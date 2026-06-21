#ifndef __VHUB_DEF_H__
#define __VHUB_DEF_H__

#include <linux/io.h>
#include <linux/kfifo.h>
#include <linux/list.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>
#include <linux/usb/gadget.h>
#include <linux/wait.h>

/*
 * ============================================================================
 *  Register Base Addresses & Ranges
 * ============================================================================
 */

#define DWC3_GLOBALS_REGS_START     0xc100
#define DWC3_GLOBALS_REGS_END       0xc6ff
#define DWC3_DEVICE_REGS_START      0xc700
#define DWC3_DEVICE_REGS_END        0xcbff
#define DWC3_OTG_REGS_START         0xcc00
#define DWC3_OTG_REGS_END           0xccff

#define DWC3_XHCI_REGS_START        0x0
#define DWC3_XHCI_REGS_END          0x7fff

#define VHUB_EP_MAP_REGS_START      0xcd00

/*
 * ============================================================================
 *  Global Registers
 * ============================================================================
 */

#define DWC3_GSBUSCFG0              0xc100
#define DWC3_GSBUSCFG1              0xc104
#define DWC3_GTXTHRCFG              0xc108
#define DWC3_GRXTHRCFG              0xc10c
#define DWC3_GCTL                   0xc110
#define DWC3_GEVTEN                 0xc114
#define DWC3_GSTS                   0xc118
#define DWC3_GUCTL1                 0xc11c
#define DWC3_GSNPSID                0xc120
#define DWC3_GGPIO                  0xc124
#define DWC3_GUID                   0xc128
#define DWC3_GUCTL                  0xc12c

#define DWC3_GPRTBIMAP0             0xc138
#define DWC3_GPRTBIMAP1             0xc13c
#define DWC3_GHWPARAMS0             0xc140
#define DWC3_GHWPARAMS1             0xc144
#define DWC3_GHWPARAMS2             0xc148
#define DWC3_GHWPARAMS3             0xc14c
#define DWC3_GHWPARAMS4             0xc150
#define DWC3_GHWPARAMS5             0xc154
#define DWC3_GHWPARAMS6             0xc158
#define DWC3_GHWPARAMS7             0xc15c
#define DWC3_GHWPARAMS8             0xc600

#define DWC3_GUSB2PHYCFG(n)         (0xc200 + ((n) * 0x04))

/*
 * ============================================================================
 *  Device Registers
 * ============================================================================
 */

#define DWC3_DCFG                   0xc700
#define DWC3_DCTL                   0xc704
#define DWC3_DEVTEN                 0xc708
#define DWC3_DSTS                   0xc70c
#define DWC3_DGCMDPAR               0xc710
#define DWC3_DGCMD                  0xc714
#define DWC3_DALEPENA               0xc720
#define DWC3_DCFG1                  0xc740 /* DWC_usb32 only */

#define DWC3_DEP_BASE(n)            (0xc800 + ((n) * 0x10))
#define DWC3_DEPCMDPAR2(n)          (DWC3_DEP_BASE(n) + 0x00)
#define DWC3_DEPCMDPAR1(n)          (DWC3_DEP_BASE(n) + 0x04)
#define DWC3_DEPCMDPAR0(n)          (DWC3_DEP_BASE(n) + 0x08)
#define DWC3_DEPCMD(n)              (DWC3_DEP_BASE(n) + 0x0c)

/*
 * ============================================================================
 *  Event Buffer Registers
 * ============================================================================
 */

#define DWC3_GEVNTADRLO(n)          (0xc400 + ((n) * 0x10))
#define DWC3_GEVNTADRHI(n)          (0xc404 + ((n) * 0x10))
#define DWC3_GEVNTSIZ(n)            (0xc408 + ((n) * 0x10))
#define DWC3_GEVNTCOUNT(n)          (0xc40c + ((n) * 0x10))

/* GEVNTSIZ bits */
#define DWC3_GEVNTSIZ_INTMASK       BIT(31)
#define DWC3_GEVNTSIZ_SIZE(n)       ((n) & 0xffff)
#define DWC3_GEVNTCOUNT_MASK        0xfffc
#define DWC3_EVENT_BUFFERS_SIZE     4096

