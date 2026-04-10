#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_pci.h>
#include <linux/of_platform.h>
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/kfifo.h>
#include <linux/refcount.h>
#include <linux/atomic.h>
#include "pcie-ls.h"
#include <linux/timer.h>
#include <linux/device.h>
#include <linux/usb/ch9.h>
#include "ls_pcie_vusb.h"

#define LS_PCEI_VUSB_CTRL_OFFSET           (0x200) // PCIe vusb control reg
#define LS_PCOE_VUSB_XHCI_CAP_OFFSET       (0x0)   // Capability Reg
#define LS_PCOE_VUSB_XHCI_OP_OFFSET        (0x80)  // Operational Reg
#define LS_PCOE_VUSB_XHCI_PT_OFFSET        (0x180)  // Port Reg
#define LS_PCOE_VUSB_XHCI_RT_OFFSET        (0x1a0) // Runtime Reg
#define LS_PCOE_VUSB_XHCI_DB_OFFSET        (0x130) // Doorbell Reg
#define LS_PCOE_VUSB_XHCI_ET_OFFSET        (0x100) // Extended Capability Pointer Reg

#define LS_PCIE_VUSB_CPU_WR_OFFSET         (0x800)

/* bit definitions */
#define USBCMD_RS       (1<<0) // run/stop 控制器
#define USBCMD_HCRST    (1<<1) // 复位控制器
#define USBCMD_INTE     (1<<2) // 中断总开关
#define USBCMD_HSEE     (1<<3)
#define USBCMD_LHCRST   (1<<7)
#define USBCMD_CSS      (1<<8)
#define USBCMD_CRS      (1<<9)
#define USBCMD_EWE      (1<<10)
#define USBCMD_EU3S     (1<<11)

#define USBSTS_HCH      (1<<0) // 控制器状态，value 与 USBCMD_RS 相反，由控制器维护
#define USBSTS_HSE      (1<<2) // 
#define USBSTS_EINT     (1<<3) // pending bit 从 0 到 1 跳变，该位置位。要先清该位，然后清 irq pending bit
#define USBSTS_PCD      (1<<4) // 多种 portsc change bit（如 Connect Status Change、Port Reset Change 等），都会置位
#define USBSTS_SSS      (1<<8) // USBCMD_CSS 置为 1，这个会被控制器设置为 1，控制器完成后，清 0 该 bit, 表示 usbcmd 的 css 完成
#define USBSTS_RSS      (1<<9) // 同上
#define USBSTS_SRE      (1<<10) 
#define USBSTS_CNR      (1<<11) // 为 1 表示控制器没准备好
#define USBSTS_HCE      (1<<12) // 控制器 error

#define PORTSC_CCS          (1<<0)  // CCS 是“此刻是否有设备连接”的真实状态
#define PORTSC_PED          (1<<1) // USB2 端口的 PED 启用依赖 端口复位
#define PORTSC_OCA          (1<<3)
#define PORTSC_PR           (1<<4)
#define PORTSC_PLS_SHIFT        5
#define PORTSC_PLS_MASK     0xf
#define PORTSC_PP           (1<<9)
#define PORTSC_SPEED_SHIFT      10
#define PORTSC_SPEED_MASK   0xf
#define PORTSC_SPEED_FULL   (1<<10)
#define PORTSC_SPEED_LOW    (2<<10)
#define PORTSC_SPEED_HIGH   (3<<10)
#define PORTSC_SPEED_SUPER  (4<<10)
#define PORTSC_PIC_SHIFT        14
#define PORTSC_PIC_MASK     0x3
#define PORTSC_LWS          (1<<16)
#define PORTSC_CSC          (1<<17) // CSC 是“状态发生过变化”的一次性事件
#define PORTSC_PEC          (1<<18)
#define PORTSC_WRC          (1<<19)
#define PORTSC_OCC          (1<<20)
#define PORTSC_PRC          (1<<21)
#define PORTSC_PLC          (1<<22)
#define PORTSC_CEC          (1<<23)
#define PORTSC_CAS          (1<<24)
#define PORTSC_WCE          (1<<25)
#define PORTSC_WDE          (1<<26)
#define PORTSC_WOE          (1<<27)
#define PORTSC_DR           (1<<30)
#define PORTSC_WPR          (1<<31)

#define IMAN_IP         (1<<0)
#define IMAN_IE         (1<<1)
#define ERDP_EHB        (1<<3)

/* Completion Code - only applicable for some types of TRBs */
#define COMP_CODE_MASK        (0xff)
#define COMP_CODE(p)          (((p) & 0xff) << 24)

enum xhci_comp_code
{
    COMP_INVALID,
    COMP_SUCCESS,
    COMP_DATA_BUFFER_ERROR,
    COMP_BABBLE_DETECTED_ERROR,
    COMP_USB_TRANSACTION_ERROR,
    COMP_TRB_ERROR,
    COMP_STALL_ERROR,
    COMP_RESOURCE_ERROR,
    COMP_BANDWIDTH_ERROR,
    COMP_NO_SLOTS_AVAILABLE_ERROR,
    COMP_INVALID_STREAM_TYPE_ERROR,
    COMP_SLOT_NOT_ENABLED_ERROR,
    COMP_ENDPOINT_NOT_ENABLED_ERROR,
    COMP_SHORT_PACKET,
    COMP_RING_UNDERRUN,
    COMP_RING_OVERRUN,
    COMP_VF_EVENT_RING_FULL_ERROR,
    COMP_PARAMETER_ERROR,
    COMP_BANDWIDTH_OVERRUN_ERROR,
    COMP_CONTEXT_STATE_ERROR,
    COMP_NO_PING_RESPONSE_ERROR,
    COMP_EVENT_RING_FULL_ERROR,
    COMP_INCOMPATIBLE_DEVICE_ERROR,
    COMP_MISSED_SERVICE_ERROR,
    COMP_COMMAND_RING_STOPPED,
    COMP_COMMAND_ABORTED,
    COMP_STOPPED,
    COMP_STOPPED_LENGTH_INVALID,
    COMP_STOPPED_SHORT_PACKET,
    COMP_MAX_EXIT_LATENCY_TOO_LARGE_ERROR,
    COMP_ISOCH_BUFFER_OVERRUN = 31,
    COMP_EVENT_LOST_ERROR,
    COMP_UNDEFINED_ERROR,
    COMP_INVALID_STREAM_ID_ERROR,
    COMP_SECONDARY_BANDWIDTH_ERROR,
    COMP_SPLIT_TRANSACTION_ERROR
};

enum
{
    PLS_U0              =  0,
    PLS_U1              =  1,
    PLS_U2              =  2,
    PLS_U3              =  3,
    PLS_DISABLED        =  4,
    PLS_RX_DETECT       =  5,
    PLS_INACTIVE        =  6,
    PLS_POLLING         =  7,
    PLS_RECOVERY        =  8,
    PLS_HOT_RESET       =  9,
    PLS_COMPILANCE_MODE = 10,
    PLS_TEST_MODE       = 11,
    PLS_RESUME          = 15,
};

#define XHCI_TRB_TYPE_MASK        (0x3f)
#define XHCI_TRB_EP_ID_MASK        (0x3f)


#define XHCI_TRB_TYPE_GET(p)      (((p) >> 10) & XHCI_TRB_TYPE_MASK)
#define XHCI_TRB_CS(p)            ((p) & BIT(0))
#define XHCI_TRB_TYPE(p)          ((((p) & XHCI_TRB_TYPE_MASK) << 10))
#define XHCI_TRB_EP_ID(p)          ((((p) & XHCI_TRB_EP_ID_MASK) << 16))

#define XHCI_SLOT_GET(p)          (((p) >> 24) & 0xff)
#define XHCI_SLOT(p)              ((((p) & 0xff) << 24))
#define XHCI_SLOT_CTX_HUB(p)      (((p) >> 26) & 0x1)
#define XHCI_SLOT_CTX_PORTS(p)    (((p) >> 24) & 0xff)
#define XHCI_SLOT_CTX_PORT_IDX(p) (((p) >> 16) & 0xff)
#define XHCI_SLOT_CTX_ROOT_STRING(p) ((p) & 0xfffff)

#define XHCI_BSR_GET(p)          (((p) >> 9) & 0x1)

#define XHCI_TRB_ISP(p)      (((p) >> 2) & 0x1)
#define XHCI_TRB_CH(p)       (((p) >> 4) & 0x1)
#define XHCI_TRB_IOC(p)      (((p) >> 5) & 0x1)
#define XHCI_TRB_DIR(p)      (((p) >> 16) & 0x1)
#define XHCI_TRB_DC(p)       (((p) >> 9) & 0x1)
#define XHCI_TRB_EP(p)       (((p) >> 16) & 0x1f)
#define XHCI_TRB_SP(p)       (((p) >> 23) & 0x1)

#define TRB_CYCLE       (1<<0)
#define TRB_TC          (1<<1)

enum xhci_trb_type
{
    TRB_NORMAL = 1,
    TRB_SETUP,
    TRB_DATA,
    TRB_STATUS,
    TRB_ISOC,
    TRB_LINK,
    TRB_EVENT_DATA,
    TRB_TR_NOOP,
    TRB_ENABLE_SLOT,
    TRB_DISABLE_SLOT,
    TRB_ADDR_DEV,
    TRB_CONFIG_EP,
    TRB_EVAL_CONTEXT,
    TRB_RESET_EP,
    TRB_STOP_RING,
    TRB_SET_DEQ,
    TRB_RESET_DEV,
    TRB_FORCE_EVENT,
    TRB_NEG_BANDWIDTH,
    TRB_SET_LT,
    TRB_GET_BW,
    TRB_FORCE_HEADER,
    TRB_CMD_NOOP,
    TRB_TRANSFER = 32,
    TRB_COMPLETION,
    TRB_PORT_STATUS,
    TRB_BANDWIDTH_EVENT,
    TRB_DOORBELL,
    TRB_HC_EVENT,
    TRB_DEV_NOTE,
    TRB_MFINDEX_WRAP,
    TRB_TYPE_MAX
};

#define EP_STATE_MASK   (0x7)

enum xhci_ep_state
{
    EP_STATE_DISABLE,
    EP_STATE_RUNNING,
    EP_STATE_HALTED,
    EP_STATE_STOPPED,
    EP_STATE_ERROR
};

#define SLOT_STATE_MASK     ((0x1f) << 27)
#define SLOT_CTX_ENTR       ((0x1f) << 27)

#define SET_SLOT_STATE(p)   ((p & 0x1f) << 27)
#define SET_SLOT_CTX_ENTR(p)   ((p & 0x1f) << 27)

enum xhci_slot_state
{
    SLOT_STATE_DISABLE,
    SLOT_STATE_ENABLE,
    SLOT_STATE_DEFAULT,
    SLOT_STATE_ADDRESSED,
    SLOT_STATE_CONFIGURED,
};

enum ep_cfg_op
{
    EP_NO_CHANGE,
    EP_ADD_ONLY,
    EP_DROP_ONLY,
    EP_DROP_AND_ADD
};

struct pcie_vhub_reg
{
    union
    {
        struct
        {
            volatile uint32_t read_event_en : 1;
            volatile uint32_t data_int_en : 1;
            volatile uint32_t data_int_clr : 1;
            volatile uint32_t data_int_raw : 1;
            volatile uint32_t data_overrun_int_en : 1;
            volatile uint32_t data_overrun_int_clr : 1;
            volatile uint32_t data_overrun_int_raw : 1;
            volatile uint32_t time_count_en : 1;
            volatile uint32_t time_count_clr : 1;
            volatile uint32_t event_num : 6;
            volatile uint32_t event_thres : 6;
            volatile uint32_t reserved : 10;
        };
        volatile uint32_t raw;
    } ctrl;
    volatile uint32_t clkdiv;
    union
    {
        struct
        {
            volatile uint32_t addr;
            volatile uint32_t data;
        };
        volatile uint64_t raw;
    } rxfifo;
};

struct xhci_cap_regs
{
    volatile uint32_t caplength;
    volatile uint32_t hcsparams1;
    volatile uint32_t hcsparams2;
    volatile uint32_t hcsparams3;
    volatile uint32_t hccparams1;
    volatile uint32_t dboff;
    volatile uint32_t rtsoff;
    volatile uint32_t hccparams2;
};

struct xhci_port_regs
{
    volatile uint32_t portsc;
    volatile uint32_t portpmsc;
    volatile uint32_t portli;
    volatile uint32_t porthlpmc; // usb2.0：If LPM is not supported (HLC = '0') then this register is reserved
}; 

struct xhci_op_regs
{
    volatile uint32_t command;
    volatile uint32_t status;
    volatile uint32_t page_size;
    volatile uint32_t reserved1;
    volatile uint32_t reserved2;
    volatile uint32_t dev_notification;
    volatile uint64_t cmd_ring;
    /* rsvd: offset 0x20-2F */
    volatile uint32_t reserved3[4];
    volatile uint64_t dcbaa_ptr;
    volatile uint32_t config_reg;
    /* rsvd: offset 0x3C-3FF */
    volatile uint32_t reserved4[241];
    volatile struct xhci_port_regs port[1]; // 400-13FFh
};

struct interrupter_regs
{
    volatile uint32_t iman;
    volatile uint32_t imod;
    volatile uint32_t erstsz;
    volatile uint32_t rsvd;
    volatile uint64_t erstba;
    volatile uint64_t erdp;
};

struct xhci_runtime_regs
{
    volatile uint32_t micro_frame;
    volatile uint32_t rsvd[7];
    volatile struct interrupter_regs ir_set[1];
};

struct ext_cap
{
    uint8_t cap_id;
    uint8_t next_cap_point;
};

struct ext_cap_legacy
{
    struct ext_cap cap;
    union
    {
        struct
        {
            uint16_t bios_owned_sem : 1;
            uint16_t rsvd : 7;
            uint16_t os_owned_sem : 1;
            uint16_t rsvd1 : 7;
        };
        uint16_t raw;
    } sync;
    uint32_t leg_ctl_sts;
};

struct ext_cap_sup_proto
{
    struct ext_cap cap;
    uint8_t minor_revision;
    uint8_t major_revision;
    uint32_t name_string;
    union
    {
        struct
        {
            uint32_t port_offect : 8;
            uint32_t port_count : 8;
            uint32_t protocol_defined : 12;
            uint32_t psic : 4;
        };
        uint32_t raw;
    } port;
    uint32_t protocol_slot_type;
};

struct erst_entry
{
    uint64_t seg_addr;
    uint32_t seg_size;
    uint32_t rsvd;
};

struct ls_pcie_vusb_event
{
    uint32_t data;
    union
    {
        struct
        {
            uint32_t is_write : 1;
            uint32_t reg : 9;
        };
        uint32_t raw;
    } addr; 
};

struct xhci_trb
{
    uint32_t field[4];
};

struct xhci_slot_ctx
{
    uint32_t dev_info;
    uint32_t dev_info2;
    uint32_t tt_info;
    uint32_t dev_state;
    /* offset 0x10 to 0x1f reserved for HC internal use */
    uint32_t reserved[4];
};

struct xhci_ep_ctx
{
    uint32_t ep_info;
    uint32_t ep_info2;
    uint64_t deq;
    uint32_t tx_info;
    /* offset 0x14 - 0x1f reserved for HC internal use */
    uint32_t reserved[3];
};

struct xhci_input_control_ctx
{
    uint32_t drop_flags;
    uint32_t add_flags;
    uint32_t rsvd2[6];
};

struct xhci_device_ctx
{
    struct xhci_slot_ctx slot_ctx;
    struct xhci_ep_ctx ep_ctx[31];
};

struct xhci_input_ctx
{
    struct xhci_input_control_ctx control_ctx;
    struct xhci_slot_ctx slot_ctx;
    struct xhci_ep_ctx ep_ctx[31];
};

