#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/dma-mapping.h>
#include <linux/usb/gadget.h>

#include "ls_pcie_vusb.h"
#include "vhub.h"
#include "ep.h"

static void vhub_req_hex_dump(const char *epname, const char *tag,
			      const void *buf, size_t len)
{
	const u8 *p = buf;
	char line[160];
	size_t row, i, n, pos;

	if (!p || !len)
		return;
	if (len > 256)
		len = 256;

	for (row = 0; row < len; row += 16) {
		n = len - row;
		if (n > 16)
			n = 16;
		pos = scnprintf(line, sizeof(line), "%s %s %04zu:",
				epname, tag, row);
		for (i = 0; i < n; i++)
			pos += scnprintf(line + pos, sizeof(line) - pos,
					 " %02x", p[row + i]);
		printk(KERN_INFO "%s\n", line);
	}
}

/*
 * One bulk/interrupt transfer in flight per endpoint: shared bounce buffer and
 * ls_pcie_vusb ep_req FIFO must not overlap. Copy IN data and submit only when
 * this request is head of req_list; otherwise epn_queue only enqueues.
 */
static int vhub_ep_submit_prepared(struct ls_pcie_vhub_req *vhub_req)
{
	struct ls_pcie_vhub_ep *vhub_ep = vhub_req->vhub_ep;
	struct usb_request *req = &vhub_req->req;
	struct ls_pcie_vusb_ep_req *ep_req = &vhub_req->ep_req;

	ep_req->addr = vhub_ep->dev->addr;
	ep_req->ep = vhub_ep->ep.address;
	ep_req->actual = 0;
	ep_req->len = req->length;
	ep_req->vusb = vhub_ep->vhub->dev.vusb;
	ep_req->complete = ls_pcie_vhub_ep_req_complete;
	ep_req->stall = 0;

	/*
	 * IN: copy gadget buffer into bounce buf here. For the 2nd/3rd URB this
	 * runs from ls_pcie_vhub_ep_req_complete → vhub_ep_try_submit_next after
	 * the previous DMA has finished; the first URB runs this on kick from
	 * ls_pcie_vhub_epn_queue.
	 */
	if (req->length) {
		if (vhub_ep->dir)
			memcpy(vhub_ep->buf, req->buf, req->length);
		ep_req->data = vhub_ep->buf;
		ep_req->data_dma = vhub_ep->buf_dma;
	} else {
		ep_req->data = NULL;
		ep_req->data_dma = 0;
	}

	return ls_pcie_vusb_req_submit(ep_req);
}

static void vhub_ep_try_submit_next(struct ls_pcie_vhub_ep *vhub_ep)
{
	struct ls_pcie_vhub_dev *dev = vhub_ep->dev;
	struct ls_pcie_vhub_req *n;
	int ret;

	spin_lock(&dev->lock);
	if (list_empty(&vhub_ep->req_list)) {
		spin_unlock(&dev->lock);
		return;
	}
	n = list_first_entry(&vhub_ep->req_list, struct ls_pcie_vhub_req, node);
	spin_unlock(&dev->lock);

	struct usb_request *req = &n->req;


    printk("vhub_ep_try_submit_next = %d!!\n", req->length);

	ret = vhub_ep_submit_prepared(n);
	if (ret)
		dev_err(dev->udev, "%s: submit next failed %d\n",
			vhub_ep->ep.name, ret);
}

int ls_pcie_vhub_ep_pool_init(struct ls_pcie_vhub *vhub, uint32_t pool_size)
{
    if (!vhub || !vhub->ep_pool.eps || !pool_size)
        return -EINVAL;

    vhub->ep_pool.size = pool_size;
    INIT_LIST_HEAD(&vhub->ep_pool.free_list);
    spin_lock_init(&vhub->ep_pool.lock);

    for (uint32_t i = 0; i < pool_size; i++) {
        struct ls_pcie_vhub_ep *ep = &vhub->ep_pool.eps[i];
        memset(ep, 0, sizeof(*ep));
        INIT_LIST_HEAD(&ep->req_list);
        INIT_LIST_HEAD(&ep->pool_node);
        INIT_LIST_HEAD(&ep->dev_node);
        ep->in_use = false;
        list_add_tail(&ep->pool_node, &vhub->ep_pool.free_list);
    }
    return 0;
}