/*
 * ============================================================================
 *  DCTL (Device Control) Bits
 * ============================================================================
 */

#define DWC3_DCTL_RUN_STOP          BIT(31)
#define DWC3_DCTL_CSFTRST           BIT(30)
#define DWC3_DCTL_LSFTRST           BIT(29)
#define DWC3_DCTL_ULSTCHNGREQ_MASK  (0x0f << 5)
#define DWC3_DCTL_ULSTCHNGREQ(n)    (((n) << 5) & DWC3_DCTL_ULSTCHNGREQ_MASK)
#define DWC3_DCTL_TSTCTRL_MASK      (0xf << 1)

/*
 * ============================================================================
 *  DCFG / DSTS Bits
 * ============================================================================
 */

#define DWC3_DCFG_DEVADDR(addr)     ((addr) << 3)
#define DWC3_DCFG_DEVADDR_MASK      DWC3_DCFG_DEVADDR(0x7f)

#define DWC3_DSTS_DEVCTRLHLT        BIT(22)
#define DWC3_DSTS_CONNECTSPD        (7 << 0)
#define DWC3_DSTS_SUPERSPEED_PLUS   (5 << 0) /* DWC_usb31 only */
#define DWC3_DSTS_SUPERSPEED        (4 << 0)
#define DWC3_DSTS_HIGHSPEED         (0 << 0)
#define DWC3_DSTS_FULLSPEED         BIT(0)

/*
 * ============================================================================
 *  DALEPENA Bits
 * ============================================================================
 */

#define DWC3_DALEPENA_EP(n)         BIT(n)

/*
 * ============================================================================
 *  DEPCMD (Device Endpoint Command) Bits
 * ============================================================================
 */

#define DWC3_DEPCMD_DEPSTARTCFG     (0x09 << 0)
#define DWC3_DEPCMD_ENDTRANSFER     (0x08 << 0)
#define DWC3_DEPCMD_UPDATETRANSFER  (0x07 << 0)
#define DWC3_DEPCMD_STARTTRANSFER   (0x06 << 0)
#define DWC3_DEPCMD_CLEARSTALL      (0x05 << 0)
#define DWC3_DEPCMD_SETSTALL        (0x04 << 0)
/* Applies for core versions 1.90a and earlier */
#define DWC3_DEPCMD_GETSEQNUMBER    (0x03 << 0)
/* Applies for core versions 1.94a and later */
#define DWC3_DEPCMD_GETEPSTATE      (0x03 << 0)
#define DWC3_DEPCMD_SETTRANSFRESOURCE (0x02 << 0)
#define DWC3_DEPCMD_SETEPCONFIG     (0x01 << 0)

#define DWC3_DEPCMD_CMD(x)          ((x) & 0xf)
#define DWC3_DEPCMD_PARAM_SHIFT     16
#define DWC3_DEPCMD_PARAM(x)        ((x) << DWC3_DEPCMD_PARAM_SHIFT)
#define DWC3_DEPCMD_GET_RSC_IDX(x)  (((x) >> DWC3_DEPCMD_PARAM_SHIFT) & 0x7f)
#define DWC3_DEPCMD_STATUS(x)       (((x) >> 12) & 0x0F)
#define DWC3_DEPCMD_HIPRI_FORCERM   BIT(11)
#define DWC3_DEPCMD_CLEARPENDIN     BIT(11)
#define DWC3_DEPCMD_CMDACT          BIT(10)
#define DWC3_DEPCMD_CMDIOC          BIT(8)

/*
 * ============================================================================
 *  DEPCFG (Device Endpoint Configuration) Bits
 * ============================================================================
 */

