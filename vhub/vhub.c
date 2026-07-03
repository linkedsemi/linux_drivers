#include <linux/clk.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/usb.h>
#include <linux/usb/hcd.h>
#include "vhub.h"

static struct usb_device_descriptor device_desc = {
    .bLength = sizeof(device_desc),
    .bDescriptorType = USB_DT_DEVICE,
    .bcdUSB =  cpu_to_le16(0x0200),
    .bDeviceClass = 0x9, // hub class
    .bDeviceSubClass = 0,
    .bDeviceProtocol = 1, // Hi-speed hub with single TT
    .bMaxPacketSize0 = 0x40, // ep0 max size
    .idVendor = 0x1234,
    .idProduct = 0x66, 
    .bcdDevice = 0x0100,
    .iManufacturer = 0, // string desc index, 0 表示不存在，host 就不会请求了
    .iProduct = 1, // string desc index
    .iSerialNumber = 0, // string desc index
    .bNumConfigurations = 0x01
};

struct usb_qualifier_descriptor vhub_dev_qualifier = {
    .bLength = 10,                 /* 描述符长度 */
    .bDescriptorType = 6,          /* DEVICE_QUALIFIER */
    .bcdUSB = 0x0200,              /* USB 2.0 */
    .bDeviceClass = 0x00,          /* Device class same as device descriptor */
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = 64,         /* 默认 EP0 最大包大小 */
    .bNumConfigurations = 1,       /* 配置数量 */
    .bRESERVED = 0                 /* 保留 */
};

static struct usb_hub_cfg_desc
{
    struct usb_config_descriptor  cfg;
    struct usb_interface_descriptor interface;
    struct usb_endpoint_descriptor endpoint;
} __packed hub_cfg_desc = {
    .cfg = {
        .bLength	= 9,
        .bDescriptorType	= USB_DT_CONFIG,
        .wTotalLength		= 9 + 9 + 7,
        .bNumInterfaces		= 1,	 // 一个 interface
        .bConfigurationValue	= 1,
        .iConfiguration		= 0, // 0 表示不存在字符串描述符
        .bmAttributes		= USB_CONFIG_ATT_ONE | USB_CONFIG_ATT_SELFPOWER, // 如果支持 wakeup，host 会休眠，controll 按道理要上中断，但是没上
        .bMaxPower		= 0,
    },
    .interface = {
        .bLength = 9,
        .bDescriptorType = USB_DT_INTERFACE,
        .bInterfaceNumber = 0,	// 表示第 0 个 interface 描述符
        .bAlternateSetting = 0, // 一个 interface 下可以有不同的配置
        .bNumEndpoints = 1,
        .bInterfaceClass = 0x9, // hub
        .bInterfaceSubClass = 0,
        .bInterfaceProtocol = 0,
        .iInterface = 0,
    },
    .endpoint = {
        .bLength = 7,
        .bDescriptorType = USB_DT_ENDPOINT,
        .bEndpointAddress = 0x81,
        .bmAttributes = 0x3, // Interrupt endpoint, notify host port status is change
        .wMaxPacketSize = 1,
        .bInterval = 0x5 // 2^4 * 125us = 2ms
    }
};

static struct usb_hub_descriptor hub_desc = {
    .bDescLength            = 11,     // 修正：5端口的真实长度是 11 字节
    .bDescriptorType        = 0x29,   
    .bNbrPorts              = 5,      
    .wHubCharacteristics    = 0x0000, // 修正：No power switching, 统一过流 (去除无效高位)
    .bPwrOn2PwrGood         = 0x32,   
    .bHubContrCurrent       = 0,      // 修正：如果不能改配置描述符，这里改 0 强行避开报错
    .u.hs.DeviceRemovable[0] = 0x00,  
    .u.hs.DeviceRemovable[1] = 0xff,  // 对应 PortPwrCtrlMask
};

static u8 vhub_str0[] = { 4, USB_DT_STRING, 0x09, 0x04 };
static u8 vhub_str1[] = { 24, USB_DT_STRING,
    0x76, 0x00, 0x69, 0x00,
    0x72, 0x00, 0x74, 0x00,
    0x75, 0x00, 0x61, 0x00,
    0x6C, 0x00,
    0x20, 0x00,
    0x68, 0x00, 0x75, 0x00,
    0x62, 0x00
};

static int dwc3_dep_command(struct ls_vhub *vhub, u8 phy_ep_idx, u32 *cmd,
                            const struct dep_command_param *param)
{
    u32 retries = 5000;
    u32 value = 0;

    vhub_writel(vhub->regs, DWC3_DEPCMDPAR0(phy_ep_idx), param->param0);
    vhub_writel(vhub->regs, DWC3_DEPCMDPAR1(phy_ep_idx), param->param1);
    vhub_writel(vhub->regs, DWC3_DEPCMDPAR2(phy_ep_idx), param->param2);
    vhub_writel(vhub->regs, DWC3_DEPCMD(phy_ep_idx), *cmd);

    do {
        value = vhub_readl(vhub->regs, DWC3_DEPCMD(phy_ep_idx));
        if (!(value & DWC3_DEPCMD_CMDACT)) {
            switch (DWC3_DEPCMD_STATUS(value))
            {
            case 0:
                break;
            case DEPEVT_TRANSFER_NO_RESOURCE:
                dev_err(&vhub->pdev->dev, "DEPEVT_TRANSFER_NO_RESOURCE\n");
                break;
            case DEPEVT_TRANSFER_BUS_EXPIRY:
                dev_err(&vhub->pdev->dev, "DEPEVT_TRANSFER_BUS_EXPIRY\n");
                break;
            default:
                dev_err(&vhub->pdev->dev, "UNKNOWN cmd status\n");
            }
            break;
        }
    } while (--retries);
    *cmd = value;

    return retries ? 0 : -ETIMEDOUT;
}

static int dwc3_dep_config(struct ls_vhub *vhub, u8 phy_ep_idx, const struct dep_command_param *param)
{
    u32 cmd = DWC3_DEPCMD_SETEPCONFIG | DWC3_DEPCMD_CMDACT;

    return dwc3_dep_command(vhub, phy_ep_idx, &cmd, param);
}

static int dwc3_ep_config(struct ls_vhub *vhub, u8 ep_number, const struct usb_endpoint_descriptor *desc, u8 config_action)
{
    u8 ep_dir = ep_number & 0x1;
    int ret;
    struct dep_command_param cmd_param;

    u16 mps = desc->wMaxPacketSize;
    u8 ep_type = usb_endpoint_type(desc);

    if (ep_type != USB_ENDPOINT_XFER_CONTROL)
    {
        cmd_param.param0 = DWC3_DEPCFG_EP_TYPE(ep_type) |
                           DWC3_DEPCFG_MAX_PACKET_SIZE(mps) |
                           DWC3_DEPCFG_ACTION(config_action);
        if (ep_dir)
            cmd_param.param0 |= DWC3_DEPCFG_FIFO_NUMBER(ep_number >> 1);

        cmd_param.param1 = DWC3_DEPCFG_XFER_COMPLETE_EN |
                           DWC3_DEPCFG_XFER_IN_PROGRESS_EN |
                           DWC3_DEPCFG_STREAM_EVENT_EN |
                           DWC3_DEPCFG_EP_NUMBER(ep_number) |
                           DWC3_DEPCFG_BINTERVAL_M1(min_t(u8, desc->bInterval - 1, 13));
        cmd_param.param2 = 0;
    }
    else
    {
        // 控制端点 IN/OUT 的 FIFONum 需一致，这里统一设为 ep_number >> 1
        cmd_param.param0 = DWC3_DEPCFG_EP_TYPE(USB_ENDPOINT_XFER_CONTROL) |
                           DWC3_DEPCFG_MAX_PACKET_SIZE(mps) |
                           DWC3_DEPCFG_ACTION(config_action) |
                           DWC3_DEPCFG_FIFO_NUMBER(ep_number >> 1);

        cmd_param.param1 = DWC3_DEPCFG_XFER_COMPLETE_EN |
                           DWC3_DEPCFG_XFER_IN_PROGRESS_EN |
                           DWC3_DEPCFG_XFER_NOT_READY_EN |
                           DWC3_DEPCFG_STREAM_EVENT_EN |
                           DWC3_DEPCFG_EP_NUMBER(ep_number);
        cmd_param.param2 = 0;
    }
    ret = dwc3_dep_config(vhub, ep_number, &cmd_param);
    vhub_writel(vhub->regs, DWC3_DALEPENA, vhub_readl(vhub->regs, DWC3_DALEPENA) | (1 << ep_number));

    return ret;
}

static int dwc3_ep_set_xfer_resource(struct ls_vhub *vhub, u8 phy_ep_idx)
{
    u32 cmd = DWC3_DEPCMD_SETTRANSFRESOURCE | DWC3_DEPCMD_CMDACT;
    struct dep_command_param param = {
        .param0 = DWC3_DEPXFERCFG_NUM_XFER_RES(1),
    };

    return dwc3_dep_command(vhub, phy_ep_idx, &cmd, &param);
}

static int dwc3_dep_start_config(struct ls_vhub *vhub, u8 XferRscIdx)
{
    int ret;
    u32 cmd = DWC3_DEPCMD_DEPSTARTCFG | DWC3_DEPCMD_CMDACT | DWC3_DEPCMD_PARAM(XferRscIdx);
    struct dep_command_param param = {0};

    ret = dwc3_dep_command(vhub, 0, &cmd, &param);
    if (ret)
        return ret;

    for (int i = XferRscIdx; i < DWC3_NUM_EPS(vhub->hwparams.hwparams3); i++) {
        vhub->ep_pool.eps[i].resource = 0;
    }

    return 0;
}

void ls_vhub_ep_prepare_trb(struct dwc3_trb *trb, dma_addr_t buf_ptr, u32 size,
                         u32 type, bool chain)
{
    trb->bptrl = lower_32_bits(buf_ptr);
    trb->bptrh = upper_32_bits(buf_ptr);
    trb->size = size;
    trb->ctrl = type;
    trb->ctrl |= (DWC3_TRB_CTRL_HWO | DWC3_TRB_CTRL_ISP_IMI);
    if (chain)
        trb->ctrl |= DWC3_TRB_CTRL_CHN;
    else
        trb->ctrl |= (DWC3_TRB_CTRL_IOC | DWC3_TRB_CTRL_LST);
}

static int ls_vhub_ep_set_stall(struct ls_vhub_ep *ep)
{
    u32 cmd = DWC3_DEPCMD_SETSTALL | DWC3_DEPCMD_CMDACT;
    struct dep_command_param param = {0};

    return dwc3_dep_command(ep->vhub, ep->number, &cmd, &param);
}

static int ls_vhub_ep_clear_stall(struct ls_vhub_ep *ep)
{
    u32 cmd = DWC3_DEPCMD_CLEARSTALL | DWC3_DEPCMD_CMDACT;
    struct dep_command_param param = {0};

    return dwc3_dep_command(ep->vhub, ep->number, &cmd, &param);
}

/*
             8字节宽度
start   ->  |--------|
            |--------|
            |--------|
            |--------|
            |--------|
            |--------|
            |--------|
            |--------|
            |--------|
            |--------|
            |--------|
            |--------|
    什么策略去分配？
*/

static int ls_vhub_txfifo_ram_depth(struct ls_vhub *vhub)
{
    int ram_depth;
    bool single_port;

    single_port = DWC3_HWPARAMS1_SPRAM_TYPE(vhub->hwparams.hwparams1);

    ram_depth = single_port ?
        DWC3_HWPARAMS6_RAM0_DEPTH(vhub->hwparams.hwparams6) :
        DWC3_HWPARAMS7_RAM1_DEPTH(vhub->hwparams.hwparams7);

    if (single_port) {
        u32 reg = vhub_readl(vhub->regs, DWC3_GTXFIFOSIZ(0));
        u32 fifo_base = DWC3_GTXFIFOSIZ_TXFSTADDR(reg);

        ram_depth -= (fifo_base >> 16);
    }

    return ram_depth;
}