struct ls_pcie_vhub_ep *ls_pcie_vhub_ep_alloc(struct ls_pcie_vhub_dev *dev, size_t buf_len)
{
    struct ls_pcie_vhub *vhub;
    struct ls_pcie_vhub_ep *ep = NULL;

    if (!dev || !dev->vhub)
        return NULL;
    if (dev->ep_count >= LS_PCIE_VHUB_DEV_EP_MAX)
        return NULL;

    vhub = dev->vhub;

    spin_lock(&vhub->ep_pool.lock);
    if (!list_empty(&vhub->ep_pool.free_list)) {
        ep = list_first_entry(&vhub->ep_pool.free_list, struct ls_pcie_vhub_ep, pool_node);
        list_del_init(&ep->pool_node);
        ep->in_use = true;
    }
    spin_unlock(&vhub->ep_pool.lock);

    if (!ep)
        return NULL;

    ep->dev = dev;
    ep->vhub = vhub;
    ep->dir = 0;
    INIT_LIST_HEAD(&ep->req_list);
    INIT_LIST_HEAD(&ep->ep.ep_list);
    INIT_LIST_HEAD(&ep->dev_node);
    ep->buf_len = 0;
    ep->name_allocated = false;
    ep->halted = false;
    ep->wedged = false;
    ep->ep_req.release = NULL;
    ep->ep_req.complete = NULL;
    refcount_set(&ep->ep_req.refcnt, 1);
    atomic_set(&ep->ep_req.cancelled, 0);

    if (buf_len) {
        ep->buf = dma_alloc_coherent(vhub->dev.dma_dev, buf_len, &ep->buf_dma,
                                     GFP_KERNEL);
        if (!ep->buf) {
            spin_lock(&vhub->ep_pool.lock);
            ep->in_use = false;
            list_add_tail(&ep->pool_node, &vhub->ep_pool.free_list);
            spin_unlock(&vhub->ep_pool.lock);
            return NULL;
        }
        ep->buf_len = buf_len;
    }

    list_add_tail(&ep->dev_node, &dev->ep_allocated);
    dev->ep_count++;
    return ep;
}

void ls_pcie_vhub_ep_free(struct ls_pcie_vhub_ep *ep)
{
    struct ls_pcie_vhub *vhub;
    struct ls_pcie_vhub_dev *dev;

    if (!ep || !ep->vhub)
        return;

    vhub = ep->vhub;
    dev = ep->dev;

    if (ep->buf) {
        dma_free_coherent(vhub->dev.dma_dev, ep->buf_len, ep->buf, ep->buf_dma);
        ep->buf = NULL;
        ep->buf_dma = 0;
        ep->buf_len = 0;
    }

    ep->dev = NULL;
    ep->vhub = NULL;
    ep->dir = 0;
    ep->halted = false;
    ep->wedged = false;
    ep->ep.desc = NULL;
    ep->ep.ops = NULL;
    if (ep->name_allocated && ep->ep.name) {
        kfree(ep->ep.name);
        ep->ep.name = NULL;
        ep->name_allocated = false;
    }

    if (dev) {
        if (!list_empty(&ep->dev_node))
            list_del_init(&ep->dev_node);
        if (dev->ep0 == ep)
            dev->ep0 = NULL;
        if (dev->ep_count)
            dev->ep_count--;
    }

    spin_lock(&vhub->ep_pool.lock);
    ep->in_use = false;
    list_add_tail(&ep->pool_node, &vhub->ep_pool.free_list);
    spin_unlock(&vhub->ep_pool.lock);
}

static void req_release(struct ls_pcie_vusb_ep_req *ep_req)
{
    struct ls_pcie_vhub_req *vhub_req = container_of(ep_req, struct ls_pcie_vhub_req, ep_req);
    printk("req_release!!\n");
    kfree(vhub_req);
}

struct usb_request *ls_pcie_vhub_alloc_request(struct usb_ep *ep, gfp_t gfp_flags)
{
    struct ls_pcie_vhub_req *req;
    struct ls_pcie_vhub_ep *vep = container_of(ep, struct ls_pcie_vhub_ep, ep);