/* DEPCFG parameter 1 */
#define DWC3_DEPCFG_INT_NUM(n)          (((n) & 0x1f) << 0)
#define DWC3_DEPCFG_XFER_COMPLETE_EN    BIT(8)
#define DWC3_DEPCFG_XFER_IN_PROGRESS_EN BIT(9)
#define DWC3_DEPCFG_XFER_NOT_READY_EN   BIT(10)
#define DWC3_DEPCFG_STREAM_EVENT_EN     BIT(13)
#define DWC3_DEPCFG_BINTERVAL_M1(n)     (((n) & 0xff) << 16)
#define DWC3_DEPCFG_STREAM_CAPABLE      BIT(24)
#define DWC3_DEPCFG_EP_NUMBER(n)        (((n) & 0x1f) << 25)
#define DWC3_DEPCFG_FIFO_BASED          BIT(31)

/* DEPCFG parameter 0 */
#define DWC3_DEPCFG_EP_TYPE(n)          (((n) & 0x3) << 1)
#define DWC3_DEPCFG_MAX_PACKET_SIZE(n)  (((n) & 0x7ff) << 3)
#define DWC3_DEPCFG_FIFO_NUMBER(n)      (((n) & 0x1f) << 17)
#define DWC3_DEPCFG_BURST_SIZE(n)       (((n) & 0xf) << 22)
#define DWC3_DEPCFG_ACTION(n)           (((n) & 0x3) << 30)

/*
 * ============================================================================
 *  DEPXFERCFG Bits
 * ============================================================================
 */

#define DWC3_DEPXFERCFG_NUM_XFER_RES(n) ((n) & 0xffff)

/*
 * ============================================================================
 *  TRB (Transfer Request Block) Definitions
 * ============================================================================
 */

/* TRB Control bits */
#define DWC3_TRB_CTRL_HWO               BIT(0)
#define DWC3_TRB_CTRL_LST               BIT(1)
#define DWC3_TRB_CTRL_CHN               BIT(2)
#define DWC3_TRB_CTRL_CSP               BIT(3)
#define DWC3_TRB_CTRL_TRBCTL(n)         (((n) & 0x3f) << 4)
#define DWC3_TRB_CTRL_ISP_IMI           BIT(10)
#define DWC3_TRB_CTRL_IOC               BIT(11)
#define DWC3_TRB_CTRL_SID_SOFN(n)       (((n) & 0xffff) << 14)
#define DWC3_TRB_CTRL_GET_SID_SOFN(n)   (((n) & (0xffff << 14)) >> 14)

/* TRB types (TRBCTL field encodings) */
#define DWC3_TRBCTL_TYPE(n)             ((n) & (0x3f << 4))
#define DWC3_TRBCTL_NORMAL              DWC3_TRB_CTRL_TRBCTL(1)
#define DWC3_TRBCTL_CONTROL_SETUP       DWC3_TRB_CTRL_TRBCTL(2)
#define DWC3_TRBCTL_CONTROL_STATUS2     DWC3_TRB_CTRL_TRBCTL(3)
#define DWC3_TRBCTL_CONTROL_STATUS3     DWC3_TRB_CTRL_TRBCTL(4)
#define DWC3_TRBCTL_CONTROL_DATA        DWC3_TRB_CTRL_TRBCTL(5)
#define DWC3_TRBCTL_ISOCHRONOUS_FIRST   DWC3_TRB_CTRL_TRBCTL(6)
#define DWC3_TRBCTL_ISOCHRONOUS         DWC3_TRB_CTRL_TRBCTL(7)
#define DWC3_TRBCTL_LINK_TRB            DWC3_TRB_CTRL_TRBCTL(8)

/* TRB Size bits */
#define DWC3_TRB_SIZE_MASK              (0x00ffffff)
#define DWC3_TRB_SIZE_LENGTH(n)         ((n) & DWC3_TRB_SIZE_MASK)
#define DWC3_TRB_SIZE_PCM1(n)           (((n) & 0x03) << 24)
#define DWC3_TRB_SIZE_TRBSTS(n)         (((n) & (0x0f << 28)) >> 28)

/* TRB Status codes */
#define DWC3_TRBSTS_OK                  0
#define DWC3_TRBSTS_MISSED_ISOC         1
#define DWC3_TRBSTS_SETUP_PENDING       2
#define DWC3_TRB_STS_XFER_IN_PROG       4

/*
 * ============================================================================
 *  Event Types
 * ============================================================================
 */

