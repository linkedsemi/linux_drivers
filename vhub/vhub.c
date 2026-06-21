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
    .bDescLength    = 9,
    .bDescriptorType    = 0x29,
    .bNbrPorts  = 5,  // 多少个 port，这里决定了 host 下发多少次 port set/get feat
    .wHubCharacteristics    = 0xe0, /* 所有端口 统一供电、统一过流保护, 是 High-Speed Hub，TT think time 为 32 FS bit, 支持端口 LED 指示灯, 不是 compound device */
    .bPwrOn2PwrGood = 0x32,
    .bHubContrCurrent   = 64,
    .u.hs.DeviceRemovable[0]    = 0, 
    .u.hs.DeviceRemovable[1]    = 0xff,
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

// 封装一些对底层寄存器操作的函数
static int dwc3_ep_config(struct ls_vhub *vhub, u8 ep_number, const struct usb_endpoint_descriptor *desc, u8 config_action)
{
    // 奇数为 IN 端点，偶数为 OUT 端点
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
        ret = dwc3_dep_config(vhub, ep_number, &cmd_param);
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
        ret = dwc3_dep_config(vhub, ep_number, &cmd_param);
    }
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

/*
 * Set resource_index=0 to reset all endpoints' resources allocation. Do this as
 * part of the power-on/soft-reset initialization.
 *
 * Set resource_index=2 to reset only non-control endpoints' resources. Do this
 * on receiving the SET_CONFIGURATION request or hibernation resume.
*/
static int dwc3_dep_start_config(struct ls_vhub *vhub, u8 XferRscIdx)
{
    u32 cmd = DWC3_DEPCMD_DEPSTARTCFG | DWC3_DEPCMD_CMDACT |
                   DWC3_DEPCMD_PARAM(XferRscIdx);
    struct dep_command_param param = {0};

    return dwc3_dep_command(vhub, 0, &cmd, &param);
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

static int ls_vhub_ep_dep_set_stall(struct ls_vhub_ep *ep)
{
    u32 cmd = DWC3_DEPCMD_SETSTALL | DWC3_DEPCMD_CMDACT;
    struct dep_command_param param = {0};

    return dwc3_dep_command(ep->vhub, ep->number, &cmd, &param);
}

static int ls_vhub_ep_dep_clear_stall(struct ls_vhub_ep *ep)
{
    u32 cmd = DWC3_DEPCMD_CLEARSTALL | DWC3_DEPCMD_CMDACT;
    struct dep_command_param param = {0};

    return dwc3_dep_command(ep->vhub, ep->number, &cmd, &param);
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
    int ret = -1;
    const struct usb_endpoint_descriptor *desc = ep->endpoint.desc;
    dev_dbg(&vhub->pdev->dev, "Enabling endpoint %d, max packet size: %d, type = %d, bInterval = %d\n", ep->number, le16_to_cpu(desc->wMaxPacketSize), usb_endpoint_type(desc), desc->bInterval);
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
        dev_dbg(&vhub->pdev->dev, "dwc3 unexpected USB2 speed: 0x%x\n", speed);
    else
        dev_dbg(&vhub->pdev->dev, "dwc3 connected at high-speed\n");

    vhub->common_ep0.out->endpoint.maxpacket = 64;
    vhub->common_ep0.in->endpoint.maxpacket = 64;
}

static void dwc3_dev_event_link_status(struct ls_vhub *vhub, const union evt_buf *evt)
{
    u8 link_state = evt->devt.evt_info & DWC3_LINK_STATE_MASK;

    switch (link_state) {
    case DWC3_LINK_STATE_U0:
        dev_dbg(&vhub->pdev->dev, "dwc3 link state: U0/ON\n");
        break;
    case DWC3_LINK_STATE_U1:
        dev_dbg(&vhub->pdev->dev, "dwc3 link state: U1\n");
        break;
    case DWC3_LINK_STATE_U2:
        dev_dbg(&vhub->pdev->dev, "dwc3 link state: U2/SLEEP\n");
        break;
    case DWC3_LINK_STATE_U3:
        dev_dbg(&vhub->pdev->dev, "dwc3 link state: U3/SUSPEND\n");
        break;
    case DWC3_LINK_STATE_RESET:
        dev_dbg(&vhub->pdev->dev, "dwc3 link state: RESET\n");
        break;
    case DWC3_LINK_STATE_RESUME:
        dev_dbg(&vhub->pdev->dev, "dwc3 link state: RESUME\n");
        break;
    default:
        dev_dbg(&vhub->pdev->dev, "dwc3 link state: 0x%x\n", link_state);
        break;
    }
}

static void dwc3_dev_event(struct ls_vhub *vhub, const union evt_buf *evt)
{
    switch (evt->devt.dev_evt_type) {
    case DWC3_DEVICE_EVENT_DISCONNECT:
        vhub->address = 0;
        vhub->addr0_dev = NULL;
        vhub->suspended = false;
        ls_vhub_disconnect_ports(vhub);
        ls_vhub_reset_addressed_eps(vhub);
        ls_vhub_restart_common_ep0(vhub);
        break;
    case DWC3_DEVICE_EVENT_RESET:
        dwc3_dev_event_reset(vhub);
        break;
    case DWC3_DEVICE_EVENT_CONNECT_DONE:
        dwc3_dev_event_connect_done(vhub);
        break;
    case DWC3_DEVICE_EVENT_LINK_STATUS_CHANGE:
        dwc3_dev_event_link_status(vhub, evt);
        if ((evt->devt.evt_info & DWC3_LINK_STATE_MASK) == DWC3_LINK_STATE_U3)
            ls_vhub_suspend_ports(vhub);
        else if ((evt->devt.evt_info & DWC3_LINK_STATE_MASK) == DWC3_LINK_STATE_U0 ||
                 (evt->devt.evt_info & DWC3_LINK_STATE_MASK) == DWC3_LINK_STATE_RESUME)
            ls_vhub_resume_ports(vhub);
        break;
    case DWC3_DEVICE_EVENT_WAKEUP:
        ls_vhub_resume_ports(vhub);
        break;
    case DWC3_DEVICE_EVENT_HIBER_REQ:
        dev_dbg(&vhub->pdev->dev, "dwc3 dev event: hibernation request\n");
        break;
    case DWC3_DEVICE_EVENT_SUSPEND:
        dev_dbg(&vhub->pdev->dev, "dwc3 dev event: suspend\n");
        if ((evt->devt.evt_info & DWC3_LINK_STATE_MASK) == DWC3_LINK_STATE_U3)
            ls_vhub_suspend_ports(vhub);
        break;
    case DWC3_DEVICE_EVENT_SOF:
        break;
    case DWC3_DEVICE_EVENT_ERRATIC_ERROR:
        dev_dbg(&vhub->pdev->dev, "dwc3 dev event: erratic error\n");
        break;
    case DWC3_DEVICE_EVENT_CMD_CMPL:
        dev_dbg(&vhub->pdev->dev, "dwc3 dev event: command complete\n");
        break;
    case DWC3_DEVICE_EVENT_OVERFLOW:
        dev_dbg(&vhub->pdev->dev, "dwc3 dev event: overflow\n");
        break;
    default:
        dev_dbg(&vhub->pdev->dev, "dwc3 dev event: unknown type %u info 0x%x\n",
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
    /* internel req, do nothing */
}

static int ls_vhub_notify_port_change(struct ls_vhub *vhub, u8 port)
{
    /* notify usb host */
    struct ls_vhub_ep *ep = vhub->epn.ep;
    struct ls_vhub_req *req = &vhub->epn.req;

    // bit map, bit0 is reserved, bit1 for port1, bit2 for port2, ...
    u8 value = 1 << (port + 1);
    memcpy(vhub->epn.buf, &value, 1);

    dev_dbg(&vhub->pdev->dev, "notify port change: port = %d, value = 0x%x\n", port, value);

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
    dev_dbg(&vhub->pdev->dev, "%s hub feature\n", is_set ? "set" : "clr");
    return 0;
}

static int ls_vhub_get_desc(struct ls_vhub *vhub, u8 type, u16 wLength)
{
    void *desc = NULL;
    u32 desc_len = 0;

    switch (type) {
    case USB_DT_DEVICE:
        dev_dbg(&vhub->pdev->dev, "USB_DT_DEVICE\n");
        desc = &device_desc;
        desc_len = sizeof(device_desc);
        break;
    case USB_DT_CONFIG:
    case USB_DT_OTHER_SPEED_CONFIG:
        dev_dbg(&vhub->pdev->dev, "USB_DT_CONFIG\n");
        desc = &hub_cfg_desc;
        desc_len = sizeof(hub_cfg_desc);
        break;
    case USB_DT_HUB:
        dev_dbg(&vhub->pdev->dev, "USB_DT_HUB\n");
        desc = &hub_desc;
        desc_len = sizeof(hub_desc);
        break;
    case USB_DT_DEVICE_QUALIFIER:
        dev_dbg(&vhub->pdev->dev, "USB_DT_DEVICE_QUALIFIER\n");
        desc = &vhub_dev_qualifier;
        desc_len = sizeof (vhub_dev_qualifier);
        break;
    default:
        dev_dbg(&vhub->pdev->dev, "unknown descriptor type\n");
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
                ls_vhub_ep0_replay(vhub, &cfg, len);
                return 0;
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
            return -1; // stall
        case USB_REQ_GET_INTERFACE:
            return -1;
        case USB_REQ_SET_INTERFACE:
            if (wValue || wIndex)
                return -1;
            return -1;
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
        case USB_REQ_CLEAR_FEATURE:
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
                return -1;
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
        return -1;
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
    return -1;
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
    dev_dbg(&vhub->pdev->dev, "%s: bRequestType %02x, bRequest %02x, wValue %04x, wIndex %04x, wLength %04x\n",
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
        return -1;
    }

    return 0;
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
            dev_dbg(&vhub->pdev->dev, "event = 0x%x\n", event);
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

    /* 8bytes */
    buf = dma_alloc_coherent(&vhub->pdev->dev, 8, &buf_dma, GFP_KERNEL);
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
    vhub->epn.buf_len = 8;
    vhub->epn.req.internel = true;
    vhub->epn.req.dir = true;

    return 0;
}

void ls_vhub_ep_map(struct ls_vhub_ep *ep)
{
    union ls_vhub_ep_map ep_map = {0};
    ep_map.dev_addr = ep->dev ? ep->dev->address : ep->vhub->address;
    ep_map.ep_num = usb_endpoint_num(ep->endpoint.desc);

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
        ls_vhub_ep_dep_clear_stall(ep);

    u32 reg = vhub_readl(vhub->regs, DWC3_DALEPENA);
    reg &= ~DWC3_DALEPENA_EP(ep->number);
    vhub_writel(vhub->regs, DWC3_DALEPENA, reg);
    ep->enabled = 0;

    return 0;
}

static void ls_vhub_epn_trb_free_all(struct ls_vhub *vhub)
{
    for (int i = 2; i < vhub->ep_pool.ep_num; i++) {
        struct ls_vhub_ep *ep = &vhub->ep_pool.eps[i];

        if (ep->ctrl || !ep->trb)
            continue;

        dma_free_coherent(&vhub->pdev->dev, sizeof(struct ls_vhub_ep_trb),
                          ep->trb, ep->trb_dma);
        ep->trb = NULL;
        ep->trb_dma = 0;
    }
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

static void ls_vhub_ep_remove_req(struct ls_vhub_ep *ep, int status)
{
    while (!list_empty(&ep->req_list)) {
        struct ls_vhub_req *req = next_request(&ep->req_list);
        ls_vhub_ep_gadget_giveback(ep, req, status);
    }
}

int ls_vhub_ep_set_halt(struct ls_vhub_ep *ep, u8 set)
{
    int ret = 0;

    if (set) {
        if (!list_empty(&ep->req_list))
            return -EAGAIN;

        ret = ls_vhub_ep_dep_set_stall(ep);
        if (ret) {
            dev_err(&ep->vhub->pdev->dev, "failed to set STALL on %s\n", ep->name);
            return ret;
        }
        ep->stall = 1;
    } else {
        if (ep->number <= 1) {
            ep->stall = 0;
            ep->wedge = 0;
            return 0;
        }

        ls_vhub_ep_stop_transfer(ep);
        ls_vhub_ep_remove_req(ep, -EPIPE);
        ret = ls_vhub_ep_dep_clear_stall(ep);
        if (!ret) {
            ep->stall = 0;
            ep->wedge = 0;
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
    // vhub_writel(vhub->regs, DWC3_GUSB2PHYCFG(0), 0x40003817);

    /*
        *(volatile u32 *)0x9600000c |= BIT(2);
        *(volatile u32 *)0x96000000=0xf5;
        *(volatile u32 *)0x96000004=0x301;
    
    */
    vhub_writel(vhub->regs, DWC3_GUSB2PHYCFG(0), 0x40002407);

    return 0;
}

static int ls_vhub_controller_init(struct ls_vhub *vhub)
{
    /* setup usb phy */
    dwc3_phy_setup(vhub);

    dwc3_hwparams_cache(vhub);
    /* soft reset */
    dwc3_core_soft_reset(vhub);
    /* init dwc3 phy reg */
    dwc3_phy_init(vhub);

    vhub_writel(vhub->regs, DWC3_DCFG, 0x480800);
    vhub_writel(vhub->regs, DWC3_GUCTL, 0xa400010);
    vhub_writel(vhub->regs, DWC3_GCTL, 0x30C12204);
    vhub_writel(vhub->regs, DWC3_DEVTEN, 0x1f);

    dwc3_event_buffer_init(vhub);
    // reset all endpoints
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
    ls_vhub_ep_pool_init(&vhub->ep_pool, 32);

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
    dev_dbg(&vhub->pdev->dev, "ls_vhub_remove start!!\n");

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
    // 8. release vhub bounce dma buffer
    dma_free_coherent(&vhub->pdev->dev, 512, vhub->bounce, vhub->bounce_dma);
    // 9. release vhub ep1 dma buffer
    dma_free_coherent(&vhub->pdev->dev, vhub->epn.buf_len, vhub->epn.buf, vhub->epn.buf_dma);
    ls_vhub_epn_trb_free_all(vhub);

    dev_dbg(&vhub->pdev->dev, "ls_vhub_remove end!!\n");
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

static struct vusb_debug_cmd debug_cmds[] = {
    {"event_buf", cmd_event_buf, "event_buf" },
    {"attach", cmd_attach_host, "attach <port>" },
    {"detach", cmd_detach_host, "detach <port>" }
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