    req = kzalloc(sizeof(*req), gfp_flags);
    if (!req)
        return NULL;

    req->vhub_ep = vep;
    req->state = VHUB_REQ_IDLE;
    req->ep_req.release = req_release;
    refcount_set(&req->ep_req.refcnt, 1);

    return &req->req;
}

void ls_pcie_vhub_free_request(struct usb_ep *ep, struct usb_request *req)
{
    struct ls_pcie_vhub_req *vhub_req = container_of(req, struct ls_pcie_vhub_req, req);
    printk("ls_pcie_vhub_free_request!!\n");
    ls_pcie_vusb_req_release(&vhub_req->ep_req);
}

int ls_pcie_vhub_epn_disable(struct usb_ep *ep)
{
    struct ls_pcie_vhub_ep *vhub_ep = container_of(ep, struct ls_pcie_vhub_ep, ep);
    struct ls_pcie_vhub_req *vhub_req, *tmp;
    struct ls_pcie_vhub_dev *dev = vhub_ep->dev;

    spin_lock(&dev->lock);
    list_for_each_entry_safe(vhub_req, tmp, &vhub_ep->req_list, node)
    {
        list_del(&vhub_req->node);
        vhub_req->state = VHUB_REQ_DISABLE;
        spin_unlock(&dev->lock);

        /* cancel ep req */
        ls_pcie_vusb_req_cancel(&vhub_req->ep_req);
        vhub_req->req.status = -ESHUTDOWN;
        usb_gadget_giveback_request(ep, &vhub_req->req);
        spin_lock(&dev->lock);
    }

    ep->desc = NULL;
    vhub_ep->halted = false;
    vhub_ep->wedged = false;
    spin_unlock(&dev->lock);

    return 0;
}

int ls_pcie_vhub_epn_enable(struct usb_ep *ep, const struct usb_endpoint_descriptor *desc)
{
    struct ls_pcie_vhub_ep *vhub_ep = container_of(ep, struct ls_pcie_vhub_ep, ep);
    printk("ls_pcie_vhub_epn_enable: ep = %p, desc->bEndpointAddress = 0x%02x\n",
           ep, desc->bEndpointAddress);

    vhub_ep->dir = !!(desc->bEndpointAddress & USB_DIR_IN);
    vhub_ep->halted = false;
    vhub_ep->wedged = false;
    vhub_ep->ep.address = desc->bEndpointAddress;
    vhub_ep->ep.desc = desc;
    return 0;
}

static int ls_pcie_vhub_ep_stall(struct ls_pcie_vhub_ep *vhub_ep)
{
    struct ls_pcie_vusb_ep_req *ep_req = &vhub_ep->ep_req;

    ep_req->data = NULL;
    ep_req->data_dma = 0;
    ep_req->addr = vhub_ep->dev->addr;
    ep_req->ep = vhub_ep->ep.address;
    ep_req->actual = 0;
    ep_req->len = 0;
    ep_req->vusb = vhub_ep->vhub->dev.vusb;
    ep_req->complete = NULL;
    ep_req->stall = 1;

    return ls_pcie_vusb_req_submit(ep_req);
}

static int ls_pcie_vhub_epn_set_halt_and_wedge(struct usb_ep *ep, bool halt, bool wedge)
{
    struct ls_pcie_vhub_ep *vhub_ep = container_of(ep, struct ls_pcie_vhub_ep, ep);
    struct ls_pcie_vhub_dev *dev = vhub_ep->dev;
    int ret;

    if (!dev)
        return -ESHUTDOWN;
    if (!ep || !ep->desc)
        return -EINVAL;

    spin_lock(&dev->lock);
    if (halt) {
        if (!list_empty(&vhub_ep->req_list)) {
            spin_unlock(&dev->lock);
            return -EAGAIN;
        }
        vhub_ep->halted = true;
        vhub_ep->wedged = wedge;
    } else {
        if (vhub_ep->wedged) {
            spin_unlock(&dev->lock);
            return -EBUSY;
        }
        vhub_ep->halted = false;
    }
    spin_unlock(&dev->lock);

    ret = ls_pcie_vhub_ep_stall(vhub_ep);
    if (ret) {
        spin_lock(&dev->lock);
        if (halt) {
            vhub_ep->halted = false;
            vhub_ep->wedged = false;
        }
        spin_unlock(&dev->lock);
    }
    return ret;
}

