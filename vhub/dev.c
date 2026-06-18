#include <linux/usb.h>
#include <linux/usb/hcd.h>
#include <linux/hid.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_pci.h>
#include <linux/of_platform.h>
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/kthread.h>
#include <linux/dma-mapping.h>
#include <linux/usb/gadget.h>
#include <linux/usb/hcd.h>
#include "vhub.h"

#define gadget_to_vdev(g)   (dev_get_platdata(&g->dev))

static struct ls_vhub_ep *_wIndex_to_dep(struct ls_vhub_dev *dev, __le16 wIndex_le);

static void ep0_internal_complete(struct usb_ep *ep, struct usb_request *req)
{
    /* internal control replies don't need upper-layer notification */
}

struct usb_request *ls_vhub_ep_alloc_request(struct usb_ep *ep, gfp_t gfp_flags)
{
    /* alloc request */
    struct ls_vhub_ep *epn = container_of(ep, struct ls_vhub_ep, endpoint);
    struct ls_vhub_req *req = kzalloc(sizeof(struct ls_vhub_req), gfp_flags);
    if (!req)
        return NULL;

    req->internel = false;
    req->dir = epn->number & 0x1;

    return &req->request;
}

void ls_vhub_ep_free_request(struct usb_ep *ep, struct usb_request *request)
{
    struct ls_vhub_req *req = container_of(request, struct ls_vhub_req, request);
    kfree(req);
}

static int ep0_delegate_req(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl)
{
    if (!dev->driver || !dev->driver->setup)
        return -ENODEV;
    return dev->driver->setup(dev->gadget, ctrl);
}

static int ep0_reply(struct ls_vhub_dev *dev, const void *data, uint16_t len)
{
    struct ls_vhub_req *req = &dev->ep0.req;

    if (len > dev->ep0.data_len)
        return -EINVAL;

    memcpy(dev->ep0.data, data, len);
    req->request.buf = dev->ep0.data;
    req->request.dma = dev->ep0.data_dma;
    req->request.length = len;
    req->request.complete = ep0_internal_complete;
    req->dma_mapped = false;
    req->internel = true;

    return dev->ep0.out->endpoint.ops->queue(&dev->ep0.out->endpoint,
                                             &req->request, GFP_ATOMIC);
}

static int ep0_set_address(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl)
{
    uint16_t wValue = le16_to_cpu(ctrl->wValue);
    uint16_t wIndex = le16_to_cpu(ctrl->wIndex);
    uint16_t wLength = le16_to_cpu(ctrl->wLength);
    unsigned long flags;

    if (wIndex || wLength || wValue > 127)
        return -EINVAL;

    ls_vhub_dev_lock(dev, &flags);
    dev->address = wValue & 0x7f;
    printk("port %d set address %d\n", dev->port_index, dev->address);

    ls_vhub_ep_enable(dev->ep0.out);
    ls_vhub_ep_enable(dev->ep0.in);
    ls_vhub_ep_map(dev->ep0.out);
    ls_vhub_ep_map(dev->ep0.in);
    dwc3_ep0_prepare_one_trb(dev->ep0.out->trb->trb, dev->ep0.out->trb_dma, 8, DWC3_TRBCTL_CONTROL_SETUP, false);
    dwc3_dep_start_transfer(dev->ep0.out, dev->ep0.out->number, dev->ep0.out->trb_dma, 0);
    if (dev->vhub->addr0_dev == dev)
        dev->vhub->addr0_dev = NULL;
    ls_vhub_dev_unlock(dev, &flags);

    usb_gadget_set_state(dev->gadget, USB_STATE_ADDRESS);
    return 0;
}

static int ep0_get_status(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl)
{
    uint16_t status = 0;
    uint16_t wLength = le16_to_cpu(ctrl->wLength);
    struct ls_vhub_ep *ep;

    switch (ctrl->bRequestType & USB_RECIP_MASK) {
    case USB_RECIP_DEVICE:
        if (dev->gadget->is_selfpowered)
            status |= BIT(0);
        break;
    case USB_RECIP_INTERFACE:
        break;
    case USB_RECIP_ENDPOINT:
        ep = _wIndex_to_dep(dev, ctrl->wIndex);
        if (!ep)
            return -EINVAL;
        if (ep->stall)
            status |= 1;
        break;
    default:
        return -EINVAL;
    }

    status = cpu_to_le16(status);
    return ep0_reply(dev, &status, min_t(uint16_t, wLength, 2));
}