static int ls_vhub_ep_txfifo_resize(struct ls_vhub_ep *ep)
{
    if (ep->ctrl) {
        return 0;
    }

    struct ls_vhub *vhub = ep->vhub;
    u32 fifo_info = vhub_readl(vhub->regs, DWC3_GTXFIFOSIZ(ep->number >> 1));
    u16 depth = DWC3_GTXFIFOSIZ_DEPTH(fifo_info);
    u32 start_addr = DWC3_GTXFIFOSIZ_TXFSTADDR(fifo_info);

    u32 mdwidth = DWC3_HWPARAMS0_MDWIDTH(vhub->hwparams.hwparams0);
    u32 word_bytes = mdwidth / 8;
    u32 words_per_512 = 512 / word_bytes;

    u16 new_depth = ALIGN_DOWN(depth, words_per_512);

    if (WARN_ON(new_depth < words_per_512))
        return -EINVAL;

    vhub_writel(vhub->regs, DWC3_GTXFIFOSIZ(ep->number >> 1), start_addr | new_depth);

    return 0;
}

int ls_vhub_ep_start_transfer(struct ls_vhub_ep *ep, u8 phy_ep_idx, dma_addr_t trb, u16 stream_id)
{
    int ret;
    u32 cmd = DWC3_DEPCMD_STARTTRANSFER | DWC3_DEPCMD_CMDACT |
                   DWC3_DEPCMD_PARAM(stream_id);
    struct dep_command_param param = {
        .param0 = upper_32_bits(trb),
        .param1 = lower_32_bits(trb),
    };

    ret = dwc3_dep_command(ep->vhub, phy_ep_idx, &cmd, &param);
    if (ret == 0) {
        ep->res_idx = DWC3_DEPCMD_GET_RSC_IDX(cmd);
        ep->transfer_started = 1;
    }

    return ret;
}

static int __ls_vhub_ep_enable(struct ls_vhub *vhub, struct ls_vhub_ep *ep, u8 action)
{
    int ret;
    const struct usb_endpoint_descriptor *desc = ep->endpoint.desc;

    dev_dbg(&vhub->pdev->dev, "Enabling endpoint %d, max packet size: %d, type = %d, bInterval = %d\n", ep->number, le16_to_cpu(desc->wMaxPacketSize), usb_endpoint_type(desc), desc->bInterval);
    /* fifo resize */
    if (ls_vhub_ep_txfifo_resize(ep) != 0) {
        dev_dbg(&vhub->pdev->dev, "endpoint[%d] resize fail!!\n", ep->number);
    }

    ret = dwc3_ep_config(vhub, ep->number, desc, action);

    if (!ret && !ep->resource) {
        ret = dwc3_ep_set_xfer_resource(vhub, ep->number);
        ep->resource = 1;
    }

    return ret;
}

static void ls_vhub_reset_ep0_pair(struct ls_vhub_ctrl_ep *ep0)
{
    struct ls_vhub_ep *out = ep0->out;
    struct ls_vhub_ep *in = ep0->in;

    ls_vhub_ep_stop_transfer(out);
    ls_vhub_ep_stop_transfer(in);

    out->stall = 0;
    in->stall = 0;
    out->wedge = 0;
    in->wedge = 0;
    ep0->state = EP0_SETUP_PHASE;
    ep0->three_stage_setup = false;
    ep0->expect_in = false;
}

static void ls_vhub_clear_ep_map(struct ls_vhub_ep *ep)
{
    ep->map->value = 0;
}

static void ls_vhub_restart_common_ep0(struct ls_vhub *vhub)
{
    struct ls_vhub_ep *out = vhub->common_ep0.out;
    struct ls_vhub_ep *in = vhub->common_ep0.in;

    ls_vhub_reset_ep0_pair(&vhub->common_ep0);
    ls_vhub_ep_enable(out);
    ls_vhub_ep_enable(in);

    ls_vhub_ep_prepare_trb(&out->trb->trb[0], out->trb_dma, 8,
                         DWC3_TRBCTL_CONTROL_SETUP, false);
    ls_vhub_ep_start_transfer(out, out->number, out->trb_dma, 0);
}

static void ls_vhub_reset_addressed_eps(struct ls_vhub *vhub)
{
    if (vhub->ep0.out) {
        ls_vhub_reset_ep0_pair(&vhub->ep0);
        ls_vhub_ep_disable(vhub->ep0.out);
        ls_vhub_ep_disable(vhub->ep0.in);
        ls_vhub_clear_ep_map(vhub->ep0.out);
        ls_vhub_clear_ep_map(vhub->ep0.in);
    }

    if (vhub->epn.ep) {
        ls_vhub_ep_stop_transfer(vhub->epn.ep);
        ls_vhub_ep_disable(vhub->epn.ep);
        ls_vhub_clear_ep_map(vhub->epn.ep);
    }
}

static void ls_vhub_reset_port_state(struct ls_pcie_vhub_port *port)
{
    port->portsc.status &= USB_PORT_STAT_CONNECTION | USB_PORT_STAT_POWER;
    port->portsc.change = 0;
}

static void ls_vhub_bus_reset_ports(struct ls_vhub *vhub)
{
    for (int i = 0; i < vhub->ports_num; i++) {
        ls_vhub_reset_port_state(&vhub->ports[i]);
        ls_vhub_dev_bus_reset(&vhub->ports[i].dev);
    }
}

static void ls_vhub_disconnect_ports(struct ls_vhub *vhub)
{
    for (int i = 0; i < vhub->ports_num; i++) {
        ls_vhub_reset_port_state(&vhub->ports[i]);
        ls_vhub_dev_disconnect(&vhub->ports[i].dev);
    }
}

static void ls_vhub_suspend_ports(struct ls_vhub *vhub)
{
    if (vhub->suspended)
        return;

    vhub->suspended = true;

    for (int i = 0; i < vhub->ports_num; i++) {
        if (vhub->ports[i].portsc.status & USB_PORT_STAT_SUSPEND)
            continue;
        ls_vhub_dev_suspend(&vhub->ports[i].dev);
    }
}

static void ls_vhub_resume_ports(struct ls_vhub *vhub)
{
    if (!vhub->suspended)
        return;

    vhub->suspended = false;

    for (int i = 0; i < vhub->ports_num; i++) {
        if (vhub->ports[i].portsc.status & USB_PORT_STAT_SUSPEND)
            continue;
        ls_vhub_dev_resume(&vhub->ports[i].dev);
    }
}

static void dwc3_dev_event_reset(struct ls_vhub *vhub)
{
    u32 reg;

    reg = vhub_readl(vhub->regs, DWC3_DCTL);
    reg &= ~DWC3_DCTL_TSTCTRL_MASK;
    reg &= ~DWC3_DCTL_ULSTCHNGREQ_MASK;
    vhub_writel(vhub->regs, DWC3_DCTL, reg);

    reg = vhub_readl(vhub->regs, DWC3_DCFG);
    reg &= ~DWC3_DCFG_DEVADDR_MASK;
    vhub_writel(vhub->regs, DWC3_DCFG, reg);

    vhub->address = 0;
    vhub->addr0_dev = NULL;
    vhub->suspended = false;

    ls_vhub_bus_reset_ports(vhub);
    ls_vhub_reset_addressed_eps(vhub);
    ls_vhub_restart_common_ep0(vhub);
}

static void dwc3_dev_event_connect_done(struct ls_vhub *vhub)
{
    u32 reg = vhub_readl(vhub->regs, DWC3_DSTS);
    u8 speed = reg & DWC3_DSTS_CONNECTSPD;

    if (speed != DWC3_DSTS_HIGHSPEED)
        vhub_dbg_vhub(vhub, "unexpected USB2 speed: 0x%x\n", speed);
    else
        vhub_dbg_vhub(vhub, "connected at high-speed\n");

    vhub->common_ep0.out->endpoint.maxpacket = 64;
    vhub->common_ep0.in->endpoint.maxpacket = 64;
}

static void dwc3_dev_event_link_status(struct ls_vhub *vhub, const union evt_buf *evt)
{
    u8 link_state = evt->devt.evt_info & DWC3_LINK_STATE_MASK;

    switch (link_state) {
    case DWC3_LINK_STATE_U0:
        vhub_dbg_vhub(vhub, "link state: U0/ON\n");
        ls_vhub_resume_ports(vhub);
        break;
    case DWC3_LINK_STATE_U3:
        vhub_dbg_vhub(vhub, "link state: U3/SUSPEND\n");
        ls_vhub_suspend_ports(vhub);
        break;
    case DWC3_LINK_STATE_RESUME:
        vhub_dbg_vhub(vhub, "link state: RESUME\n");
        ls_vhub_resume_ports(vhub);
        break;
    case DWC3_LINK_STATE_RESET:
        vhub_dbg_vhub(vhub, "link state: RESET\n");
        break;
    case DWC3_LINK_STATE_U1:    /* USB3 only, for USB2-only controller this won't appear */
        vhub_dbg_vhub(vhub, "link state: U1\n");
        break;
    case DWC3_LINK_STATE_U2:    /* USB3 only, for USB2-only controller this won't appear */
        vhub_dbg_vhub(vhub, "link state: U2/SLEEP\n");
        break;
    default:
        vhub_dbg_vhub(vhub, "link state: 0x%x\n", link_state);
        break;
    }
}

static void dwc3_dev_event_disconnect(struct ls_vhub *vhub)
{
    vhub->address = 0;
    vhub->addr0_dev = NULL;
    vhub->suspended = false;

    ls_vhub_disconnect_ports(vhub);
    ls_vhub_reset_addressed_eps(vhub);
    ls_vhub_restart_common_ep0(vhub);

    vhub_dbg_vhub(vhub, "device event: DISCONNECT\n");
}

static void dwc3_dev_event(struct ls_vhub *vhub, const union evt_buf *evt)
{
    switch (evt->devt.dev_evt_type) {
    case DWC3_DEVICE_EVENT_DISCONNECT:
        dwc3_dev_event_disconnect(vhub);
        break;
    case DWC3_DEVICE_EVENT_RESET:
        dwc3_dev_event_reset(vhub);
        break;
    case DWC3_DEVICE_EVENT_CONNECT_DONE:
        dwc3_dev_event_connect_done(vhub);
        break;
    case DWC3_DEVICE_EVENT_LINK_STATUS_CHANGE:
        dwc3_dev_event_link_status(vhub, evt);
        break;
    case DWC3_DEVICE_EVENT_WAKEUP:
        ls_vhub_resume_ports(vhub);
        break;
    case DWC3_DEVICE_EVENT_HIBER_REQ:
        vhub_dbg_vhub(vhub, "device event: hibernation request\n");
        break;
    case DWC3_DEVICE_EVENT_SUSPEND:
        vhub_dbg_vhub(vhub, "device event: suspend\n");
        if ((evt->devt.evt_info & DWC3_LINK_STATE_MASK) == DWC3_LINK_STATE_U3)
            ls_vhub_suspend_ports(vhub);
        break;
    case DWC3_DEVICE_EVENT_SOF:
        break;
    case DWC3_DEVICE_EVENT_ERRATIC_ERROR:
        vhub_dbg_vhub(vhub, "device event: erratic error\n");
        break;
    case DWC3_DEVICE_EVENT_CMD_CMPL:
        vhub_dbg_vhub(vhub, "device event: command complete\n");
        break;
    case DWC3_DEVICE_EVENT_OVERFLOW:
        vhub_dbg_vhub(vhub, "device event: overflow\n");
        break;
    default:
        vhub_dbg_vhub(vhub, "device event: unknown type %u info 0x%x\n",
                       evt->devt.dev_evt_type, evt->devt.evt_info);
        break;
    }
}

static void ls_vhub_ep0_req_complete(struct usb_ep *ep, struct usb_request *req)
{
    /* internel req, do nothing */
}

static void ls_vhub_ep1_req_complete(struct usb_ep *ep, struct usb_request *req)
{
    struct ls_vhub_ep *lep = container_of(ep, struct ls_vhub_ep, endpoint);

    vhub_dbg_ep(lep, "ep1 req complete: actual = %d\n", req->actual);
}