static int ls_pcie_vhub_epn_set_halt(struct usb_ep *ep, int value)
{
    printk("ls_pcie_vhub_epn_set_halt ep->address = %x!!\n", ep->address);
    dump_stack();
    return ls_pcie_vhub_epn_set_halt_and_wedge(ep, !!value, false);
}

static int ls_pcie_vhub_epn_set_wedge(struct usb_ep *ep)
{
    printk("ls_pcie_vhub_epn_set_wedge ep->address = %x!!\n", ep->address);
    dump_stack();
    return ls_pcie_vhub_epn_set_halt_and_wedge(ep, true, true);
}

int ls_pcie_vhub_ep_req_complete(struct ls_pcie_vusb_ep_req *req)
{
    struct ls_pcie_vhub_req *vhub_req = container_of(req, struct ls_pcie_vhub_req, ep_req);
    struct ls_pcie_vhub_ep *vhub_ep = vhub_req->vhub_ep;
    struct ls_pcie_vhub_dev *vhub_dev = vhub_ep->dev;
    bool do_giveback = false;

    spin_lock(&vhub_dev->lock);
    if (vhub_req->state == VHUB_REQ_BUSY) {
        list_del(&vhub_req->node);
        vhub_req->state = VHUB_REQ_IDLE;
        do_giveback = true;
    }
    spin_unlock(&vhub_dev->lock);

    if (!do_giveback) {
        printk(KERN_DEBUG "%s: ep_req_complete skip (not BUSY) ep=0x%02x\n",
               __func__, vhub_ep->ep.address);
        return 0;
    }

    printk(KERN_INFO "%s: %s ep=0x%02x %s len=%zu actual=%zu data=%p\n",
           __func__, vhub_ep->ep.name, vhub_ep->ep.address,
           vhub_ep->dir ? "IN" : "OUT", req->len, req->actual, req->data);

    vhub_req->req.actual = req->actual;
    vhub_req->req.status = 0;

    if (!vhub_ep->dir && req->actual)
        memcpy(vhub_req->req.buf, req->data, req->actual);

    usb_gadget_giveback_request(&vhub_ep->ep, &vhub_req->req);

    vhub_ep_try_submit_next(vhub_ep);
    return 0;
}

int ls_pcie_vhub_epn_queue(struct usb_ep *ep, struct usb_request *req, gfp_t gfp_flags)
{
    struct ls_pcie_vhub_req *vhub_req = container_of(req, struct ls_pcie_vhub_req, req);
    struct ls_pcie_vhub_ep *vhub_ep = container_of(ep, struct ls_pcie_vhub_ep, ep);
    struct ls_pcie_vhub_dev *vhub_dev = vhub_ep->dev;
    bool kick;
    int ret = 0;

    printk("%s queue request: length = %d, ep = 0x%02x\n", ep->name, req->length, ep->address);

    spin_lock(&vhub_dev->lock);
    if (vhub_dev->resetting) {
        spin_unlock(&vhub_dev->lock);
        return -ESHUTDOWN;
    }
    if (!vhub_ep->ep.desc || vhub_ep->dev->connected == false) {
        spin_unlock(&vhub_dev->lock);
        dev_dbg(vhub_dev->udev, "%s: can't queue to disabled endpoint\n", ep->name);
        return -EINVAL;
    }
    if (vhub_ep->halted) {
        spin_unlock(&vhub_dev->lock);
        return -EPIPE;
    }
    if (req->length > vhub_ep->buf_len) {
        spin_unlock(&vhub_dev->lock);
        dev_err(vhub_dev->udev, "%s: request %u exceeds ep bounce buffer %zu\n",
                ep->name, req->length, vhub_ep->buf_len);
        return -EMSGSIZE;
    }

    kick = list_empty(&vhub_ep->req_list);
    list_add_tail(&vhub_req->node, &vhub_ep->req_list);
    vhub_req->state = VHUB_REQ_BUSY;
    spin_unlock(&vhub_dev->lock);

    req->status = -EINPROGRESS;
    req->actual = 0;

    if (!kick && req->length && req->buf) {
        const char *tag = vhub_ep->dir ? "IN req->buf(queued)"
                                       : "OUT req->buf(queued)";

        vhub_req_hex_dump(ep->name, tag, req->buf, req->length);
    }

    if (kick) {
        if (req->length && req->buf) {
            const char *tag = vhub_ep->dir ? "IN req->buf"
                                           : "OUT req->buf(pre-dma)";

            vhub_req_hex_dump(ep->name, tag, req->buf, req->length);
        }
        ret = vhub_ep_submit_prepared(vhub_req);
        if (ret) {
            spin_lock(&vhub_dev->lock);
            list_del(&vhub_req->node);
            vhub_req->state = VHUB_REQ_IDLE;
            spin_unlock(&vhub_dev->lock);
            return ret;
        }
    }

    return 0;
}

