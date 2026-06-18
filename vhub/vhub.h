#ifndef __VHUB_H__
#define __VHUB_H__

#include "vhub_def.h"

int ls_vhub_attach(struct ls_vhub *vhub, int port_idx);
int ls_vhub_detach(struct ls_vhub *vhub, int port_idx);

/*
    正常执行，返回 0
    返回其他值，将对该端点进行 stall
*/
int ls_vhub_setup(struct ls_vhub *vhub, struct usb_ctrlrequest *ctrl);
int ls_vhub_dev_setup(struct ls_vhub_dev *dev, struct usb_ctrlrequest *ctrl);

// usb gadget device init
int ls_vhub_dev_init(struct ls_vhub *vhub, uint8_t port_idx);
int ls_vhub_dev_deinit(struct ls_vhub *vhub, uint8_t port_idx);
int ls_vhub_dev_reset(struct ls_vhub *vhub, uint8_t port_idx);

/* usb gadget ep function */
int ls_vhub_ep_gadget_giveback(struct ls_vhub_ep *ep, struct ls_vhub_req *req, int status);
int ls_vhub_ep_set_halt(struct ls_vhub_ep *ep, uint8_t set);

/* ep pool */
int ls_vhub_ep_pool_init(struct ls_vhub_ep_pool *ep_pool, uint8_t ep_num);
struct ls_vhub_ep *ls_vhub_ep_alloc(struct ls_vhub_ep_pool *ep_pool, uint8_t dir);
void ls_vhub_ep_free(struct ls_vhub_ep_pool *ep_pool, struct ls_vhub_ep *ep);

// ep function
int ls_vhub_ep0_init(struct ls_vhub *vhub, struct ls_vhub_dev *dev, struct ls_vhub_ep *ep);
int ls_vhub_epn_init(struct ls_vhub *vhub, struct ls_vhub_dev *dev, struct ls_vhub_ep *ep);
int ls_vhub_ep_enable(struct ls_vhub_ep *ep);
int ls_vhub_ep_disable(struct ls_vhub_ep *ep);
void ls_vhub_ep_map(struct ls_vhub_ep *ep);
struct usb_request *ls_vhub_ep_alloc_request(struct usb_ep *ep, gfp_t gfp_flags);
void ls_vhub_ep_free_request(struct usb_ep *ep, struct usb_request *request);

// ep event handle
int ls_vhub_ep0_handle(struct ls_vhub *vhub, const union evt_buf *evt);
int ls_vhub_epn_handle(struct ls_vhub *vhub, const union evt_buf *evt);

// controller ops 
int ls_vhub_ep_stop_transfer(struct ls_vhub_ep *ep);

void dwc3_ep0_prepare_one_trb(struct dwc3_trb *trb, dma_addr_t buf_ptr, uint32_t size, uint32_t type, bool chain);
int dwc3_dep_start_transfer(struct ls_vhub_ep *ep, uint8_t phy_ep_idx, dma_addr_t trb, uint16_t stream_id);
int dwc3_dep_set_stall(struct ls_vhub_ep *ep);
int dwc3_dep_clear_stall(struct ls_vhub_ep *ep);

#endif //__VHUB_H__