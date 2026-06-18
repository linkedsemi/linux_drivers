#include "vhub.h"
#include <linux/platform_device.h>

#define DEPEVT_STATUS_CONTROL_DATA              1
#define DEPEVT_STATUS_CONTROL_STATUS            2

static struct usb_endpoint_descriptor ep0_desc = {
    .bLength = USB_DT_ENDPOINT_SIZE,
    .bDescriptorType = USB_DT_ENDPOINT,
    .bmAttributes = USB_ENDPOINT_XFER_CONTROL,
    .wMaxPacketSize  = cpu_to_le16(64),
    .bEndpointAddress = 0
};

static struct ls_vhub_ctrl_ep *ls_vhub_cur_ctrl_ep(struct ls_vhub *vhub, uint8_t ep_num)
{
    struct ls_vhub_ep *ep = &vhub->ep_pool.eps[ep_num];

    if (ep->common) {
        return &vhub->common_ep0;
    } else if (ep->dev) {
        return &ep->dev->ep0;
    }

    return &vhub->ep0;
}

static int ls_vhub_ep0_out_start(struct ls_vhub_ep *ep)
{
    dwc3_ep0_prepare_one_trb(&ep->trb->trb[0], ep->trb_dma, 8, DWC3_TRBCTL_CONTROL_SETUP, false);
    return dwc3_dep_start_transfer(ep, ep->number, ep->trb_dma, 0);
}

static int ls_vhub_ep0_stall_and_restart(struct ls_vhub_ep *ep)
{
    /* stall ep0 */
    struct ls_vhub_ctrl_ep *ctrl_ep = ls_vhub_cur_ctrl_ep(ep->vhub, ep->number);
    ls_vhub_ep_set_halt(ep, 1);
    /* switch setup state, prepare receive setup packet */
    ctrl_ep->state = EP0_SETUP_PHASE;
    return ls_vhub_ep0_out_start(ep);
}

void dwc3_ep0_prepare_one_trb(struct dwc3_trb *trb, dma_addr_t buf_ptr, uint32_t size, uint32_t type, bool chain)
{
    trb->bptrl = lower_32_bits(buf_ptr);
    trb->bptrh = upper_32_bits(buf_ptr);
    trb->size = size;
    trb->ctrl = type;
    trb->ctrl |= (DWC3_TRB_CTRL_HWO | DWC3_TRB_CTRL_ISP_IMI);
    if (chain)
        trb->ctrl |= DWC3_TRB_CTRL_CHN;
    else
        trb->ctrl |= (DWC3_TRB_CTRL_IOC | DWC3_TRB_CTRL_LST);
}

static void ls_vhub_ep0_xfer_status(struct ls_vhub *vhub, struct ls_vhub_ep *ep)
{
    struct ls_vhub_ctrl_ep *ctrl_ep = ls_vhub_cur_ctrl_ep(vhub, ep->number);

    ctrl_ep->state = EP0_STATUS_PHASE;

    if (ctrl_ep->three_stage_setup == true) {
        /* three stage, send or receive zlp */
        dwc3_ep0_prepare_one_trb(&ep->trb->trb[0], ep->trb_dma, 0, DWC3_TRBCTL_CONTROL_STATUS3, false);
    } else {
        dwc3_ep0_prepare_one_trb(&ep->trb->trb[0], ep->trb_dma, 0, DWC3_TRBCTL_CONTROL_STATUS2, false);
    }
    dwc3_dep_start_transfer(ep, ep->number, ep->trb_dma, 0);
}

static int ls_vhub_ep0_map_req(struct ls_vhub *vhub, struct ls_vhub_req *req)
{
    int ret;

    if (req->internel)
        return 0;

    ret = usb_gadget_map_request_by_dev(&vhub->pdev->dev, &req->request, req->dir);
    if (ret)
        return ret;

    req->dma_mapped = true;
    return 0;
}