/* Device events */
#define DWC3_DEVICE_EVENT_DISCONNECT            0
#define DWC3_DEVICE_EVENT_RESET                 1
#define DWC3_DEVICE_EVENT_CONNECT_DONE          2
#define DWC3_DEVICE_EVENT_LINK_STATUS_CHANGE    3
#define DWC3_DEVICE_EVENT_WAKEUP                4
#define DWC3_DEVICE_EVENT_HIBER_REQ             5
#define DWC3_DEVICE_EVENT_SUSPEND               6
#define DWC3_DEVICE_EVENT_SOF                   7
#define DWC3_DEVICE_EVENT_ERRATIC_ERROR         9
#define DWC3_DEVICE_EVENT_CMD_CMPL              10
#define DWC3_DEVICE_EVENT_OVERFLOW              11

/* Endpoint events */
enum ep_evt {
    DEPEVT_XferComplete   = 1,
    DEPEVT_XferInProgress = 2,
    DEPEVT_XferNotReady   = 3,
    DEPEVT_StreamEvt      = 6,
    DEPEVT_EPCmdCmplt     = 7,
};

/* Endpoint event status codes */
#define DEPEVT_TRANSFER_NO_RESOURCE     1
#define DEPEVT_TRANSFER_BUS_EXPIRY      2

/* Link states */
#define DWC3_LINK_STATE_MASK            0x0f
#define DWC3_LINK_STATE_U0              0x00
#define DWC3_LINK_STATE_U1              0x01
#define DWC3_LINK_STATE_U2              0x02
#define DWC3_LINK_STATE_U3              0x03
#define DWC3_LINK_STATE_RESET           0x0e
#define DWC3_LINK_STATE_RESUME          0x0f

/*
 * ============================================================================
 *  TRB Data Structures
 * ============================================================================
 */

struct dwc3_trb {
    u32 bptrl;
    u32 bptrh;
    u32 size;
    u32 ctrl;
};

struct ls_vhub_ep_trb {
    struct dwc3_trb trb[2];
};

/*
 * ============================================================================
 *  Event Buffer
 * ============================================================================
 */

/*
 * DWC3 event buffer entry — bit 0 discriminates endpoint vs device event.
 *
 * DWC3 standard:  bit 0 = 0 → endpoint event
 *                 bit 0 = 1 → device event
 *
 * The two structs below provide dual views of the same 32-bit event word.
 * Field is_dep reads bit 0: 0 means this is a dep (endpoint) event,
 * 1 means this is a device event (hence the ! in EVT_IS_DEPEVT).
 */
union evt_buf {
    /* Endpoint event view (bit 0 == 0) */
    struct {
        u32 is_dep      : 1;  /* [0]           0 for endpoint event       */
        u32 phy_ep_num  : 5;  /* [5:1]         physical endpoint number    */
        u32 ep_evt_type : 4;  /* [9:6]         endpoint event type         */
        u32             : 2;  /* [11:10]       reserved                    */
        u32 evt_status  : 4;  /* [15:12]       event status                */
        u32 evt_param   : 16; /* [31:16]       event parameter             */
    } depevt;

    /* Device event view (bit 0 == 1) */
    struct {
        u32 is_devt     : 1;  /* [0]           1 for device event          */
        u32             : 7;  /* [7:1]         reserved                    */
        u32 dev_evt_type: 5;  /* [12:8]        device event type           */
        u32             : 3;  /* [15:13]       reserved                    */
        u32 evt_info    : 9;  /* [24:16]       event info                  */
        u32             : 7;  /* [31:25]       reserved                    */
    } devt;
};

/*
 * EVT_IS_DEPEVT returns true (non-zero) for endpoint events.
 *
 * DWC3 standard: bit 0 = 0 → endpoint event, bit 0 = 1 → device event.
 * is_dep reads bit 0, so endpoint events have is_dep == 0, and !0 == 1.
 */
#define EVT_IS_DEPEVT(evt)  (!(evt)->depevt.is_dep)

struct event_buffer {
    void *buf;
    dma_addr_t dma;
    u32 length;
    u32 dequeue;
};