static int ep0_set_config(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl)
{
    int ret;
    enum usb_device_state state = dev->gadget->state;
    uint32_t cfg = le16_to_cpu(ctrl->wValue);

    switch (state) {
    case USB_STATE_DEFAULT:
        return -EINVAL;
    case USB_STATE_ADDRESS:
        ret = ep0_delegate_req(dev, ctrl);
        if (cfg && !ret)
            usb_gadget_set_state(dev->gadget, USB_STATE_CONFIGURED);
    break;
    case USB_STATE_CONFIGURED:
        ret = ep0_delegate_req(dev, ctrl);
        if (!cfg && !ret)
            usb_gadget_set_state(dev->gadget, USB_STATE_ADDRESS);
        break;
    default:
        ret = -EINVAL;
    }

    return ret;
}

static int dwc3_ep0_handle_device(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl, int set)
{
    u32 wValue;
    u32 wIndex;
    int ret = 0;

    wValue = le16_to_cpu(ctrl->wValue);
    wIndex = le16_to_cpu(ctrl->wIndex);

    switch (wValue) {
    case USB_DEVICE_REMOTE_WAKEUP:
        break;

    case USB_DEVICE_U1_ENABLE:
        break;
    case USB_DEVICE_U2_ENABLE:
        break;
    case USB_DEVICE_LTM_ENABLE:
        ret = -EINVAL;
        break;
    case USB_DEVICE_TEST_MODE:
        break;
    default:
        ret = -EINVAL;
    }

    return ret;
}

static int dwc3_ep0_handle_intf(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl, int set)
{
    uint32_t wValue = le16_to_cpu(ctrl->wValue);

    switch (wValue) {
    case USB_INTRF_FUNC_SUSPEND:
        return ep0_delegate_req(dev, ctrl);
    }

    return -EINVAL;
}

static struct ls_vhub_ep *_wIndex_to_dep(struct ls_vhub_dev *dev, __le16 wIndex_le)
{
    struct ls_vhub_ep *ep, *tmp;
    uint8_t address = le16_to_cpu(wIndex_le);

    list_for_each_entry_safe(ep, tmp, &dev->ep_list, dev_node) {
        if (ep->endpoint.address == address)
            return ep;
    }
    return NULL;
}

static int ls_vhub_ep_remove_req(struct ls_vhub_ep *ep, int status)
{
    while (!list_empty(&ep->req_list)) {
        struct ls_vhub_req *req = next_request(&ep->req_list);
        ls_vhub_ep_gadget_giveback(ep, req, status);
    }
    return 0;
}

int ls_vhub_ep_set_halt(struct ls_vhub_ep *ep, uint8_t set)
{
    int ret;
    if (set) {
        if (!list_empty(&ep->req_list))
            return -EAGAIN;

        ret = dwc3_dep_set_stall(ep);
        if (ret) {
            printk("failed to clear STALL on %s\n", ep->name);
            return ret;
        }
        ep->stall = 1;
    } else {
        /* ep0 don't clear  */
        if (ep->number <= 1) {
            ep->stall = 1;
            ep->wedge = 1;
            return 0;
        }

        /* 
            Command 8: End Transfer (DEPENDXFER)
                After receiving a ClearFeature (STALL) control transfer, software issues End Transfer followed by Clear Stall, followed by Start Transfer.
        */

        ls_vhub_ep_stop_transfer(ep);
        ls_vhub_ep_remove_req(ep, -EPIPE);
        /* clear stall */
        ret = dwc3_dep_clear_stall(ep);
        if (!ret) {
            ep->stall = 0;
            ep->wedge = 0;
        }
    }

    return ret;
}

static int dwc3_ep0_handle_endpoint(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl, int set)
{
    uint32_t wValue;
    wValue = le16_to_cpu(ctrl->wValue);
    struct ls_vhub_ep *epn;

    switch (wValue) {
    case USB_ENDPOINT_HALT:
        epn = _wIndex_to_dep(dev, ctrl->wIndex);
        if (epn == NULL)
            return -EINVAL;

        if (set)
            return ls_vhub_ep_set_halt(epn, set);
        if (epn->wedge)
            return 0;

        return ls_vhub_ep_set_halt(epn, set);
    default:
        return -EINVAL;
    }
}