static int ls_vhub_ep0_xfer_data(struct ls_vhub *vhub, struct ls_vhub_ep *ep, struct ls_vhub_req *req)
{
    /* start transfer */
    uint32_t trb_len = 0;
    int ret;

    printk("req->request.length = %d, req->dir = %d, ep->endpoint.maxpacket = %d\n", req->request.length, req->dir, ep->endpoint.maxpacket);

    if (req->request.length == 0) {
        if (!req->dir)
            trb_len = ep->endpoint.maxpacket;
        dwc3_ep0_prepare_one_trb(&ep->trb->trb[0], vhub->bounce_dma, trb_len, DWC3_TRBCTL_CONTROL_DATA, false);
    } else if (!IS_ALIGNED(req->request.length, ep->endpoint.maxpacket) && (req->dir == 0)) {
        /* 长度不为 maxpacket 整数倍的包，且是 out 方向，需要最后一个 trb 补齐 */
        uint32_t maxpacket = ep->endpoint.maxpacket;
        uint32_t rem = req->request.length % maxpacket;
        ret = ls_vhub_ep0_map_req(vhub, req);
        if (ret)
            return ret;
        dwc3_ep0_prepare_one_trb(&ep->trb->trb[0], req->request.dma, req->request.length, DWC3_TRBCTL_CONTROL_DATA, true);
        /* align to mps */
        dwc3_ep0_prepare_one_trb(&ep->trb->trb[1], vhub->bounce_dma, maxpacket - rem, DWC3_TRBCTL_CONTROL_DATA, false);
    } else if (IS_ALIGNED(req->request.length, ep->endpoint.maxpacket) && req->request.length && req->request.zero) {
        /* 最后一包等于 mps, 且需要收发 zlp */
        ret = ls_vhub_ep0_map_req(vhub, req);
        if (ret)
            return ret;
        dwc3_ep0_prepare_one_trb(&ep->trb->trb[0], req->request.dma, req->request.length, DWC3_TRBCTL_CONTROL_DATA, true);
        if (!req->dir)
            trb_len = ep->endpoint.maxpacket;
        /* prepare zlp trb */
        dwc3_ep0_prepare_one_trb(&ep->trb->trb[1], vhub->bounce_dma, trb_len, DWC3_TRBCTL_CONTROL_DATA, false);
    } else {
        /* trb length aligned mps or in direction */
        ret = ls_vhub_ep0_map_req(vhub, req);
        if (ret)
            return ret;
        dwc3_ep0_prepare_one_trb(&ep->trb->trb[0], req->request.dma, req->request.length, DWC3_TRBCTL_CONTROL_DATA, false);
    }

    /* start transfer */
    ret = dwc3_dep_start_transfer(ep, ep->number, ep->trb_dma, 0);
    if (ret) {
        printk("EP0 start transfer fail, %d!!\n", ret);
    }
    return ret;
}

static int ls_vhub_ep0_dispatch_setup(struct ls_vhub *vhub, struct ls_vhub_ep *ep, struct usb_ctrlrequest *setup_packet)
{
    if (ep->common) {
        if (vhub->address == 0)
            return ls_vhub_setup(vhub, setup_packet);

        if (!vhub->addr0_dev)
            return -ENODEV;

        return ls_vhub_dev_setup(vhub->addr0_dev, setup_packet);
    }

    if (ep->dev)
        return ls_vhub_dev_setup(ep->dev, setup_packet);

    return ls_vhub_setup(vhub, setup_packet);
}

static int ls_vhub_ep0_setup(struct ls_vhub *vhub, const union evt_buf *evt)
{
    int ret = -EINVAL;
    uint8_t ep_num = evt->depevt.phy_ep_num;
    struct ls_vhub_ep *ep = &vhub->ep_pool.eps[ep_num];
    struct ls_vhub_ctrl_ep *ctrl_ep = ls_vhub_cur_ctrl_ep(vhub, ep_num);
    struct usb_ctrlrequest *setup_packet = (struct usb_ctrlrequest *)ep->trb;

    if (ep->dev && !ep->dev->enabled) {
        goto out;
    }

    ctrl_ep->three_stage_setup = setup_packet->wLength != 0;
    ctrl_ep->expect_in = ctrl_ep->three_stage_setup && !!(setup_packet->bRequestType & USB_DIR_IN);
    ret = ls_vhub_ep0_dispatch_setup(vhub, ep, setup_packet);

out:
    if (ret) {
        /* stall ep0 */
        ls_vhub_ep0_stall_and_restart(ep);
    }

    return ret;
}

