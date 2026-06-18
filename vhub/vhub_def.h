
#include <linux/interrupt.h>
#include <linux/dma-mapping.h>
#include <linux/delay.h>
#include <linux/kfifo.h>
#include <linux/usb.h>
#include <linux/usb/gadget.h>
#include <linux/usb/hcd.h>

#define DWC3_GLOBALS_REGS_START     0xc100
#define VHUB_EP_MAP_REGS_START      0xcd00

/* Device Registers */
#define DWC3_DCFG		0xc700
#define DWC3_DCTL		0xc704
#define DWC3_DEVTEN		0xc708
#define DWC3_DSTS		0xc70c
#define DWC3_DGCMDPAR		0xc710
#define DWC3_DGCMD		0xc714
#define DWC3_DALEPENA	0xc720
#define DWC3_DCFG1		0xc740 /* DWC_usb32 only */

#define DWC3_DEP_BASE(n)	(0xc800 + ((n) * 0x10))
#define DWC3_DEPCMDPAR2(n)	(DWC3_DEP_BASE(n) + 0x00)
#define DWC3_DEPCMDPAR1(n)	(DWC3_DEP_BASE(n) + 0x04)
#define DWC3_DEPCMDPAR0(n)	(DWC3_DEP_BASE(n) + 0x08)
#define DWC3_DEPCMD(n)		(DWC3_DEP_BASE(n) + 0x0c)

/* Device Control Register */
#define DWC3_DCTL_RUN_STOP    BIT(31)
#define DWC3_DCTL_CSFTRST     BIT(30)
#define DWC3_DCTL_LSFTRST     BIT(29)
#define DWC3_GUSB2PHYCFG(n)   (0xc200 + ((n) * 0x04))
#define DWC3_DCTL_ULSTCHNGREQ_MASK	(0x0f << 5)
#define DWC3_DCTL_ULSTCHNGREQ(n) (((n) << 5) & DWC3_DCTL_ULSTCHNGREQ_MASK)

#define DWC3_GSBUSCFG0		0xc100
#define DWC3_GSBUSCFG1		0xc104
#define DWC3_GTXTHRCFG		0xc108
#define DWC3_GRXTHRCFG		0xc10c
#define DWC3_GCTL		0xc110
#define DWC3_GEVTEN		0xc114
#define DWC3_GSTS		0xc118
#define DWC3_GUCTL1		0xc11c
#define DWC3_GSNPSID		0xc120
#define DWC3_GGPIO		0xc124
#define DWC3_GUID		0xc128
#define DWC3_GUCTL		0xc12c

#define DWC3_GEVNTADRLO(n)	(0xc400 + ((n) * 0x10))
#define DWC3_GEVNTADRHI(n)	(0xc404 + ((n) * 0x10))
#define DWC3_GEVNTSIZ(n)	(0xc408 + ((n) * 0x10))
#define DWC3_GEVNTCOUNT(n)	(0xc40c + ((n) * 0x10))
/* Global Event Size Registers */
#define DWC3_GEVNTSIZ_INTMASK		BIT(31)
#define DWC3_GEVNTSIZ_SIZE(n)		((n) & 0xffff)

#define DWC3_XHCI_REGS_START		0x0
#define DWC3_XHCI_REGS_END		0x7fff
#define DWC3_GLOBALS_REGS_START		0xc100
#define DWC3_GLOBALS_REGS_END		0xc6ff
#define DWC3_DEVICE_REGS_START		0xc700
#define DWC3_DEVICE_REGS_END		0xcbff
#define DWC3_OTG_REGS_START		0xcc00
#define DWC3_OTG_REGS_END		0xccf


#define DWC3_GPRTBIMAP0     0xc138
#define DWC3_GPRTBIMAP1     0xc13c
#define DWC3_GHWPARAMS0     0xc140
#define DWC3_GHWPARAMS1     0xc144
#define DWC3_GHWPARAMS2     0xc148
#define DWC3_GHWPARAMS3     0xc14c
#define DWC3_GHWPARAMS4     0xc150
#define DWC3_GHWPARAMS5     0xc154
#define DWC3_GHWPARAMS6     0xc158
#define DWC3_GHWPARAMS7     0xc15c
#define DWC3_GHWPARAMS8     0xc600