static int ls_vhub_notify_port_change(struct ls_vhub *vhub, u8 port)
{
    /* notify usb host */
    struct ls_vhub_ep *ep = vhub->epn.ep;
    struct ls_vhub_req *req = &vhub->epn.req;

    /* ep1 not ready yet — port changes queued before endpoint init are harmless to drop */
    if (!ep || !vhub->epn.buf)
        return 0;

    if (!list_empty(&req->node)) {
        /* TODO: log error */
        vhub_dbg_vhub(vhub, "notify port change don't complete: port = %d\n", port);
        return 0;
    }

    // bit map, bit0 is reserved, bit1 for port1, bit2 for port2, ...
    u8 value = 1 << (port + 1);
    memcpy(vhub->epn.buf, &value, 1);

    vhub_dbg_vhub(vhub, "notify port change: port = %d, value = 0x%x\n", port, value);

    req->request.buf = vhub->epn.buf;
    req->request.length = 1;
    req->request.dma = vhub->epn.buf_dma;
    req->request.actual = 0;
    req->request.complete = ls_vhub_ep1_req_complete;
    req->dma_mapped = false;
    /* queue  */
    ls_vhub_epn_queue_req(ep, req);

    return 0;
}

static int ls_vhub_ep0_replay(struct ls_vhub *vhub, void *data, size_t len)
{
    struct ls_vhub_ctrl_ep *ep0;

    /* copy ep data buffer */
    if (vhub->address)
    {
        memcpy(vhub->ep0.data, data, len);
        vhub->ep0.req.request.buf = vhub->ep0.data;
        vhub->ep0.req.request.dma = vhub->ep0.data_dma;
        vhub->ep0.req.request.length = len;
        vhub->ep0.req.request.complete = ls_vhub_ep0_req_complete;
        ep0 = &vhub->ep0;
    }
    else
    {
        memcpy(vhub->common_ep0.data, data, len);
        vhub->common_ep0.req.request.buf = vhub->common_ep0.data;
        vhub->common_ep0.req.request.dma = vhub->common_ep0.data_dma;
        vhub->common_ep0.req.request.length = len;
        vhub->common_ep0.req.request.complete = ls_vhub_ep0_req_complete;
        ep0 = &vhub->common_ep0;
        dev_dbg(&vhub->pdev->dev, "ls_vhub_ep0_replay %px, %d, %pa\n", ep0->req.request.buf, ep0->req.request.length, &ep0->req.request.dma);
    }
    /* internal ep0 */
    ls_vhub_ep0_queue_req(ep0->out, &ep0->req);

    return 0;
}

static int ls_vhub_dev_status(struct ls_vhub *vhub, u16 wLength)
{
    /* Device GET_STATUS: 2 bytes, mostly zeros for this simple hub device. */
    u16 len = MIN(wLength, (u16)2);
    u16 status = cpu_to_le16(0);

    ls_vhub_ep0_replay(vhub, &status, len);

    return 0;
}

static int ls_vhub_feature(struct ls_vhub *vhub, u16 wIndex, u16 wValue, bool is_set)
{
    vhub_dbg_vhub(vhub, "%s hub feature\n", is_set ? "set" : "clr");
    return 0;
}

static int ls_vhub_get_desc(struct ls_vhub *vhub, u8 type, u16 wLength)
{
    void *desc = NULL;
    u32 desc_len = 0;

    switch (type) {
    case USB_DT_DEVICE:
        vhub_dbg_vhub(vhub, "GET_DESCRIPTOR: device\n");
        desc = &device_desc;
        desc_len = sizeof(device_desc);
        break;
    case USB_DT_CONFIG:
        vhub_dbg_vhub(vhub, "GET_DESCRIPTOR: config\n");
        desc = &hub_cfg_desc;
        desc_len = sizeof(hub_cfg_desc);
        break;
    case USB_DT_OTHER_SPEED_CONFIG:
        return -1;
        break;
    case USB_DT_HUB:
        vhub_dbg_vhub(vhub, "GET_DESCRIPTOR: hub\n");
        desc = &hub_desc;
        desc_len = sizeof(hub_desc);
        break;
    case USB_DT_DEVICE_QUALIFIER:
        vhub_dbg_vhub(vhub, "GET_DESCRIPTOR: device qualifier\n");
        desc = &vhub_dev_qualifier;
        desc_len = sizeof (vhub_dev_qualifier);
        break;
    default:
        vhub_dbg_vhub(vhub, "GET_DESCRIPTOR: unknown type %u\n", type);
        desc = NULL;
        desc_len = 0;
        break;
    }

    desc_len = MIN(wLength, desc_len);

    /* Start transfer on correct EP0 IN endpoint. */
    ls_vhub_ep0_replay(vhub, desc, desc_len);

    return 0;
}

static int ls_vhub_get_string(struct ls_vhub *vhub, u8 index, u16 wLength)
{
    u8 *str_desc = NULL;
    u16 len = 0;

    if (index == 0 || index == 1) {
        str_desc = index ? vhub_str1 : vhub_str0;
        len = MIN(wLength, str_desc[0]);
        return ls_vhub_ep0_replay(vhub, str_desc, len);
    }

    return -EINVAL;
}

static int ls_vhub_port_status(struct ls_vhub *vhub, u8 port_index)
{
    u32 raw;
    if (!port_index || port_index > vhub->ports_num)
        return -EINVAL;

    struct ls_pcie_vhub_port *port = &vhub->ports[port_index - 1];
    raw = port->portsc.raw;

    return ls_vhub_ep0_replay(vhub, &raw, 4);
}

static int ls_vhub_set_address(struct ls_vhub *vhub, u16 address)
{
    vhub->address = address & 0x7f;

    dwc3_dep_start_config(vhub, 2);
    /* enable vhub self ep0 */
    ls_vhub_ep_enable(vhub->ep0.out);
    ls_vhub_ep_enable(vhub->ep0.in);
    ls_vhub_ep_map(vhub->ep0.out);
    ls_vhub_ep_map(vhub->ep0.in);

    dev_dbg(&vhub->pdev->dev, "ls_vhub_set_address %d, out %d, in %d\n", address, vhub->ep0.out->number, vhub->ep0.in->number);
    ls_vhub_ep_prepare_trb(&vhub->ep0.out->trb->trb[0], vhub->ep0.out->trb_dma, 8, DWC3_TRBCTL_CONTROL_SETUP, false);
    ls_vhub_ep_start_transfer(vhub->ep0.out, vhub->ep0.out->number, vhub->ep0.out->trb_dma, 0);

    return 0;
}

static int ls_vhub_set_config(struct ls_vhub *vhub, u16 config)
{
    dev_dbg(&vhub->pdev->dev, "set configuration = %u\n", config);

    if (config > 1)
        return -EINVAL;

    if (!config) {
        ls_vhub_ep_stop_transfer(vhub->epn.ep);
        ls_vhub_ep_disable(vhub->epn.ep);
        ls_vhub_clear_ep_map(vhub->epn.ep);
        return 0;
    }

    /* enable vhub self ep1 */
    ls_vhub_ep_enable(vhub->epn.ep);
    ls_vhub_ep_map(vhub->epn.ep);

    return 0;
}

static int ls_vhub_std_req(struct ls_vhub *vhub, struct usb_ctrlrequest *setup)
{
    u8 type = setup->bRequestType;
    u8 req = setup->bRequest;
    u16 wValue  = le16_to_cpu(setup->wValue);
    u16 wIndex  = le16_to_cpu(setup->wIndex);
    u16 wLength = le16_to_cpu(setup->wLength);

    if ((type & USB_RECIP_MASK) == USB_RECIP_DEVICE) {
        switch (req) {
        case USB_REQ_SET_ADDRESS:
            return ls_vhub_set_address(vhub, wValue);
        case USB_REQ_GET_STATUS:
            return ls_vhub_dev_status(vhub, wLength);
        case USB_REQ_SET_FEATURE:
            return ls_vhub_feature(vhub, wIndex, wValue, 1);
        case USB_REQ_CLEAR_FEATURE:
            return ls_vhub_feature(vhub, wIndex, wValue, 0);
        case USB_REQ_GET_CONFIGURATION:
            {
                u8 cfg = vhub->epn.ep->enabled ? 1 : 0;
                u16 len = MIN(wLength, (u16)1);
                return ls_vhub_ep0_replay(vhub, &cfg, len);
            }
        case USB_REQ_SET_CONFIGURATION:
            return ls_vhub_set_config(vhub, wValue);
        case USB_REQ_GET_DESCRIPTOR:
            switch (wValue >> 8) {
            case USB_DT_DEVICE:
            case USB_DT_CONFIG:
            case USB_DT_DEVICE_QUALIFIER:
            case USB_DT_OTHER_SPEED_CONFIG:
                return ls_vhub_get_desc(vhub, wValue >> 8, wLength);
            case USB_DT_STRING:
                return ls_vhub_get_string(vhub, wValue & 0xff, wLength);
            }
            dev_dbg(&vhub->pdev->dev, "USB_REQ_GET_DESCRIPTOR type = %d\n", wValue >> 8);
            return -ENOTSUPP; // stall
        case USB_REQ_GET_INTERFACE:
            return -ENOTSUPP;
        case USB_REQ_SET_INTERFACE:
            return -ENOTSUPP;
        }
    }

    if ((type & USB_RECIP_MASK) == USB_RECIP_INTERFACE) {
        switch (req) {
        case USB_REQ_GET_STATUS:
            return 0;
        }
    }

    if ((type & USB_RECIP_MASK) == USB_RECIP_ENDPOINT) {
        switch (req) {
        case USB_REQ_GET_STATUS:
            return 0;
        case USB_REQ_SET_FEATURE:
            vhub_dbg_vhub(vhub, "endpoint SET_FEATURE\n");
            return 0;
        case USB_REQ_CLEAR_FEATURE:
            vhub_dbg_vhub(vhub, "endpoint CLEAR_FEATURE\n");
            return 0;
        }
    }

    return 0;
}

enum ls_vhub_port_action {
    LS_VHUB_PORT_RESET_BEGIN,
    LS_VHUB_PORT_RESET_DONE_HS,
    LS_VHUB_PORT_ENABLE,
    LS_VHUB_PORT_DISABLE,
    LS_VHUB_PORT_SUSPEND,
    LS_VHUB_PORT_RESUME,
    LS_VHUB_PORT_ATTACH,
    LS_VHUB_PORT_DETACH,
};

static void ls_vhub_port_set(struct ls_vhub *vhub, u8 port_idx,
                             enum ls_vhub_port_action action)
{
    struct ls_pcie_vhub_port *p = &vhub->ports[port_idx];
    u16 old_status = p->portsc.status;
    u16 clr = 0, set = 0;
    bool change = false;

    switch (action) {
    case LS_VHUB_PORT_RESET_BEGIN:
        clr = USB_PORT_STAT_ENABLE | USB_PORT_STAT_SUSPEND;
        set = USB_PORT_STAT_RESET;
        change = false;
        break;
    case LS_VHUB_PORT_RESET_DONE_HS:
        clr = USB_PORT_STAT_RESET;
        set = USB_PORT_STAT_ENABLE | USB_PORT_STAT_HIGH_SPEED;
        change = true;
        break;
    case LS_VHUB_PORT_ENABLE:
        set = USB_PORT_STAT_ENABLE;
        change = true;
        break;
    case LS_VHUB_PORT_DISABLE:
        clr = USB_PORT_STAT_ENABLE;
        change = true;
        break;
    case LS_VHUB_PORT_SUSPEND:
        set = USB_PORT_STAT_SUSPEND;
        change = true;
        break;
    case LS_VHUB_PORT_RESUME:
        clr = USB_PORT_STAT_SUSPEND;
        change = true;
        break;
    case LS_VHUB_PORT_ATTACH:
        set = USB_PORT_STAT_CONNECTION;
        change = true;
        break;
    case LS_VHUB_PORT_DETACH:
        clr = USB_PORT_STAT_CONNECTION | USB_PORT_STAT_ENABLE;
        change = true;
        break;
    }

    p->portsc.status = (old_status & ~clr) | set;
    if (!change)
        return;

    u16 chg = p->portsc.status ^ old_status;
    chg &= USB_PORT_STAT_C_CONNECTION |
           USB_PORT_STAT_C_ENABLE |
           USB_PORT_STAT_C_SUSPEND |
           USB_PORT_STAT_C_OVERCURRENT |
           USB_PORT_STAT_C_RESET |
           USB_PORT_STAT_C_L1;

    if (p->portsc.status & USB_PORT_STAT_ENABLE)
        chg &= ~USB_PORT_STAT_C_ENABLE;

    p->portsc.change = chg;

    if (chg) {
        /* notify host */
        ls_vhub_notify_port_change(vhub, port_idx);
    }
}