int ls_pcie_vhub_epn_dequeue(struct usb_ep *ep, struct usb_request *req)
{
    struct ls_pcie_vhub_ep *vhub_ep = container_of(ep, struct ls_pcie_vhub_ep, ep);
    struct ls_pcie_vhub_dev *vhub_dev = vhub_ep->dev;
    struct ls_pcie_vhub_req *dq_req = container_of(req, struct ls_pcie_vhub_req, req);
    struct ls_pcie_vhub_req *vhub_req, *tmp;

    printk("%s dequeue request: ep = 0x%02x\n", ep->name, ep->address);

    spin_lock(&vhub_dev->lock);
    list_for_each_entry_safe(vhub_req, tmp, &vhub_ep->req_list, node) {
        if (vhub_req == dq_req) {
            bool head = (vhub_req == list_first_entry(&vhub_ep->req_list,
                        struct ls_pcie_vhub_req, node));

            list_del(&dq_req->node);
            dq_req->state = VHUB_REQ_DEQUEUE;
            spin_unlock(&vhub_dev->lock);

            ls_pcie_vusb_req_cancel(&dq_req->ep_req);
            req->status = -ECONNRESET;
            usb_gadget_giveback_request(ep, req);

            if (head)
                vhub_ep_try_submit_next(vhub_ep);
            return 0;
        }
    }
    spin_unlock(&vhub_dev->lock);

    return 0;
}

static const struct usb_ep_ops ls_pcie_vhub_epn_ops = {
    .enable = ls_pcie_vhub_epn_enable,
    .disable = ls_pcie_vhub_epn_disable,
    .queue = ls_pcie_vhub_epn_queue,
    .dequeue = ls_pcie_vhub_epn_dequeue,
    .set_halt = ls_pcie_vhub_epn_set_halt,
    .set_wedge = ls_pcie_vhub_epn_set_wedge, // 一旦 wedge 了，Host 的 CLEAR_FEATURE(ENDPOINT_HALT) 也清不掉。
    .alloc_request = ls_pcie_vhub_alloc_request,
    .free_request = ls_pcie_vhub_free_request,
};

struct ls_pcie_vhub_ep *ls_pcie_vhub_epn_alloc(struct ls_pcie_vhub_dev *dev)
{
    struct ls_pcie_vhub_ep *ep = NULL;
    uint8_t idx;

    if (dev->ep_count >= LS_PCIE_VHUB_DEV_EP_MAX)
        return NULL;

    idx = dev->ep_count;

    ep = ls_pcie_vhub_ep_alloc(dev, 512);
    if (!ep)
        return NULL;

    ep->ep.name = kasprintf(GFP_KERNEL, "p%d-ep%d", dev->port_index, idx);
    ep->name_allocated = true;
    ep->ep.maxpacket = 512;
    ep->ep.ops = &ls_pcie_vhub_epn_ops;
    ep->ep.caps.type_bulk = true;
    ep->ep.caps.type_int = true;
    ep->ep.caps.dir_in = true;
    ep->ep.caps.dir_out = true;
    usb_ep_set_maxpacket_limit(&ep->ep, 512);
    INIT_LIST_HEAD(&ep->req_list);
    list_add_tail(&ep->ep.ep_list, &dev->gadget.ep_list);

    return ep;
}