static int ep0_handle_feature(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl, int set)
{
    u32 recip;
    int ret;

    recip = ctrl->bRequestType & USB_RECIP_MASK;

    switch (recip) {
    case USB_RECIP_DEVICE:
        ret = dwc3_ep0_handle_device(dev, ctrl, set);
        break;
    case USB_RECIP_INTERFACE:
        ret = dwc3_ep0_handle_intf(dev, ctrl, set);
        break;
    case USB_RECIP_ENDPOINT:
        ret = dwc3_ep0_handle_endpoint(dev, ctrl, set);
        break;
    default:
        ret = -EINVAL;
    }

    return ret;
}

static int ep0_std_req(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl)
{
    int ret = 0;
    switch (ctrl->bRequest) {
    case USB_REQ_GET_STATUS:
        ret = ep0_get_status(dev, ctrl);
        break;
    case USB_REQ_CLEAR_FEATURE:
        ret = ep0_handle_feature(dev, ctrl, 0);
        break;
    case USB_REQ_SET_FEATURE:
        ret = ep0_handle_feature(dev, ctrl, 1);
        break;
    case USB_REQ_SET_ADDRESS:
        ret = ep0_set_address(dev, ctrl);
        break;
    case USB_REQ_SET_CONFIGURATION:
        ret = ep0_set_config(dev, ctrl);
        break;
    case USB_REQ_SET_SEL:
        ret = -EOPNOTSUPP;
        break;
    case USB_REQ_SET_ISOCH_DELAY:
        ret = -EOPNOTSUPP;
        break;
    default:
        if (ctrl->bRequest == USB_REQ_GET_DESCRIPTOR && (ctrl->wValue >> 8) == USB_DT_DEBUG) {
            return -EOPNOTSUPP;
        }
        ret = ep0_delegate_req(dev, ctrl);
    }

    return ret;
}

int ls_vhub_dev_setup(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl)
{
    int ret;
    printk("%s: port = %d, bRequestType %02x, bRequest %02x, wValue %04x, wIndex %04x, wLength %04x\n",
    __func__, dev->port_index, ctrl->bRequestType, ctrl->bRequest,
    le16_to_cpu(ctrl->wValue), le16_to_cpu(ctrl->wIndex),
    le16_to_cpu(ctrl->wLength));

    if ((ctrl->bRequestType & USB_TYPE_MASK) == USB_TYPE_STANDARD)
        ret = ep0_std_req(dev, ctrl);
    else
        ret = ep0_delegate_req(dev, ctrl);

    return ret;
}

static void ls_vhub_dev_release(struct device *dev)
{
    kfree(dev);
}


static int udc_pullup(struct usb_gadget *gadget, int is_on)
{
    struct ls_vhub_dev *dev = gadget_to_vdev(gadget);
    struct ls_vhub *vhub = dev->vhub;
    if (is_on) {
        printk("device connected\n");
        ls_vhub_attach(vhub, dev->port_index);
    } else {
        printk("device disconnected\n");
        ls_vhub_detach(vhub, dev->port_index);
    }

    return 0;
}

static int udc_start(struct usb_gadget *gadget, struct usb_gadget_driver *driver)
{
    struct ls_vhub_dev *dev = gadget_to_vdev(gadget);
    struct ls_vhub *vhub = dev->vhub;
    unsigned long flags;

    dev->ep0.data_len = 64;
    /* alloc internel usr data dma buffer */
    dev->ep0.data = dma_alloc_coherent(&vhub->pdev->dev, dev->ep0.data_len, &dev->ep0.data_dma, GFP_KERNEL);
    /* alloc trb dma buffer */
    dev->ep0.out->trb = dma_alloc_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), &dev->ep0.out->trb_dma, GFP_KERNEL);
    dev->ep0.in->trb = dma_alloc_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), &dev->ep0.in->trb_dma, GFP_KERNEL);
    /* nomem */
    if (!dev->ep0.data || !dev->ep0.out->trb || !dev->ep0.in->trb) {
        if (dev->ep0.data) {
            dma_free_coherent(&vhub->pdev->dev, dev->ep0.data_len, dev->ep0.data, dev->ep0.data_dma);
        }
        if (dev->ep0.out->trb) {
            dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), dev->ep0.out->trb, dev->ep0.out->trb_dma);
        }
        if (dev->ep0.in->trb) {
            dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), dev->ep0.in->trb, dev->ep0.in->trb_dma);
        }
        return -ENOMEM;
    }

    ls_vhub_dev_lock(dev, &flags);
    dev->driver = driver;
    dev->gadget->is_selfpowered = 1;
    ls_vhub_dev_unlock(dev, &flags);

    return 0;
}