static int ls_vhub_hub_status(struct ls_vhub *vhub)
{
    dev_dbg(&vhub->pdev->dev, "hub status!!\n");
    return ls_vhub_ep0_replay(vhub, "\0\0\0\0", 4);
}

static int ls_vhub_port_reset(struct ls_vhub *vhub, u8 port)
{
    dev_dbg(&vhub->pdev->dev, "reset port[%d]\n", port);
    ls_vhub_port_set(vhub, port-1, LS_VHUB_PORT_RESET_BEGIN);
    vhub->addr0_dev = &vhub->ports[port-1].dev;
    ls_vhub_dev_reset(vhub, port-1);
    ls_vhub_port_set(vhub, port-1, LS_VHUB_PORT_RESET_DONE_HS);

    return 0;
}

static int ls_vhub_class_req(struct ls_vhub *vhub, struct usb_ctrlrequest *setup)
{
    u16 wValue, wIndex, wLength;

    wValue = le16_to_cpu(setup->wValue);
    wIndex = le16_to_cpu(setup->wIndex);
    wLength = le16_to_cpu(setup->wLength);

    switch ((setup->bRequestType << 8) | setup->bRequest) {
    case GetHubStatus:
        return ls_vhub_hub_status(vhub);
    case GetPortStatus:
        return ls_vhub_port_status(vhub, wIndex & 0xf);
    case GetHubDescriptor:
        {
            if (wValue != (USB_DT_HUB << 8))
                return -ENOTSUPP;
            u16 len = MIN(wLength, (u16)sizeof(hub_desc));
            return ls_vhub_ep0_replay(vhub, &hub_desc, len);
        }
    case SetHubFeature:
    case ClearHubFeature:
        /* No feature, just complete the requests */
        if (wValue == C_HUB_LOCAL_POWER ||
            wValue == C_HUB_OVER_CURRENT)
            return 0;
        /* ep stall, xhci 4.10.2.1 stall error */
        return -ENOTSUPP;
    case SetPortFeature:
        {
            u8 port = wIndex & 0xf;
            if (!port || port > vhub->ports_num)
                return -EINVAL;
            switch (wValue) {
            case USB_PORT_FEAT_POWER:
                vhub->ports[port-1].portsc.status |= USB_PORT_STAT_POWER;
                break;
            case USB_PORT_FEAT_ENABLE:
                ls_vhub_port_set(vhub, port-1, LS_VHUB_PORT_ENABLE);
                break;
            case USB_PORT_FEAT_RESET:
                ls_vhub_port_reset(vhub, port);
                break;
            case USB_PORT_FEAT_SUSPEND:
                ls_vhub_port_set(vhub, port-1, LS_VHUB_PORT_SUSPEND);
                break;
            case USB_PORT_FEAT_TEST:
            case USB_PORT_FEAT_INDICATOR:
                /* ACK only */
                break;
            default:
                return -EOPNOTSUPP;
            }
            return 0;
        }
    case ClearPortFeature:
        {
            u8 port = wIndex & 0xf;
            if (!port || port > vhub->ports_num)
                return -EINVAL;
            struct ls_pcie_vhub_port *p = &vhub->ports[port - 1];
            switch (wValue) {
            case USB_PORT_FEAT_ENABLE:
                ls_vhub_port_set(vhub, port - 1, LS_VHUB_PORT_DISABLE);
                break;
            case USB_PORT_FEAT_SUSPEND:
                ls_vhub_port_set(vhub, port - 1, LS_VHUB_PORT_RESUME);
                break;
            case USB_PORT_FEAT_POWER:
                p->portsc.status &= ~USB_PORT_STAT_POWER;
                break;
            case USB_PORT_FEAT_INDICATOR:
                break;
            case USB_PORT_FEAT_C_CONNECTION:
            case USB_PORT_FEAT_C_ENABLE:
            case USB_PORT_FEAT_C_SUSPEND:
            case USB_PORT_FEAT_C_OVER_CURRENT:
            case USB_PORT_FEAT_C_RESET:
                p->portsc.change &= ~(1u << (wValue - 16));
                break;
            default:
                return -EOPNOTSUPP;
            }
            return 0;
        }
    case ClearTTBuffer:
    case ResetTT:
    case StopTT:
        return 0;
    case GetTTState:
        return 0;
    default:
        dev_err(&vhub->pdev->dev, "Unknown class request\n");
    }
    return -EOPNOTSUPP;
}

int ls_vhub_attach(struct ls_vhub *vhub, int port_idx)
{
    /* update port state */
    ls_vhub_port_set(vhub, port_idx, LS_VHUB_PORT_ATTACH);

    return 0;
}

int ls_vhub_detach(struct ls_vhub *vhub, int port_idx)
{
    if (vhub->addr0_dev == &vhub->ports[port_idx].dev)
        vhub->addr0_dev = NULL;

    ls_vhub_port_set(vhub, port_idx, LS_VHUB_PORT_DETACH);
    return 0;
}

int ls_vhub_setup(struct ls_vhub *vhub, struct usb_ctrlrequest *ctrl)
{
    vhub_dbg_vhub(vhub, "%s: bRequestType %02x, bRequest %02x, wValue %04x, wIndex %04x, wLength %04x\n",
                  __func__, ctrl->bRequestType, ctrl->bRequest,
                  le16_to_cpu(ctrl->wValue), le16_to_cpu(ctrl->wIndex),
                  le16_to_cpu(ctrl->wLength));

    /* analyze setup buffer */
    switch (ctrl->bRequestType & USB_TYPE_MASK) {
    case USB_TYPE_STANDARD:
        return ls_vhub_std_req(vhub, ctrl);
    case USB_TYPE_CLASS:
        return ls_vhub_class_req(vhub, ctrl);
    case USB_TYPE_VENDOR:
    default:
        dev_err(&vhub->pdev->dev, "Not supported setup request\n");
    }

    return -ENOTSUPP;
}

static void dwc3_endpoint_event(struct ls_vhub *vhub, const union evt_buf *evt)
{
    u8 ep_num = evt->depevt.phy_ep_num;
    struct ls_vhub_ep *ep = &vhub->ep_pool.eps[ep_num];

    if (ep->ctrl) {
        /* control endpoint, only PEP0-3, route by address */
        ls_vhub_ep0_handle(vhub, evt);
    } else {
        /* non-control endpoint, find by phy ep num */
        ls_vhub_epn_handle(vhub, evt);
    }
}

static int ls_vhub_evt_thread(void *data)
{
    struct ls_vhub *vhub = data;
    const union evt_buf *evt;
    u32 event;

    while (!kthread_should_stop()) {
         /* wakeup by kfifo is not empty or thread should stop */
        wait_event_interruptible(
            vhub->wq,
            !kfifo_is_empty(&vhub->fifo) ||
            kthread_should_stop()
        );

        if (kthread_should_stop()) {
            dev_dbg(&vhub->pdev->dev, "vhub thread exit!!\n");
            break;
        }

        while (kfifo_get(&vhub->fifo, &event)) {
            evt = (union evt_buf *)&event;
            vhub_dbg_vhub(vhub, "event = 0x%x\n", event);
            spin_lock(&vhub->lock);
            if (EVT_IS_DEPEVT(evt)) {
                dwc3_endpoint_event(vhub, evt);
            } else {
                dwc3_dev_event(vhub, evt);
            }
            spin_unlock(&vhub->lock);
        }

        /* unmask interrupt */
        size_t size = vhub_readl(vhub->regs, DWC3_GEVNTSIZ(0));
        size &= ~DWC3_GEVNTSIZ_INTMASK;

        vhub_writel(vhub->regs, DWC3_GEVNTSIZ(0), size);
    }
    return 0;
}

static irqreturn_t ls_vhub_irq(int irq, void *arg)
{
    struct ls_vhub *vhub = arg;
    struct event_buffer *evt_buf = &vhub->evt_buf;
    u32 len_words = evt_buf->length / sizeof(u32);

    u32 count = vhub_readl(vhub->regs, DWC3_GEVNTCOUNT(0));
    count &= DWC3_GEVNTCOUNT_MASK;
    if (!count)
        return IRQ_NONE;

    u32 size = vhub_readl(vhub->regs, DWC3_GEVNTSIZ(0));
    size |= DWC3_GEVNTSIZ_INTMASK;
    vhub_writel(vhub->regs, DWC3_GEVNTSIZ(0), size);

    u32 processed = 0;
    while (processed < count) {
        u32 evt = ((u32 *)evt_buf->buf)[evt_buf->dequeue];
        kfifo_put(&vhub->fifo, evt);
        evt_buf->dequeue = (evt_buf->dequeue + 1) % len_words;
        processed += sizeof(u32);
    }

    vhub_writel(vhub->regs, DWC3_GEVNTCOUNT(0), processed);
    wake_up(&vhub->wq);

    return IRQ_HANDLED;
}


static inline void dwc3_gadget_dctl_write_safe(struct ls_vhub *vhub, u32 value)
{
    value &= ~DWC3_DCTL_ULSTCHNGREQ_MASK;
    vhub_writel(vhub->regs, DWC3_DCTL, value);
}

static void ls_vhub_common_ep0_init(struct ls_vhub *vhub)
{
    struct ls_vhub_ep *common_ep0 = &vhub->ep_pool.eps[0];
    struct ls_vhub_ep *common_ep1 = &vhub->ep_pool.eps[1];

    vhub->common_ep0.out = common_ep0;
    vhub->common_ep0.in = common_ep1;
    vhub->common_ep0.req.dma_mapped = false;
    vhub->common_ep0.req.internel = true;
    vhub->common_ep0.state = EP0_SETUP_PHASE;

    /* init default ep0 */
    ls_vhub_ep0_init(vhub, NULL, common_ep0);
    ls_vhub_ep0_init(vhub, NULL, common_ep1);
    /* enable default ep0 */
    ls_vhub_ep_enable(common_ep0);
    ls_vhub_ep_enable(common_ep1);
    /* init new device control endpoint */
    /* start ep0, prepare receive setup packet */

    common_ep0->trb = dma_alloc_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), &common_ep0->trb_dma, GFP_KERNEL);
    common_ep1->trb = dma_alloc_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), &common_ep1->trb_dma, GFP_KERNEL);

    ls_vhub_ep_prepare_trb(&common_ep0->trb->trb[0], common_ep0->trb_dma, 8, DWC3_TRBCTL_CONTROL_SETUP, false);
    ls_vhub_ep_start_transfer(common_ep0, 0, common_ep0->trb_dma, 0);
    /* alloc data dma buffer */
    vhub->common_ep0.data_len = 512;
    vhub->common_ep0.data = dma_alloc_coherent(&vhub->pdev->dev, vhub->common_ep0.data_len, &vhub->common_ep0.data_dma, GFP_KERNEL);

    /* bounce buffer */
    vhub->bounce = dma_alloc_coherent(&vhub->pdev->dev, 512, &vhub->bounce_dma, GFP_KERNEL);
}

static void ls_vhub_self_ep0_init(struct ls_vhub *vhub)
{
    /* alloc vhub control endpoint */
    vhub->ep0.out = ls_vhub_ep_alloc(&vhub->ep_pool, 0);
    vhub->ep0.in = ls_vhub_ep_alloc(&vhub->ep_pool, 1);
    vhub->ep0.out->ctrl = 1;
    vhub->ep0.in->ctrl = 1;
    vhub->ep0.req.dma_mapped = false;
    vhub->ep0.req.internel = true;
    vhub->ep0.state = EP0_SETUP_PHASE;

    /* vhub ep0 init */
    ls_vhub_ep0_init(vhub, NULL, vhub->ep0.out);
    ls_vhub_ep0_init(vhub, NULL, vhub->ep0.in);

    /* alloc trb dma buffer */
    vhub->ep0.out->trb = dma_alloc_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), &vhub->ep0.out->trb_dma, GFP_KERNEL);
    vhub->ep0.in->trb = dma_alloc_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), &vhub->ep0.in->trb_dma, GFP_KERNEL);

    /* alloc data dma buffer */
    vhub->ep0.data_len = 512;
    vhub->ep0.data = dma_alloc_coherent(&vhub->pdev->dev, vhub->ep0.data_len, &vhub->ep0.data_dma, GFP_KERNEL);
}

