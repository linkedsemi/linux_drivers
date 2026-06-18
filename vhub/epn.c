#include "vhub.h"
#include <linux/platform_device.h>

static int ls_vhub_epn_kick_transfer(struct ls_vhub_ep *epn);

static int ls_vhub_epn_xfer_complete(struct ls_vhub_ep *epn)
{
    int ret = 0;
    struct ls_vhub_req *req;
    uint32_t remain;
    struct dwc3_trb *trb;
    unsigned long flags;

    ls_vhub_dev_lock(epn->dev, &flags);
    req = next_request(&epn->req_list);
    epn->transfer_started = 0;
    epn->res_idx = 0;

    if (!req) {
        ls_vhub_dev_lock(epn->dev, &flags);
        return 0;
    }

    trb = epn->trb->trb;
    remain = trb->size & DWC3_TRB_SIZE_MASK;
    req->request.actual = req->request.length - remain;
    req->request.status = 0;

    if (req->chain) {
        trb++;
        trb->ctrl &= ~DWC3_TRB_CTRL_HWO;
        req->chain = false;
    }
    ls_vhub_ep_gadget_giveback(epn, req, 0);

    req = next_request(&epn->req_list);
    if (req) {
        /* prepare next */
        ret = ls_vhub_epn_kick_transfer(epn);
    }
    ls_vhub_dev_unlock(epn->dev, &flags);

    return ret;
}

int ls_vhub_epn_handle(struct ls_vhub *vhub, const union evt_buf *evt)
{
    enum ep_evt evt_type = evt->depevt.ep_evt_type;
    uint8_t ep_num = evt->depevt.phy_ep_num;
    struct ls_vhub_ep *ep = &vhub->ep_pool.eps[ep_num];

    switch (evt_type) {
    case DEPEVT_XferComplete:
        printk("ls_vhub_epn_handle: XferComplete\n");
        return ls_vhub_epn_xfer_complete(ep);
    case DEPEVT_XferNotReady:
        printk("ls_vhub_epn_handle: XferNotReady\n");
        break;
    case DEPEVT_EPCmdCmplt:
        printk("ls_vhub_epn_handle: EPCmdCmplt\n");
        break;
    default:
        break;
    }

    return 0;
}

static int ls_vhub_epn_enable(struct usb_ep *ep, const struct usb_endpoint_descriptor *desc)
{
    struct ls_vhub_ep *epn = container_of(ep, struct ls_vhub_ep, endpoint);
    unsigned long flags;
    int ret;

    ls_vhub_dev_lock(epn->dev, &flags);
    /* enable ep */
    epn->endpoint.address = desc->bEndpointAddress;
    epn->endpoint.desc = desc;

    ret = ls_vhub_ep_enable(epn);
    if (ret == 0) {
        ls_vhub_ep_map(epn);
    }
    ls_vhub_dev_unlock(epn->dev, &flags);

    return ret;
}

static int ls_vhub_epn_disable(struct usb_ep *ep)
{
    struct ls_vhub_ep *epn = container_of(ep, struct ls_vhub_ep, endpoint);
    struct ls_vhub *vhub = epn->vhub;
    unsigned long flags;

    if (epn->stall)
        dwc3_dep_clear_stall(epn);
    /* stop transfer */
    ls_vhub_ep_stop_transfer(epn);
    /* disable ep */
    ls_vhub_ep_disable(epn);

    epn->stall = 0;
    epn->wedge = 0;
    list_del_init(&epn->endpoint.ep_list);
    list_del_init(&epn->dev_node);

    ls_vhub_dev_lock(epn->dev, &flags);
    while (!list_empty(&epn->req_list)) {
        struct ls_vhub_req *req = next_request(&epn->req_list);
        ls_vhub_ep_gadget_giveback(epn, req, -ESHUTDOWN);
    }
    /* free epn */
    ls_vhub_ep_free(&vhub->ep_pool, epn);
    ls_vhub_dev_unlock(epn->dev, &flags);

    return 0;
}

static bool ls_vhub_needs_extra_trb(struct ls_vhub_ep *epn, struct ls_vhub_req *req)
{
    unsigned int maxp = usb_endpoint_maxp(epn->endpoint.desc);
    unsigned int rem = req->request.length % maxp;

    if ((req->request.length && req->request.zero && !rem &&
         !usb_endpoint_xfer_isoc(epn->endpoint.desc)) || 
         (!req->dir && rem)) {
            req->chain = true;
            return true;
        }

    return false;
}