static int udc_stop(struct usb_gadget *gadget)
{
    struct ls_vhub_dev *dev = gadget_to_vdev(gadget);
    struct ls_vhub *vhub = dev->vhub;
    unsigned long flags;

    ls_vhub_dev_lock(dev, &flags);

    dev->enabled = 0;
    dev->driver = NULL;
    dev->address = 0;
    /* remove req */
    ls_vhub_ep_remove_req(dev->ep0.out, -ESHUTDOWN);
    ls_vhub_dev_unlock(dev, &flags);

    /* disable ep0 */
    ls_vhub_ep_stop_transfer(dev->ep0.out);
    ls_vhub_ep_stop_transfer(dev->ep0.in);
    ls_vhub_ep_disable(dev->ep0.out);
    ls_vhub_ep_disable(dev->ep0.in);
    /* unmap */
    dev->ep0.out->map->value = 0;
    dev->ep0.in->map->value = 0;

    /* free trb */
    if (dev->ep0.out->trb)
        dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), dev->ep0.out->trb, dev->ep0.out->trb_dma);
    if (dev->ep0.in->trb)
        dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), dev->ep0.in->trb, dev->ep0.in->trb_dma);
    if (dev->ep0.data)
        dma_free_coherent(&vhub->pdev->dev, dev->ep0.data_len,  dev->ep0.data, dev->ep0.data_dma);

    return 0;
}

static struct usb_ep *udc_match_ep(struct usb_gadget *gadget, struct usb_endpoint_descriptor *desc, struct usb_ss_ep_comp_descriptor *ss_desc)
{
    struct ls_vhub_dev *dev = gadget_to_vdev(gadget);
    struct ls_vhub *vhub = dev->vhub;
    struct usb_ep *ep;
    struct ls_vhub_ep *epn;
    unsigned long flags;

    ls_vhub_dev_lock(dev, &flags);

    list_for_each_entry(ep, &gadget->ep_list, ep_list) {
        if (usb_gadget_ep_match_desc(gadget, ep, desc, ss_desc)) {
            ls_vhub_dev_unlock(dev, &flags);
            return ep;
        }
    }

    epn = ls_vhub_ep_alloc(&vhub->ep_pool, usb_endpoint_dir_in(desc));
    if (!epn) {
        ls_vhub_dev_unlock(dev, &flags);
        return NULL;
    }
    ls_vhub_dev_unlock(dev, &flags);

    if (ls_vhub_epn_init(vhub, dev, epn)) {
        ls_vhub_dev_lock(dev, &flags);
        ls_vhub_ep_free(&vhub->ep_pool, epn);
        ls_vhub_dev_unlock(dev, &flags);
        return NULL;
    }

    list_add_tail(&epn->endpoint.ep_list, &gadget->ep_list);
    printk("[%s] allocated new endpoint [%d]\n", dev->udev->kobj.name, epn->number);

    return &epn->endpoint;
}

int ls_vhub_ep_gadget_giveback(struct ls_vhub_ep *ep, struct ls_vhub_req *req, int status)
{
    req->request.status = status;
    list_del_init(&req->node);

    if (ep->dev && req->dma_mapped) {
        /* unmap request dma buffer */
        usb_gadget_unmap_request_by_dev(&ep->vhub->pdev->dev, &req->request, req->dir);
        req->dma_mapped = false;
    }

    /* notify upper layer */
    if (ep->dev)
        spin_unlock(&ep->dev->lock);

    usb_gadget_giveback_request(&ep->endpoint, &req->request);
    if (ep->dev)
        spin_lock(&ep->dev->lock);

    return 0;
}