struct ls_pcie_vusb_ep_ring
{
    uint64_t first_trb;
    uint64_t deq_addr;
    uint8_t ccs;
};

struct ls_pcie_vusb_ep_token
{
    struct xhci_trb trb;
    uint64_t deq_addr;
    struct list_head node;
};

struct ls_pcie_vusb_ep
{
    struct ls_pcie_vusb_ep_ring ep_ring;
    enum xhci_ep_state state;
    struct list_head token_list;
    struct list_head ep_req;
    spinlock_t lock;
};

struct ls_pcie_vusb_slot
{
    struct
    {
        uint64_t cpu_ctx;
        struct xhci_device_ctx *ctx;
        dma_addr_t dma;
    } dev;

    struct
    {
        uint64_t cpu_ctx;
        struct xhci_input_ctx *ctx;
        dma_addr_t dma;
    } input;

    /*
     * USB device address for software routing (ls_pcie_vusb_slot_find):
     * 0xff = slot unused (probe / after free_slot), 0 = default / post-reset
     * or post-enable before Address Device, 1..127 = assigned (addr_pool).
     */
    uint8_t address;
    struct ls_pcie_vusb_ep ep[31];
    enum xhci_slot_state state;
    struct ls_pcie_vusb *vusb;

    struct
    {
        struct xhci_trb trb;
        uint64_t ep_deq;
    } setup;

    struct
    {
        struct xhci_trb trb;
        uint64_t ep_deq;
    } data;

    struct
    {
        struct xhci_trb trb;
        uint64_t ep_deq;
    } status;

    struct work_struct work;
    struct ls_pcie_vusb_port *port;
    int16_t id;
};

#define MAX_HC_SLOTS        256

struct xhci_dev_ctx_array
{
    uint64_t dev_ctx_ptrs[MAX_HC_SLOTS];
    dma_addr_t dma;
};

struct ls_pcie_vusb;

struct ls_pcie_vusb_port
{
    uint32_t portsc;
    struct ls_pcie_vusb_dev *vdev;
    spinlock_t lock;
};

#define LS_PCIE_VUSB_PORT_NUM           (1)

struct ls_pcie_vusb
{
    struct platform_device *pdev;
    struct ls_pcie *pcie;
    struct pci_epf *epf;
    void __iomem *base;
    struct task_struct *thread;
    struct list_head reg_list;
    wait_queue_head_t wq;
    uint8_t is_run;
    DECLARE_KFIFO(fifo, struct ls_pcie_vusb_event, 64);
    uint32_t cur_cmd;
    struct ls_pcie_vusb_port port[LS_PCIE_VUSB_PORT_NUM];
    struct ls_pcie_vusb_slot slot[8];
    struct xhci_dev_ctx_array *dcbaa;
    uint64_t cpu_dcbaa;
    uint8_t addr_pool[128];

    struct
    {
        void *trb;
        dma_addr_t trb_dma;
    } ep_cmd;

    struct
    {
        struct dma_chan *write;
        struct dma_chan *read;
        struct completion read_comp;
        struct completion write_comp;
        struct spinlock write_lock;
        struct spinlock read_lock;
    } dma_chan;

    struct
    {
        void *trb;
        dma_addr_t trb_dma;
        uint64_t addr;
        uint64_t deq_addr;
        uint8_t ccs;
    } crcr;

    struct
    {
        void *trb;
        dma_addr_t trb_dma;
        struct erst_entry entry;
        uint64_t seg_end;
        uint64_t deq_addr;
        uint64_t enq_addr;
        uint8_t pcs;
        struct spinlock lock;
    } event_ring;
};

static struct workqueue_struct *vusb_wq;

static int ls_pcie_vusb_dev_attach(struct ls_pcie_vusb *vusb, uint8_t port);
static int ls_pcie_vusb_dev_detach(struct ls_pcie_vusb *vusb, uint8_t port);
static struct ls_pcie_vusb_slot *ls_pcie_vusb_slot_find(struct ls_pcie_vusb *vusb, uint8_t addr);

static inline void vusb_ep_req_get(struct ls_pcie_vusb_ep_req *req)
{
    refcount_inc(&req->refcnt);
}

static inline void vusb_ep_req_put(struct ls_pcie_vusb_ep_req *req)
{
    if (refcount_dec_and_test(&req->refcnt)) {
        void (*release)(struct ls_pcie_vusb_ep_req *req) = READ_ONCE(req->release);
        if (release)
            release(req);
    }
}

int ls_pcie_vusb_connect_dev(struct ls_pcie_vusb_dev *dev)
{
    if (!dev || !dev->vusb)
        return -EINVAL;

    struct ls_pcie_vusb *vusb = dev->vusb;
    if (vusb->is_run)
         return ls_pcie_vusb_dev_attach(vusb, dev->port_idx);
    return -EBUSY;
}
EXPORT_SYMBOL(ls_pcie_vusb_connect_dev);

int ls_pcie_vusb_disconnect_dev(struct ls_pcie_vusb_dev *dev)
{
    struct ls_pcie_vusb *vusb;

    if (!dev || !dev->vusb)
        return -EINVAL;

    vusb = dev->vusb;
    if (!vusb->is_run)
        return 0;

    return ls_pcie_vusb_dev_detach(vusb, dev->port_idx);
}
EXPORT_SYMBOL(ls_pcie_vusb_disconnect_dev);

int ls_pcie_vusb_add_dev(struct ls_pcie_vusb_dev *dev, struct ls_pcie_vusb_ops *ops)
{
    struct ls_pcie_vusb *vusb = dev->vusb;

    for (int i = 0; i < ARRAY_SIZE(vusb->port); i++) {
        if (vusb->port[i].vdev == NULL) {
            printk("ls_pcie_vusb_add_dev!!\n");
            vusb->port[i].vdev = dev;
            dev->ops = ops;
            dev->port_idx = i;
            dev->dma_dev = vusb->pcie->pci.dev;
            return 0;
        }
    }

    return -1;
}
EXPORT_SYMBOL(ls_pcie_vusb_add_dev);

int ls_pcie_vusb_delete_dev(struct ls_pcie_vusb_dev *dev)
{
    struct ls_pcie_vusb *vusb = dev->vusb;

    if (!vusb)
        return -EINVAL;

    for (int i = 0; i < ARRAY_SIZE(vusb->port); i++) {
        if (vusb->port[i].vdev == dev) {
            vusb->port[i].vdev = NULL;
            dev->ops = NULL;
            return 0;
        }
    }

    return -ENOENT;
}
EXPORT_SYMBOL(ls_pcie_vusb_delete_dev);

static void ls_pcie_vusb_raise_irq(struct ls_pcie_vusb *vusb)
{
    pci_epc_raise_irq(vusb->epf->epc, vusb->epf->func_no, vusb->epf->vfunc_no, PCI_IRQ_MSI, 1);
}

static inline int ls_pcie_vusb_write_remote_mem(struct ls_pcie_vusb *vusb, phys_addr_t remote, phys_addr_t data, size_t len);

static int ls_pcie_vusb_post_event(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    struct xhci_op_regs *op = vusb->base + LS_PCOE_VUSB_XHCI_OP_OFFSET + LS_PCIE_VUSB_CPU_WR_OFFSET;
    struct xhci_runtime_regs *rt = vusb->base + LS_PCOE_VUSB_XHCI_RT_OFFSET + LS_PCIE_VUSB_CPU_WR_OFFSET;
    struct xhci_trb *vtrb = vusb->event_ring.trb;
    uint64_t next_enq;
    
    spin_lock(&vusb->event_ring.lock);

    next_enq = vusb->event_ring.enq_addr + sizeof(struct xhci_trb);
    if (next_enq >= vusb->event_ring.seg_end) {
        next_enq = vusb->event_ring.entry.seg_addr;
    }

    if (next_enq == (vusb->event_ring.deq_addr & ~0xF)) {
        printk("VUSB: Event Ring Full! Host is too slow.\n");
        spin_unlock(&vusb->event_ring.lock);
        return -ENOSPC; 
    }

    *vtrb = *trb;
    vtrb->field[3] &= cpu_to_le32(~0x1); 
    vtrb->field[3] |= vusb->event_ring.pcs;

    ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)vusb->event_ring.enq_addr, 
                                 (phys_addr_t)vusb->event_ring.trb_dma, sizeof(*trb));

    op->status |= USBSTS_EINT; 
    rt->ir_set[0].iman |= IMAN_IP;
    rt->ir_set[0].erdp |= ERDP_EHB;

    vusb->event_ring.enq_addr = next_enq;
    if (vusb->event_ring.enq_addr == vusb->event_ring.entry.seg_addr) {
        vusb->event_ring.pcs ^= 1;
        printk("VUSB: Event ring wrap around, PCS flipped to %d\n", vusb->event_ring.pcs);
    }

    spin_unlock(&vusb->event_ring.lock);

    ls_pcie_vusb_raise_irq(vusb);

    return 0;
}

static inline uint8_t ep_addr_to_index(uint8_t ep_addr)
{
    uint8_t ep_num = ep_addr & USB_ENDPOINT_NUMBER_MASK;

    /* EP0: IN / OUT 共用 */
    if (ep_num == 0)
        return 0;

    return (ep_num << 1) - 1 + !!(ep_addr & USB_ENDPOINT_DIR_MASK);
}
static inline int ls_pcie_vusb_read_remote_mem(struct ls_pcie_vusb *vusb, phys_addr_t remote, phys_addr_t data, size_t len)
{
    spin_lock(&vusb->dma_chan.read_lock);
    int ret = ls_pcie_dma_read_write(vusb->dma_chan.read, data, remote, 
            len, NULL, NULL, &vusb->dma_chan.read_comp, true);
    spin_unlock(&vusb->dma_chan.read_lock);
    return ret;
}

static inline int ls_pcie_vusb_write_remote_mem(struct ls_pcie_vusb *vusb, phys_addr_t remote, phys_addr_t data, size_t len)
{
    spin_lock(&vusb->dma_chan.write_lock);
    int ret = ls_pcie_dma_read_write(vusb->dma_chan.write, remote,
            data, len, NULL, NULL, &vusb->dma_chan.write_comp, false);
    spin_unlock(&vusb->dma_chan.write_lock);
    return ret;
}

static void ls_pcie_vusb_halt_ep_and_sync_ctx(struct ls_pcie_vusb_slot *slot, uint8_t ep_index)
{
    struct ls_pcie_vusb *vusb = slot->vusb;

    if (!slot->dev.ctx || ep_index >= ARRAY_SIZE(slot->ep))
        return;

    slot->dev.ctx->ep_ctx[ep_index].ep_info &= ~EP_STATE_MASK;
    slot->dev.ctx->ep_ctx[ep_index].ep_info |= EP_STATE_HALTED;
    slot->ep[ep_index].state = EP_STATE_HALTED;
    ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)slot->dev.cpu_ctx,
                                  (phys_addr_t)slot->dev.dma,
                                  sizeof(struct xhci_device_ctx));
}

enum ls_vusb_ctrl_type
{
    LS_VUSB_CTRL_SETUP,
    LS_VUSB_CTRL_RESET,
    LS_VUSB_CTRL_EP_REQ_COMPLETE,
    LS_VUSB_CTRL_EP_REQ_RELEASE,
};

struct ls_vusb_ctrl_msg
{
    struct work_struct work;
    enum ls_vusb_ctrl_type type;

    union
    {
        struct
        {
            struct ls_pcie_vusb_dev *vdev;
            uint8_t setup[8];
            uint8_t addr;
        } setup;

        struct
        {
            struct ls_pcie_vusb_ep_req *ep_req;
        } ep_req_complete;

        struct
        {
            struct ls_pcie_vusb_ep_req *ep_req;
        } ep_req_release;
    };
};

static void vusb_ctrl_work(struct work_struct *work)
{
    struct ls_vusb_ctrl_msg *msg = container_of(work, struct ls_vusb_ctrl_msg, work);
    struct ls_pcie_vusb_dev *vdev = NULL;
    struct ls_pcie_vusb_ep_req *ep_req;
    int ret = 0;
    switch (msg->type)
    {
    case LS_VUSB_CTRL_SETUP:
        vdev = msg->setup.vdev;
        if (vdev && vdev->ops && vdev->ops->setup_packet) {
            ret = vdev->ops->setup_packet(
                    vdev,
                    msg->setup.setup,
                    msg->setup.addr);
        }
        break;
    case LS_VUSB_CTRL_RESET:
        break;
    case LS_VUSB_CTRL_EP_REQ_COMPLETE:
        ep_req = msg->ep_req_complete.ep_req;
        if (ep_req) {
            if (ep_req->complete)
                ep_req->complete(ep_req);
            vusb_ep_req_put(ep_req);
        }
        break;
    case LS_VUSB_CTRL_EP_REQ_RELEASE:
        ep_req = msg->ep_req_release.ep_req;
        if (ep_req) {
            vusb_ep_req_put(ep_req);
        }
        break;
    }
    kfree(msg);
}

static void vusb_submit_setup(struct ls_pcie_vusb_dev *vdev, uint8_t *setup, uint8_t addr)
{
    struct ls_vusb_ctrl_msg *msg;

    msg = kzalloc(sizeof(*msg), GFP_ATOMIC);
    if (!msg)
        return;

    msg->type = LS_VUSB_CTRL_SETUP;
    msg->setup.vdev = vdev;
    memcpy(msg->setup.setup, setup, 8);
    msg->setup.addr = addr;

    INIT_WORK(&msg->work, vusb_ctrl_work);
    queue_work(vusb_wq, &msg->work);
}

static void vusb_submit_ep_req_complete(struct ls_pcie_vusb_ep_req *ep_req)
{
    struct ls_vusb_ctrl_msg *msg;

    msg = kzalloc(sizeof(*msg), GFP_ATOMIC);
    if (!msg)
        return;

    msg->type = LS_VUSB_CTRL_EP_REQ_COMPLETE;
    msg->ep_req_complete.ep_req = ep_req;

    INIT_WORK(&msg->work, vusb_ctrl_work);
    queue_work(vusb_wq, &msg->work);
}

static void vusb_submit_ep_req_release(struct ls_pcie_vusb_ep_req *ep_req)
{
    struct ls_vusb_ctrl_msg *msg;

    msg = kzalloc(sizeof(*msg), GFP_ATOMIC);
    if (!msg)
        return;

    msg->type = LS_VUSB_CTRL_EP_REQ_RELEASE;
    msg->ep_req_release.ep_req = ep_req;

    INIT_WORK(&msg->work, vusb_ctrl_work);
    queue_work(vusb_wq, &msg->work);
}