static int ls_vhub_endpoint1_init(struct ls_vhub *vhub)
{
    u8 *buf;
    dma_addr_t buf_dma;
    struct ls_vhub_ep *ep;

    ep = ls_vhub_ep_alloc(&vhub->ep_pool, 1);
    if (!ep)
        return -ENOMEM;
    ep->endpoint.desc = &hub_cfg_desc.endpoint;

    if (ls_vhub_epn_init(vhub, NULL, ep)) {
        ls_vhub_ep_free(&vhub->ep_pool, ep);
        return -ENOMEM;
    }

    ep->trb = dma_alloc_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb),
                                 &ep->trb_dma, GFP_KERNEL);
    if (!ep->trb) {
        ls_vhub_ep_free(&vhub->ep_pool, ep);
        return -ENOMEM;
    }

    buf = dma_alloc_coherent(&vhub->pdev->dev, 4096, &buf_dma, GFP_KERNEL);
    if (!buf) {
        dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb),
                          ep->trb, ep->trb_dma);
        ep->trb = NULL;
        ep->trb_dma = 0;
        ls_vhub_ep_free(&vhub->ep_pool, ep);
        return -ENOMEM;
    }

    vhub->epn.ep = ep;
    vhub->epn.buf = buf;
    vhub->epn.buf_dma = buf_dma;
    vhub->epn.buf_len = 4096;
    vhub->epn.req.internel = true;
    vhub->epn.req.dir = true;
    INIT_LIST_HEAD(&vhub->epn.req.node);

    return 0;
}

void ls_vhub_ep_map(struct ls_vhub_ep *ep)
{
    union ls_vhub_ep_map ep_map = {0};
    ep_map.dev_addr = ep->dev ? ep->dev->address : ep->vhub->address;
    ep_map.ep_num = usb_endpoint_num(ep->endpoint.desc);
    vhub_dbg_ep(ep, "ep map: dev_addr = %d, ep_num = %d\n", ep_map.dev_addr, ep_map.ep_num);
    /* write map reg */
    ep->map->value = ep_map.value;
}

int ls_vhub_ep_enable(struct ls_vhub_ep *ep)
{
    int ret = __ls_vhub_ep_enable(ep->vhub, ep, Initialize_EP_State);

    if (!ret)
        ep->enabled = 1;

    return ret;
}

int ls_vhub_ep_disable(struct ls_vhub_ep *ep)
{
    struct ls_vhub *vhub = ep->vhub;

    if (!ep->enabled)
        return 0;

    if (ep->stall)
        ls_vhub_ep_clear_stall(ep);

    u32 reg = vhub_readl(vhub->regs, DWC3_DALEPENA);
    reg &= ~DWC3_DALEPENA_EP(ep->number);
    vhub_writel(vhub->regs, DWC3_DALEPENA, reg);
    ep->enabled = 0;

    return 0;
}

int ls_vhub_ep_stop_transfer(struct ls_vhub_ep *ep)
{
    int ret;
    u32 cmd;
    struct dep_command_param param = {0};

    if (!ep || !ep->transfer_started) {
        return 0;
    }

    cmd = DWC3_DEPCMD_ENDTRANSFER | DWC3_DEPCMD_CMDACT |
          DWC3_DEPCMD_HIPRI_FORCERM | DWC3_DEPCMD_PARAM(ep->res_idx);

    ret = dwc3_dep_command(ep->vhub, ep->number, &cmd, &param);
    if (ret)
        dev_err(&ep->vhub->pdev->dev, "end transfer failed on ep %d: %d\n", ep->number, ret);

    ep->transfer_started = 0;
    ep->res_idx = 0;

    if (ep->trb) {
        ep->trb->trb[0].ctrl &= ~DWC3_TRB_CTRL_HWO;
        ep->trb->trb[1].ctrl &= ~DWC3_TRB_CTRL_HWO;
    }

    return ret;
}

int ls_vhub_ep_set_halt(struct ls_vhub_ep *ep, u8 set)
{
    int ret = 0;

    if (set) {
        if (!list_empty(&ep->req_list))
            return -EAGAIN;

        vhub_dbg_ep(ep, "set stall ep %d\n", ep->number);

        ret = ls_vhub_ep_set_stall(ep);
        if (ret) {
            dev_err(&ep->vhub->pdev->dev, "failed to set STALL on %s\n", ep->name);
            return ret;
        }
        ep->stall = 1;
    } else {
        if (ep->ctrl) {
            ep->stall = 0;
            ep->wedge = 0;
            return 0;
        }

        ls_vhub_ep_stop_transfer(ep);
        ret = ls_vhub_ep_clear_stall(ep);
        if (!ret) {
            ep->stall = 0;
            ep->wedge = 0;
        }

        if (ep->delay_start) {
            ls_vhub_epn_kick_transfer(ep);
            ep->delay_start = 0;
        }
    }

    return ret;
}

static void dwc3_event_buffer_init(struct ls_vhub *vhub)
{
    /* alloc event dma buffer */
    struct event_buffer *evt = &vhub->evt_buf;
    evt->length = DWC3_EVENT_BUFFERS_SIZE;
    evt->dequeue = 0;
    evt->buf = dma_alloc_coherent(&vhub->pdev->dev, DWC3_EVENT_BUFFERS_SIZE, &evt->dma, GFP_KERNEL);
    /* config event regs */
    vhub_writel(vhub->regs, DWC3_GEVNTADRLO(0), lower_32_bits(evt->dma));
    vhub_writel(vhub->regs, DWC3_GEVNTADRHI(0), upper_32_bits(evt->dma));
    vhub_writel(vhub->regs, DWC3_GEVNTSIZ(0), evt->length);
    vhub_writel(vhub->regs, DWC3_GEVNTCOUNT(0), 0);
}

static void dwc3_event_buffer_deinit(struct ls_vhub *vhub)
{
    struct event_buffer *evt = &vhub->evt_buf;
    if (!evt->buf)
        return;

    u32 reg = vhub_readl(vhub->regs, DWC3_DSTS);
    if (!(reg & DWC3_DSTS_DEVCTRLHLT))
        return;

    evt->dequeue = 0;

    vhub_writel(vhub->regs, DWC3_GEVNTADRLO(0), 0);
    vhub_writel(vhub->regs, DWC3_GEVNTADRHI(0), 0);
    vhub_writel(vhub->regs, DWC3_GEVNTSIZ(0), DWC3_GEVNTSIZ_INTMASK | DWC3_GEVNTSIZ_SIZE(0));
    reg = vhub_readl(vhub->regs, DWC3_GEVNTCOUNT(0));
    vhub_writel(vhub->regs, DWC3_GEVNTCOUNT(0), reg);
    dma_free_coherent(&vhub->pdev->dev, evt->length, evt->buf, evt->dma);
}

static void dwc3_hwparams_cache(struct ls_vhub *vhub)
{
    struct dwc3_hwparams *parms = &vhub->hwparams;

    /* alloc event dma buffer */
    parms->hwparams0 = vhub_readl(vhub->regs, DWC3_GHWPARAMS0);
    parms->hwparams1 = vhub_readl(vhub->regs, DWC3_GHWPARAMS1);
    parms->hwparams2 = vhub_readl(vhub->regs, DWC3_GHWPARAMS2);
    parms->hwparams3 = vhub_readl(vhub->regs, DWC3_GHWPARAMS3);
    parms->hwparams4 = vhub_readl(vhub->regs, DWC3_GHWPARAMS4);
    parms->hwparams5 = vhub_readl(vhub->regs, DWC3_GHWPARAMS5);
    parms->hwparams6 = vhub_readl(vhub->regs, DWC3_GHWPARAMS6);
    parms->hwparams7 = vhub_readl(vhub->regs, DWC3_GHWPARAMS7);
    parms->hwparams8 = vhub_readl(vhub->regs, DWC3_GHWPARAMS8);

    dev_dbg(&vhub->pdev->dev, "DWC3 HWPARAMS:\n");
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS0 = 0x%08x\n", parms->hwparams0);
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS1 = 0x%08x\n", parms->hwparams1);
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS2 = 0x%08x\n", parms->hwparams2);
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS3 = 0x%08x\n", parms->hwparams3);
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS4 = 0x%08x\n", parms->hwparams4);
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS5 = 0x%08x\n", parms->hwparams5);
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS6 = 0x%08x\n", parms->hwparams6);
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS7 = 0x%08x\n", parms->hwparams7);
    dev_dbg(&vhub->pdev->dev, "  HWPARAMS8 = 0x%08x\n", parms->hwparams8);
}

static int dwc3_core_soft_reset(struct ls_vhub *vhub)
{
    int retries = 1000;

    u32 reg = vhub_readl(vhub->regs, DWC3_DCTL);
    reg |= DWC3_DCTL_CSFTRST;
    reg &= ~DWC3_DCTL_RUN_STOP;
    dwc3_gadget_dctl_write_safe(vhub, reg);

    do {
        reg = vhub_readl(vhub->regs, DWC3_DCTL);
        if (!(reg & DWC3_DCTL_CSFTRST))
            break;
        udelay(1);
    } while (--retries);

    if (retries == 0) {
        dev_err(&vhub->pdev->dev, "DWC3 controller soft reset failed!!!\n");
        return -1;
    }

    return 0;
}

static int dwc3_core_run(struct ls_vhub *vhub)
{
    /* controller run */
    u32 reg = vhub_readl(vhub->regs, DWC3_DCTL);
    reg |= DWC3_DCTL_RUN_STOP;
    vhub_writel(vhub->regs, DWC3_DCTL, reg);
    return 0;
}

static int dwc3_core_stop(struct ls_vhub *vhub)
{
    /* controller stop */
    u32 reg = vhub_readl(vhub->regs, DWC3_DCTL);
    reg &= ~DWC3_DCTL_RUN_STOP;
    vhub_writel(vhub->regs, DWC3_DCTL, reg);
    return 0;
}

static void __iomem *hw_base;
#define REG_CTRL   0x00
#define REG_CFG    0x04
#define REG_STATUS 0x0c

static int dwc3_phy_setup(struct ls_vhub *vhub)
{
    /* setup vendor specific phy */

    hw_base = ioremap(0x96000000, 0x100);
    if (!hw_base)
        return -ENOMEM;

    u32 val = readl(hw_base + REG_STATUS);
    val |= BIT(2);
    writel(val, hw_base + REG_STATUS);
    writel(0xf5,  hw_base + REG_CTRL);
    writel(0x301, hw_base + REG_CFG);

    return 0;
}

static int dwc3_phy_init(struct ls_vhub *vhub)
{
    /* high-speed, slelect ulpi */
    vhub_writel(vhub->regs, DWC3_GUSB2PHYCFG(0), 0x40003817);
    // vhub_writel(vhub->regs, DWC3_GUSB2PHYCFG(0), 0x40002407); // utmi

    return 0;
}

static int dwc3_clk_setup(struct ls_vhub *vhub)
{
    int ret = 0;
    /* zynq */
    vhub->clk = devm_clk_get_optional(&vhub->pdev->dev, "vhub-clk");
    ret = clk_prepare_enable(vhub->clk);
    if (ret) {
        dev_err(&vhub->pdev->dev, "Failed to enable vhub-clk, %d\n", ret);
        return ret;
    }

    return 0;
}