int ls_vhub_dev_reset(struct ls_vhub *vhub, uint8_t port_idx)
{
    struct ls_pcie_vhub_port *port = &vhub->ports[port_idx];
    struct ls_vhub_dev *dev = &port->dev;
    unsigned long flags;

    if (!dev->driver)
        return 0;

    dev->address = 0;

    if (dev->enabled) {
        /* notify upper layer */
        usb_gadget_udc_reset(dev->gadget, dev->driver);
        /* stop and reset ep0 */
        ls_vhub_dev_lock(dev, &flags);
        ls_vhub_ep_stop_transfer(dev->ep0.out);
        ls_vhub_ep_stop_transfer(dev->ep0.in);
        dev->ep0.out->stall = 0;
        dev->ep0.in->stall = 0;
        dev->ep0.out->wedge = 0;
        dev->ep0.in->wedge = 0;
        dev->ep0.state = EP0_SETUP_PHASE;
        ls_vhub_ep_disable(dev->ep0.out);
        ls_vhub_ep_disable(dev->ep0.in);
        ls_vhub_dev_unlock(dev, &flags);
        /* remove ep0 req */
        ls_vhub_ep_remove_req(dev->ep0.out, -ESHUTDOWN);
    }
    dev->enabled = 1;

    return 0;
}

static void ls_vhub_gadget_release(struct device *dev)
{
    struct usb_gadget *gadget = container_of(dev, struct usb_gadget, dev);
    kfree(gadget);
}

static const struct usb_gadget_ops _gadget_ops = {
    .pullup = udc_pullup,
    .udc_start	= udc_start,
    .udc_stop	= udc_stop,
    .match_ep = udc_match_ep
};

int ls_vhub_dev_init(struct ls_vhub *vhub, uint8_t port_idx)
{
    struct ls_pcie_vhub_port *port = &vhub->ports[port_idx];
    struct ls_vhub_dev *dev = &port->dev;
    int ret = 0;

    port->portsc.status = USB_PORT_STAT_POWER;
    port->portsc.change = 0;

    dev->vhub = vhub;
    dev->port_index = port_idx;
    dev->address = 0;
    dev->common_ep0 = &vhub->common_ep0;

    INIT_LIST_HEAD(&dev->ep_list);

    dev->ep0.out = ls_vhub_ep_alloc(&vhub->ep_pool, 0);
    dev->ep0.in = ls_vhub_ep_alloc(&vhub->ep_pool, 1);
    dev->ep0.state = EP0_SETUP_PHASE;
    dev->ep0.req.internel = true;
    dev->ep0.req.dma_mapped = false;

    ls_vhub_ep0_init(vhub, dev, dev->ep0.out);
    ls_vhub_ep0_init(vhub, dev, dev->ep0.in);

    spin_lock_init(&dev->lock);

    /* new udev instance */
    dev->udev = kzalloc(sizeof(struct device), GFP_KERNEL);
    if (!dev->udev) {
        return -ENOMEM;
    }
    device_initialize(dev->udev);
    dev->udev->release = ls_vhub_dev_release;
    dev->udev->parent = &vhub->pdev->dev; // 建立父子关系，在 sys 中呈现出来
    dev_set_name(dev->udev, "ls-vhub:p%d", port_idx);

    ret = device_add(dev->udev);
    if (ret) {
        put_device(dev->udev);
        printk("failed to add udev\n"); 
        return ret;
    }

    /* new gadget instance */
    dev->gadget = kzalloc(sizeof(struct usb_gadget), GFP_KERNEL);
    INIT_LIST_HEAD(&dev->gadget->ep_list);
    /* gadget link vdev */
    dev->gadget->dev.platform_data = dev;
    dev->gadget->ops = &_gadget_ops;
    dev->gadget->ep0 = &dev->ep0.out->endpoint;
    dev->gadget->name = "ls-vhub-gadget";
    dev->gadget->max_speed = USB_SPEED_HIGH;
    dev->gadget->speed = USB_SPEED_HIGH;
    dev->gadget->dev.of_node = vhub->pdev->dev.of_node;
    dev->gadget->dev.of_node_reused = true;
    ret = usb_add_gadget_udc_release(dev->udev, dev->gadget, ls_vhub_gadget_release);

    return ret;
}

int ls_vhub_dev_deinit(struct ls_vhub *vhub, uint8_t port_idx)
{
    struct ls_pcie_vhub_port *port = &vhub->ports[port_idx];
    struct ls_vhub_dev *dev = &port->dev;
    usb_del_gadget_udc(dev->gadget);
    device_unregister(dev->udev);

    return 0;
}