static int ls_pcie_vusb_ctrl_ep_handle(struct ls_pcie_vusb_slot *slot, struct ls_pcie_vusb_ep_req *ep_req)
{
    struct ls_pcie_vusb *vusb = slot->vusb;
    uint8_t ep_index = ep_addr_to_index(ep_req->ep);
    struct usb_ctrlrequest *setup = (struct usb_ctrlrequest *)&slot->setup.trb;
    uint16_t setup_wlen = le16_to_cpu(setup->wLength);
    bool has_data_stage = setup_wlen != 0;
    bool stall = !!ep_req->stall;
    bool status_ioc = XHCI_TRB_IOC(slot->status.trb.field[3]);
    bool setup_in = !!(setup->bRequestType & USB_DIR_IN);
    int dma_ret = 0;

    ep_req->actual = 0;

    if (ep_index >= ARRAY_SIZE(slot->ep))
        return -EINVAL;

    if (stall)
        ls_pcie_vusb_halt_ep_and_sync_ctx(slot, ep_index);

    if (has_data_stage) {
        uint32_t cpu_buffer_len = slot->data.trb.field[2] & 0x1ffff;
        uint32_t actual_len = MIN(ep_req->len, setup_wlen);
        uint64_t cpu_ddr = slot->data.trb.field[0] | ((uint64_t)slot->data.trb.field[1] << 32);
        bool isp = XHCI_TRB_ISP(slot->data.trb.field[3]);
        bool ioc = XHCI_TRB_IOC(slot->data.trb.field[3]);

        if (ep_req->data && !stall) {
            if (setup_in) {
                /* DMA write to host buffer */
                dma_ret = ls_pcie_vusb_write_remote_mem(vusb, cpu_ddr, (phys_addr_t)ep_req->data_dma, actual_len);
            } else {
                /* DMA read from host buffer */
                dma_ret = ls_pcie_vusb_read_remote_mem(vusb, cpu_ddr, (phys_addr_t)ep_req->data_dma, actual_len);
            }
        }

        {
            struct xhci_trb event_trb = {0};
            event_trb.field[0] = slot->data.ep_deq;
            event_trb.field[1] = 0;

            if (dma_ret) {
                event_trb.field[2] = COMP_CODE(COMP_USB_TRANSACTION_ERROR);
                ep_req->actual = 0;
                isp = false;
            } else if (!stall) {
                event_trb.field[2] = COMP_CODE(COMP_SUCCESS);
                if (actual_len != cpu_buffer_len && isp)
                    event_trb.field[2] = COMP_CODE(COMP_SHORT_PACKET);
                else
                    isp = false;
                event_trb.field[2] |= (cpu_buffer_len - actual_len);
                ep_req->actual = actual_len;
            } else {
                event_trb.field[2] = COMP_CODE(COMP_STALL_ERROR);
                ep_req->actual = 0;
            }

            event_trb.field[3] = XHCI_SLOT(slot->id) |
                                 XHCI_TRB_TYPE(TRB_TRANSFER) |
                                 XHCI_TRB_EP_ID(ep_index + 1);

            /*
             * Data stage event follows IOC/ISP rule in normal case.
             * STALL must always generate a transfer event.
             */
            if (ioc || isp || stall)
                ls_pcie_vusb_post_event(vusb, &event_trb);
        }
    }

    /*
     * Status stage event:
     * - normal path: obey IOC in status TRB.
     * - STALL with no data stage: still return one transfer event as STALL.
     * - STALL with data stage: event already reported on data TRB.
     */
    if ((status_ioc && !stall) || (stall && !has_data_stage)) {
        struct xhci_trb status_event = {0};
        status_event.field[0] = slot->status.ep_deq;
        status_event.field[1] = 0;
        status_event.field[2] = stall ?
                                COMP_CODE(COMP_STALL_ERROR) :
                                COMP_CODE(COMP_SUCCESS);
        status_event.field[3] = XHCI_SLOT(slot->id) |
                                XHCI_TRB_TYPE(TRB_TRANSFER) |
                                XHCI_TRB_EP_ID(ep_index + 1);

        ls_pcie_vusb_post_event(vusb, &status_event);
    }

    vusb_submit_ep_req_complete(ep_req);

    return 0;
}

/* Avoid linux/print_hex_dump.h (not present in some vendor trees). */
static void ls_pcie_vusb_hex_dump(const char *prefix, const void *buf, size_t len)
{
	const u8 *p = buf;
	char line[128];
	size_t row, i, n, pos;

	if (!p || !len)
		return;
	if (len > 256)
		len = 256;

	for (row = 0; row < len; row += 16) {
		n = len - row;
		if (n > 16)
			n = 16;
		pos = scnprintf(line, sizeof(line), "%s %04zu:", prefix, row);
		for (i = 0; i < n; i++)
			pos += scnprintf(line + pos, sizeof(line) - pos,
					 " %02x", p[row + i]);
		printk(KERN_INFO "%s\n", line);
	}
}

static void ls_pcie_vusb_ep0_match(struct ls_pcie_vusb_slot *slot)
{
    struct ls_pcie_vusb_ep *ep = &slot->ep[0];

    spin_lock(&ep->lock);
    while (!list_empty(&ep->ep_req))
    {
        struct ls_pcie_vusb_ep_req *req = list_first_entry(&ep->ep_req, struct ls_pcie_vusb_ep_req, node);
        list_del(&req->node);
        vusb_ep_req_get(req);
        spin_unlock(&ep->lock);
        /* control endpoint handle */
        ls_pcie_vusb_ctrl_ep_handle(slot, req);
        spin_lock(&ep->lock);
    }
    spin_unlock(&ep->lock);
}

static void ls_pcie_vusb_epn_match(struct ls_pcie_vusb_slot *slot, struct ls_pcie_vusb_ep *ep)
{
    spin_lock(&ep->lock);
    if (list_empty(&ep->ep_req) || list_empty(&ep->token_list))
    {
        spin_unlock(&ep->lock);
        return;
    }

    while (!list_empty(&ep->ep_req) && !list_empty(&ep->token_list))
    {
        struct ls_pcie_vusb_ep_req *req = list_first_entry(&ep->ep_req, struct ls_pcie_vusb_ep_req, node);
        struct ls_pcie_vusb_ep_token *token = list_first_entry(&ep->token_list, struct ls_pcie_vusb_ep_token, node);
        /* remove node */
        vusb_ep_req_get(req);
        list_del(&req->node);
        list_del(&token->node);
        spin_unlock(&ep->lock);

        /* prepare for transfer */
        uint8_t ep_index = ep_addr_to_index(req->ep);

        uint32_t cpu_buf_len = token->trb.field[2] & 0x1ffff;
        uint64_t cpu_buf_addr = token->trb.field[0] | ((uint64_t)token->trb.field[1] << 32);
        bool isp = XHCI_TRB_ISP(token->trb.field[3]);
        bool ioc = XHCI_TRB_IOC(token->trb.field[3]);
        uint32_t actual_len = MIN(req->len, cpu_buf_len);
        struct ls_pcie_vusb *vusb = slot->vusb;
        int dma_ret = 0;

        printk("slot %d ep_index = %d, req->ep = 0x%x, actual_len = %d, cpu_buf_len = %d, stall = %d\n", slot->id, ep_index, req->ep, actual_len, cpu_buf_len, req->stall);
        if (req->data && actual_len) {
            printk("req->data %p data_dma %pad len %zu\n", req->data,
                   &req->data_dma, req->len);
            if (req->ep & USB_DIR_IN)
                ls_pcie_vusb_hex_dump("epn match IN req->data:", req->data,
                                      actual_len);
        }

        if (req->stall) {
            ls_pcie_vusb_halt_ep_and_sync_ctx(slot, ep_index);

            token->trb.field[0] = token->deq_addr;
            token->trb.field[1] = 0;
            token->trb.field[2] = COMP_CODE(COMP_STALL_ERROR) | cpu_buf_len;
            token->trb.field[3] = XHCI_SLOT(slot->id) | XHCI_TRB_TYPE(TRB_TRANSFER) | XHCI_TRB_EP_ID(ep_index + 1);

            ls_pcie_vusb_post_event(vusb, &token->trb);
            kfree(token);

            req->actual = 0;
            vusb_submit_ep_req_complete(req);
            spin_lock(&ep->lock);
            break;
        }

        if (req->ep & USB_DIR_IN)
        {
            printk("write remote ddr, actual_len = %d\n", actual_len);
            /* DMA write to host buffer */
            dma_ret = ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)cpu_buf_addr, (phys_addr_t)req->data_dma, actual_len);
        }
        else
        {
            /* DMA read from host buffer, TODO: 读实际的大小  */
            printk("read remote ddr, actual_len = %d\n", actual_len);
            dma_ret = ls_pcie_vusb_read_remote_mem(vusb, (phys_addr_t)cpu_buf_addr, (phys_addr_t)req->data_dma, actual_len);
            if (!dma_ret && req->data && actual_len)
                ls_pcie_vusb_hex_dump("ep match OUT req->data:", req->data,
                                      actual_len);
        }

        /* transfer event trb prepare */
        token->trb.field[0] = token->deq_addr;
        token->trb.field[1] = 0;
        token->trb.field[2] = COMP_CODE(COMP_SUCCESS);
        token->trb.field[3] = XHCI_SLOT(slot->id) | XHCI_TRB_TYPE(TRB_TRANSFER) | XHCI_TRB_EP_ID(ep_index + 1);

        if (dma_ret) {
            token->trb.field[2] = COMP_CODE(COMP_USB_TRANSACTION_ERROR);
            req->actual = 0;
            isp = false;
        } else if (actual_len < cpu_buf_len && isp) {
            printk("COMP_SHORT_PACKET, actual_len = %d, cpu_buf_len = %d\n", actual_len, cpu_buf_len);
            token->trb.field[2] = COMP_CODE(COMP_SHORT_PACKET);
            req->actual = actual_len;
        } else {
            isp = 0;
            req->actual = actual_len;
        }

        if (!dma_ret)
            token->trb.field[2] |= cpu_buf_len - actual_len;

        printk("token->trb.field[2] = %d\n", token->trb.field[2]);

        if (ioc || isp || dma_ret)
        {
            ls_pcie_vusb_post_event(vusb, &token->trb);
        }
        /* free token */
        kfree(token);

        vusb_submit_ep_req_complete(req);

        spin_lock(&ep->lock);
    }
    spin_unlock(&ep->lock);
}

static void ls_pcie_vusb_slot_work(struct work_struct *work)
{
    struct ls_pcie_vusb_slot *slot = container_of(work, struct ls_pcie_vusb_slot, work);

    ls_pcie_vusb_ep0_match(slot);
    for (int i = 1; i < 31; i++)
    {
        struct ls_pcie_vusb_ep *ep = &slot->ep[i];
        if (ep->state == EP_STATE_RUNNING) {
            ls_pcie_vusb_epn_match(slot, ep);
        }
    }
}

static struct ls_pcie_vusb_slot *ls_pcie_vusb_slot_find(struct ls_pcie_vusb *vusb, uint8_t addr)
{
    /* 0xff is reserved for unused slots; never route transfers as that address. */
    if (addr == 0xff)
        return NULL;

    for (int i = 1; i < ARRAY_SIZE(vusb->slot); i++) {
        if (vusb->slot[i].address == addr)
            return &vusb->slot[i];
    }
    return NULL;
}

int ls_pcie_vusb_req_release(struct ls_pcie_vusb_ep_req *req)
{
    vusb_submit_ep_req_release(req);
    return 0;
}
EXPORT_SYMBOL(ls_pcie_vusb_req_release);

int ls_pcie_vusb_req_cancel(struct ls_pcie_vusb_ep_req *req)
{
    struct ls_pcie_vusb_slot *slot = ls_pcie_vusb_slot_find(req->vusb, req->addr);
    uint8_t ep_index;
    struct ls_pcie_vusb_ep *ep;

    if (!slot)
        return -EINVAL;

    ep_index = ep_addr_to_index(req->ep);
    if (ep_index >= ARRAY_SIZE(slot->ep))
        return -EINVAL;
    ep = &slot->ep[ep_index];
    struct ls_pcie_vusb_ep_req *iter, *tmp;

    spin_lock(&ep->lock);
    list_for_each_entry_safe(iter, tmp, &ep->ep_req, node)
    {
        if (iter == req)
        {
            /* remove ep req */
            list_del(&req->node);
            spin_unlock(&ep->lock);
            /*
             * Hold one in-flight ref for async complete work.
             * Owner ref is managed by alloc/free_request path.
             */
            vusb_ep_req_get(req);
            atomic_set(&req->cancelled, 1);
            req->actual = 0;
            vusb_submit_ep_req_complete(req);
            return 0;
        }
    }
    spin_unlock(&ep->lock);

    atomic_set(&req->cancelled, 1);
    return 0;
}
EXPORT_SYMBOL(ls_pcie_vusb_req_cancel);

int ls_pcie_vusb_req_submit(struct ls_pcie_vusb_ep_req *req)
{
    struct ls_pcie_vusb_slot *slot = ls_pcie_vusb_slot_find(req->vusb, req->addr);
    uint8_t ep_index;
    struct ls_pcie_vusb_ep *ep;

    if (!slot)
        return -EINVAL;

    ep_index = ep_addr_to_index(req->ep);
    if (ep_index >= ARRAY_SIZE(slot->ep))
        return -EINVAL;
    ep = &slot->ep[ep_index];
    printk("slot id = %d, ep: %d, submit req\n", slot->id, ep_index);
    atomic_set(&req->cancelled, 0);
    spin_lock(&ep->lock);
    list_add_tail(&req->node, &ep->ep_req);
    spin_unlock(&ep->lock);

    schedule_work(&slot->work);

    return 0;
}
EXPORT_SYMBOL(ls_pcie_vusb_req_submit);

struct pcie_vusb_reg_info
{
    const char *name;
    void __iomem *base;
    uint32_t addr;
    uint32_t size;
    int (*write_reg)(struct pcie_vusb_reg_info *reg_info, uint32_t reg, uint32_t data);
    int (*read_reg)(struct pcie_vusb_reg_info *reg_info, uint32_t reg);
    struct list_head tlist;
    struct ls_pcie_vusb *vusb;
};

static int pcie_vusb_reg_ops_register(struct ls_pcie_vusb *vusb, struct pcie_vusb_reg_info *reg_info)
{
    reg_info->vusb = vusb;
    list_add_tail(&reg_info->tlist, &vusb->reg_list);
    return 0;
}

static int pcie_vusb_cap_reg_init(void __iomem *base)
{
    struct xhci_cap_regs *reg = base;

    reg->caplength = LS_PCOE_VUSB_XHCI_OP_OFFSET | 0x110 << 16; // interface version 1.1.0
    reg->hcsparams1 = 0x1000108; // 1 ports, 8 slot,  1 Interrupter Register set
    reg->hcsparams2 = 0x0000000f; // Max Scratchpad Buffers set 0
    reg->hcsparams3 = 0x00000000; // U1 Device Exit Latency、U2 Device Exit Latency
    reg->hccparams1 = 0x400000; // Extended Capabilities Pointer 0x40 << 2 = 0x100, support 32-bit Addressing Capability, 32bytes Context Size
    reg->hccparams2 = 0; // 0
    reg->dboff = LS_PCOE_VUSB_XHCI_DB_OFFSET; // doorbell 寄存器的偏移
    reg->rtsoff = LS_PCOE_VUSB_XHCI_RT_OFFSET; // run time 寄存器偏移

    return 0;
}

static int pcie_vusb_ext_reg_init(void __iomem *base)
{
    struct ext_cap_legacy *legacy = base;
    struct ext_cap_sup_proto *sup_proto = (struct ext_cap_sup_proto *)(base + 0x10);

    legacy->cap.cap_id = 1;
    legacy->cap.next_cap_point = 4; // 0x10
    legacy->sync.raw = 0;
    legacy->leg_ctl_sts = 0;

    sup_proto->cap.cap_id = 2;
    sup_proto->cap.next_cap_point = 0;

    // usb 2.0
    sup_proto->major_revision = 2;
    sup_proto->minor_revision = 0;
    sup_proto->name_string = 0x20425355; // usb 

    sup_proto->port.port_offect = 1;
    sup_proto->port.port_count = 1;
    sup_proto->port.psic = 0;
    sup_proto->port.protocol_defined = 0x0; // not support hardware lpm
    sup_proto->protocol_slot_type = 0; // USB3 or USB2 xHCI Supported Protocol Capability shall be set to 0

    return 0;
}

static int pcie_vusb_op_reg_init(void __iomem *base)
{
    struct xhci_op_regs *reg = base;
    reg->page_size = 1;
    reg->command = 0;
    reg->status = USBSTS_HCH;
    reg->config_reg = 0;
    reg->dcbaa_ptr = 0;

    return 0;
}

