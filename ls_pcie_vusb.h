#ifndef __LS_PCIE_VUSB_H__
#define __LS_PCIE_VUSB_H__

#include <linux/types.h>
#include <linux/dma-mapping.h>
#include <linux/list.h>

struct ls_pcie_vusb_dev;
struct ls_pcie_vusb;

struct ls_pcie_vusb_ops
{
    int (*set_address)(struct ls_pcie_vusb_dev *vusb_dev, uint8_t addr);
    int (*setup_packet)(struct ls_pcie_vusb_dev *vusb_dev, uint8_t *setup, uint8_t addr);
    int (*reset)(struct ls_pcie_vusb_dev *vusb_dev);
};

struct ls_pcie_vusb_dev
{
    struct ls_pcie_vusb_ops *ops;
    int port_idx;
    uint8_t addr;
    struct ls_pcie_vusb *vusb;
    void *dma_dev;
};

struct ls_pcie_vusb_ep_req
{
    void *data;
    dma_addr_t data_dma;
    size_t len;
    size_t actual;
    struct ls_pcie_vusb *vusb;
    uint8_t ep;
    uint8_t addr;
    uint8_t stall;
    int status;
    struct list_head node;
    int (*complete)(struct ls_pcie_vusb_ep_req *req);
};

/* bind port */
int ls_pcie_vusb_add_dev(struct ls_pcie_vusb_dev *dev, struct ls_pcie_vusb_ops *ops);
/* unbind port */
int ls_pcie_vusb_delete_dev(struct ls_pcie_vusb_dev *dev);
/* attach port */
int ls_pcie_vusb_connect_dev(struct ls_pcie_vusb_dev *dev);
/* detach port */
int ls_pcie_vusb_disconnect_dev(struct ls_pcie_vusb_dev *dev);
/* submit req */
int ls_pcie_vusb_req_submit(struct ls_pcie_vusb_ep_req *req);
/* cancel req */
int ls_pcie_vusb_req_cancel(struct ls_pcie_vusb_ep_req *req);
/* flush req */
void ls_pcie_vusb_req_flush(struct ls_pcie_vusb_ep_req *req);

#endif //__LS_PCIE_VUSB_H__