static int ls_vhub_controller_init(struct ls_vhub *vhub)
{
    /* setup usb clk */
    dwc3_clk_setup(vhub);
    /* setup usb phy */
    dwc3_phy_setup(vhub);
    /* cache hardware params */
    dwc3_hwparams_cache(vhub);
    /* soft reset */
    dwc3_core_soft_reset(vhub);
    /* init dwc3 phy reg */
    dwc3_phy_init(vhub);

    /*
     * DCFG: Device Configuration
     *   DevSpd[2:0]   = 0    (HS)
     *   DevAddr[9:3]  = 0
     *   BIT(11)       = 1    (LPM_CAP, pre-2.90a)
     *   NUMP[21:17]   = 4    (receive buffers)
     *   BIT(22)       = 1    (LPM_CAP, >= 2.90a)
     */
    vhub_writel(vhub->regs, DWC3_DCFG, 0x480800);

    /*
     * GUCTL: Global User Control
     *   REFCLKPER[31:22] = 41    (24MHz refclk period in ns)
     *   DTFT[8:0]        = 16    (device timeout: 16*256*8ns = 32us)
     */
    vhub_writel(vhub->regs, DWC3_GUCTL, 0xa400010);

    /*
     * GCTL: Global Control
     *   PWRDNSCALE[31:19] = 0x618
     *   BIT(16)           = U2RSTECN
     *   PRTCAPDIR[13:12]  = 2    (DEVICE)
     *   BIT(9)
     *   BIT(2)            = U2EXIT_LFPS
     */
    vhub_writel(vhub->regs, DWC3_GCTL, 0x30C12204);

    /*
     * DEVTEN: Device Event Enable
     *   BIT(16) = 1
     *   BIT(15) = 1
     *   BIT(14) = 1
     *   BIT(13) = 1
     *   BIT(12) = 1  (VNDRDEVTSTRCVEDEN)
     *   BIT(9)  = 1  (ERRTICERREN)
     *   BIT(8)  = 1
     *   BIT(6)  = 1  (U3L2L1SUSPEN)
     *   BIT(5)  = 1  (HIBERNATIONREQEVTEN)
     *   BIT(4)  = 1  (WKUPEVTEN)
     *   BIT(3)  = 1  (ULSTCNGEN)
     *   BIT(2)  = 1  (CONNECTDONEEN)
     *   BIT(1)  = 1  (USBRSTEN)
     *   BIT(0)  = 1  (DISCONNEVTEN)
     */
    vhub_writel(vhub->regs, DWC3_DEVTEN, 0x1F37F);

    dwc3_event_buffer_init(vhub);
    /* reset all endpoints */
    dwc3_dep_start_config(vhub, 0);

    return 0;
}

static ssize_t debug_cmd_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count);
static ssize_t debug_cmd_show(struct device *dev, struct device_attribute *attr, char *buf);
static DEVICE_ATTR_RW(debug_cmd);

static int ls_vhub_port_init(struct ls_vhub *vhub, u8 port_num)
{
    vhub->ports = devm_kzalloc(&vhub->pdev->dev, sizeof(*vhub->ports) * port_num, GFP_KERNEL);
    vhub->ports_num = port_num;

    for (int i = 0; i < port_num; i++) {
        ls_vhub_dev_init(vhub, i);
    }

    return 0;
}

static int ls_vhub_port_deinit(struct ls_vhub *vhub, u8 port_num)
{
    for (int i = 0; i < port_num; i++) {
        ls_vhub_dev_deinit(vhub, i);
    }

    return 0;
}

static int ls_vhub_endpoint0_init(struct ls_vhub *vhub)
{
    // ep0 setup
    ls_vhub_common_ep0_init(vhub);
    ls_vhub_self_ep0_init(vhub);

    return 0;
}

static int ls_vhub_probe(struct platform_device *pdev)
{
    struct ls_vhub *vhub;
    struct resource *res;
    int ret;
    struct resource dwc_res;

    vhub = devm_kzalloc(&pdev->dev, sizeof(*vhub), GFP_KERNEL);
    if (!vhub)
        return -ENOMEM;

    vhub->pdev = pdev;
    res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
    if (!res) {
        dev_err(&pdev->dev, "no MEM resource\n");
        return -ENODEV;
    }

    /* res 指向了一个位置，不能随便修改，这里做深拷贝 */
    dwc_res = *res;
    dwc_res.start += DWC3_GLOBALS_REGS_START;
    vhub->regs = devm_ioremap_resource(&pdev->dev, &dwc_res);
    if (IS_ERR(vhub->regs))
        return PTR_ERR(vhub->regs);
    dev_dbg(&pdev->dev, "vhub regs: phys=%pa size=0x%llx mapped=%px\n", &dwc_res.start, resource_size(&dwc_res), vhub->regs);

    platform_set_drvdata(pdev, vhub);
    /* init ep pool */
    vhub->ep_pool.eps = devm_kzalloc(&pdev->dev, sizeof(struct ls_vhub_ep) * 32, GFP_KERNEL);
    vhub->ep_pool.map_table = vhub->regs + VHUB_EP_MAP_REGS_START - DWC3_GLOBALS_REGS_START;
    vhub->ep_pool.map_table_num = 30;
    ls_vhub_ep_pool_init(vhub, 32);

    vhub->irq = platform_get_irq(pdev, 0);
    if (vhub->irq < 0) {
        dev_err(&pdev->dev, "failed to get irq\n");
        return vhub->irq;
    }

    INIT_KFIFO(vhub->fifo);
    init_waitqueue_head(&vhub->wq);
    spin_lock_init(&vhub->lock);
    /* thread create */
    vhub->thread = kthread_run(ls_vhub_evt_thread, vhub, "ls_vhub");
    /* irq install */
    ret = devm_request_irq(&pdev->dev, vhub->irq, ls_vhub_irq, 0, dev_name(&pdev->dev), vhub);
    /* controller init */
    ls_vhub_controller_init(vhub);
    /* vhub endpoint0 init */
    ls_vhub_endpoint0_init(vhub);
    /* init vhub port and alloc pair ep0 */
    ls_vhub_port_init(vhub, 5);
    /* vhub endpoint1 init */
    ls_vhub_endpoint1_init(vhub);
    /* sysfs init */
    device_create_file(&pdev->dev, &dev_attr_debug_cmd);
    dwc3_core_run(vhub);

    return ret;
}

static void ls_vhub_remove(struct platform_device *pdev)
{
    struct ls_vhub *vhub = platform_get_drvdata(pdev);
    device_remove_file(&pdev->dev, &dev_attr_debug_cmd);
    vhub_dbg_vhub(vhub, "remove start\n");

    if (hw_base)
        iounmap(hw_base);

    // 1. deinit port device
    ls_vhub_port_deinit(vhub, 5);
    // 2. stop service thread
    if (vhub->thread)
        kthread_stop(vhub->thread);
    // 3. stop dwc3 controller
    dwc3_core_stop(vhub);
    // 4. disable irq
    vhub_writel(vhub->regs, DWC3_DEVTEN, 0x00);
    // 5. release event buffer
    dwc3_event_buffer_deinit(vhub);
    // 6. release common ep0 dma buffer
    dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), vhub->common_ep0.out->trb, vhub->common_ep0.out->trb_dma);
    dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), vhub->common_ep0.in->trb, vhub->common_ep0.in->trb_dma);
    dma_free_coherent(&vhub->pdev->dev, vhub->common_ep0.data_len, vhub->common_ep0.data, vhub->common_ep0.data_dma);
    // 7. release vhub ep0 dma buffer
    dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), vhub->ep0.out->trb, vhub->ep0.out->trb_dma);
    dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), vhub->ep0.in->trb, vhub->ep0.in->trb_dma);
    dma_free_coherent(&vhub->pdev->dev, vhub->ep0.data_len, vhub->ep0.data, vhub->ep0.data_dma);
    dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb), vhub->epn.ep->trb, vhub->epn.ep->trb_dma);
    // 8. release vhub bounce dma buffer
    dma_free_coherent(&vhub->pdev->dev, 512, vhub->bounce, vhub->bounce_dma);
    // 9. release vhub ep1 dma buffer
    dma_free_coherent(&vhub->pdev->dev, vhub->epn.buf_len, vhub->epn.buf, vhub->epn.buf_dma);

    vhub_dbg_vhub(vhub, "remove end\n");
}

static const struct of_device_id ls_vhub_match_table[] = {
    { .compatible = "linkedsemi,ls-vhub", .data = NULL},
    { }
};

static struct platform_driver ls_vhub_driver = {
    .driver = {
        .name = "ls-vhub",
        .of_match_table = of_match_ptr(ls_vhub_match_table),
    },
    .probe = ls_vhub_probe,
    .remove_new = ls_vhub_remove,
};

static int __init ls_vhub_init(void)
{
    return platform_driver_register(&ls_vhub_driver);
}

static void __exit ls_vhub_exit(void)
{
    platform_driver_unregister(&ls_vhub_driver);
}

module_init(ls_vhub_init)
module_exit(ls_vhub_exit)

int ls_vhub_debug;
module_param_named(vhub_debug, ls_vhub_debug, int, 0644);
MODULE_PARM_DESC(vhub_debug, "Enable verbose ls-vhub logs (0=off, 1=on)");

MODULE_DEVICE_TABLE(of, ls_vhub_match_table);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zytang");
MODULE_DESCRIPTION("Linkedsemi vhub driver");

/* debug commands */
struct vusb_debug_cmd
{
    const char *name;
    int (*handler)(struct ls_vhub *hub, int argc, char **argv);
    const char *help;
};

static int cmd_event_buf(struct ls_vhub *hub, int argc, char **argv)
{
    /* check event buffer */
    struct event_buffer *evt = &hub->evt_buf;
    for (int i = 0; i < evt->length / sizeof(u32); i++) {
        u32 evt_val = ((u32 *)evt->buf)[i];
        dev_dbg(&hub->pdev->dev, "phy_addr = 0x%llx, evt_buf[%d] = 0x%08x\n", evt->dma + i * sizeof(u32), i, evt_val);
    }

    return 0;
}

static int cmd_attach_host(struct ls_vhub *hub, int argc, char **argv)
{
    /* check event buffer */
    u32 port = simple_strtol(argv[1], NULL, 0);
    unsigned long flags;

    dev_dbg(&hub->pdev->dev, "attach port = %d\n", port);
    ls_vhub_lock(hub, &flags);
    ls_vhub_attach(hub, port);
    ls_vhub_unlock(hub, &flags);

    return 0;
}

static int cmd_detach_host(struct ls_vhub *hub, int argc, char **argv)
{
    /* check event buffer */
    u32 port = simple_strtol(argv[1], NULL, 0);
    unsigned long flags;

    dev_dbg(&hub->pdev->dev, "detach port = %d\n", port);
    ls_vhub_lock(hub, &flags);
    ls_vhub_detach(hub, port);
    ls_vhub_unlock(hub, &flags);

    return 0;
}

static int ulpi_phy_read(struct ls_vhub *vhub, u8 reg_addr, u8 *val)
{
    u32 reg;
    int retries = 100;

    /* issue read: NEWREGREQ=1, REGWR=0, REGADDR=reg_addr */
    reg = DWC3_ULPI_PHYACC_NEWREGREQ |
          DWC3_ULPI_PHYACC_REGADDR(reg_addr);
    vhub_writel(vhub->regs, DWC3_GUSB2PHYACC_ULPI(0), reg);

    /* poll for completion */
    do {
        reg = vhub_readl(vhub->regs, DWC3_GUSB2PHYACC_ULPI(0));
        if (reg & DWC3_ULPI_PHYACC_VSTSDONE)
            break;
        udelay(1);
    } while (--retries);

    if (!retries) {
        dev_err(&vhub->pdev->dev, "ULPI PHY read timeout, reg=0x%02x\n", reg_addr);
        return -ETIMEDOUT;
    }

    *val = reg & 0xff;
    return 0;
}

static int ulpi_phy_write(struct ls_vhub *vhub, u8 reg_addr, u8 val)
{
    u32 reg;
    int retries = 100;

    reg = DWC3_ULPI_PHYACC_NEWREGREQ |
          DWC3_ULPI_PHYACC_REGWR |
          DWC3_ULPI_PHYACC_REGADDR(reg_addr) |
          DWC3_ULPI_PHYACC_REGDATA(val);
    vhub_writel(vhub->regs, DWC3_GUSB2PHYACC_ULPI(0), reg);

    do {
        reg = vhub_readl(vhub->regs, DWC3_GUSB2PHYACC_ULPI(0));
        if (reg & DWC3_ULPI_PHYACC_VSTSDONE)
            break;
        udelay(1);
    } while (--retries);

    if (!retries) {
        dev_err(&vhub->pdev->dev, "ULPI PHY write timeout, reg=0x%02x\n", reg_addr);
        return -ETIMEDOUT;
    }

    return 0;
}