/*
 * ============================================================================
 *  EP Map Register
 * ============================================================================
 */

union ls_vhub_ep_map {
    u32 value;
    struct {
        u32 dev_addr : 7;
        u32 ep_num   : 4;
        u32 rsvd     : 21;
    };
};

/*
 * ============================================================================
 *  Hardware Parameters
 * ============================================================================
 */

struct dwc3_hwparams {
    u32 hwparams0;
    u32 hwparams1;
    u32 hwparams2;
    u32 hwparams3;
    u32 hwparams4;
    u32 hwparams5;
    u32 hwparams6;
    u32 hwparams7;
    u32 hwparams8;
    u32 hwparams9;
};

/*
 * ============================================================================
 *  Core VHub Data Structures
 * ============================================================================
 */

/* EP0 state machine */
enum ls_vhub_ep0_state {
    EP0_UNCONNECTED = 0,
    EP0_SETUP_PHASE,
    EP0_DATA_PHASE,
    EP0_STATUS_PHASE
};

/* Endpoint configuration action */
enum ep_config_action {
    Initialize_EP_State,
    Restore_EP_State,
    Modify_EP_State
};

/* Forward declarations */
struct ls_vhub_dev;
struct ls_vhub;

/*
 * USB request wrapper — extends struct usb_request with tracking fields
 * for DMA mapping, transfer direction, chaining, and internal allocation.
 */
struct ls_vhub_req {
    struct usb_request request;
    struct list_head node;
    bool dma_mapped : 1;
    bool dir : 1;
    bool chain : 1;
    bool internel : 1;
};

/*
 * Virtual endpoint — a software endpoint that maps to a physical DWC3
 * endpoint via the EP map register.
 */
struct ls_vhub_ep {
    struct usb_ep endpoint;
    struct ls_vhub_dev *dev;
    struct ls_vhub *vhub;
    volatile union ls_vhub_ep_map *map;
    struct ls_vhub_ep_trb *trb;
    dma_addr_t trb_dma;
    struct list_head dev_node;
    struct list_head req_list;
    char name[8];
    u8 number;
    u8 res_idx;
    bool used : 1;
    bool ctrl : 1;
    bool common : 1;
    bool resource : 1;
    bool stall : 1;
    bool wedge : 1;
    bool enabled : 1;
    bool transfer_started : 1;
};

/*
 * Physical endpoint pool — manages the 32 DWC3 physical endpoints
 * and their corresponding EP map registers.
 */
struct ls_vhub_ep_pool {
    struct ls_vhub_ep *eps;
    volatile union ls_vhub_ep_map *map_table;
    u16 ep_num;
    u16 map_table_num;
};

/*
 * Control endpoint (EP0) state — used by both the vhub itself (common_ep0)
 * and each downstream device.
 */
struct ls_vhub_ctrl_ep {
    struct ls_vhub_ep *out;
    struct ls_vhub_ep *in;
    /* Some setup requests are handled internally by the vhub rather than
     * forwarded to the gadget driver. req is used to construct those requests.
     */
    struct ls_vhub_req req;
    void *data;
    dma_addr_t data_dma;
    u16 data_len;
    enum ls_vhub_ep0_state state;
    bool three_stage_setup : 1;
    bool expect_in : 1;
};

/*
 * Virtual USB device — one per downstream port. Each has its own EP0
 * and a set of allocated non-control endpoints from the pool.
 */
struct ls_vhub_dev {
    struct usb_gadget_driver *driver;
    struct usb_gadget *gadget;  /* gadget struct with descriptors etc. */
    struct device *udev;        /* registered with kernel since not auto-created */
    struct ls_vhub_ctrl_ep ep0;
    struct ls_vhub_ctrl_ep *common_ep0;
    struct list_head ep_list;   /* ep0 + matched endpoints from pool */
    struct ls_vhub *vhub;
    u8 address;
    u8 port_index;
    u8 enabled;
};

/*
 * Downstream port — each port exposes one virtual device with
 * associated port status/change bits (USB hub port semantics).
 */
struct ls_pcie_vhub_port {
    union {
        struct {
            u16 status;
            u16 change;
        };
        u32 raw;
    } portsc;
    struct ls_vhub_dev dev;
};