#define DWC3_EVENT_BUFFERS_SIZE     (4096)
#define DWC3_EP_MAP_REGS		0xcd00

#define DWC3_TRB_SIZE_MASK	(0x00ffffff)
#define DWC3_TRB_SIZE_LENGTH(n)	((n) & DWC3_TRB_SIZE_MASK)
#define DWC3_TRB_SIZE_PCM1(n)	(((n) & 0x03) << 24)
#define DWC3_TRB_SIZE_TRBSTS(n)	(((n) & (0x0f << 28)) >> 28)

#define DWC3_TRBSTS_OK			0
#define DWC3_TRBSTS_MISSED_ISOC		1
#define DWC3_TRBSTS_SETUP_PENDING	2
#define DWC3_TRB_STS_XFER_IN_PROG	4

#define DWC3_DALEPENA_EP(n)		BIT(n)

#define DWC3_DSTS_DEVCTRLHLT		BIT(22)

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

struct event_buffer
{
    void *buf;
    dma_addr_t dma;
    uint32_t length;
    uint32_t dequeue;
};

/* TRB Control */
#define DWC3_TRB_CTRL_HWO		BIT(0)
#define DWC3_TRB_CTRL_LST		BIT(1)
#define DWC3_TRB_CTRL_CHN		BIT(2)
#define DWC3_TRB_CTRL_CSP		BIT(3)
#define DWC3_TRB_CTRL_TRBCTL(n)		(((n) & 0x3f) << 4)
#define DWC3_TRB_CTRL_ISP_IMI		BIT(10)
#define DWC3_TRB_CTRL_IOC		BIT(11)
#define DWC3_TRB_CTRL_SID_SOFN(n)	(((n) & 0xffff) << 14)
#define DWC3_TRB_CTRL_GET_SID_SOFN(n)	(((n) & (0xffff << 14)) >> 14)

#define DWC3_TRBCTL_TYPE(n)		((n) & (0x3f << 4))
#define DWC3_TRBCTL_NORMAL		DWC3_TRB_CTRL_TRBCTL(1)
#define DWC3_TRBCTL_CONTROL_SETUP	DWC3_TRB_CTRL_TRBCTL(2)
#define DWC3_TRBCTL_CONTROL_STATUS2	DWC3_TRB_CTRL_TRBCTL(3)
#define DWC3_TRBCTL_CONTROL_STATUS3	DWC3_TRB_CTRL_TRBCTL(4)
#define DWC3_TRBCTL_CONTROL_DATA	DWC3_TRB_CTRL_TRBCTL(5)
#define DWC3_TRBCTL_ISOCHRONOUS_FIRST	DWC3_TRB_CTRL_TRBCTL(6)
#define DWC3_TRBCTL_ISOCHRONOUS		DWC3_TRB_CTRL_TRBCTL(7)
#define DWC3_TRBCTL_LINK_TRB		DWC3_TRB_CTRL_TRBCTL(8)

struct dwc3_trb
{
    uint32_t bptrl;
    uint32_t bptrh;
    uint32_t size;
    uint32_t ctrl;
};

enum ls_vhub_ep0_state {
    EP0_UNCONNECTED = 0,
    EP0_SETUP_PHASE,
    EP0_DATA_PHASE,
    EP0_STATUS_PHASE
};

struct ls_vhub_dev;
struct ls_vhub;

typedef enum
{
    ACTION_INIT,
    ACTION_RESTORE,
    ACTION_MODIFY,
} ep_action_t;

union ls_vhub_ep_map
{
    uint32_t value;
    struct
    {
        uint32_t dev_addr : 7;
        uint32_t ep_num: 4;
        uint32_t rsvd: 21;
    };
};

struct ls_vhub_ep_trb
{
    struct dwc3_trb trb[2];
};

struct ls_vhub_req
{
    struct usb_request request;
    struct list_head node;
    bool dma_mapped : 1;
    bool dir : 1;
    bool chain : 1;
    bool internel: 1;
};