static int pcie_vusb_rt_reg_init(void __iomem *base)
{
    struct xhci_runtime_regs *reg = base;

    reg->ir_set[0].iman = 0;
    reg->ir_set[0].imod = 0;

    reg->ir_set[0].erstsz = 0;
    reg->ir_set[0].erstba = 0;
    reg->ir_set[0].erdp = 0;

    return 0;
}

static int cap_reg_write(struct pcie_vusb_reg_info *reg_info, uint32_t reg, uint32_t data)
{
    printk("cap_reg_write reg = 0x%x, data = %x\n", reg, data);
    return 0;
}

static int cap_reg_read(struct pcie_vusb_reg_info *reg_info, uint32_t reg)
{
    printk("cap_reg_read reg = 0x%x\n", reg);
    return 0;
}

static struct pcie_vusb_reg_info cap_reg = {
    .name = "cap reg",
    .addr = LS_PCOE_VUSB_XHCI_CAP_OFFSET,
    .size = 0x20,
    .write_reg = cap_reg_write,
    .read_reg = cap_reg_read
};

static int pcie_vusb_reset(struct ls_pcie_vusb *vusb, struct xhci_op_regs *regs)
{
    /*
        所有操作寄存器（Operational Registers）**都会被复位，包括：
        端口寄存器（Port Registers）
        端口状态机（Port State Machines）
        它们都会回到 初始值
    */
    printk("pcie_vusb_reset\n");

    vusb->is_run = 0;
    vusb->cur_cmd = 0;
    
    vusb->crcr.addr = 0;
    vusb->crcr.deq_addr = 0;
    vusb->crcr.ccs = 1;

    spin_lock(&vusb->event_ring.lock);
    vusb->event_ring.enq_addr = 0;
    vusb->event_ring.deq_addr = 0;
    vusb->event_ring.seg_end = 0;
    vusb->event_ring.pcs = 1;
    spin_unlock(&vusb->event_ring.lock);

    regs->command = 0;
    regs->status = USBSTS_HCH;
    regs->dcbaa_ptr = 0;
    regs->config_reg = 0;
    regs->dev_notification = 0;
    regs->cmd_ring = 0;

    regs->port[0].portsc = PLS_RX_DETECT << PORTSC_PLS_SHIFT | PORTSC_PP;

    return 0;
}

static int pcie_vusb_run(struct ls_pcie_vusb *vusb, struct xhci_op_regs *regs)
{
    printk("pcie_vusb_run\n");
    /* update reg */
    regs->status &= ~USBSTS_HCH;
    vusb->is_run = 1;

    return 0;
}

static int pcie_vusb_stop(struct ls_pcie_vusb *vusb, struct xhci_op_regs *regs)
{
    printk("pcie_vusb_stop\n");
    /* 应该要通知上层 gadget 驱动, host disconnect 掉你了 */
    vusb->is_run = 0;
    regs->status |= USBSTS_HCH;
    return 0;
}

static int op_cmd_reg_handle(struct pcie_vusb_reg_info *reg_info, uint32_t data)
{
    struct xhci_op_regs *regs = reg_info->base;
    struct ls_pcie_vusb *vusb = reg_info->vusb;
    uint32_t old_cmd = vusb->cur_cmd;

    if (data & USBCMD_HCRST) {
        pcie_vusb_reset(reg_info->vusb, regs);
        vusb->cur_cmd = 0;
        return 0;
    }

    if ((data & USBCMD_RS) && !(old_cmd & USBCMD_RS)) {
        pcie_vusb_run(vusb, regs);
    } else if (!(data & USBCMD_RS) && (old_cmd & USBCMD_RS)) {
        pcie_vusb_stop(vusb, regs);
    }

    vusb->cur_cmd = data & (USBCMD_RS | USBCMD_INTE | USBCMD_HSEE | USBCMD_EWE);
    /* 镜像 USBCMD，便于 xhci-hcd 回读；HCRST 为脉冲位，复位路径已清零 */
    regs->command = data & ~USBCMD_HCRST;

    return 0;
}

static int op_reg_write(struct pcie_vusb_reg_info *reg_info, uint32_t reg, uint32_t data)
{
    struct xhci_op_regs *regs = reg_info->base;
    struct ls_pcie_vusb *vusb = reg_info->vusb;

    switch (reg)
    {
    case 0x80:
        op_cmd_reg_handle(reg_info, data);
        break;
    case 0x84:
        /* update reg value */
        regs->status &= ~(data & (USBSTS_HSE | USBSTS_EINT | USBSTS_PCD | USBSTS_SRE));
        break;
    case 0x88:
        printk("pagesize %d\n", data);
        break;
    case 0x94:
        printk("dnctrl %d\n", data);
        break;
    case 0x98:
        break;
    case 0x9c:
        vusb->crcr.addr = regs->cmd_ring & ~BIT(0);
        vusb->crcr.deq_addr = vusb->crcr.addr;
        printk("vusb->crcr.addr %llx, cmd_ring reg %llx\n", vusb->crcr.addr, regs->cmd_ring);
        break;
    case 0xb0:
        break;
    case 0xb4:
        vusb->cpu_dcbaa = regs->dcbaa_ptr;
        /* config atu */
        printk("dcbaap %llx, reg %llx\n", (uint64_t)vusb->cpu_dcbaa, regs->dcbaa_ptr);
        break;
    case 0xb8:
        printk("config %d\n", regs->config_reg);
        break;
    }
    return 0;
}

static int op_reg_read(struct pcie_vusb_reg_info *reg_info, uint32_t reg)
{
    return 0;
}

static struct pcie_vusb_reg_info op_reg = {
    .name = "op reg",
    .addr = LS_PCOE_VUSB_XHCI_OP_OFFSET,
    .size = 0x3c,
    .write_reg = op_reg_write,
    .read_reg = op_reg_read
};

static int ls_pcie_vusb_port_reset(struct pcie_vusb_reg_info *reg_info, uint8_t port_idx)
{
    struct xhci_op_regs *regs = reg_info->base;
    struct ls_pcie_vusb *vusb = reg_info->vusb;
    unsigned long flags;
    uint32_t portsc;

    if (vusb->port[port_idx].vdev && vusb->port[port_idx].vdev->ops->reset)
        vusb->port[port_idx].vdev->ops->reset(vusb->port[port_idx].vdev);

    spin_lock_irqsave(&vusb->port[port_idx].lock, flags);
    portsc = vusb->port[port_idx].portsc;
    portsc &= ~(PORTSC_PLS_MASK << PORTSC_PLS_SHIFT);
    portsc |= PLS_U0 << PORTSC_PLS_SHIFT;
    portsc |= PORTSC_PED;
    portsc &= ~PORTSC_PR;
    portsc |= PORTSC_PRC;
    vusb->port[port_idx].portsc = portsc;
    regs->port[port_idx].portsc = portsc;
    spin_unlock_irqrestore(&vusb->port[port_idx].lock, flags);

    /* post event */
    {
        struct xhci_trb trb = {0};
        trb.field[0] = (port_idx + 1) << 24;
        trb.field[1] = 0;
        trb.field[2] = COMP_CODE(COMP_SUCCESS);
        trb.field[3] = XHCI_TRB_TYPE(TRB_PORT_STATUS);

        ls_pcie_vusb_post_event(vusb, &trb);
    }

    return 0;
}

static int port_reg_write(struct pcie_vusb_reg_info *reg_info, uint32_t reg, uint32_t data)
{
    struct xhci_op_regs *regs = reg_info->base;
    struct ls_pcie_vusb *vusb = reg_info->vusb;
    uint8_t port_idx;
    unsigned long flags;
    uint32_t portsc;
    uint32_t w1c_mask = PORTSC_CSC | PORTSC_PEC | PORTSC_WRC |
                        PORTSC_OCC | PORTSC_PRC | PORTSC_PLC |
                        PORTSC_CEC | PORTSC_CAS;
    uint32_t rw_mask = PORTSC_PP | PORTSC_WCE | PORTSC_WDE | PORTSC_WOE;

    switch (reg)
    {
    case 0x180:
        port_idx = 0;
        spin_lock_irqsave(&vusb->port[port_idx].lock, flags);
        portsc = vusb->port[port_idx].portsc;

        /* W1C bits */
        portsc &= ~(data & w1c_mask);

        /* RW bits */
        portsc &= ~rw_mask;
        portsc |= (data & rw_mask);

        /* PLS write via LWS */
        if (data & PORTSC_LWS) {
            portsc &= ~(PORTSC_PLS_MASK << PORTSC_PLS_SHIFT);
            portsc |= data & (PORTSC_PLS_MASK << PORTSC_PLS_SHIFT);
        }

        vusb->port[port_idx].portsc = portsc;
        regs->port[port_idx].portsc = portsc;
        spin_unlock_irqrestore(&vusb->port[port_idx].lock, flags);

        /* PR triggers reset handling */
        if (data & PORTSC_PR)
            ls_pcie_vusb_port_reset(reg_info, port_idx);
        break;
    case 0x184:
        break;
    case 0x188:
        break;
    case 0x18c:
        break;
    default:
        return -EINVAL;
    }

    return 0;
}

static int port_reg_read(struct pcie_vusb_reg_info *reg_info, uint32_t reg)
{
    return 0;
}

static struct pcie_vusb_reg_info pt_reg = {
    .name = "port reg",
    .addr = LS_PCOE_VUSB_XHCI_PT_OFFSET,
    .size = 0x10, // one set
    .write_reg = port_reg_write,
    .read_reg = port_reg_read
};

static int rt_reg_write(struct pcie_vusb_reg_info *reg_info, uint32_t reg, uint32_t data)
{
    struct xhci_runtime_regs *regs = reg_info->base;
    struct ls_pcie_vusb *vusb = reg_info->vusb;

    switch (reg)
    {
    case 0x1c0:
        regs->ir_set[0].iman &= ~(data & (IMAN_IP));
        break;
    case 0x1c4:
        break;
    case 0x1c8:
        break;
    case 0x1d0:
        break;
    case 0x1d4:
        ls_pcie_vusb_read_remote_mem(vusb, regs->ir_set[0].erstba, (phys_addr_t)vusb->event_ring.trb_dma, sizeof(struct erst_entry));
        vusb->event_ring.entry = *(struct erst_entry *)vusb->event_ring.trb;
        vusb->event_ring.seg_end = vusb->event_ring.entry.seg_addr + vusb->event_ring.entry.seg_size * sizeof(struct xhci_trb);
        printk("vusb->erst_et.seg_addr = 0x%llx, vusb->erst_et.seg_size = 0x%x\n", vusb->event_ring.entry.seg_addr, vusb->event_ring.entry.seg_size);
        break;
    case 0x1d8:
        /* EHB - RW1C */
        break;
    case 0x1dc:
        vusb->event_ring.deq_addr = regs->ir_set[0].erdp & ~ERDP_EHB;
        if (vusb->event_ring.enq_addr == 0) {
            vusb->event_ring.enq_addr = regs->ir_set[0].erdp;
        }
        break;
    }

    return 0;
}

static int rt_reg_read(struct pcie_vusb_reg_info *reg_info, uint32_t reg)
{
    if (reg == 0x1a0)
    {
        printk("read frame index\n");
    }
    return 0;
}

static struct pcie_vusb_reg_info rt_reg = {
    .name = "rt reg",
    .addr = LS_PCOE_VUSB_XHCI_RT_OFFSET,
    .size = 0x40,
    .write_reg = rt_reg_write,
    .read_reg = rt_reg_read
};

static int ls_pcie_vusb_alloc_slot(struct ls_pcie_vusb *vusb)
{
    for (int i = 1; i < ARRAY_SIZE(vusb->slot); i++) {
        if (vusb->slot[i].vusb == NULL) {
            vusb->slot[i].vusb = vusb;
            vusb->slot[i].id = i;
            vusb->slot[i].address = 0;
            return i;
        }
    }

    return -1;
}

static int ls_pcie_vusb_free_slot(struct ls_pcie_vusb *vusb, int slot_id)
{
    if (slot_id < 1 || slot_id >= (int)ARRAY_SIZE(vusb->slot))
        return -1;

    vusb->slot[slot_id].address = 0xff;
    vusb->slot[slot_id].vusb = NULL;
    vusb->slot[slot_id].id = -1;

    return 0;
}

static int ls_pcie_vusb_post_event(struct ls_pcie_vusb *vusb, struct xhci_trb *trb);

struct ls_pcie_cmd_handler
{
    enum xhci_trb_type type;
    int (*handler)(struct ls_pcie_vusb *vusb, struct xhci_trb *trb);
};

static int enable_slot_handler(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    int slot_idx = ls_pcie_vusb_alloc_slot(vusb);
    struct xhci_trb event_trb;

    printk("enable slot(%d)\n", slot_idx);

    vusb->slot[slot_idx].state = SLOT_STATE_ENABLE;

    event_trb.field[0] = vusb->crcr.deq_addr;
    event_trb.field[1] = 0;
    if (slot_idx < 0) {
        event_trb.field[2] = COMP_CODE(COMP_NO_SLOTS_AVAILABLE_ERROR);
        event_trb.field[3] = XHCI_TRB_TYPE(TRB_COMPLETION);
    } else {
        event_trb.field[2] = COMP_CODE(COMP_SUCCESS);
        event_trb.field[3] = XHCI_SLOT(slot_idx) | XHCI_TRB_TYPE(TRB_COMPLETION);
    }

    ls_pcie_vusb_post_event(vusb, &event_trb);

    return 0;
}

static void ls_pcie_vusb_addr_free(struct ls_pcie_vusb *vusb, uint8_t addr);

static int disable_slot_handler(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    /* A typical use would be to free a Device Slot when a USB device is disconnected. */

    /*
        • Disable the Doorbell register for the slot
        • Free any bandwidth allocated to the periodic endpoints of the device
        • Terminate any slot related USB activity (e.g. packet transfers)
        • Free any internal resources associated with the slot
        • Internally flag the slot as “available” for subsequent reassignment by an Enable Slot
            Command. i.e. the Device Context Base Address Array entry for the slot is no longer
            considered valid by the xHC and software can free the Device Context, Transfer Ring,
            Stream Context Array, etc. data structures associated with the slot.
    */
    int slot_id = XHCI_SLOT_GET(trb->field[3]);
    struct ls_pcie_vusb_slot *slot = &vusb->slot[slot_id];
    struct xhci_trb event_trb;

    printk("disable slot(%d)\n", slot_id);

    event_trb.field[0] = vusb->crcr.deq_addr;
    event_trb.field[1] = 0;
    event_trb.field[2] = COMP_CODE(COMP_SUCCESS);
    event_trb.field[3] = XHCI_SLOT(slot_id) | XHCI_TRB_TYPE(TRB_COMPLETION);

    ls_pcie_vusb_addr_free(vusb, slot->address);
    ls_pcie_vusb_free_slot(vusb, slot_id);

    slot->state = SLOT_STATE_DISABLE;
    slot->address = 0xff;
    slot->port = NULL;

    vusb->dcbaa->dev_ctx_ptrs[slot_id] = 0;

    /* free slot resource */
    if (slot->input.ctx != NULL) {
        dma_free_coherent(vusb->pcie->pci.dev, sizeof(struct xhci_device_ctx), slot->input.ctx, slot->input.dma);
        slot->input.ctx = NULL;
    }

    if (slot->dev.ctx != NULL) {
        dma_free_coherent(vusb->pcie->pci.dev, sizeof(struct xhci_device_ctx), slot->dev.ctx, slot->dev.dma);
        slot->dev.ctx = NULL;
    }

    ls_pcie_vusb_post_event(vusb, &event_trb);

    return 0;
}

