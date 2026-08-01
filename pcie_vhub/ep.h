#ifndef __LS_PCIE_VHUB_EP_H__
#define __LS_PCIE_VHUB_EP_H__

#include <linux/usb/gadget.h>

struct usb_request *ls_pcie_vhub_alloc_request(struct usb_ep *ep, gfp_t gfp_flags);
void ls_pcie_vhub_free_request(struct usb_ep *ep, struct usb_request *req);

int ls_pcie_vhub_epn_enable(struct usb_ep *ep, const struct usb_endpoint_descriptor *desc);
int ls_pcie_vhub_epn_disable(struct usb_ep *ep);
int ls_pcie_vhub_epn_queue(struct usb_ep *ep, struct usb_request *req, gfp_t gfp_flags);
int ls_pcie_vhub_epn_dequeue(struct usb_ep *ep, struct usb_request *req);

int ls_pcie_vhub_ep_pool_init(struct ls_pcie_vhub *vhub, uint32_t pool_size);
struct ls_pcie_vhub_ep *ls_pcie_vhub_ep_alloc(struct ls_pcie_vhub_dev *dev, size_t buf_len);
struct ls_pcie_vhub_ep *ls_pcie_vhub_epn_alloc(struct ls_pcie_vhub_dev *dev);
void ls_pcie_vhub_ep_free(struct ls_pcie_vhub_ep *ep);
int ls_pcie_vhub_ep_req_complete(struct ls_pcie_vusb_ep_req *req);

#endif /* __LS_PCIE_VHUB_EP_H__ */