struct ls_vhub_ep
{
    struct usb_ep endpoint;
    struct ls_vhub_dev *dev;
    struct ls_vhub *vhub;
    volatile union ls_vhub_ep_map *map;
    struct ls_vhub_ep_trb *trb;
    dma_addr_t trb_dma;
    struct list_head dev_node;
    struct list_head req_list;
    char name[8];
    uint8_t number;
    uint8_t res_idx;
    uint8_t used : 1;
    uint8_t ctrl : 1;
    uint8_t common : 1;
    uint8_t resource : 1;
    uint8_t stall : 1;
    uint8_t wedge : 1;
    uint8_t enabled : 1;
    uint8_t transfer_started : 1;
};

struct ls_vhub_ep_pool
{
    struct ls_vhub_ep *eps;
    volatile union ls_vhub_ep_map *map_table;
    uint16_t ep_num;
    uint16_t map_table_num;
};

struct ls_vhub_ctrl_ep
{
    struct ls_vhub_ep *out;
    struct ls_vhub_ep *in;
    struct ls_vhub_req req; // 某些 setup 请求，不需要提交到上层 gadget driver，而是 vhub 内部处理的，使用 ep0_req 来构造这些请求
    void *data;
    dma_addr_t data_dma;
    uint16_t data_len;
    enum ls_vhub_ep0_state state;
    bool three_stage_setup : 1;
    bool expect_in : 1;
};

struct ls_vhub_dev
{
    struct usb_gadget_driver *driver;
    struct usb_gadget *gadget; // 该设备对应的 gadget 结构体，包含了设备的描述符等信息
    struct device *udev; // 由于该设备并不是 kernel 自己创建的，因此向 kernel 中注册一个设备
    struct ls_vhub_ctrl_ep ep0;
    struct ls_vhub_ctrl_ep *common_ep0;
    struct list_head ep_list; /* ep0 + matched endpoints from pool */
    struct ls_vhub *vhub;
	spinlock_t lock;
    uint8_t address;
    uint8_t port_index;
    uint8_t enabled;
};

struct ls_pcie_vhub_port
{
    union
    {
        struct
        {
            uint16_t status;
            uint16_t change;
        };
        uint32_t raw;
    } portsc;
    struct ls_vhub_dev dev;
};

struct ls_vhub
{
    struct platform_device *pdev;
    void __iomem *regs;
    struct task_struct *thread;
    DECLARE_KFIFO(fifo, uint32_t, 64);
    wait_queue_head_t wq;
    struct ls_vhub_dev *addr0_dev;
    int irq;
    struct dwc3_hwparams hwparams;
    struct event_buffer evt_buf;
    struct ls_pcie_vhub_port *ports;
    uint8_t ports_num;
    struct ls_vhub_ep_pool ep_pool;
    uint8_t address;
    uint8_t configuration;
    enum ls_vhub_ep0_state ep0_state;
    void *bounce;
    dma_addr_t bounce_dma;
    struct ls_vhub_ctrl_ep common_ep0;
    struct ls_vhub_ctrl_ep ep0;
    struct
    {
        struct ls_vhub_ep *ep;
        uint8_t *buf;
        dma_addr_t buf_dma;
        struct ls_vhub_req req;
        uint16_t buf_len;
    } epn;
};

union dep_command {
    struct {
        uint32_t cmdtyp : 4,
            reserved1 : 4,
            cmdioc : 1,
            reserved2 : 1,
            cmdact : 1,
            hipri_forcerm : 1,
            cmdstatus : 4,
            commandparam : 16;
    } cmd;
    uint32_t val;
};

union dep_command_param {
    struct {
        uint32_t Reserved4 : 1,
            EPType : 2,
            MPS : 11,
            Reserved5 : 3,
            FIFONum : 5,
            BrstSiz : 4,
            Reserved6 : 4,
            ConfigAction : 2;
        uint32_t IntrNum : 5,
            Reserved1 : 3,
            XferCmplEn : 1,
            XferInProgEn : 1,
            XferNRdyEn : 1,
            Reserved2 : 2,
            StreamEvtEn : 1,
            TRBWrBack : 1,
            EBCMode : 1,
            bInterval_m1 : 8,
            StrmCap : 1,
            EpDir : 1,
            EpNum : 4,
            Reserved3 : 1,
            FIFOBased : 1;
        uint32_t ep_state;
    } cfg;
    struct {
        uint32_t NumXferRes : 16;
    } xfercfg;
    struct {
        uint32_t td_addr_high;
        uint32_t td_addr_low;
    } startxfer;
    uint32_t param[3];
};