static uint8_t ls_pcie_vusb_addr_alloc(struct ls_pcie_vusb *vusb)
{
    for (int i = 1; i < ARRAY_SIZE(vusb->addr_pool); i++) {
        if (vusb->addr_pool[i] == 0) {
            vusb->addr_pool[i] = i;
            return i;
        }
    }

    return 0;
}

static void ls_pcie_vusb_addr_free(struct ls_pcie_vusb *vusb, uint8_t addr)
{
    if (!addr || addr >= ARRAY_SIZE(vusb->addr_pool))
        return;
    vusb->addr_pool[addr] = 0;
}

static int addr_dev_handler(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    int slot_id = XHCI_SLOT_GET(trb->field[3]);
    struct ls_pcie_vusb_slot *slot = &vusb->slot[slot_id];
    struct ls_pcie_vusb_port *port = slot->port;

    if (slot_id < 1 || slot_id >= (int)ARRAY_SIZE(vusb->slot) || slot->vusb == NULL) {
        return -1;
    }

    /* fetch dcbaa */
    ls_pcie_vusb_read_remote_mem(vusb, (phys_addr_t)(vusb->cpu_dcbaa), (phys_addr_t)(vusb->dcbaa->dma), sizeof (vusb->dcbaa->dev_ctx_ptrs));

    /* alloc input ctx dma memory */
    printk("vusb->slot[%x].input.cpu_ctx = %llx\n", slot_id, slot->input.cpu_ctx);
    if (slot->input.ctx == NULL) {
        slot->input.ctx = dma_alloc_coherent(vusb->pcie->pci.dev, sizeof (struct xhci_input_ctx), &slot->input.dma, GFP_KERNEL);
    }
    /* alloc output ctx dma memory */
    printk("vusb->slot[%d].dev.cpu_ctx = %llx\n", slot_id, slot->dev.cpu_ctx);
    if (slot->dev.ctx == NULL) {
        slot->dev.ctx = dma_alloc_coherent(vusb->pcie->pci.dev, sizeof (struct xhci_device_ctx), &slot->dev.dma, GFP_KERNEL);
    }

    slot->input.cpu_ctx = trb->field[0] | ((uint64_t)trb->field[1] << 32);
    slot->dev.cpu_ctx = vusb->dcbaa->dev_ctx_ptrs[slot_id];

    /* fetch input ctx */
    ls_pcie_vusb_read_remote_mem(vusb, (phys_addr_t)(slot->input.cpu_ctx), (phys_addr_t)(slot->input.dma),
				     sizeof(struct xhci_input_ctx));

    struct xhci_input_ctx *input_ctx = slot->input.ctx;
    uint8_t port_index = XHCI_SLOT_CTX_PORT_IDX(input_ctx->slot_ctx.dev_info2);
    uint8_t hub = XHCI_SLOT_CTX_HUB(input_ctx->slot_ctx.dev_info);
    uint8_t root_hub_port = XHCI_SLOT_CTX_PORTS(input_ctx->slot_ctx.dev_info2);
    uint8_t root_string = XHCI_SLOT_CTX_ROOT_STRING(input_ctx->slot_ctx.dev_info);
    /* 根据 root_string 找到 root hub port, 并把这个 slot 绑定到这个 port 上 */
    printk("slot_id = %d port_index = %d, hub = %d, root_hub_port = %d, root_string = %d", slot_id, port_index, hub, root_hub_port, root_string);

    if (XHCI_BSR_GET(trb->field[3])) {
        /* When this flag is set to ‘0’ the Address Device Command shall generate a USB SET_ADDRESS request to the device */
        /* When this flag is set to ‘1’ the Address Device Command shall not generate a USB SET_ADDRESS request */
        printk("When this flag is set to 1 the Address Device Command shall not generate a USB SET_ADDRESS request\n");

        /* show input ctx */
        printk("dev_info = %x, dev_info2 = %x, tt_info = %x, dev_state = %x \n", slot->input.ctx->slot_ctx.dev_info, 
                                                slot->input.ctx->slot_ctx.dev_info2,
                                                slot->input.ctx->slot_ctx.tt_info,
                                                slot->input.ctx->slot_ctx.dev_state);

        printk("ep_info = %x, ep_info2 = %x, deq = %llx, tx_info = %x \n", slot->input.ctx->ep_ctx[0].ep_info, 
                                                slot->input.ctx->ep_ctx[0].ep_info2,
                                                slot->input.ctx->ep_ctx[0].deq,
                                                slot->input.ctx->ep_ctx[0].tx_info);
        slot->ep[0].ep_ring.ccs = 1;
        slot->ep[0].ep_ring.deq_addr = slot->input.ctx->ep_ctx[0].deq & ~0xf;

        printk("add_flags = %x, drop_flags = %x\n", slot->input.ctx->control_ctx.add_flags, 
                                                slot->input.ctx->control_ctx.drop_flags);

        slot->dev.ctx->slot_ctx = slot->input.ctx->slot_ctx;
        slot->dev.ctx->ep_ctx[0] = slot->input.ctx->ep_ctx[0];

        slot->dev.ctx->ep_ctx[0].ep_info &= ~EP_STATE_MASK;
        slot->dev.ctx->ep_ctx[0].ep_info |= EP_STATE_RUNNING;
        slot->ep[0].state = EP_STATE_RUNNING;

        slot->dev.ctx->slot_ctx.dev_state &= ~SLOT_STATE_MASK;
        slot->dev.ctx->slot_ctx.dev_state |= SET_SLOT_STATE(SLOT_STATE_DEFAULT);
        slot->state = SLOT_STATE_DEFAULT;

        /* bind root hub port */
        if (port == NULL) {
            printk("slot (%d) bind port (%d)\n", slot_id, port_index - 1);
            slot->port = &vusb->port[port_index - 1];
        }
    } else {
        printk("When this flag is set to 0 the Address Device Command shall generate a USB SET_ADDRESS request to the device\n");
        /* show input ctx */
        printk("dev_info = %x, dev_info2 = %x, tt_info = %x, dev_state = %x \n", slot->input.ctx->slot_ctx.dev_info, 
                                                slot->input.ctx->slot_ctx.dev_info2,
                                                slot->input.ctx->slot_ctx.tt_info,
                                                slot->input.ctx->slot_ctx.dev_state);

        printk("ep_info = %x, ep_info2 = %x, deq = %llx, tx_info = %x \n", slot->input.ctx->ep_ctx[0].ep_info, 
                                                slot->input.ctx->ep_ctx[0].ep_info2,
                                                slot->input.ctx->ep_ctx[0].deq,
                                                slot->input.ctx->ep_ctx[0].tx_info);

        if (slot->port == NULL && port_index >= 1 &&
            port_index <= LS_PCIE_VUSB_PORT_NUM)
            slot->port = &vusb->port[port_index - 1];
        port = slot->port;

        uint8_t addr = ls_pcie_vusb_addr_alloc(vusb);
        /* construct set_address setup packet to be send the device, call uplayer api */
        if (addr >= 1 && port && port->vdev && port->vdev->ops &&
            port->vdev->ops->set_address) {
            if (port->vdev->addr == 0)
                port->vdev->addr = addr;
            /* wait set_address success */
            printk("address %d allocated for slot %d\n", addr, slot_id);
            port->vdev->ops->set_address(port->vdev, addr);
        }

        slot->address = addr;
        slot->ep[0].ep_ring.ccs = 1;
        slot->ep[0].ep_ring.deq_addr = slot->input.ctx->ep_ctx[0].deq & ~0xf;

        printk("add_flags = %x, drop_flags = %x\n", slot->input.ctx->control_ctx.add_flags, 
                                                slot->input.ctx->control_ctx.drop_flags);

        slot->dev.ctx->slot_ctx = slot->input.ctx->slot_ctx;
        slot->dev.ctx->ep_ctx[0] = slot->input.ctx->ep_ctx[0];

        slot->dev.ctx->ep_ctx[0].ep_info &= ~EP_STATE_MASK;
        slot->dev.ctx->ep_ctx[0].ep_info |= EP_STATE_RUNNING;

        slot->dev.ctx->slot_ctx.dev_state &= ~SLOT_STATE_MASK;
        slot->dev.ctx->slot_ctx.dev_state |= SET_SLOT_STATE(SLOT_STATE_ADDRESSED);
        slot->dev.ctx->slot_ctx.dev_state |= addr;
        slot->state = SLOT_STATE_ADDRESSED;
    }

    /* update output ctx */
    ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)slot->dev.cpu_ctx, (phys_addr_t)slot->dev.dma, sizeof (struct xhci_device_ctx));

    /* post event */
    struct xhci_trb event_trb;
    event_trb.field[0] = vusb->crcr.deq_addr;
    event_trb.field[1] = 0;
    event_trb.field[2] = COMP_CODE(COMP_SUCCESS);
    event_trb.field[3] = XHCI_SLOT(slot_id) | XHCI_TRB_TYPE(TRB_COMPLETION);

    ls_pcie_vusb_post_event(vusb, &event_trb);

    return 0;
}

static void ls_pcie_vusb_ep_clear_tokens(struct ls_pcie_vusb_ep *ep);

static int reset_dev_handler(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    int slot = XHCI_SLOT_GET(trb->field[3]);
    struct ls_pcie_vusb_slot *vslot;
    enum xhci_slot_state state;
    struct xhci_trb event_trb;

    if (slot < 1 || slot >= ARRAY_SIZE(vusb->slot))
        return -EINVAL;

    vslot = &vusb->slot[slot];
    state = vslot->state;

    event_trb.field[0] = vusb->crcr.deq_addr & ~(0xf);
    event_trb.field[1] = 0;
    event_trb.field[3] = XHCI_SLOT(slot) | XHCI_TRB_TYPE(TRB_COMPLETION);

    if (!vslot->vusb || !vslot->dev.ctx) {
        event_trb.field[2] = COMP_CODE(COMP_TRB_ERROR);
        ls_pcie_vusb_post_event(vusb, &event_trb);
        return 0;
    }

    if (state == SLOT_STATE_ADDRESSED || state == SLOT_STATE_CONFIGURED) {
        /*
            If the Device Slot is in the Addressed or Configured state:
            • Abort any USB transactions to the Device.
            • Set the Slot State field of Slot Context to the Default state.
            • Set the Context Entries field of Slot Context to ‘1’.
            • Set the USB Device Address field of Slot Context to ‘0’.
            • For each Endpoint Context of the Device Context (except the Default Control
            Endpoint):
                • Set the Endpoint Context EP State field to Disabled
        */
        event_trb.field[2] = COMP_CODE(COMP_SUCCESS);
        printk("reset slot ctx!!\n");

        ls_pcie_vusb_addr_free(vusb, vslot->address);
        vslot->address = 0;
        vslot->state = SLOT_STATE_DEFAULT;

        /* Keep EP0 running, disable EP1..EP30 and drop queued tokens. */
        for (int ep_index = 1; ep_index < ARRAY_SIZE(vslot->ep); ep_index++) {
            vslot->dev.ctx->ep_ctx[ep_index].ep_info &= ~EP_STATE_MASK;
            vslot->dev.ctx->ep_ctx[ep_index].ep_info |= EP_STATE_DISABLE;
            vslot->dev.ctx->ep_ctx[ep_index].deq = 0;
            vslot->ep[ep_index].state = EP_STATE_DISABLE;
            ls_pcie_vusb_ep_clear_tokens(&vslot->ep[ep_index]);
        }

        /*
         * Slot back to Default:
         * - slot state = Default
         * - context entries = 1 (EP0 only)
         * - USB device address = 0
         */
        vslot->dev.ctx->slot_ctx.dev_state &= ~(SLOT_STATE_MASK | 0xff);
        vslot->dev.ctx->slot_ctx.dev_state |= SET_SLOT_STATE(SLOT_STATE_DEFAULT);
        vslot->dev.ctx->slot_ctx.dev_info &= ~SLOT_CTX_ENTR;
        vslot->dev.ctx->slot_ctx.dev_info |= SET_SLOT_CTX_ENTR(1);

        if (ls_pcie_vusb_write_remote_mem(vusb,
                                          (phys_addr_t)vslot->dev.cpu_ctx,
                                          (phys_addr_t)vslot->dev.dma,
                                          sizeof(struct xhci_device_ctx))) {
            event_trb.field[2] = COMP_CODE(COMP_USB_TRANSACTION_ERROR);
        }
    } else {
        event_trb.field[2] = COMP_CODE(COMP_CONTEXT_STATE_ERROR);
        printk("current state not reset slot ctx!!\n");
    }

    ls_pcie_vusb_post_event(vusb, &event_trb);

    return 0;
}

static void ls_pcie_vusb_ep_clear_tokens(struct ls_pcie_vusb_ep *ep)
{
    spin_lock(&ep->lock);
    while (!list_empty(&ep->token_list)) {
        struct ls_pcie_vusb_ep_token *token =
            list_first_entry(&ep->token_list, struct ls_pcie_vusb_ep_token, node);
        list_del(&token->node);
        kfree(token);
    }
    spin_unlock(&ep->lock);
}

static void ls_pcie_vusb_ep_apply_add(struct ls_pcie_vusb_slot *slot, int ep_index)
{
    printk("add endpoint ep_index = %d, ep_info = %x, ep_info2 = %x, deq = %llx, tx_info = %x \n",
           ep_index,
           slot->input.ctx->ep_ctx[ep_index].ep_info,
           slot->input.ctx->ep_ctx[ep_index].ep_info2,
           slot->input.ctx->ep_ctx[ep_index].deq,
           slot->input.ctx->ep_ctx[ep_index].tx_info);

    slot->dev.ctx->slot_ctx.dev_info = slot->input.ctx->slot_ctx.dev_info;
    slot->dev.ctx->ep_ctx[ep_index] = slot->input.ctx->ep_ctx[ep_index];
    slot->dev.ctx->ep_ctx[ep_index].ep_info &= ~EP_STATE_MASK;
    slot->dev.ctx->ep_ctx[ep_index].ep_info |= EP_STATE_RUNNING;
    slot->ep[ep_index].state = EP_STATE_RUNNING;
    slot->ep[ep_index].ep_ring.deq_addr = slot->input.ctx->ep_ctx[ep_index].deq & ~0xf;
    slot->ep[ep_index].ep_ring.ccs = 1;
}

static void ls_pcie_vusb_ep_apply_drop(struct ls_pcie_vusb_slot *slot, int ep_index)
{
    printk("drop endpoint ep_index = %d, ep_info = %x, ep_info2 = %x, deq = %llx, tx_info = %x \n",
           ep_index,
           slot->input.ctx->ep_ctx[ep_index].ep_info,
           slot->input.ctx->ep_ctx[ep_index].ep_info2,
           slot->input.ctx->ep_ctx[ep_index].deq,
           slot->input.ctx->ep_ctx[ep_index].tx_info);

    slot->dev.ctx->ep_ctx[ep_index].ep_info &= ~EP_STATE_MASK;
    slot->dev.ctx->ep_ctx[ep_index].ep_info |= EP_STATE_DISABLE;
    slot->dev.ctx->ep_ctx[ep_index].deq = 0;
    slot->ep[ep_index].state = EP_STATE_DISABLE;
    ls_pcie_vusb_ep_clear_tokens(&slot->ep[ep_index]);
}