static int cmd_ulpi_phy_reg(struct ls_vhub *hub, int argc, char **argv)
{
    u8 reg_addr, val;
    int ret;

    if (argc < 2) {
        /* dump key USB3320 registers */
        u8 vidl, vidh, pidl, pidh;
        u8 func_ctrl, iface_ctrl, otg_ctrl;
        u8 usb_intr, debug, usb_io;

        ulpi_phy_read(hub, 0x00, &vidl);       /* Vendor ID Low */
        ulpi_phy_read(hub, 0x01, &vidh);       /* Vendor ID High */
        ulpi_phy_read(hub, 0x02, &pidl);       /* Product ID Low */
        ulpi_phy_read(hub, 0x03, &pidh);       /* Product ID High */
        ulpi_phy_read(hub, 0x04, &func_ctrl);  /* Function Control */
        ulpi_phy_read(hub, 0x07, &iface_ctrl); /* Interface Control */
        ulpi_phy_read(hub, 0x0A, &otg_ctrl);   /* OTG Control */
        ulpi_phy_read(hub, 0x13, &usb_intr);   /* USB Interrupt Status */
        ulpi_phy_read(hub, 0x15, &debug);      /* Debug (Linestate) */
        ulpi_phy_read(hub, 0x39, &usb_io);     /* USB IO & Power Mgmt */

        dev_info(&hub->pdev->dev,
            "USB3320 regs:\n"
            "  VID Low            (0x00) = 0x%02x\n"
            "  VID High           (0x01) = 0x%02x\n"
            "  PID Low            (0x02) = 0x%02x\n"
            "  PID High           (0x03) = 0x%02x\n"
            "  Function Control   (0x04) = 0x%02x\n"
            "  Interface Control  (0x07) = 0x%02x\n"
            "  OTG Control        (0x0A) = 0x%02x\n"
            "  USB Intr Status    (0x13) = 0x%02x\n"
            "  Debug (Linestate)  (0x15) = 0x%02x\n"
            "  USB IO & Pwr Mgmt  (0x39) = 0x%02x\n",
            vidl, vidh, pidl, pidh,
            func_ctrl, iface_ctrl, otg_ctrl, usb_intr, debug, usb_io);
        return 0;
    }

    /* read or write specific register */
    ret = kstrtou8(argv[1], 0, &reg_addr);
    if (ret)
        return ret;

    if (argc >= 3) {
        ret = kstrtou8(argv[2], 0, &val);
        if (ret)
            return ret;
        ret = ulpi_phy_write(hub, reg_addr, val);
        dev_info(&hub->pdev->dev, "ULPI write reg 0x%02x = 0x%02x (%s)\n",
                 reg_addr, val, ret ? "FAIL" : "OK");
    } else {
        ret = ulpi_phy_read(hub, reg_addr, &val);
        dev_info(&hub->pdev->dev, "ULPI read  reg 0x%02x = 0x%02x (%s)\n",
                 reg_addr, val, ret ? "FAIL" : "OK");
    }

    return ret;
}

/* ep1 test data context — freed in completion callback */
struct ep1_test_ctx {
    struct ls_vhub *vhub;
    void *buf;
    dma_addr_t dma;
    size_t len;
    struct ls_vhub_req req;
};

static int finish = 0;

static void ep1_test_complete(struct usb_ep *ep, struct usb_request *request)
{
    struct ep1_test_ctx *ctx = request->context;

    vhub_dbg_vhub(ctx->vhub, "ep1_test: sent %d/%zu bytes, status = %d\n",
                  request->actual, ctx->len, request->status);

    dma_free_coherent(&ctx->vhub->pdev->dev, ctx->len, ctx->buf, ctx->dma);
    kfree(ctx);
    finish = 5;
}

/*
 * Inject test data via ep1 (interrupt IN endpoint) to the host.
 * Usage: ep1_test <bytes> [fill_byte]
 *   bytes    — number of bytes to send (1 ~ 65536)
 *   fill_byte — optional, fill pattern (0~255), default is incrementing 0,1,2,...
 */
static int cmd_ep1_test(struct ls_vhub *hub, int argc, char **argv)
{
    struct ep1_test_ctx *ctx;
    unsigned long size, fill = 0;
    bool inc_fill = true;
    unsigned long flags;
    int ret;

    if (argc < 2) {
        dev_err(&hub->pdev->dev, "usage: ep1_test <bytes> [fill_byte]\n");
        return -EINVAL;
    }

    ret = kstrtoul(argv[1], 0, &size);
    if (ret || size == 0 || size > 65536) {
        dev_err(&hub->pdev->dev, "ep1_test: invalid size %s (1~65536)\n", argv[1]);
        return -EINVAL;
    }

    if (argc >= 3) {
        ret = kstrtoul(argv[2], 0, &fill);
        if (ret || fill > 255) {
            dev_err(&hub->pdev->dev, "ep1_test: invalid fill byte %s\n", argv[2]);
            return -EINVAL;
        }
        inc_fill = false;
    }

    ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
    if (!ctx)
        return -ENOMEM;

    ctx->vhub = hub;
    ctx->len = size;
    ctx->buf = dma_alloc_coherent(&hub->pdev->dev, size, &ctx->dma, GFP_KERNEL);
    if (!ctx->buf) {
        dev_err(&hub->pdev->dev, "ep1_test: dma_alloc %zu bytes failed\n", size);
        kfree(ctx);
        return -ENOMEM;
    }

    /* fill buffer */
    if (inc_fill) {
        for (size_t i = 0; i < size; i++)
            ((u8 *)ctx->buf)[i] = (u8)(i & 0xff);
    } else {
        memset(ctx->buf, (u8)fill, size);
    }

    ctx->req.request.buf      = ctx->buf;
    ctx->req.request.length   = size;
    ctx->req.request.dma      = ctx->dma;
    ctx->req.request.actual   = 0;
    ctx->req.request.complete = ep1_test_complete;
    ctx->req.request.context  = ctx;
    ctx->req.dma_mapped       = false;
    ctx->req.internel       = true;
    ctx->req.dir = true;

    finish = 0;

    ls_vhub_lock(hub, &flags);
    ret = ls_vhub_epn_queue_req(hub->epn.ep, &ctx->req);
    ls_vhub_unlock(hub, &flags);

    while (finish <= 5)
    {
        struct ls_vhub_ep *ep = hub->epn.ep;
        u8 ep_num  = ep->number;                        /* 物理端点号 */
        u32 gsts       = vhub_readl(hub->regs, DWC3_GSTS);
        u32 buserr_lo  = vhub_readl(hub->regs, DWC3_GBUSERRADDRLO);
        u32 buserr_hi  = vhub_readl(hub->regs, DWC3_GBUSERRADDRHI);
        u32 dsts       = vhub_readl(hub->regs, DWC3_DSTS);
        u32 evt_cnt    = vhub_readl(hub->regs, DWC3_GEVNTCOUNT(0));
        u32 depcmd     = vhub_readl(hub->regs, DWC3_DEPCMD(ep_num));
        u32 trb0_size  = ep->trb->trb[0].size;
        u32 trb0_ctrl  = ep->trb->trb[0].ctrl;
        u32 trb1_ctrl  = ep->trb->trb[1].ctrl;
        u8  fifo_nr    = ep_num >> 1;                      /* TX FIFO 索引 */
        u32 mdwidth;   /* RAM 数据宽度 (bits), 来自 GHWPARAMS0[15:8] */
        u32 txfifo_depth;
        u32 txfifo_space;

        /* MDWIDTH: 一次读 GHWPARAMS0 即可 */
        mdwidth = (vhub_readl(hub->regs, DWC3_GHWPARAMS0) >> 8) & 0xff;

        /* GTXFIFOSIZ: 直接读 depth */
        txfifo_depth = vhub_readl(hub->regs, DWC3_GTXFIFOSIZ(fifo_nr)) & 0xffff;

        /* GDBGFIFOSPACE: NUM=FIFO编号, TYPE=0(TxFIFO), 先写后读 */
        vhub_writel(hub->regs, DWC3_GDBGFIFOSPACE,
                    DWC3_GDBGFIFOSPACE_NUM(fifo_nr) |
                    DWC3_GDBGFIFOSPACE_TYPE(0));
        txfifo_space = DWC3_GDBGFIFOSPACE_SPACE(vhub_readl(hub->regs, DWC3_GDBGFIFOSPACE));

        vhub_dbg_vhub(hub,
            "ep1_test: ep%d trb0[ctrl=0x%x size=%u] trb1[ctrl=0x%x] "
            "DSTS=0x%x GSTS=0x%x BusErr=%llx EvtCnt=0x%x TxFIFO%u=%u/%u mdwidth=%u DEPCMD=0x%x\n",
            ep_num,
            trb0_ctrl, trb0_size & DWC3_TRB_SIZE_MASK, trb1_ctrl,
            dsts, gsts, (u64)buserr_hi << 32 | buserr_lo,
            evt_cnt, fifo_nr, txfifo_space, txfifo_depth, mdwidth, depcmd);

        msleep(3000);
        finish++;
    }

    dev_info(&hub->pdev->dev, "ep1_test: queued %zu bytes, fill=%s\n",
             size, inc_fill ? "increment" : argv[2]);
    return ret;
}

/* Dump DWC3 controller info: bus_clk rate, TX FIFO, RAM clock */
static const char *usb_lnkst_name(u32 lnkst, u32 connectspd)
{
    if (connectspd == 4) { /* SuperSpeed */
        static const char * const ss_names[] = {
            [0] = "U0",      [1] = "U1",       [2] = "U2",
            [3] = "U3",      [4] = "SS_DIS",    [5] = "RX_DET",
            [6] = "SS_INACT",[7] = "POLL",      [8] = "RECOV",
            [9] = "HRESET",  [10] = "CMPLY",    [11] = "LPBK",
            [15] = "Resume/Reset"
        };
        if (lnkst < 16 && ss_names[lnkst])
            return ss_names[lnkst];
        return "Reserved";
    }
    /* HS/FS/LS */
    static const char * const hs_names[] = {
        [0] = "On",    [2] = "Sleep(L1)",  [3] = "Suspend(L2)",
        [4] = "Disconnected", [5] = "EarlySuspend",
        [14] = "Reset", [15] = "Resume"
    };
    if (lnkst < 16 && hs_names[lnkst])
        return hs_names[lnkst];
    return "Reserved";
}

/*
 * cmd_status — dump key controller / endpoint registers for debugging
 * USB Transaction Errors (COMP_USB_TRANSACTION_ERROR) from the device side.
 *
 * Covers: GSTS, DSTS, DCTL, DCFG, DEVTEN, GEVNTCOUNT0, DALEPENA, DGCMD,
 *         and DEPCMDn for every physical endpoint.
 */