#define DWC3_DEPCMD_DEPSTARTCFG    (0x09 << 0)
#define DWC3_DEPCMD_ENDTRANSFER    (0x08 << 0)
#define DWC3_DEPCMD_UPDATETRANSFER (0x07 << 0)
#define DWC3_DEPCMD_STARTTRANSFER  (0x06 << 0)
#define DWC3_DEPCMD_CLEARSTALL     (0x05 << 0)
#define DWC3_DEPCMD_SETSTALL       (0x04 << 0)
/* This applies for core versions 1.90a and earlier */
#define DWC3_DEPCMD_GETSEQNUMBER (0x03 << 0)
/* This applies for core versions 1.94a and later */
#define DWC3_DEPCMD_GETEPSTATE        (0x03 << 0)
#define DWC3_DEPCMD_SETTRANSFRESOURCE (0x02 << 0)
#define DWC3_DEPCMD_SETEPCONFIG       (0x01 << 0)

/* Device Endpoint Command Register */
#define DWC3_DEPCMD_PARAM_SHIFT    16
#define DWC3_DEPCMD_PARAM(x)       ((x) << DWC3_DEPCMD_PARAM_SHIFT)
#define DWC3_DEPCMD_GET_RSC_IDX(x) (((x) >> DWC3_DEPCMD_PARAM_SHIFT) & 0x7f)
#define DWC3_DEPCMD_STATUS(x)      (((x) >> 12) & 0x0F)
#define DWC3_DEPCMD_HIPRI_FORCERM  BIT(11)
#define DWC3_DEPCMD_CLEARPENDIN    BIT(11)
#define DWC3_DEPCMD_CMDACT         BIT(10)
#define DWC3_DEPCMD_CMDIOC         BIT(8)
#define DWC3_GEVNTCOUNT_MASK       0xfffc

#define DEPEVT_TRANSFER_NO_RESOURCE     1
#define DEPEVT_TRANSFER_BUS_EXPIRY      2

#define DWC3_GEVNTSIZ_INTMASK       BIT(31)
#define DWC3_DCFG_DEVADDR(addr)     ((addr) << 3)
#define DWC3_DCFG_DEVADDR_MASK      DWC3_DCFG_DEVADDR(0x7f)
#define DWC3_DSTS_CONNECTSPD        (7 << 0)

#define DWC3_DSTS_SUPERSPEED_PLUS	(5 << 0) /* DWC_usb31 only */
#define DWC3_DSTS_SUPERSPEED		(4 << 0)
#define DWC3_DSTS_HIGHSPEED		(0 << 0)
#define DWC3_DSTS_FULLSPEED		BIT(0)

enum ep_evt {
    DEPEVT_XferComplete = 1,
    DEPEVT_XferInProgress = 2,
    DEPEVT_XferNotReady = 3,
    DEPEVT_StreamEvt = 6,
    DEPEVT_EPCmdCmplt = 7,
};

enum ep_config_action {
    Initialize_EP_State,
    Restore_EP_State,
    Modify_EP_State
};

union evt_buf {
    struct {
        uint32_t :1,
                phy_ep_num:5,
                ep_evt_type:4,
                :2,
                evt_status:4,
                evt_param:16;
    }depevt;
    struct {
        uint32_t :8,
                dev_evt_type:5,
                :3,
                evt_info:9,
                :7;
    }devt;
    uint32_t dev_ep:1;
};

static inline struct ls_vhub_req *next_request(struct list_head *list)
{
    return list_first_entry_or_null(list, struct ls_vhub_req, node);
}

static inline void ls_vhub_dev_lock(struct ls_vhub_dev *dev, unsigned long *flags)
{
    if (dev)
        spin_lock_irqsave(&dev->lock, *flags);
}

static inline void ls_vhub_dev_unlock(struct ls_vhub_dev *dev, unsigned long *flags)
{
    if (dev)
        spin_unlock_irqrestore(&dev->lock, *flags);
}

static inline uint32_t vhub_readl(void __iomem *base, uint32_t offset)
{
    return readl(base + offset - DWC3_GLOBALS_REGS_START);
}

static inline void vhub_writel(void __iomem *base, uint32_t offset, uint32_t value)
{
    writel(value, base + offset - DWC3_GLOBALS_REGS_START);
}