static int ls_pcie_vusb_config_ep(struct ls_pcie_vusb_slot *slot)
{
    const int xhci_ep_ctx0_flag_bit = 1; /* add/drop flag bit1 maps to ep0 context */
    if (!slot || !slot->input.ctx || !slot->dev.ctx)
        return -EINVAL;

    /*
     * xHCI add/drop flag bitmap:
     * bit0 -> Slot Context, bit1 -> EP0 Context, bit2.. -> EP1.. contexts.
     * We only handle EP1..EP30 here, so skip Slot+EP0 by shifting 2 bits.
     */
    uint32_t add_flags = slot->input.ctx->control_ctx.add_flags >> (xhci_ep_ctx0_flag_bit + 1);
    uint32_t drop_flags = slot->input.ctx->control_ctx.drop_flags >> (xhci_ep_ctx0_flag_bit + 1);

    /* Endpoint Context 1..30, skip ep0 (context 0) */
    for (int ep_index = 1; ep_index < 31; ep_index++) {
        int ep_flag_bit = ep_index - 1; /* after >>2, bit0 maps to EP1 */
        bool add = !!(add_flags & BIT(ep_flag_bit));
        bool drop = !!(drop_flags & BIT(ep_flag_bit));

        if (!add && !drop)
            continue;

        if (add && drop) {
            printk("drop and add endpoint ep_index = %d\n", ep_index);
            ls_pcie_vusb_ep_clear_tokens(&slot->ep[ep_index]);
            ls_pcie_vusb_ep_apply_add(slot, ep_index);
            continue;
        }

        if (add) {
            if (slot->ep[ep_index].state == EP_STATE_RUNNING) {
                printk("add flag ep state error!!!!!!!!!\n");
                continue;
            }
            ls_pcie_vusb_ep_apply_add(slot, ep_index);
            continue;
        }

        if (slot->ep[ep_index].state == EP_STATE_DISABLE) {
            printk("drop flag ep state error!!!!!!!!!\n");
            continue;
        }
        ls_pcie_vusb_ep_apply_drop(slot, ep_index);
    }

    bool ep_running = false;
    int last_ctx_entry = 1; /* at least ep0 */
    for (int i = 1; i < 31; i++) {
        if (slot->ep[i].state == EP_STATE_RUNNING) {
            ep_running = true;
            last_ctx_entry = i + 1;
        }
    }

    if (ep_running)
    {
        /* update contex entries */
        printk("config_ep_handler SLOT_STATE_CONFIGURED: slot_id = %d, slot_state = %d\n", slot->id, slot->state);
        slot->dev.ctx->slot_ctx.dev_info = slot->input.ctx->slot_ctx.dev_info;
        slot->dev.ctx->slot_ctx.dev_info2 = slot->input.ctx->slot_ctx.dev_info2;
        /* update tt flag */
        slot->dev.ctx->slot_ctx.tt_info = slot->input.ctx->slot_ctx.tt_info;
        /* switch slot contex to configed state */
        slot->dev.ctx->slot_ctx.dev_state &= ~SLOT_STATE_MASK;
        slot->dev.ctx->slot_ctx.dev_state |= SET_SLOT_STATE(SLOT_STATE_CONFIGURED); // Slot State
        slot->dev.ctx->slot_ctx.dev_info &= ~SLOT_CTX_ENTR;
        slot->dev.ctx->slot_ctx.dev_info |= SET_SLOT_CTX_ENTR(last_ctx_entry);
        slot->state = SLOT_STATE_CONFIGURED;
    }
    else
    {
        /* and transition a Device Slot from the Addressed to the Configured state */
        printk("config_ep_handler SLOT_STATE_ADDRESSED: slot_id = %d, slot_state = %d\n", slot->id, slot->state);
        slot->dev.ctx->slot_ctx.dev_state &= ~SLOT_STATE_MASK;
        slot->dev.ctx->slot_ctx.dev_state |= SET_SLOT_STATE(SLOT_STATE_ADDRESSED); // Slot State
        slot->dev.ctx->slot_ctx.dev_info &= ~SLOT_CTX_ENTR;
        slot->dev.ctx->slot_ctx.dev_info |= SET_SLOT_CTX_ENTR(1);
        slot->state = SLOT_STATE_ADDRESSED;
    }

    return 0;
}

static int ls_pcie_vusb_deconfig_ep( struct ls_pcie_vusb_slot *slot)
{
    if (!slot || !slot->dev.ctx)
        return -EINVAL;

    for (int ep_index = 1; ep_index < 31; ep_index++) {
        struct ls_pcie_vusb_ep *ep = &slot->ep[ep_index];

        spin_lock(&ep->lock);
        while (!list_empty(&ep->token_list)) {
            struct ls_pcie_vusb_ep_token *token = list_first_entry(&ep->token_list, struct ls_pcie_vusb_ep_token, node);
            list_del(&token->node);
            kfree(token);
        }
        spin_unlock(&ep->lock);

        slot->dev.ctx->ep_ctx[ep_index].ep_info &= ~EP_STATE_MASK;
        slot->dev.ctx->ep_ctx[ep_index].ep_info |= EP_STATE_DISABLE;
        slot->dev.ctx->ep_ctx[ep_index].deq = 0;
        ep->state = EP_STATE_DISABLE;
    }

    slot->dev.ctx->slot_ctx.dev_state &= ~SLOT_STATE_MASK;
    slot->dev.ctx->slot_ctx.dev_state |= SET_SLOT_STATE(SLOT_STATE_ADDRESSED);
    slot->dev.ctx->slot_ctx.dev_info &= ~SLOT_CTX_ENTR;
    slot->dev.ctx->slot_ctx.dev_info |= SET_SLOT_CTX_ENTR(1);
    slot->state = SLOT_STATE_ADDRESSED;

    return 0;
}

static int config_ep_handler(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    int slot_id = XHCI_SLOT_GET(trb->field[3]);
    struct ls_pcie_vusb_slot *slot = &vusb->slot[slot_id];
    uint8_t dc = XHCI_TRB_DC(trb->field[3]); // decoinfig
    struct xhci_trb event_trb = {0};
    int ret;

    if (slot_id <= 0 || slot_id >= ARRAY_SIZE(vusb->slot)) {
        event_trb.field[2] = COMP_CODE(COMP_SLOT_NOT_ENABLED_ERROR);
        goto out;
    }

    /* fetch dcbaa */
    ret = ls_pcie_vusb_read_remote_mem(vusb,(phys_addr_t)(vusb->cpu_dcbaa), (phys_addr_t)(vusb->dcbaa->dma), sizeof (vusb->dcbaa->dev_ctx_ptrs));
    if (ret) {
        event_trb.field[2] = COMP_CODE(COMP_USB_TRANSACTION_ERROR);
        goto out;
    }

    slot->input.cpu_ctx = trb->field[0] | ((uint64_t)trb->field[1] << 32);
    slot->dev.cpu_ctx = vusb->dcbaa->dev_ctx_ptrs[slot_id];
    if (!slot->input.cpu_ctx || !slot->dev.cpu_ctx || !slot->input.ctx || !slot->dev.ctx) {
        event_trb.field[2] = COMP_CODE(COMP_TRB_ERROR);
        goto out;
    }

    /* fetch input ctx */
    ret = ls_pcie_vusb_read_remote_mem(vusb, (phys_addr_t)(slot->input.cpu_ctx), (phys_addr_t)(slot->input.dma),
				     sizeof(struct xhci_input_ctx));
    if (ret) {
        event_trb.field[2] = COMP_CODE(COMP_USB_TRANSACTION_ERROR);
        goto out;
    }
    /* show input ctx */
    printk("config_ep_handler add_flags = %d, drop_flags = %d, dev_info = %x, dev_info2 = %x, tt_info = %x, dev_state = %x slot_id = %d\n", 
                                            slot->input.ctx->control_ctx.add_flags,
                                            slot->input.ctx->control_ctx.drop_flags,
                                            slot->input.ctx->slot_ctx.dev_info, 
                                            slot->input.ctx->slot_ctx.dev_info2,
                                            slot->input.ctx->slot_ctx.tt_info,
                                            slot->input.ctx->slot_ctx.dev_state,
                                            slot_id);
    printk("slot->state == %d, dc = %d, slot_id = %d\n", slot->state, dc, slot_id);

    if (slot->vusb) {
        if (slot->state == SLOT_STATE_ADDRESSED 
            || slot->state == SLOT_STATE_CONFIGURED) {
            if (!dc) {
                ret = ls_pcie_vusb_config_ep(slot);
            } else {
                ret = ls_pcie_vusb_deconfig_ep(slot);
                printk("deconfig xhci!!!!!!!!!\n");
            }
            event_trb.field[2] = ret ? COMP_CODE(COMP_CONTEXT_STATE_ERROR) : COMP_CODE(COMP_SUCCESS);
        } else {
            event_trb.field[2] = COMP_CODE(COMP_CONTEXT_STATE_ERROR);
        }
    }
    else {
        event_trb.field[2] = COMP_CODE(COMP_SLOT_NOT_ENABLED_ERROR);
    }

    if (event_trb.field[2] == COMP_CODE(COMP_SUCCESS)) {
        ret = ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)slot->dev.cpu_ctx, (phys_addr_t)slot->dev.dma,  sizeof (struct xhci_device_ctx));
        if (ret)
            event_trb.field[2] = COMP_CODE(COMP_USB_TRANSACTION_ERROR);
    }

out:
    /* port event */
    event_trb.field[0] = vusb->crcr.deq_addr & ~(0xf);
    event_trb.field[1] = 0;
    event_trb.field[3] = XHCI_SLOT(slot_id) | XHCI_TRB_TYPE(TRB_COMPLETION);
    ls_pcie_vusb_post_event(vusb, &event_trb);

    return 0;
}

static int stop_ring_handler(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    /*
        If the TR Dequeue Pointer references an Event Data TRB when a TD is stopped,
        the xHC shall execute it before generating the Command Completion Event, by
        generating an Event Data Transfer Event if the IOC flag was set and advancing to
        the next TRB

        the xHC shall write the final value of the endpoint’s Dequeue Pointer to the TR Dequeue 
        Pointer field and CCS flag to the DCS field of the Output Endpoint Context
        or Stream Context associated with the stopped Transfer Ring.

        If the Stop Endpoint Command interrupted the execution of a TD, then insert a Transfer Event on the Event Ring and initialize the following fields
    */

    /* if ep is running */
    int slot_id = XHCI_SLOT_GET(trb->field[3]);
    uint8_t ep_index = XHCI_TRB_EP(trb->field[3]) - 1;
    struct xhci_trb event_trb;
    struct ls_pcie_vusb_slot *slot = &vusb->slot[slot_id];

    /* 如果设备移除，这个 xhci 驱动会下发这个命令给 xhci 控制器，
        如果 ep ring 正在执行传输，这里要看怎么处理, 暂时先这样 */

    /*
        If the Stop Endpoint Command interrupted the execution of a TD, then insert a
        Transfer Event on the Event Ring and initialize the following fields:
            • TRB Type = Transfer Event.
            • Slot ID = The value of the command’s Slot ID.
            • Endpoint ID = The value of the command’s Endpoint ID.
            • If the TRB referenced by the TR Dequeue Pointer is an Event Data TRB:
            • ED = ‘1’.
            • Parameter Component (TRB Pointer) = 64 bits of Event Data TRB Parameter
                component.
            • Length = The value of the Event Data Transfer Length Accumulator (EDTLA).
                Refer to section 4.11.5.2 for a description of EDTLA.
        • else // The the TRB referenced by the TR Dequeue Pointer is not an Event Data TRB
            • ED = ‘0’.
            • TRB Pointer = The address of the TRB interrupted by the command.
            • Length = The number of bytes remaining to be moved for the interrupted TRB.
            • Completion Code = Stopped (refer to Table 6-85).
            • Clear all other fields of the event TRB to ‘0’.
            • Cycle bit = Event Ring’s PCS flag.
            
    */
    if (slot->state != SLOT_STATE_DISABLE)
    {
        if (slot->ep[ep_index].state == EP_STATE_RUNNING)
        {
            /*
                • Stop the USB activity for the pipe as described above.
                • Stop the Transfer Ring activity for the pipe as described above.
                • Write Dequeue Pointer value to the Output Endpoint or Stream Context TR Dequeue Pointer field.
                • Write CCS value to the Output Endpoint or Stream Context Dequeue Cycle State (DCS) field.
                • Removed the endpoint from the xHC’s Pipe Schedule.
                • Set the Endpoint State (EP State) field to Stopped.
                • Completion Code = Success
            */
            spin_lock(&slot->ep[ep_index].lock);
            /* remove all tokens */
            while (!list_empty(&slot->ep[ep_index].token_list)) {
                struct ls_pcie_vusb_ep_token *token = list_first_entry(&slot->ep[ep_index].token_list, struct ls_pcie_vusb_ep_token, node);
                list_del(&token->node);
                kfree(token);
            }
            spin_unlock(&slot->ep[ep_index].lock);

            slot->dev.ctx->ep_ctx[ep_index].deq = slot->ep[ep_index].ep_ring.deq_addr | slot->ep[ep_index].ep_ring.ccs;
            slot->dev.ctx->ep_ctx[ep_index].ep_info &= ~EP_STATE_MASK;
            slot->dev.ctx->ep_ctx[ep_index].ep_info |= EP_STATE_STOPPED;
            event_trb.field[2] = COMP_CODE(COMP_SUCCESS);
        }
        else
        {
            event_trb.field[2] = COMP_CODE(COMP_CONTEXT_STATE_ERROR);
        }
    }
    else
    {
        event_trb.field[2] = COMP_CODE(COMP_SLOT_NOT_ENABLED_ERROR);
    }

    if (event_trb.field[2] == COMP_CODE(COMP_SUCCESS))
    {
        /* update output ctx */
        ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)slot->dev.cpu_ctx, (phys_addr_t)slot->dev.dma, sizeof (struct xhci_device_ctx));
    }

    /* port event */
    event_trb.field[0] = vusb->crcr.deq_addr & ~(0xf);
    event_trb.field[1] = 0;
    event_trb.field[3] = XHCI_SLOT(slot_id) | XHCI_TRB_TYPE(TRB_COMPLETION);
    ls_pcie_vusb_post_event(vusb, &event_trb);

    return 0;
}

static int reset_ep_handler(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    /* 处理 device halt 导致 xhci 驱动发 reset ep command */
    int slot_id = XHCI_SLOT_GET(trb->field[3]);
    uint8_t ep_index = XHCI_TRB_EP(trb->field[3]) - 1;
    struct xhci_trb event_trb = {0};
    struct ls_pcie_vusb_slot *slot = &vusb->slot[slot_id];

    printk("reset_ep_handler slot_id = %d, ep_index = %d\n", slot_id, ep_index);

    if (slot->state == SLOT_STATE_DISABLE) {
        event_trb.field[2] = COMP_CODE(COMP_SLOT_NOT_ENABLED_ERROR);
        goto out;
    }

    if (slot->state == SLOT_STATE_ENABLE || slot->ep[ep_index].state != EP_STATE_HALTED) {
        event_trb.field[2] = COMP_CODE(COMP_CONTEXT_STATE_ERROR);
        goto out;
    }

    spin_lock(&slot->ep[ep_index].lock);
    while (!list_empty(&slot->ep[ep_index].token_list)) {
        struct ls_pcie_vusb_ep_token *token = list_first_entry(&slot->ep[ep_index].token_list, struct ls_pcie_vusb_ep_token, node);
        list_del(&token->node);
        kfree(token);
    }
    spin_unlock(&slot->ep[ep_index].lock);

    /*
     * Reset Endpoint clears halt/error and transitions endpoint to Stopped.
     * Software may then issue Set TR Dequeue Pointer before restarting ring.
     */
    slot->dev.ctx->ep_ctx[ep_index].ep_info &= ~EP_STATE_MASK;
    slot->dev.ctx->ep_ctx[ep_index].ep_info |= EP_STATE_STOPPED;
    slot->ep[ep_index].state = EP_STATE_STOPPED;
    slot->dev.ctx->ep_ctx[ep_index].deq = slot->ep[ep_index].ep_ring.deq_addr | slot->ep[ep_index].ep_ring.ccs;

    ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)slot->dev.cpu_ctx, (phys_addr_t)slot->dev.dma, sizeof(struct xhci_device_ctx));
    event_trb.field[2] = COMP_CODE(COMP_SUCCESS);

