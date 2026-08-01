#ifndef __LS_PCIE_VUSB_H__
#define __LS_PCIE_VUSB_H__

#include <linux/types.h>
#include <linux/dma-mapping.h>
#include <linux/list.h>
#include <linux/refcount.h>
#include <linux/atomic.h>

struct ls_pcie_vusb_dev;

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
    void *vusb;
    void *dma_dev;
};

struct ls_pcie_vusb_ep_req
{
    void *data;
    dma_addr_t data_dma;
    size_t len;
    size_t actual;
    uint8_t ep; // logic ep num, such as: 0x81 0x1 0x0 0x80
    uint8_t addr;
    uint8_t stall;
    struct list_head node;
    void *vusb;
    refcount_t refcnt;
    atomic_t cancelled; /* 0: normal, 1: cancelled/disable-endpoint */
    int (*complete)(struct ls_pcie_vusb_ep_req *req);
    void (*release)(struct ls_pcie_vusb_ep_req *req);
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
/* release req */
int ls_pcie_vusb_req_release(struct ls_pcie_vusb_ep_req *req);

#endif //__LS_PCIE_VUSB_H__