static void ls_vhub_prepare_one_trb(struct ls_vhub_ep *epn, struct dwc3_trb *trb, 
                                        dma_addr_t dma_buf, uint32_t size, bool chain)
{
    trb->bptrl = lower_32_bits(dma_buf);
    trb->bptrh = upper_32_bits(dma_buf);
    trb->size = DWC3_TRB_SIZE_LENGTH(size);

    switch (usb_endpoint_type(epn->endpoint.desc)) {
    case USB_ENDPOINT_XFER_CONTROL:
        trb->ctrl = DWC3_TRBCTL_CONTROL_SETUP;
        break;
    case USB_ENDPOINT_XFER_ISOC:
        break;
    case USB_ENDPOINT_XFER_BULK:
    case USB_ENDPOINT_XFER_INT:
        trb->ctrl = DWC3_TRBCTL_NORMAL;
        break;
    default:
        break;
    }

    if (chain) {
        trb->ctrl |= DWC3_TRB_CTRL_CHN;
    } else {
        trb->ctrl |= DWC3_TRB_CTRL_IOC | DWC3_TRB_CTRL_LST;
    }

    trb->ctrl |= DWC3_TRB_CTRL_HWO;
}

static int ls_vhub_epn_kick_transfer(struct ls_vhub_ep *epn)
{
    struct usb_ep *ep = &epn->endpoint;
    struct ls_vhub *vhub = epn->vhub;
    struct ls_vhub_req *req = next_request(&epn->req_list);
    int ret;

    uint32_t maxp = usb_endpoint_maxp(ep->desc);
    uint32_t rem = req->request.length % maxp;
    bool extra_trb = ls_vhub_needs_extra_trb(epn, req);

    if (req->internel == false) {
        ret = usb_gadget_map_request_by_dev(&vhub->pdev->dev, &req->request, req->dir);
        if (ret)
            return ret;
        req->dma_mapped = true;
    }

    printk("kick_transfer number: %d, extra_trb: %d, rem = %d, maxp = %d, length = %d, internel = %d\n", epn->number, extra_trb, rem, maxp, req->request.length, req->internel);
    /* Prepare a normal TRB */
    if (req->dir || req->request.length) {
        ls_vhub_prepare_one_trb(epn, &epn->trb->trb[0], req->request.dma, req->request.length, extra_trb);
    }

    /* Prepare extra TRBs for ZLP and MPS OUT transfer alignment */
    if ((!req->dir && !req->request.length) || extra_trb) {
        ls_vhub_prepare_one_trb(epn, &epn->trb->trb[1], epn->vhub->bounce_dma, req->dir ? 0 : maxp - rem, false);
    }

    /* start transfer */
    ret = dwc3_dep_start_transfer(epn, epn->number, epn->trb_dma, 0);
    if (ret) {
        /* stop transfer */
        ls_vhub_ep_stop_transfer(epn);
        ls_vhub_ep_gadget_giveback(epn, req, -ECONNRESET);
    }

    return ret;
}

static int ls_vhub_epn_queue(struct usb_ep *ep, struct usb_request *request, gfp_t gfp_flags)
{
    struct ls_vhub_ep *epn = container_of(ep, struct ls_vhub_ep, endpoint);
    struct ls_vhub_req *req = container_of(request, struct ls_vhub_req, request);
    unsigned long flags;
    int ret = 0;

    ls_vhub_dev_lock(epn->dev, &flags);
    if (!epn->enabled) {
        ret = -ESHUTDOWN;
        goto out;
    }

    req->request.actual = 0;
    req->request.status = -EINPROGRESS;
    list_add_tail(&req->node, &epn->req_list);
    if (next_request(&epn->req_list) != req) {
        // 单次 req 必须等着上次完成，才能执行下一个 req，暂时不考虑支持 UPDATETRANSFER，太复杂
        printk("port[%d], ep[%s] req list not empty\n", epn->dev->port_index, ep->name);
        goto out;
    }
    ret = ls_vhub_epn_kick_transfer(epn);

out:
    ls_vhub_dev_unlock(epn->dev, &flags);
    return ret;
}