/* Endpoint command parameter block (passed to DEPCMD registers) */
struct dep_command_param {
    u32 param2;
    u32 param1;
    u32 param0;
};

/*
 * Top-level vhub device — owns the DWC3 controller, event processing,
 * endpoint pool, and all downstream ports.
 */
struct ls_vhub {
    /* Platform & MMIO */
    struct platform_device *pdev;
    void __iomem *regs;
    int irq;

    /* Event processing */
    struct event_buffer evt_buf;
    struct task_struct *thread;
    DECLARE_KFIFO(fifo, u32, 64);
    wait_queue_head_t wq;

    /*
     * Lock — protects all mutable state below. Held during event processing
     * and all public API calls. Dropped temporarily when calling into gadget
     * driver callbacks to avoid re-entrancy.
     */
    spinlock_t lock;

    /* Hardware parameters (cached from GHWPARAMS registers at init) */
    struct dwc3_hwparams hwparams;

    /* Physical endpoint pool — 32 endpoints shared across all virtual devices */
    struct ls_vhub_ep_pool ep_pool;

    /*
     * Hub identity — the vhub itself is a USB hub device. It gets enumerated
     * by the host and assigned an address just like any downstream device.
     */
    u8 address;
    bool suspended;

    /*
     * Control endpoints for the hub device:
     *
     *   common_ep0  — shared address-0 EP0, used before SET_ADDRESS (handles
     *                 all EP0 traffic to address 0, including the hub itself
     *                 and newly-connected downstream devices).
     *   ep0         — hub's own EP0, active after SET_ADDRESS. Handles
     *                 hub-class requests (port status, feature, reset, etc.)
     *                 and standard device requests.
     */
    struct ls_vhub_ctrl_ep common_ep0;
    struct ls_vhub_ctrl_ep ep0;

    /* Device currently occupying address 0 (NULL after SET_ADDRESS completes) */
    struct ls_vhub_dev *addr0_dev;

    /* Downstream USB ports */
    u8 ports_num;
    struct ls_pcie_vhub_port *ports;

    /*
     * Hub interrupt endpoint — used to send Port Status Change notifications
     * to the host. ep points to a physical endpoint from the pool; buf/buf_dma
     * hold the status-change bitmap. req is pre-allocated so status updates
     * can be submitted without dynamic allocation.
     */
    struct {
        struct ls_vhub_ep *ep;
        struct ls_vhub_req req;
        u8 *buf;
        dma_addr_t buf_dma;
        u16 buf_len;
    } epn;

    /* Shared DMA bounce buffer (512 bytes) for TRB alignment padding */
    void *bounce;
    dma_addr_t bounce_dma;
};

/*
 * ============================================================================
 *  Inline Helpers
 * ============================================================================
 */

static inline struct device *vhub_ep_dev(struct ls_vhub_ep *ep)
{
    return ep->dev ? ep->dev->udev : &ep->vhub->pdev->dev;
}

static inline struct ls_vhub_req *next_request(struct list_head *list)
{
    return list_first_entry_or_null(list, struct ls_vhub_req, node);
}

static inline void ls_vhub_lock(struct ls_vhub *vhub, unsigned long *flags)
{
    spin_lock_irqsave(&vhub->lock, *flags);
}

static inline void ls_vhub_unlock(struct ls_vhub *vhub, unsigned long *flags)
{
    spin_unlock_irqrestore(&vhub->lock, *flags);
}

/*
 * Register I/O helpers.
 *
 * Note: offsets are passed as absolute DWC3 register addresses. The helpers
 * rebase them relative to DWC3_GLOBALS_REGS_START because the iomem base
 * is mapped at that offset (the XHCI region below it is not mapped).
 */
static inline u32 vhub_readl(void __iomem *base, u32 offset)
{
    return readl(base + offset - DWC3_GLOBALS_REGS_START);
}

static inline void vhub_writel(void __iomem *base, u32 offset, u32 value)
{
    writel(value, base + offset - DWC3_GLOBALS_REGS_START);
}

#endif