static void ls_vhub_ep0_data_complete(struct ls_vhub *vhub, const union evt_buf *evt)
{
    uint8_t ep_num = evt->depevt.phy_ep_num;
    struct ls_vhub_ep *ep0_xfer = &vhub->ep_pool.eps[ep_num];
    struct ls_vhub_ep *ep0_out = ((ep_num & 1) == 0) ? ep0_xfer : --ep0_xfer; // ep0 out
    struct ls_vhub_ep *ep0_req = ep0_out;
    struct ls_vhub_req *req;
    unsigned long flags;

    if (ep_num == 0 || ep_num == 1) {
        if (vhub->address && vhub->addr0_dev) {
            ep0_req = vhub->addr0_dev->ep0.out;
        }
    }

    ls_vhub_dev_lock(ep0_req->dev, &flags);

    /* get current ep0_req req */
    req = next_request(&ep0_req->req_list);
    if (req == NULL) {
        ls_vhub_dev_unlock(ep0_req->dev, &flags);
        return;
    }

    struct dwc3_trb *trb = ep0_xfer->trb->trb;

    uint32_t status = DWC3_TRB_SIZE_TRBSTS(trb->size);
    if (status == DWC3_TRBSTS_SETUP_PENDING) {
        /* give back gadget */
        ls_vhub_ep_gadget_giveback(ep0_req, req, -ECONNRESET);
        ls_vhub_dev_unlock(ep0_req->dev, &flags);
        return;
    }

    uint32_t remain_len = trb->size & DWC3_TRB_SIZE_MASK;
    uint32_t xfer_len = req->request.length - remain_len;
    req->request.actual += xfer_len;

    if (req->dir && xfer_len < req->request.length) {
        if (!list_empty(&ep0_req->req_list)) {
            ls_vhub_ep_gadget_giveback(ep0_req, next_request(&ep0_req->req_list), -ECONNRESET);
        }
        ls_vhub_ep0_stall_and_restart(ep0_out);
    } else {
        /* data stage complete, give back gadget */
        ls_vhub_ep_gadget_giveback(ep0_req, req, 0);
    }

    ls_vhub_dev_unlock(ep0_req->dev, &flags);
}

static void ls_vhub_ep0_status(struct ls_vhub *vhub, const union evt_buf *evt)
{
    unsigned long flags;
    uint8_t ep_num = evt->depevt.phy_ep_num & ~BIT(0);
    struct ls_vhub_ep *ep0_out = &vhub->ep_pool.eps[ep_num];
    struct ls_vhub_ctrl_ep *ctrl_ep = ls_vhub_cur_ctrl_ep(vhub, ep_num);

    ls_vhub_dev_lock(ep0_out->dev, &flags);
    /* update ep0 state */
    ctrl_ep->state = EP0_SETUP_PHASE;

    struct ls_vhub_req *req = next_request(&ep0_out->req_list);
    if (req != NULL) {
        /* two stage transfer complete */
        ls_vhub_ep_gadget_giveback(ep0_out, req, 0);
    }
    /* prepare reveice next setup ppacket */
    ls_vhub_ep0_out_start(ep0_out);

    ls_vhub_dev_unlock(ep0_out->dev, &flags);
}

static void ls_vhub_ep0_xfer_notready(struct ls_vhub *vhub, const union evt_buf *evt)
{
    uint8_t ep_num = evt->depevt.phy_ep_num;
    struct ls_vhub_ep *ep = &vhub->ep_pool.eps[ep_num];

    switch (evt->depevt.evt_status) {
    case DEPEVT_STATUS_CONTROL_DATA:
        break;
    case DEPEVT_STATUS_CONTROL_STATUS:
        ls_vhub_ep0_xfer_status(vhub, ep);
        break;
    default:
        break;
    }
}

static void ls_vhub_ep0_xfer_complete(struct ls_vhub *vhub, const union evt_buf *evt)
{
    struct ls_vhub_ctrl_ep *ctrl_ep = ls_vhub_cur_ctrl_ep(vhub, evt->depevt.phy_ep_num);
    struct ls_vhub_ep *ep = &vhub->ep_pool.eps[evt->depevt.phy_ep_num];
    unsigned long flags;

    ls_vhub_dev_lock(ep->dev, &flags);
    ep->transfer_started = 0;
    ep->res_idx = 0;
    ls_vhub_dev_unlock(ep->dev, &flags);

    switch (ctrl_ep->state) {
    case EP0_SETUP_PHASE:
        ls_vhub_ep0_setup(vhub, evt);
        break;
    case EP0_DATA_PHASE:
        ls_vhub_ep0_data_complete(vhub, evt);
        break;
    case EP0_STATUS_PHASE:
        ls_vhub_ep0_status(vhub, evt);
        break;
    default:
        break;
    }
}