static int cmd_status(struct ls_vhub *hub, int argc, char **argv)
{
    u32 gsts       = vhub_readl(hub->regs, DWC3_GSTS);
    u32 dsts       = vhub_readl(hub->regs, DWC3_DSTS);
    u32 dctl       = vhub_readl(hub->regs, DWC3_DCTL);
    u32 dcfg       = vhub_readl(hub->regs, DWC3_DCFG);
    u32 devten     = vhub_readl(hub->regs, DWC3_DEVTEN);
    u32 evtcnt0    = vhub_readl(hub->regs, DWC3_GEVNTCOUNT(0));
    u32 dalepena   = vhub_readl(hub->regs, DWC3_DALEPENA);
    u32 dgcmd      = vhub_readl(hub->regs, DWC3_DGCMD);
    u32 connectspd = dsts & 7;
    u32 lnkst      = (dsts >> 18) & 0xf;
    u32 soffn      = (dsts >> 3) & 0x3fff;
    u32 hwparams3  = vhub_readl(hub->regs, DWC3_GHWPARAMS3);
    int num_eps    = (hwparams3 >> 12) & 0x3f;

    dev_info(&hub->pdev->dev,
        "========== Controller Status ==========\n");

    /* ---- GSTS ---- */
    dev_info(&hub->pdev->dev,
        "[GSTS   0x%08x] BUSERRADDRVLD=%d  CSRTimeout=%d  DeviceIP=%d  HostIP=%d  CURMOD=%d(%s)\n",
        gsts,
        !!(gsts & BIT(4)),  !!(gsts & BIT(5)),
        !!(gsts & BIT(6)),  !!(gsts & BIT(7)),
        gsts & 3, (gsts & 3) == 0 ? "Device" : ((gsts & 3) == 1 ? "Host" : "?"));

    /* ---- DSTS ---- */
    dev_info(&hub->pdev->dev,
        "[DSTS   0x%08x] DCNRD=%d  COREIDLE=%d  DEVCTRLHLT=%d  RXFIFOEMPTY=%d  "
        "USBLnkSt=0x%x(%s)  SOFFN=0x%x(%u)  CONNECTSPD=%d(%s)\n",
        dsts,
        !!(dsts & BIT(29)), !!(dsts & BIT(23)), !!(dsts & BIT(22)), !!(dsts & BIT(17)),
        lnkst, usb_lnkst_name(lnkst, connectspd),
        soffn, soffn,
        connectspd,
        connectspd == 4 ? "SuperSpeed" :
        connectspd == 0 ? "HighSpeed" :
        connectspd == 1 ? "FullSpeed" : "?");

    /* ---- DCTL ---- */
    dev_info(&hub->pdev->dev,
        "[DCTL   0x%08x] RUN_STOP=%d  CSFTRST=%d  ULStChngReq=0x%x\n",
        dctl,
        !!(dctl & BIT(31)), !!(dctl & BIT(30)),
        (dctl >> 5) & 0xf);

    /* ---- DCFG ---- */
    dev_info(&hub->pdev->dev,
        "[DCFG   0x%08x] DevAddr=%u  DevSpd=%u  NumP=%u\n",
        dcfg,
        (dcfg >> 3) & 0x7f,  /* DevAddr */
        dcfg & 7,             /* DevSpd */
        (dcfg >> 17) & 0x1f); /* NumP */

    /* ---- DEVTEN ---- */
    dev_info(&hub->pdev->dev,
        "[DEVTEN 0x%08x] Disconn=%d  USBRst=%d  ConnectDone=%d  "
        "ULStChng=%d  WkUp=%d  HiberReq=%d  L1Susp=%d  "
        "Sof=%d  ErrticErr=%d  CmdCmplt=%d  EvntOverflow=%d  "
        "VndrDevTst=%d\n",
        devten,
        !!(devten & BIT(0)),  !!(devten & BIT(1)),  !!(devten & BIT(2)),
        !!(devten & BIT(3)),  !!(devten & BIT(4)),  !!(devten & BIT(5)),
        !!(devten & BIT(8)),  !!(devten & BIT(7)),
        !!(devten & BIT(9)),  !!(devten & BIT(10)),
        !!(devten & BIT(11)), !!(devten & BIT(12)));

    /* ---- GEVNTCOUNT0 ---- */
    dev_info(&hub->pdev->dev,
        "[EVTCNT0 0x%08x] count=%u  EVNT_HANDLER_BUSY=%d\n",
        evtcnt0, evtcnt0 >> 2, !!(evtcnt0 & BIT(31)));

    /* ---- DALEPENA ---- */
    dev_info(&hub->pdev->dev,
        "[DALEPENA 0x%08x] active_eps=0x%08x\n",
        dalepena, dalepena);

    /* ---- DGCMD ---- */
    dev_info(&hub->pdev->dev,
        "[DGCMD  0x%08x] CMDTYP=0x%x  CMDACT=%d  CMDIOC=%d  CMDSTATUS=0x%x\n",
        dgcmd,
        dgcmd & 0xff, !!(dgcmd & BIT(10)), !!(dgcmd & BIT(8)),
        (dgcmd >> 12) & 0xf);

    /* ---- DEPCMD for each physical endpoint ---- */
    dev_info(&hub->pdev->dev, "--- Per-Endpoint Status (%d phys eps) ---\n", num_eps);
    for (int n = 0; n < num_eps; n++) {
        u32 depcmd = vhub_readl(hub->regs, DWC3_DEPCMD(n));
        u32 cmdtyp     = depcmd & 0xf;
        u32 cmdact     = !!(depcmd & BIT(10));
        u32 cmdioc     = !!(depcmd & BIT(8));
        u32 cmdstatus  = (depcmd >> 12) & 0xf;
        u32 hi_pri_frm = !!(depcmd & BIT(11));

        /* only print endpoints with cmdact set or non-zero fields */
        if (cmdact || cmdstatus || cmdtyp)
            dev_info(&hub->pdev->dev,
                "  DEPCMD[%2d] 0x%08x: CMDTYP=0x%x CMDACT=%d "
                "CMDIOC=%d HiPri/ForceRM=%d CMDSTATUS=0x%x%s\n",
                n, depcmd, cmdtyp, cmdact, cmdioc, hi_pri_frm,
                cmdstatus,
                cmdstatus == 0 ? "(OK)" :
                cmdstatus == 1 ? "(CmdErr)" :
                cmdstatus == 2 ? "(NoResource)" : "");
    }

    dev_info(&hub->pdev->dev,
        "==========================================\n");

    return 0;
}

static int cmd_controller_info(struct ls_vhub *hub, int argc, char **argv)
{
    unsigned long clk_rate = hub->clk ? clk_get_rate(hub->clk) : 0;

    dev_info(&hub->pdev->dev,
        "=== DWC3 Controller Info ===\n"
        "  bus_clk (vhub-clk) = %lu Hz (%lu.%03lu MHz)\n"
        "  EN_PWROPT          = 0 (no clock gating)\n",
        clk_rate, clk_rate / 1000000, (clk_rate / 1000) % 1000);

    /* Dump key GCTL clock fields */
    u32 gctl = vhub_readl(hub->regs, DWC3_GCTL);
    dev_info(&hub->pdev->dev,
        "  GCTL          = 0x%08x\n"
        "    DSBLCLKGTNG  = %d\n"
        "    RAMCLKSEL    = %d (%s)\n"
        "    PWRDNSCALE   = 0x%x\n",
        gctl,
        gctl & 1,
        (gctl >> 6) & 3,
        ((gctl >> 6) & 3) == 0 ? "bus_clk" :
        ((gctl >> 6) & 3) == 1 ? "pipe_clk" :
        ((gctl >> 6) & 3) == 2 ? "pipe/2" : "mac2_clk",
        (gctl >> 19) & 0x1fff);

    /* Dump TX FIFO sizes — device mode: one per IN endpoint, 16 total */
    u32 mdwidth = (vhub_readl(hub->regs, DWC3_GHWPARAMS0) >> 8) & 0xff;
    dev_info(&hub->pdev->dev,
        "  MDWIDTH = %u bits (%u bytes/word)\n", mdwidth, mdwidth / 8);
    for (int i = 0; i < 16; i++) {
        u32 txfifo = vhub_readl(hub->regs, 0xc300 + i * 4);
        u32 depth = txfifo & 0xffff;
        dev_info(&hub->pdev->dev,
            "  GTXFIFOSIZ[%2d] = 0x%08x (addr=0x%04x, depth=%u words = %u bytes)\n",
            i, txfifo, (txfifo >> 16) & 0xffff, depth, depth * (mdwidth / 8));
    }

    /* Dump HW params */
    u32 hw0 = vhub_readl(hub->regs, DWC3_GHWPARAMS0);
    u32 hw1 = vhub_readl(hub->regs, DWC3_GHWPARAMS1);
    dev_info(&hub->pdev->dev,
        "  GHWPARAMS0 = 0x%08x\n"
        "  GHWPARAMS1 = 0x%08x\n",
        hw0, hw1);

    return 0;
}

/* Dump all TX FIFO and RX FIFO space usage via GDBGFIFOSPACE */
static int cmd_fifo_space(struct ls_vhub *hub, int argc, char **argv)
{
    u32 mdwidth = (vhub_readl(hub->regs, DWC3_GHWPARAMS0) >> 8) & 0xff;
    u32 word_bytes = mdwidth / 8;
    u32 hwparams3 = vhub_readl(hub->regs, DWC3_GHWPARAMS3);

    /* GHWPARAMS3: NUM_EPS[17:12] = total physical endpoints */
    int num_eps = (hwparams3 >> 12) & 0x3f;

    dev_info(&hub->pdev->dev, "=== FIFO Space (MDWIDTH=%u bits, %u B/word, %d phys eps, "
             "TX RAM depth=%d) ===\n",
             mdwidth, word_bytes, num_eps,
             ls_vhub_txfifo_ram_depth(hub));

    /* TX FIFO: query by FIFO number (not physical endpoint number),
     * because GDBGFIFOSPACE TYPE=0 maps NUM directly to TxFIFO[NUM].
     */
    dev_info(&hub->pdev->dev, "--- TX FIFO ---\n");
    for (int ep = 1; ep < num_eps; ep += 2) {
        u8 fifo_nr = ep >> 1;
        u32 txfifosiz = vhub_readl(hub->regs, DWC3_GTXFIFOSIZ(fifo_nr));
        u32 depth = txfifosiz & 0xffff;

        if (depth == 0)
            continue;

        vhub_writel(hub->regs, DWC3_GDBGFIFOSPACE,
                    DWC3_GDBGFIFOSPACE_NUM(fifo_nr) |     /* NUM = FIFO number */
                    DWC3_GDBGFIFOSPACE_TYPE(0));           /* 0 = TxFIFO */
        u32 space = DWC3_GDBGFIFOSPACE_SPACE(
                    vhub_readl(hub->regs, DWC3_GDBGFIFOSPACE));

        dev_info(&hub->pdev->dev,
            "  ep%-2d → TxFIFO%-2u: %4u/%4u words (%5u/%5u bytes)%s\n",
            ep, fifo_nr, space, depth,
            space * word_bytes, depth * word_bytes,
            space == depth ? " [empty]" : "");
    }

    /* RX FIFO: shared, query via FIFO 0 (single RXFIFO in device mode) */
    dev_info(&hub->pdev->dev, "--- RX FIFO (shared) ---\n");
    {
        u32 rxfifosiz = vhub_readl(hub->regs, DWC3_GRXFIFOSIZ(0));
        u32 rx_depth = rxfifosiz & 0xffff;

        vhub_writel(hub->regs, DWC3_GDBGFIFOSPACE,
                    DWC3_GDBGFIFOSPACE_NUM(0) |
                    DWC3_GDBGFIFOSPACE_TYPE(1));           /* 1 = RxFIFO */
        u32 rx_space = DWC3_GDBGFIFOSPACE_SPACE(
                       vhub_readl(hub->regs, DWC3_GDBGFIFOSPACE));

        dev_info(&hub->pdev->dev,
            "  shared RxFIFO:   %4u/%4u words (%5u/%5u bytes)%s\n",
            rx_space, rx_depth,
            rx_space * word_bytes, rx_depth * word_bytes,
            rx_space == rx_depth ? " [empty]" : "");
    }

    return 0;
}

// TODO: 添加一个 trace 机制，用于跟踪驱动路径
static struct vusb_debug_cmd debug_cmds[] = {
    {"event_buf",    cmd_event_buf,    "event_buf" },
    {"attach",       cmd_attach_host,  "attach <port>" },
    {"detach",       cmd_detach_host,  "detach <port>" },
    {"ulpi_phy_reg", cmd_ulpi_phy_reg, "ulpi_phy_reg [addr] [val]"},
    {"ep1_test",     cmd_ep1_test,     "ep1_test <bytes> [fill_byte]"},
    {"fifo",         cmd_fifo_space,     "fifo — dump all TX/RX FIFO space via GDBGFIFOSPACE"},
    {"info",         cmd_controller_info, "info — dump controller clock/FIFO info"},
    {"status",       cmd_status,         "status — dump GSTS/DSTS/DCTL/DCFG/DEVTEN/EVTCNT/DALEPENA/DGCMD/DEPCMD for debugging"},
};

static int run_debug_cmd(struct ls_vhub *vhub, char *buf)
{
    char *argv[8];
    int argc = 0;
    char *token;
    int i;

    while ((token = strsep(&buf, " \n")) != NULL) {
        if (*token == '\0')
            continue;

        argv[argc++] = token;

        if (argc >= ARRAY_SIZE(argv))
            break;
    }

    if (argc == 0)
        return -EINVAL;

    for (i = 0; i < ARRAY_SIZE(debug_cmds); i++) {
        if (!strcmp(argv[0], debug_cmds[i].name))
            return debug_cmds[i].handler(vhub, argc, argv);
    }

    dev_warn(&vhub->pdev->dev, "unknown cmd: %s\n", argv[0]);
    return -EINVAL;
}

static ssize_t debug_cmd_store(struct device *dev,
                               struct device_attribute *attr,
                               const char *buf,
                               size_t count)
{
    struct ls_vhub *vhub = dev_get_drvdata(dev);
    char kbuf[128];

    strncpy(kbuf, buf, sizeof(kbuf));
    kbuf[sizeof(kbuf) - 1] = '\0';

    run_debug_cmd(vhub, kbuf);

    return count;
}

static ssize_t debug_cmd_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    int i;
    int len = 0;

    for (i = 0; i < ARRAY_SIZE(debug_cmds); i++)
        len += sprintf(buf + len, "%s : %s\n",
                       debug_cmds[i].name,
                       debug_cmds[i].help);

    return len;
}