static int ls_vhub_epn_dequeue(struct usb_ep *ep, struct usb_request *request)
{
    struct ls_vhub_ep *epn = container_of(ep, struct ls_vhub_ep, endpoint);
    struct ls_vhub_req *req = container_of(request, struct ls_vhub_req, request);
    struct ls_vhub_req *iter, *tmp;
    unsigned long flags;
    bool active = false;
    int ret = -EINVAL;

    ls_vhub_dev_lock(epn->dev, &flags);
    list_for_each_entry_safe(iter, tmp, &epn->req_list, node) {
        if (iter != req)
            continue;

        /* 当前 req 可能已经被提交给了控制器 */
        active = next_request(&epn->req_list) == req;
        if (active)
            ls_vhub_ep_stop_transfer(epn);

        ls_vhub_ep_gadget_giveback(epn, req, -ECONNRESET);
        ret = 0;
        break;
    }

    if (!ret && active && epn->enabled) {
        req = next_request(&epn->req_list);
        if (req) {
            ret = ls_vhub_epn_kick_transfer(epn);
            if (ret)
                ls_vhub_ep_gadget_giveback(epn, req, ret);
        }
    }
    ls_vhub_dev_unlock(epn->dev, &flags);

    return ret;
}

static int ls_vhub_epn_set_halt(struct usb_ep *ep, int value)
{
    struct ls_vhub_ep *epn = container_of(ep, struct ls_vhub_ep, endpoint);
    int ret;
    unsigned long flags;
    printk("ls_vhub_epn_set_halt %d\n", epn->number);

    ls_vhub_dev_lock(epn->dev, &flags);
    if (value) {
        if (!list_empty(&epn->req_list))
            ret = -EAGAIN;
        else
            ret = dwc3_dep_set_stall(epn);
        if (ret)
            goto out;
        epn->stall = 1;
        epn->wedge = 0;
    } else {
        if (epn->wedge) {
            ret = 0;
            goto out;
        }
        ret = dwc3_dep_clear_stall(epn);
        if (!ret)
            epn->stall = 0;
    }

out:
    ls_vhub_dev_unlock(epn->dev, &flags);
    return ret;
}

static int ls_vhub_epn_set_wedge(struct usb_ep *ep)
{
    struct ls_vhub_ep *epn = container_of(ep, struct ls_vhub_ep, endpoint);
    int ret;
    unsigned long flags;
    printk("ls_vhub_epn_set_wedge %d\n", epn->number);

    ls_vhub_dev_lock(epn->dev, &flags);
    ret = dwc3_dep_set_stall(epn);
    if (!ret) {
        epn->stall = 1;
        epn->wedge = 1;
    }
    ls_vhub_dev_unlock(epn->dev, &flags);

    return ret;
}

static const struct usb_ep_ops _epn_ops = {
    .enable = ls_vhub_epn_enable,
    .disable = ls_vhub_epn_disable,
    .alloc_request = ls_vhub_ep_alloc_request,
    .free_request = ls_vhub_ep_free_request,
    .queue = ls_vhub_epn_queue,
    .dequeue = ls_vhub_epn_dequeue,
    .set_halt = ls_vhub_epn_set_halt,
    .set_wedge = ls_vhub_epn_set_wedge
};

int ls_vhub_epn_init(struct ls_vhub *vhub, struct ls_vhub_dev *dev, struct ls_vhub_ep *ep)
{
    uint8_t dir_in = ep->number & 0x1;

    /* layze alloc */
    if (!ep->trb) {
        ep->trb = dma_alloc_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), &ep->trb_dma, GFP_KERNEL);
        if (!ep->trb)
            return -ENOMEM;
    }

    INIT_LIST_HEAD(&ep->req_list);
    INIT_LIST_HEAD(&ep->endpoint.ep_list);
    INIT_LIST_HEAD(&ep->dev_node);
    ep->endpoint.ops = &_epn_ops;
    snprintf(ep->name, sizeof(ep->name), "ep%u%s", ep->number >> 1,dir_in ? "in" : "out");

    if (dev) {
        ep->endpoint.name = ep->name;
        /* insert dev node */
        list_add_tail(&ep->dev_node, &dev->ep_list);
    }

    ep->endpoint.caps.type_control = false;
    ep->endpoint.caps.type_bulk = true;
    ep->endpoint.caps.type_int = true;
    ep->endpoint.caps.type_iso = false;
    ep->endpoint.caps.dir_in = dir_in;
    ep->endpoint.caps.dir_out = !dir_in;

    ep->common = false;
    ep->ctrl = false;
    ep->resource = false;
    ep->dev = dev;
    ep->vhub = vhub;

    return 0;
}