static int ls_vhub_ep0_queue(struct usb_ep *ep, struct usb_request *request, gfp_t gfp_flags)
{
    int ret = 0;
    struct ls_vhub_ep *ep0 = container_of(ep, struct ls_vhub_ep, endpoint);
    struct ls_vhub_ep *lock_ep = ep0;
    struct ls_vhub_req *req = container_of(request, struct ls_vhub_req, request);
    struct ls_vhub *vhub = ep0->vhub;
    unsigned long flags;
    struct ls_vhub_ctrl_ep *ctrl_ep;

    if (ep0->dev && ep0->dev->enabled == false) {
        printk("device not enabled, queue fail!!\n");
        return -ENOTCONN;
    }

    req->request.actual	= 0;
    req->request.status	= -EINPROGRESS;

    ls_vhub_dev_lock(lock_ep->dev, &flags);
    list_add_tail(&req->node, &ep0->req_list);

    /* get actual transfer ep0 */
    if (ep0->dev && ep0->dev->address == 0) {
        ep0 = vhub->common_ep0.out;
    }
    ctrl_ep = ls_vhub_cur_ctrl_ep(vhub, ep0->number);
    /* current dir */
    req->dir = ctrl_ep->expect_in;

    if (ctrl_ep->three_stage_setup) {
        ctrl_ep->state = EP0_DATA_PHASE;
        ls_vhub_ep0_xfer_data(vhub, ep0 + ctrl_ep->expect_in, req);
    }

    ls_vhub_dev_unlock(lock_ep->dev, &flags);

    return ret;
}

static int ls_vhub_ep_dequeue(struct usb_ep *ep, struct usb_request *request)
{
    struct ls_vhub_ep *ep0 = container_of(ep, struct ls_vhub_ep, endpoint);
    struct ls_vhub_req *req = container_of(request, struct ls_vhub_req, request);
    struct ls_vhub_req *iter, *tmp;
    unsigned long flags;
    int ret = -EINVAL;

    ls_vhub_dev_lock(ep0->dev, &flags);
    list_for_each_entry_safe(iter, tmp, &ep0->req_list, node) {
        if (iter != req)
            continue;

        if (next_request(&ep0->req_list) == req)
            ls_vhub_ep_stop_transfer(ep0);

        ls_vhub_ep_gadget_giveback(ep0, req, -ECONNRESET);
        ret = 0;
        break;
    }
    ls_vhub_dev_unlock(ep0->dev, &flags);

    return ret;
}

static int ls_vhub_ep0_set_halt(struct usb_ep *ep, int value)
{
    struct ls_vhub_ep *ep0 = container_of(ep, struct ls_vhub_ep, endpoint);
    unsigned long flags;

    ls_vhub_dev_lock(ep0->dev, &flags);
    if (value) {
        ls_vhub_ep0_stall_and_restart(ep0);
    } else {
        ep0->stall = 0;
    }
    ls_vhub_dev_unlock(ep0->dev, &flags);

    return 0;
}

static int ls_vhub_ep_set_wedge(struct usb_ep *ep)
{
    struct ls_vhub_ep *ep0 = container_of(ep, struct ls_vhub_ep, endpoint);
    unsigned long flags;
    printk("ls_vhub_ep_set_wedge %d\n", ep0->number);

    ls_vhub_dev_lock(ep0->dev, &flags);
    dwc3_dep_set_stall(ep0);
    ls_vhub_dev_unlock(ep0->dev, &flags);

    return 0;
}

static const struct usb_ep_ops _ep0_ops = {
    .alloc_request = ls_vhub_ep_alloc_request,
    .free_request = ls_vhub_ep_free_request,
    .queue = ls_vhub_ep0_queue, // gadget driver call
    .dequeue = ls_vhub_ep_dequeue,
    .set_halt = ls_vhub_ep0_set_halt,
    .set_wedge = ls_vhub_ep_set_wedge,
};

int ls_vhub_ep0_handle(struct ls_vhub *vhub, const union evt_buf *evt)
{
    enum ep_evt evt_type = evt->depevt.ep_evt_type;

    switch (evt_type) {
    case DEPEVT_XferComplete:
        ls_vhub_ep0_xfer_complete(vhub, evt);
        break;
    case DEPEVT_XferNotReady:
        ls_vhub_ep0_xfer_notready(vhub, evt);
    break;
    case DEPEVT_EPCmdCmplt:
        break;
    default:
        break;
    }

    return 0;
}

int ls_vhub_ep0_init(struct ls_vhub *vhub, struct ls_vhub_dev *dev, struct ls_vhub_ep *ep)
{
    ep->endpoint.desc = &ep0_desc;
    INIT_LIST_HEAD(&ep->endpoint.ep_list);
    INIT_LIST_HEAD(&ep->req_list);

    ep->endpoint.ops = &_ep0_ops;
    ep->endpoint.name = "ep0";
    ep->endpoint.caps.type_control = true;
    usb_ep_set_maxpacket_limit(&ep->endpoint, 64);
    ep->ctrl = true;
    ep->dev = dev;
    ep->vhub = vhub;

    if (dev) {
        /* insert dev ep list */
        list_add_tail(&ep->dev_node, &dev->ep_list);
    }

    return 0;
}