out:
    event_trb.field[0] = vusb->crcr.deq_addr & ~(0xf);
    event_trb.field[1] = 0;
    event_trb.field[3] = XHCI_SLOT(slot_id) | XHCI_TRB_TYPE(TRB_COMPLETION);
    ls_pcie_vusb_post_event(vusb, &event_trb);
    return 0;
}

static int set_deq_handler(struct ls_pcie_vusb *vusb, struct xhci_trb *trb)
{
    int slot_id = XHCI_SLOT_GET(trb->field[3]);
    uint8_t ep_index = XHCI_TRB_EP(trb->field[3]) - 1;
    uint16_t stream_id = trb->field[2] & 0xffff;
    struct xhci_trb event_trb = {0};
    struct ls_pcie_vusb_slot *slot;
    uint64_t deq;
    uint64_t deq_addr;
    uint8_t dcs;
    int ret = 0;

    /* command completion event */
    event_trb.field[0] = vusb->crcr.deq_addr & ~(0xf);
    event_trb.field[1] = 0;
    event_trb.field[3] = XHCI_SLOT(slot_id) | XHCI_TRB_TYPE(TRB_COMPLETION);

    if (slot_id <= 0 || slot_id >= ARRAY_SIZE(vusb->slot)) {
        event_trb.field[2] = COMP_CODE(COMP_SLOT_NOT_ENABLED_ERROR);
        goto out;
    }
    slot = &vusb->slot[slot_id];

    if (slot->state == SLOT_STATE_DISABLE) {
        event_trb.field[2] = COMP_CODE(COMP_SLOT_NOT_ENABLED_ERROR);
        goto out;
    }

    if (slot->state == SLOT_STATE_ENABLE) {
        event_trb.field[2] = COMP_CODE(COMP_CONTEXT_STATE_ERROR);
        goto out;
    }

    if (slot->ep[ep_index].state != EP_STATE_STOPPED && slot->ep[ep_index].state != EP_STATE_ERROR) {
        event_trb.field[2] = COMP_CODE(COMP_CONTEXT_STATE_ERROR);
        goto out;
    }

    /* Streams are not supported in this controller model yet. */
    if (stream_id != 0) {
        event_trb.field[2] = COMP_CODE(COMP_TRB_ERROR);
        goto out;
    }

    deq = ((uint64_t)trb->field[1] << 32) | trb->field[0];
    dcs = deq & 0x1;
    deq_addr = deq & ~(0xfULL);
    if (!deq_addr || (deq_addr & 0xf)) {
        event_trb.field[2] = COMP_CODE(COMP_PARAMETER_ERROR);
        goto out;
    }

    /* Drop cached tokens referencing old ring state */
    ls_pcie_vusb_ep_clear_tokens(&slot->ep[ep_index]);

    slot->ep[ep_index].ep_ring.deq_addr = deq_addr;
    slot->ep[ep_index].ep_ring.ccs = dcs;
    if (slot->dev.ctx) {
        slot->dev.ctx->ep_ctx[ep_index].deq = deq_addr | dcs;
    } else {
        event_trb.field[2] = COMP_CODE(COMP_TRB_ERROR);
        goto out;
    }

    ret = ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)slot->dev.cpu_ctx,
                                        (phys_addr_t)slot->dev.dma,
                                        sizeof(struct xhci_device_ctx));
    if (ret) {
        event_trb.field[2] = COMP_CODE(COMP_USB_TRANSACTION_ERROR);
        goto out;
    }

    event_trb.field[2] = COMP_CODE(COMP_SUCCESS);

out:
    ls_pcie_vusb_post_event(vusb, &event_trb);
    return 0;
}

static struct ls_pcie_cmd_handler cmd_handler[] = {
    {TRB_ENABLE_SLOT, enable_slot_handler},
    {TRB_DISABLE_SLOT, disable_slot_handler},
    {TRB_ADDR_DEV, addr_dev_handler},
    {TRB_RESET_DEV, reset_dev_handler},
    {TRB_CONFIG_EP, config_ep_handler},
    {TRB_STOP_RING, stop_ring_handler},
    {TRB_RESET_EP, reset_ep_handler},
    {TRB_SET_DEQ, set_deq_handler},
};

static int ls_pcie_vusb_cmd_handle(struct ls_pcie_vusb *vusb)
{
    struct xhci_trb *trb = vusb->crcr.trb;

    while (1)
    {
        /* read remote mem */
        ls_pcie_vusb_read_remote_mem(vusb, vusb->crcr.deq_addr, 
                                    (phys_addr_t)vusb->crcr.trb_dma, 
                                    sizeof(struct xhci_trb));

        uint32_t control = le32_to_cpu(trb->field[3]);
        uint32_t type = XHCI_TRB_TYPE_GET(control);

        if (vusb->crcr.ccs != (control & TRB_CYCLE))
            break;

        /* link trb */
        if (type == TRB_LINK)
        {
            if (control & TRB_TC)
                vusb->crcr.ccs ^= 1;
            printk("cmd ring next segment\n");
            vusb->crcr.deq_addr = (uint64_t)trb->field[1] << 32 | (trb->field[0] & ~(0xf));
            continue; 
        }

        /* process command */
        int ret = -1;
        for (int i = 0; i < ARRAY_SIZE(cmd_handler); i++)
        {
            if (cmd_handler[i].type == type)
            {
                if (cmd_handler[i].handler)
                    ret = cmd_handler[i].handler(vusb, trb);
                break;
            }
        }

        if (ret != 0)
            printk("CMD handle failed: type %d, ret %d\n", type, ret);

        /* update deq point */
        vusb->crcr.deq_addr += sizeof(struct xhci_trb);
    }

    return 0;
}

struct ls_pcie_ep_handler
{
    enum xhci_trb_type type;
    int (*handler)(struct ls_pcie_vusb_slot *slot, struct xhci_trb *trb, uint8_t slot_id, uint8_t ep_num);
};

static int normal_trb_ep_handler(struct ls_pcie_vusb_slot *slot, struct xhci_trb *trb, uint8_t slot_id, uint8_t ep_num)
{
    /* bulk or interrupt */
    /* allocate token */
    struct ls_pcie_vusb_ep_token *token = kzalloc(sizeof(*token), GFP_KERNEL);
    if (!token)
        return -ENOMEM;

    token->trb = *trb;
    token->deq_addr = slot->ep[ep_num].ep_ring.deq_addr;
    printk("slot: %d, normal trb, ep: %d, 0x%x 0x%x\n", slot_id, ep_num, trb->field[2], trb->field[3]);
    /* insert token */
    spin_lock(&slot->ep[ep_num].lock);
    list_add_tail(&token->node, &slot->ep[ep_num].token_list);
    spin_unlock(&slot->ep[ep_num].lock);
    /* schedule work */
    schedule_work(&slot->work);

    return 0;
}

static int setup_stage_trb_ep_handler(struct ls_pcie_vusb_slot *slot, struct xhci_trb *trb, uint8_t slot_id, uint8_t ep_num)
{
    /* push gadget framework */
    struct usb_ctrlrequest *setup = (struct usb_ctrlrequest *)&trb->field[0];
    printk("setup_stage_trb_ep_handler: 0x%x 0x%x 0x%x 0x%x 0x%x\n", setup->bRequestType, setup->bRequest, setup->wValue, setup->wIndex, setup->wLength);
    slot->setup.trb = *trb;

    return 0;
}

static int data_stage_trb_ep_handler(struct ls_pcie_vusb_slot *slot, struct xhci_trb *trb, uint8_t slot_id, uint8_t ep_num)
{
    slot->data.trb = *trb;
    slot->data.ep_deq = slot->ep[ep_num].ep_ring.deq_addr & ~(0xf);

    return 0;
}

static int status_stage_trb_ep_handler(struct ls_pcie_vusb_slot *slot, struct xhci_trb *trb, uint8_t slot_id, uint8_t ep_num)
{
    slot->status.trb = *trb;
    slot->status.ep_deq = slot->ep[ep_num].ep_ring.deq_addr & ~(0xf);
    /* notify upper layer */
    vusb_submit_setup(slot->port->vdev, (uint8_t *)&slot->setup.trb, slot->address);

    return 0;
}

static int isoch_trb_ep_handler(struct ls_pcie_vusb_slot *slot, struct xhci_trb *trb, uint8_t slot_id, uint8_t ep_num)
{
    printk("isoch_trb_ep_handler!!\n");
    return 0;
}

static int noop_trb_ep_handler(struct ls_pcie_vusb_slot *slot, struct xhci_trb *trb, uint8_t slot_id, uint8_t ep_num)
{
    printk("noop_trb_ep_handler!!\n");
    return 0;
}

static struct ls_pcie_ep_handler ep_handler[] = {
    {TRB_NORMAL, normal_trb_ep_handler},
    {TRB_SETUP, setup_stage_trb_ep_handler},
    {TRB_DATA, data_stage_trb_ep_handler},
    {TRB_STATUS, status_stage_trb_ep_handler},
    {TRB_ISOC, isoch_trb_ep_handler},
    {TRB_TR_NOOP, noop_trb_ep_handler},
};

static int ls_pcie_vusb_ep_handle(struct ls_pcie_vusb *vusb, uint8_t slot_id, uint32_t data)
{
    struct ls_pcie_vusb_slot *slot = &vusb->slot[slot_id];
    uint8_t ep_index = (data & 0xff) - 1;
    struct ls_pcie_vusb_ep *ep = &slot->ep[ep_index];
    struct xhci_trb *trb = vusb->ep_cmd.trb;

    if (ep_index >= 31 || !slot->dev.ctx)
        return -EINVAL;

    /*
     * After Reset Endpoint + Set TR Dequeue Pointer, software rings doorbell to
     * restart the endpoint. Transition STOPPED -> RUNNING at this point.
     */
    if (ep->state == EP_STATE_STOPPED) {
        slot->dev.ctx->ep_ctx[ep_index].ep_info &= ~EP_STATE_MASK;
        slot->dev.ctx->ep_ctx[ep_index].ep_info |= EP_STATE_RUNNING;
        ep->state = EP_STATE_RUNNING;
        ls_pcie_vusb_write_remote_mem(vusb, (phys_addr_t)slot->dev.cpu_ctx,
                                      (phys_addr_t)slot->dev.dma,
                                      sizeof(struct xhci_device_ctx));
    }

    while (1)
    {
        ls_pcie_vusb_read_remote_mem(vusb, ep->ep_ring.deq_addr, 
                                    (phys_addr_t)vusb->ep_cmd.trb_dma, 
                                    sizeof(struct xhci_trb));

        uint32_t control = le32_to_cpu(trb->field[3]);
        
        if (ep->ep_ring.ccs != (control & TRB_CYCLE))
            break;

        uint32_t type = XHCI_TRB_TYPE_GET(control);

        if (type == TRB_LINK)
        {
            if (control & TRB_TC)
                ep->ep_ring.ccs ^= 1;
            printk("ep ring next segment\n");
            ep->ep_ring.deq_addr = (uint64_t)trb->field[1] << 32 | (trb->field[0] & ~(0xf));
            continue; 
        }

        int ret = -1;
        for (int i = 0; i < ARRAY_SIZE(ep_handler); i++)
        {
            if (ep_handler[i].type == type)
            {
                if (ep_handler[i].handler)
                    ret = ep_handler[i].handler(slot, trb, slot_id, ep_index);
                break;
            }
        }

        if (ret != 0)
            printk("ep handle failed: type %d, ret %d\n", type, ret);

        ep->ep_ring.deq_addr += sizeof(struct xhci_trb);
    }

    return 0;
}

static int db_reg_write(struct pcie_vusb_reg_info *reg_info, uint32_t reg, uint32_t data)
{
    unsigned int idx;

    if (reg < reg_info->addr ||
	    reg >= reg_info->addr + reg_info->size)
        return -EINVAL;

    idx = (reg - reg_info->addr) / sizeof(uint32_t);

    /* xHCI: doorbell 0 = command ring, 1..N = device slots */
    if (idx == 0)
        ls_pcie_vusb_cmd_handle(reg_info->vusb);
    else if (idx < ARRAY_SIZE(reg_info->vusb->slot))
        ls_pcie_vusb_ep_handle(reg_info->vusb, idx, data);

    return 0;
}

static int db_reg_read(struct pcie_vusb_reg_info *reg_info, uint32_t reg)
{
    printk("db_reg_read reg = 0x%x\n", reg);
    return 0;
}

static struct pcie_vusb_reg_info db_reg = {
    .name = "db reg",
    .addr = LS_PCOE_VUSB_XHCI_DB_OFFSET,
    .size = 0x20,
    .write_reg = db_reg_write,
    .read_reg = db_reg_read
};

static int et_reg_write(struct pcie_vusb_reg_info *reg_info, uint32_t reg, uint32_t data)
{
    printk("et_reg_write reg = 0x%x, data = %x\n", reg, data);
    return 0;
}

static int et_reg_read(struct pcie_vusb_reg_info *reg_info, uint32_t reg)
{
    printk("et_reg_read reg = 0x%x\n", reg);
    return 0;
}

static struct pcie_vusb_reg_info et_reg = {
    .name = "et reg",
    .addr = LS_PCOE_VUSB_XHCI_ET_OFFSET,
    .size = 0x20,
    .write_reg = et_reg_write,
    .read_reg = et_reg_read
};


static int ls_pcie_vusb_port_update(struct ls_pcie_vusb *vusb, uint8_t port, int attach)
{
    struct xhci_op_regs *op = vusb->base + LS_PCOE_VUSB_XHCI_OP_OFFSET + LS_PCIE_VUSB_CPU_WR_OFFSET;
    uint32_t old_portsc;
    unsigned long flags;

    if (!vusb || port >= ARRAY_SIZE(vusb->port))
        return -EINVAL;

    spin_lock_irqsave(&vusb->port[port].lock, flags);
    old_portsc = vusb->port[port].portsc;
    vusb->port[port].portsc &= ~(PORTSC_CCS | PORTSC_PED |
                                 (PORTSC_PLS_MASK << PORTSC_PLS_SHIFT));
    vusb->port[port].portsc |= PORTSC_PP;

    if (attach) {
        vusb->port[port].portsc |= PORTSC_SPEED_HIGH | PORTSC_CCS;
        vusb->port[port].portsc |= (PLS_POLLING << PORTSC_PLS_SHIFT);
    } else {
        vusb->port[port].portsc |= (PLS_RX_DETECT << PORTSC_PLS_SHIFT);
    }

    if (!!(old_portsc & PORTSC_CCS) != !!(vusb->port[port].portsc & PORTSC_CCS))
        vusb->port[port].portsc |= PORTSC_CSC;
    if (!!(old_portsc & PORTSC_PED) != !!(vusb->port[port].portsc & PORTSC_PED))
        vusb->port[port].portsc |= PORTSC_PEC;

    op->port[port].portsc = vusb->port[port].portsc;
    spin_unlock_irqrestore(&vusb->port[port].lock, flags);

    return 0;
}

static void ls_pcie_vusb_port_flush_slot(struct ls_pcie_vusb_slot *slot)
{
    int i;

    for (i = 0; i < ARRAY_SIZE(slot->ep); i++) {
        struct ls_pcie_vusb_ep *ep = &slot->ep[i];
        unsigned long flags;

        spin_lock_irqsave(&ep->lock, flags);
        while (!list_empty(&ep->token_list)) {
            struct ls_pcie_vusb_ep_token *token;
            token = list_first_entry(&ep->token_list, struct ls_pcie_vusb_ep_token, node);
            list_del(&token->node);
            kfree(token);
        }
        while (!list_empty(&ep->ep_req)) {
            struct ls_pcie_vusb_ep_req *req;
            req = list_first_entry(&ep->ep_req, struct ls_pcie_vusb_ep_req, node);
            list_del(&req->node);
            atomic_set(&req->cancelled, 1);
            req->actual = 0;
            vusb_ep_req_get(req);
            vusb_submit_ep_req_complete(req);
        }
        ep->state = EP_STATE_DISABLE;
        spin_unlock_irqrestore(&ep->lock, flags);
    }
}

static int ls_pcie_vusb_dev_attach(struct ls_pcie_vusb *vusb, uint8_t port)
{
    struct xhci_trb trb = {0};
    int ret;

    if (!vusb || port >= ARRAY_SIZE(vusb->port))
        return -EINVAL;
    if (!vusb->port[port].vdev)
        return -ENODEV;
    if (vusb->port[port].portsc & PORTSC_CCS)
        return 0;

    trb.field[0] = (port + 1) << 24;
    trb.field[1] = 0;
    trb.field[2] = COMP_CODE(COMP_SUCCESS);
    trb.field[3] = TRB_PORT_STATUS << 10;

    ret = ls_pcie_vusb_port_update(vusb, port, 1);
    if (ret)
        return ret;
    ret = ls_pcie_vusb_post_event(vusb, &trb);
    if (ret)
        return ret;

    return 0;
}

static int ls_pcie_vusb_dev_detach(struct ls_pcie_vusb *vusb, uint8_t port)
{
    struct xhci_trb trb = {0};
    int ret;
    int i;

    if (!vusb || port >= ARRAY_SIZE(vusb->port))
        return -EINVAL;
    if (!(vusb->port[port].portsc & PORTSC_CCS))
        return 0;

    for (i = 1; i < ARRAY_SIZE(vusb->slot); i++) {
        struct ls_pcie_vusb_slot *slot = &vusb->slot[i];
        if (slot->vusb != vusb || slot->port != &vusb->port[port])
            continue;
        ls_pcie_vusb_port_flush_slot(slot);
    }

    trb.field[0] = (port + 1) << 24;
    trb.field[1] = 0;
    trb.field[2] = COMP_CODE(COMP_SUCCESS);
    trb.field[3] = TRB_PORT_STATUS << 10;

    ret = ls_pcie_vusb_port_update(vusb, port, 0);
    if (ret)
        return ret;
    ret = ls_pcie_vusb_post_event(vusb, &trb);
    if (ret)
        return ret;

    return 0;
}

static struct pci_epf *find_epf_by_name(struct pci_epc *epc, const char *name)
{
    struct pci_epf *epf;

    mutex_lock(&epc->list_lock);
    list_for_each_entry(epf, &epc->pci_epf, list) {
        if (strcmp(epf->name, name) == 0) {
            mutex_unlock(&epc->list_lock);
            return epf;
        }
    }
    mutex_unlock(&epc->list_lock);
    return NULL;
}

static irqreturn_t ls_pcie_vusb_irq(int irq, void *arg)
{
    int event_num;
    struct ls_pcie_vusb *vusb = arg;
    struct pcie_vhub_reg __iomem *reg = (vusb->base + LS_PCEI_VUSB_CTRL_OFFSET);
    event_num = reg->ctrl.event_num;

    if (reg->ctrl.data_overrun_int_raw) {
        dev_err(&vusb->pdev->dev,"fifo overrun!!, event_num %d\n", reg->ctrl.event_num);
        reg->ctrl.data_overrun_int_clr = 1;
    }

    for (int i = 0; i < event_num; i++) {
        struct ls_pcie_vusb_event event;
        event.addr.raw = reg->rxfifo.addr;
        event.data = reg->rxfifo.data;
        kfifo_put(&vusb->fifo, event);
    }

    if (event_num)
        wake_up(&vusb->wq);

    reg->ctrl.data_int_clr = 1;

    return IRQ_HANDLED;
}

static int pcie_vusb_event_dispatch(struct ls_pcie_vusb *vusb, struct ls_pcie_vusb_event *event)
{
    struct pcie_vusb_reg_info *reg_info;

    list_for_each_entry(reg_info, &vusb->reg_list, tlist) {
        if (event->addr.reg >= reg_info->addr && 
            event->addr.reg < (reg_info->addr + reg_info->size)) {
            if (event->addr.is_write)
                reg_info->write_reg(reg_info, event->addr.reg, event->data);
            else
                reg_info->read_reg(reg_info, event->addr.reg);
        }
    }

    return 0;
}

static int pcie_vusb_thread(void *data)
{
    struct ls_pcie_vusb *vusb = data;
    struct ls_pcie_vusb_event event;
    while (!kthread_should_stop()) {
         /* wakeup by kfifo is not empty or thread should stop */
        wait_event_interruptible(
            vusb->wq,
            !kfifo_is_empty(&vusb->fifo) ||
            kthread_should_stop()
        );

        if (kthread_should_stop())
            break;

        while (kfifo_get(&vusb->fifo, &event)) {
            pcie_vusb_event_dispatch(vusb, &event);
        }
    }
    return 0;
}

static int pcie_vusb_reg_init(void __iomem *base)
{
    pcie_vusb_cap_reg_init(base + LS_PCOE_VUSB_XHCI_CAP_OFFSET);
    pcie_vusb_ext_reg_init(base + LS_PCOE_VUSB_XHCI_ET_OFFSET);
    pcie_vusb_op_reg_init(base + LS_PCOE_VUSB_XHCI_OP_OFFSET);
    pcie_vusb_rt_reg_init(base + LS_PCOE_VUSB_XHCI_RT_OFFSET);

    return 0;
}

static int pcie_vusb_ops_init(struct ls_pcie_vusb *vusb)
{
    cap_reg.base = vusb->base;
    op_reg.base = (char *)vusb->base + LS_PCOE_VUSB_XHCI_OP_OFFSET + LS_PCIE_VUSB_CPU_WR_OFFSET;
    rt_reg.base = (char *)vusb->base + LS_PCOE_VUSB_XHCI_RT_OFFSET + LS_PCIE_VUSB_CPU_WR_OFFSET;
    db_reg.base = (char *)vusb->base + LS_PCOE_VUSB_XHCI_DB_OFFSET + LS_PCIE_VUSB_CPU_WR_OFFSET;
    et_reg.base = (char *)vusb->base + LS_PCOE_VUSB_XHCI_ET_OFFSET + LS_PCIE_VUSB_CPU_WR_OFFSET;
    pt_reg.base = (char *)vusb->base + LS_PCOE_VUSB_XHCI_OP_OFFSET + LS_PCIE_VUSB_CPU_WR_OFFSET;

    pcie_vusb_reg_ops_register(vusb, &cap_reg);
    pcie_vusb_reg_ops_register(vusb, &op_reg);
    pcie_vusb_reg_ops_register(vusb, &pt_reg);
    pcie_vusb_reg_ops_register(vusb, &rt_reg);
    pcie_vusb_reg_ops_register(vusb, &db_reg);
    pcie_vusb_reg_ops_register(vusb, &et_reg);

    return 0;
}

static int pcie_vusb_init(struct ls_pcie_vusb *vusb)
{
    struct pcie_vhub_reg __iomem *reg = (vusb->base + LS_PCEI_VUSB_CTRL_OFFSET);

    /* flfo flush */
    reg->ctrl.data_overrun_int_clr = 1;
    /* init ctrl reg */
    reg->ctrl.raw = 0;
    reg->ctrl.data_int_en = 1;
    reg->ctrl.data_overrun_int_en = 1;
    reg->ctrl.event_thres = 0;
    reg->ctrl.time_count_en = 1;

    INIT_LIST_HEAD(&vusb->reg_list);

    pcie_vusb_reg_init((char *)vusb->base + LS_PCIE_VUSB_CPU_WR_OFFSET);
    pcie_vusb_ops_init(vusb);

    INIT_KFIFO(vusb->fifo);
    init_waitqueue_head(&vusb->wq);
    vusb->thread = kthread_run(pcie_vusb_thread, vusb, "pcie_vusb");

    return 0;
}

static int ls_pcie_vusb_probe(struct platform_device *pdev)
{
    struct device_node *parent = of_get_parent(pdev->dev.of_node);
    int irq, ret;
    struct ls_pcie_vusb *vusb;
    dma_addr_t dma;

    if (!parent) {
        dev_err(&pdev->dev, "Failed to get parent device node\n");
        return -ENODEV;
    }

    struct platform_device *parent_pdev = of_find_device_by_node(parent);
    if (!parent_pdev) {
        dev_err(&pdev->dev, "Failed to get parent platform device\n");
        return -ENODEV;
    }

    struct resource *res = platform_get_resource_byname(parent_pdev, IORESOURCE_MEM, "xhci_vhub");
    if (!res) {
        dev_err(&pdev->dev, "no resource\n");
        return -ENODEV;
    }

    vusb = devm_kzalloc(&pdev->dev, sizeof(*vusb), GFP_KERNEL);
    if (!vusb) {
        dev_err(&pdev->dev, "Failed to allocate memory for pcie vusb\n");
        return -ENOMEM;
    }

    vusb->base = devm_ioremap_resource(&pdev->dev, res);
    vusb->pcie = platform_get_drvdata(parent_pdev);
    vusb->pdev = pdev;

    vusb->dma_chan.write = ls_pcie_request_dma_chan(vusb->pcie, true);
    vusb->dma_chan.read = ls_pcie_request_dma_chan(vusb->pcie, false);

    vusb->epf = find_epf_by_name(vusb->pcie->pci.ep.epc, "xhci_vhub");

    vusb->dcbaa = dma_alloc_coherent(vusb->pcie->pci.dev, sizeof (struct xhci_dev_ctx_array), &dma, GFP_KERNEL);
    vusb->dcbaa->dma = dma;

    vusb->ep_cmd.trb = dma_alloc_coherent(vusb->pcie->pci.dev, sizeof (struct xhci_trb), &vusb->ep_cmd.trb_dma, GFP_KERNEL);
    vusb->crcr.trb = dma_alloc_coherent(vusb->pcie->pci.dev, sizeof (struct xhci_trb), &vusb->crcr.trb_dma, GFP_KERNEL);
    vusb->event_ring.trb = dma_alloc_coherent(vusb->pcie->pci.dev, sizeof (struct xhci_trb), &vusb->event_ring.trb_dma, GFP_KERNEL);

    platform_set_drvdata(pdev, vusb);

    /* init ep req list and workqueue */
    for (int i = 0; i < ARRAY_SIZE(vusb->slot); i++) {
        INIT_WORK(&vusb->slot[i].work, ls_pcie_vusb_slot_work);
        vusb->slot[i].address = 0xff;
        /* ep token list init */
        for (int j = 0; j < ARRAY_SIZE(vusb->slot[i].ep); j++) {
            INIT_LIST_HEAD(&vusb->slot[i].ep[j].token_list);
            INIT_LIST_HEAD(&vusb->slot[i].ep[j].ep_req);
        }
    }
    for (int i = 0; i < ARRAY_SIZE(vusb->port); i++) {
        spin_lock_init(&vusb->port[i].lock);
        vusb->port[i].portsc = (PLS_RX_DETECT << PORTSC_PLS_SHIFT) | PORTSC_PP;
    }

    vusb_wq = alloc_workqueue("vusb-wq", WQ_UNBOUND | WQ_MEM_RECLAIM, 0);

    irq = platform_get_irq(pdev, 0);
    if (irq < 0) {
        dev_err(&pdev->dev, "get irq fail\n");
        return irq;
    }

    ret = devm_request_irq(&pdev->dev, irq, ls_pcie_vusb_irq, 0,
                dev_name(&pdev->dev), vusb);

    if (ret < 0) {
        dev_err(&pdev->dev, "cannot request irq\n");
        return ret;
    }
    pcie_vusb_init(vusb);
    ret = of_platform_populate(pdev->dev.of_node, NULL, NULL, &pdev->dev);
    if (ret < 0) {
        dev_err(&pdev->dev, "of_platform_populate fail\n");
        return ret;
    }

    return 0;
}

static int pcie_vusb_deinit(struct ls_pcie_vusb *vusb)
{
    struct pcie_vhub_reg __iomem *reg = (vusb->base + LS_PCEI_VUSB_CTRL_OFFSET);

    /* clear fifo */
    reg->ctrl.data_overrun_int_clr = 1;
    /* disable vusb */
    reg->ctrl.raw = 0;

    return 0;
}

static void ls_pcie_vusb_remove(struct platform_device *pdev)
{
    struct ls_pcie_vusb *vusb =  platform_get_drvdata(pdev);

    printk("wait thread exit\n");

    if (vusb->thread)
        kthread_stop(vusb->thread);

    printk("destroy workqueue!!\n");
    destroy_workqueue(vusb_wq);

    printk("release dma chan!!\n");
    spin_lock(&vusb->dma_chan.read_lock);
    ls_pcie_dma_release_chan(vusb->dma_chan.read);
    spin_unlock(&vusb->dma_chan.read_lock);

    spin_lock(&vusb->dma_chan.write_lock);
    ls_pcie_dma_release_chan(vusb->dma_chan.write);
    spin_unlock(&vusb->dma_chan.write_lock);

    printk("free dma res!!\n");
    dma_free_coherent(vusb->pcie->pci.dev, sizeof (*vusb->dcbaa), vusb->dcbaa, vusb->dcbaa->dma);
    dma_free_coherent(vusb->pcie->pci.dev, sizeof(struct xhci_trb), vusb->event_ring.trb, vusb->event_ring.trb_dma);
    dma_free_coherent(vusb->pcie->pci.dev, sizeof(struct xhci_trb), vusb->ep_cmd.trb, vusb->ep_cmd.trb_dma);
    dma_free_coherent(vusb->pcie->pci.dev, sizeof(struct xhci_trb), vusb->crcr.trb, vusb->crcr.trb_dma);

    for (int i = 0; i < ARRAY_SIZE(vusb->slot); i++) {
        if (vusb->slot[i].dev.ctx != NULL) {
            dma_free_coherent(vusb->pcie->pci.dev, sizeof(struct xhci_device_ctx), vusb->slot[i].dev.ctx, vusb->slot[i].dev.dma);
            vusb->slot[i].dev.ctx = NULL;
        }
        if (vusb->slot[i].input.ctx != NULL) {
            dma_free_coherent(vusb->pcie->pci.dev, sizeof (struct xhci_input_ctx), vusb->slot[i].input.ctx, vusb->slot[i].input.dma);
            vusb->slot[i].input.ctx = NULL;
        }
    }

    printk("deinit vusb!!\n");
    pcie_vusb_deinit(vusb);
}

static const struct of_device_id ls_pcie_vusb_match_table[] = {
    { .compatible = "linkedsemi,ls-pcie-vusb", .data = NULL},
    { }
};

static struct platform_driver ls_pcie_vusb_driver = {
    .driver = {
        .name = "ls-pcie-vusb",
        .of_match_table = of_match_ptr(ls_pcie_vusb_match_table),
    },
    .probe = ls_pcie_vusb_probe,
    .remove_new = ls_pcie_vusb_remove,
};

static int __init ls_pcie_vusb_init(void)
{
    return platform_driver_register(&ls_pcie_vusb_driver);
}

static void __exit ls_pcie_vusb_exit(void)
{
    platform_driver_unregister(&ls_pcie_vusb_driver);
}

module_init(ls_pcie_vusb_init)
module_exit(ls_pcie_vusb_exit)

MODULE_DEVICE_TABLE(of, ls_pcie_vusb_match_table);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zytang");
MODULE_DESCRIPTION("Linkedsemi PCIe vusb driver");
