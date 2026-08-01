#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/device.h>
#include <linux/usb.h>
#include <linux/usb/hcd.h>
#include <linux/dma-mapping.h>
#include "ls_pcie_vusb.h"
#include "vhub.h"
#include "ep.h"

static struct usb_device_descriptor device_desc = {
    .bLength = sizeof(device_desc),
    .bDescriptorType = USB_DT_DEVICE,
    .bcdUSB =  cpu_to_le16(0x0200),
    .bDeviceClass = 0x9, // hub class
    .bDeviceSubClass = 0,
    .bDeviceProtocol = 1, // Hi-speed hub with single TT
    .bMaxPacketSize0 = 0x40, // ep0 max size
    .idVendor = 0x2fe3, // zephyr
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
        .bInterval = 0xc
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

static uint8_t vhub_str0[] = { 4, USB_DT_STRING, 0x09, 0x04 };
static uint8_t vhub_str1[] = { 24, USB_DT_STRING,
    0x76, 0x00, 0x69, 0x00,
    0x72, 0x00, 0x74, 0x00,
    0x75, 0x00, 0x61, 0x00,
    0x6C, 0x00,
    0x20, 0x00,
    0x68, 0x00, 0x75, 0x00,
    0x62, 0x00
};

static int ls_pcie_vhub_ep_send(struct ls_pcie_vhub_ep *ep, uint8_t ep_num, void *data, size_t length, bool stall)
{
    struct ls_pcie_vusb_ep_req *req = &ep->ep_req;

    if (!ep)
        return -EINVAL;

    if (length > ep->buf_len)
        return -EMSGSIZE;

    if (data) {
        memcpy(ep->buf, data, length);
        req->data = ep->buf;
        req->data_dma = ep->buf_dma;
    } else {
        req->data = NULL;
        req->data_dma = 0;
    }

    req->len = length;
    req->ep = ep_num;
    req->addr = ep->vhub->dev.addr;
    req->vusb = ep->vhub->dev.vusb;
    req->stall = stall;
    req->complete = NULL;

    return ls_pcie_vusb_req_submit(req);
}

static int ls_pcie_vhub_ep0_submit(struct ls_pcie_vhub *vhub, void *data, size_t len, bool stall)
{
    return ls_pcie_vhub_ep_send(&vhub->ep0, 0x80, data, len, stall);
}

static int ls_pcie_vhub_notify_port_change(struct ls_pcie_vhub *vhub, uint8_t port)
{
    struct ls_pcie_vhub_ep *ep1 = &vhub->ep1;
    uint8_t notify_value = 1 << (port + 1); // bit map, bit0 is reserved, bit1 for port1, bit2 for port2, ...
    ls_pcie_vhub_ep_send(ep1, 0x81, &notify_value, 1, 0);

    return 0;
}

enum vhub_port_action {
    VHUB_PORT_RESET_BEGIN,
    VHUB_PORT_RESET_DONE_HS,
    VHUB_PORT_ENABLE,
    VHUB_PORT_DISABLE,
    VHUB_PORT_SUSPEND,
    VHUB_PORT_RESUME,
    VHUB_PORT_ATTACH,
    VHUB_PORT_DETACH,
};

static void ls_pcie_vhub_port_set( struct ls_pcie_vhub *vhub, uint8_t port, enum vhub_port_action action)
{
    struct ls_pcie_vhub_port *p = &vhub->ports[port];
    uint16_t old_status = p->portsc.status;
    uint16_t clr = 0, set = 0;
    bool change = false;

    switch (action) {
    case VHUB_PORT_RESET_BEGIN:
        clr = USB_PORT_STAT_ENABLE | USB_PORT_STAT_SUSPEND;
        set = USB_PORT_STAT_RESET;
        change = false;
        break;
    case VHUB_PORT_RESET_DONE_HS:
        clr = USB_PORT_STAT_RESET;
        set = USB_PORT_STAT_ENABLE | USB_PORT_STAT_HIGH_SPEED;
        change = true;
        break;
    case VHUB_PORT_ENABLE:
        set = USB_PORT_STAT_ENABLE;
        change = true;
        break;
    case VHUB_PORT_DISABLE:
        clr = USB_PORT_STAT_ENABLE;
        change = true;
        break;
    case VHUB_PORT_SUSPEND:
        set = USB_PORT_STAT_SUSPEND;
        change = true;
        break;
    case VHUB_PORT_RESUME:
        clr = USB_PORT_STAT_SUSPEND;
        change = true;
        break;
    case VHUB_PORT_ATTACH:
        set = USB_PORT_STAT_CONNECTION;
        change = true;
        break;
    case VHUB_PORT_DETACH:
        clr = USB_PORT_STAT_CONNECTION | USB_PORT_STAT_ENABLE;
        change = true;
        break;
    }

    p->portsc.status = (old_status & ~clr) | set;

    if (!change)
        return;

    uint16_t chg = p->portsc.status ^ old_status;
    chg &= USB_PORT_STAT_C_CONNECTION |
           USB_PORT_STAT_C_ENABLE |
           USB_PORT_STAT_C_SUSPEND |
           USB_PORT_STAT_C_OVERCURRENT |
           USB_PORT_STAT_C_RESET |
           USB_PORT_STAT_C_L1;

    if (p->portsc.status & USB_PORT_STAT_ENABLE)
        chg &= ~USB_PORT_STAT_C_ENABLE;

    p->portsc.change = chg;

    printk("port(%d): status = 0x%x changed = 0x%x\n", port, p->portsc.status, chg);

    if (chg) {
        printk("notify port change!!\n");
        ls_pcie_vhub_notify_port_change(vhub, port);
    }
}

int ls_pcie_vhub_detach(struct ls_pcie_vhub *vhub, uint8_t port_idx)
{
    if (!vhub || port_idx >= vhub->ports_num)
        return -EINVAL;

    /* setup_dev is only valid for default-address control flow. */
    if (vhub->setup_dev == &vhub->ports[port_idx].dev)
        vhub->setup_dev = NULL;

    ls_pcie_vhub_port_set(vhub, port_idx, VHUB_PORT_DETACH);
    return 0;
}

int ls_pcie_vhub_attach(struct ls_pcie_vhub *vhub, uint8_t port_idx)
{
    if (!vhub || port_idx >= vhub->ports_num)
        return -EINVAL;

    printk("ls_pcie_vhub_attach: port_idx = %d, ep0.buf = %p\n", port_idx, vhub->ep0.buf);
    ls_pcie_vhub_port_set(vhub, port_idx, VHUB_PORT_ATTACH);
    return 0;
}

static int ls_pcie_vhub_dev_status(struct ls_pcie_vhub *vhub, uint16_t wLength)
{
    return ls_pcie_vhub_ep0_submit(vhub, &vhub->status, MIN_T(uint16_t, wLength, 2), false);
}

static int ls_pcie_vhub_feature(struct ls_pcie_vhub *vhub, uint16_t wIndex, uint16_t wValue, bool is_set)
{
    /**/
    printk("%s hub feature\n", is_set ? "set" : "clr");
    return 0;
}

static int ls_pcie_vhub_stall(struct ls_pcie_vhub *vhub)
{
    printk("ls_pcie_vhub_stall\n");
    return ls_pcie_vhub_ep0_submit(vhub, NULL, 0, true);
}

static int ls_pcie_vhub_get_desc(struct ls_pcie_vhub *vhub,
                                    uint8_t type,
                                    uint16_t wLength)
{
    void *desc = NULL;
    uint32_t desc_len = 0;
    bool stall = 0;

    switch (type) {
    case USB_DT_DEVICE:
        printk("USB_DT_DEVICE\n");
        desc = &device_desc;
        desc_len = sizeof(device_desc);
        break;

    case USB_DT_CONFIG:
    case USB_DT_OTHER_SPEED_CONFIG:
        printk("USB_DT_CONFIG\n");
        desc = &hub_cfg_desc;
        desc_len = sizeof(hub_cfg_desc);
        break;

    case USB_DT_HUB:
        printk("USB_DT_HUB\n");
        desc = &hub_desc;
        desc_len = sizeof(hub_desc);
        break;

    case USB_DT_DEVICE_QUALIFIER:
        printk("USB_DT_DEVICE_QUALIFIER\n");
        desc = &vhub_dev_qualifier;
        desc_len = sizeof (vhub_dev_qualifier);
        break;
    default:
        desc = NULL;
        desc_len = 0;
        stall = 1;
        break;
    }

    return ls_pcie_vhub_ep_send(&vhub->ep0, 0x80, desc, MIN(wLength, desc_len), stall);
}

static int ls_pcie_vhub_get_string(struct ls_pcie_vhub *vhub, uint8_t index, uint16_t wLength)
{
    uint8_t *str_desc = NULL;
    uint16_t len = 0;
    bool stall = false;

    if (index == 0 || index == 1) {
        str_desc = index ? vhub_str1 : vhub_str0;
        len = MIN(wLength, str_desc[0]);
    } else {
        printk("get string(%d) stall\n", index);
        stall = true;
    }

    return ls_pcie_vhub_ep_send(&vhub->ep0, 0x80, str_desc, len, stall);
}

static int ls_pcie_vhub_std_req(struct ls_pcie_vhub *vhub, struct usb_ctrlrequest *setup)
{
    uint8_t type = setup->bRequestType;
    uint8_t req = setup->bRequest;
    uint16_t wValue  = le16_to_cpu(setup->wValue);
    uint16_t wIndex  = le16_to_cpu(setup->wIndex);
    uint16_t wLength = le16_to_cpu(setup->wLength);

    if ((type & USB_RECIP_MASK) == USB_RECIP_DEVICE) {
        switch (req) {
        case USB_REQ_SET_ADDRESS:
            vhub->dev.addr = wValue;
            return 0;
        case USB_REQ_GET_STATUS:
            return ls_pcie_vhub_dev_status(vhub, wLength);
        case USB_REQ_SET_FEATURE:
            return ls_pcie_vhub_feature(vhub, wIndex, wValue, 1);
        case USB_REQ_CLEAR_FEATURE:
            return ls_pcie_vhub_feature(vhub, wIndex, wValue, 0);
        case USB_REQ_GET_CONFIGURATION:
            return 0;
        case USB_REQ_SET_CONFIGURATION:
            printk("set configuration = %u\n", wValue);
            return ls_pcie_vhub_ep_send(&vhub->ep0, 0x80, NULL, 0, 0);
        case USB_REQ_GET_DESCRIPTOR:
            switch (wValue >> 8) {
            case USB_DT_DEVICE:
            case USB_DT_CONFIG:
            case USB_DT_DEVICE_QUALIFIER:
            case USB_DT_OTHER_SPEED_CONFIG:
                return ls_pcie_vhub_get_desc(vhub, wValue >> 8, wLength);
            case USB_DT_STRING:
                return ls_pcie_vhub_get_string(vhub, wValue & 0xff, wLength);
            }
            return ls_pcie_vhub_stall(vhub);
        case USB_REQ_GET_INTERFACE:
            return 0;
        case USB_REQ_SET_INTERFACE:
            if (wValue || wIndex)
                return ls_pcie_vhub_stall(vhub);
            return 0;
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

    return ls_pcie_vhub_stall(vhub);
}

static int ls_pcie_vhub_hub_status(struct ls_pcie_vhub *vhub)
{
    printk("ls_pcie_vhub_hub_status!!\n");
    return ls_pcie_vhub_ep0_submit(vhub, "\0\0\0\0", 4, false);
}

static int ls_pcie_vhub_port_status(struct ls_pcie_vhub *vhub, uint8_t port_index)
{
    uint32_t raw;
    /* get port status */
    if (!port_index || port_index > vhub->ports_num)
        return -EINVAL;

    struct ls_pcie_vhub_port *port = &vhub->ports[port_index - 1];
    printk("ls_pcie_vhub_port_status, %d %d!!\n", port->portsc.status, port->portsc.change);
    raw = port->portsc.raw;

    return ls_pcie_vhub_ep0_submit(vhub, &raw, 4, false);
}

static int ls_pcie_vuhub_port_reset(struct ls_pcie_vhub *vhub, uint8_t port_index)
{
    int ret;
    if (port_index >= vhub->ports_num)
        return -EINVAL;

    /* finish setup stage */
    ret = ls_pcie_vhub_ep0_submit(vhub, NULL, 0, false);
    if (ret)
        return ret;

    /* update port status */
    ls_pcie_vhub_port_set(vhub, port_index, VHUB_PORT_RESET_BEGIN);
    /* dev reset */
    ls_pcie_vhub_dev_reset(&vhub->ports[port_index].dev);
    /* port change */
    ls_pcie_vhub_port_set(vhub, port_index, VHUB_PORT_RESET_DONE_HS);
    /* vhub mark current setup_dev */
    printk("port reset, port_index = %d\n", port_index);
    vhub->setup_dev = &vhub->ports[port_index].dev;

    return ret;
}

static int ls_pcie_vuhub_port_suspend(struct ls_pcie_vhub *vhub, uint8_t port_index)
{
    /* update port status */
    return 0;
}


static int ls_pcie_vhub_set_port_feature(struct ls_pcie_vhub *vhub, uint8_t port_idx, uint16_t feat)
{
    struct ls_pcie_vhub_port *port;

    if (port_idx == 0 || port_idx > vhub->ports_num) {
        /* stall*/
        return -EINVAL;
    }
    port_idx--;

    port = &vhub->ports[port_idx];

    switch (feat) {
    case USB_PORT_FEAT_POWER:
        printk("set feat power!!\n");
        port->portsc.status |= USB_PORT_STAT_POWER;
        break;
    case USB_PORT_FEAT_RESET:
        printk("set feat reset!!\n");
        return ls_pcie_vuhub_port_reset(vhub, port_idx);
    case USB_PORT_FEAT_SUSPEND:
        printk("set feat suspend!!\n");
        port->portsc.status |= USB_PORT_STAT_SUSPEND;
        return ls_pcie_vuhub_port_suspend(vhub, port_idx);
        break;
    case USB_PORT_FEAT_TEST:
    case USB_PORT_FEAT_INDICATOR:
        /* 可直接 ACK，不实现 */
        printk("set feat ??!!\n");
        break;
    default:
        /* stall*/
        return -EOPNOTSUPP;
    }

    /* ep transfer */
    printk("set port feature ep transfer\n");
    return ls_pcie_vhub_ep0_submit(vhub, NULL, 0, false);
}
static int ls_pcie_vhub_clr_port_feature(struct ls_pcie_vhub *vhub, uint8_t port, uint16_t feat)
{
	struct ls_pcie_vhub_port *p;

	if (port == 0 || port > vhub->ports_num)
        return -EINVAL;
	port--;
	p = &vhub->ports[port];

    switch(feat) {
    case USB_PORT_FEAT_ENABLE:
        printk("clr feat enable!!\n");
        break;
    case USB_PORT_FEAT_SUSPEND:
        printk("clr feat suspend!!\n");
        break;
    case USB_PORT_FEAT_POWER:
        printk("clr feat power!!\n");
        break;
    case USB_PORT_FEAT_INDICATOR:
        printk("clr feat indicator!!\n");
        break;
    case USB_PORT_FEAT_C_CONNECTION:
    case USB_PORT_FEAT_C_ENABLE:
    case USB_PORT_FEAT_C_SUSPEND:
    case USB_PORT_FEAT_C_OVER_CURRENT:
    case USB_PORT_FEAT_C_RESET:
        p->portsc.change &= ~(1u << (feat - 16));
        printk("clear feat = %d, port = %d, change = %x, status = %x\n", feat, port, p->portsc.change, p->portsc.status);
        break;
    }

    /* ep transfer */
    printk("clr port feature ep transfer\n");
    return ls_pcie_vhub_ep0_submit(vhub, NULL, 0, false);
}

static int ls_pcie_vhub_class_req(struct ls_pcie_vhub *vhub, struct usb_ctrlrequest *setup)
{
    uint16_t wValue, wIndex, wLength;

    wValue = le16_to_cpu(setup->wValue);
    wIndex = le16_to_cpu(setup->wIndex);
    wLength = le16_to_cpu(setup->wLength);

    switch ((setup->bRequestType << 8) | setup->bRequest) {
    case GetHubStatus:
        printk("GetHubStatus\n");
        ls_pcie_vhub_hub_status(vhub);
        break;
    case GetPortStatus:
        printk("GetPortStatus(%d)\n", wIndex & 0xff);
        ls_pcie_vhub_port_status(vhub, wIndex & 0xf);
        break;
    case GetHubDescriptor:
        {
            if (wValue != (USB_DT_HUB << 8))
                return -1;
            printk("GetHubDescriptor(%d)\n", wIndex & 0xff);
            size_t len = MIN_T(size_t, sizeof(hub_desc), wLength);
            printk("GetHubDescriptor, ep0->ep_req.len = %ld\n", len);
            ls_pcie_vhub_ep0_submit(vhub, &hub_desc, len, false);
        }
        break;
    case SetHubFeature:
    case ClearHubFeature:
        printk("Get/SetHubFeature(%d)\n", wValue);
        /* No feature, just complete the requests */
        if (wValue == C_HUB_LOCAL_POWER ||
            wValue == C_HUB_OVER_CURRENT)
            return 0;
        /* ep stall, xhci 4.10.2.1 stall error */
        return -1;
    case SetPortFeature:
        printk("SetPortFeature(%d,%d)\n", wIndex & 0xf, wValue);
        ls_pcie_vhub_set_port_feature(vhub, wIndex & 0xf, wValue);
        return 0;
    case ClearPortFeature:
        printk("ClearPortFeature(%d,%d)\n", wIndex & 0xf, wValue);
        ls_pcie_vhub_clr_port_feature(vhub, wIndex & 0xf, wValue);
        return 0;
    case ClearTTBuffer:
    case ResetTT:
    case StopTT:
        return 0;
    case GetTTState:
        return 0;
    default:
        printk("Unknown class request\n");
    }
    return -1;
}

static struct ls_pcie_vhub_dev *ls_pcie_vhub_find_dev(struct ls_pcie_vhub *vhub, uint8_t addr)
{
    /* 0 is USB default address: resolve via setup_dev path only. */
    if (addr == LS_PCIE_VHUB_ADDR_DEFAULT ||
        addr == LS_PCIE_VHUB_ADDR_UNUSED)
        return NULL;

    for (int i = 0; i < vhub->ports_num; i++) {
        struct ls_pcie_vhub_port *port = &vhub->ports[i];
        if (port->dev.connected &&
            port->dev.enabled &&
            port->dev.addr == addr) {
            return &port->dev;
        }
    }

    return NULL;
}

static struct ls_pcie_vhub_dev *ls_pcie_vhub_get_setup_dev(struct ls_pcie_vhub *vhub)
{
    if (!vhub->setup_dev)
        return NULL;

    if (!vhub->setup_dev->connected || !vhub->setup_dev->enabled)
        return NULL;

    return vhub->setup_dev;
}

static int vhub_handle_root_setup(struct ls_pcie_vhub *vhub, struct usb_ctrlrequest *ctrl)
{
    switch (ctrl->bRequestType & USB_TYPE_MASK) {

    case USB_TYPE_STANDARD:
        return ls_pcie_vhub_std_req(vhub, ctrl);
    case USB_TYPE_CLASS:
        return ls_pcie_vhub_class_req(vhub, ctrl);
    case USB_TYPE_VENDOR:
        printk("root hub vendor request not supported\n");
        return ls_pcie_vhub_stall(vhub);
    default:
        printk("root hub reserved request type\n");
        return ls_pcie_vhub_stall(vhub);
    }
}

static int vhub_handle_dev_setup(struct ls_pcie_vhub *vhub, struct usb_ctrlrequest *ctrl, uint8_t addr)
{
    struct ls_pcie_vhub_dev *dev;

    /* USB default-address traffic must target the current setup device. */
    if (addr == LS_PCIE_VHUB_ADDR_DEFAULT)
        dev = ls_pcie_vhub_get_setup_dev(vhub);
    else
        dev = ls_pcie_vhub_find_dev(vhub, addr);

    if (!dev) {
        printk("vhub: no device for addr %u\n", addr);
        return -ENODEV;
    }

    return ls_pcie_vhub_dev_setup(dev, ctrl);
}

static int vhub_setup_packet(struct ls_pcie_vusb_dev *vdev, uint8_t *setup, uint8_t addr)
{
    struct usb_ctrlrequest *ctrl = (struct usb_ctrlrequest *)setup;
    struct ls_pcie_vhub *vhub = container_of(vdev, struct ls_pcie_vhub, dev);

    if (addr == vdev->addr)
        return vhub_handle_root_setup(vhub, ctrl);

    return vhub_handle_dev_setup(vhub, ctrl, addr);
}

static int vhub_set_address(struct ls_pcie_vusb_dev *vdev, uint8_t addr)
{
    /* set address */
    struct ls_pcie_vhub *vhub = container_of(vdev, struct ls_pcie_vhub, dev);
    struct ls_pcie_vhub_dev *dev;
    int ret;

    if (addr == LS_PCIE_VHUB_ADDR_DEFAULT || addr >= 128)
        return -EINVAL;

    if (vdev->addr == addr) {
        /* is vhub, nothing to do */
    } else {
        struct usb_ctrlrequest ctrl = {
            .bRequestType = USB_DIR_OUT | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
            .bRequest = USB_REQ_SET_ADDRESS,
            .wValue = addr,
            .wIndex = 0,
            .wLength = 0
        };

        /*
         * At this stage the downstream device is still at USB default address
         * and tracked by setup_dev; do not resolve by target addr here.
         */
        dev = ls_pcie_vhub_get_setup_dev(vhub);
        /* notify the device */
        if (dev) {
            printk("vhub_set_address: addr = %d, port_index = %d\n", addr, dev->port_index);
            ret = ls_pcie_vhub_dev_setup(dev, &ctrl);
            if (ret)
                return ret;
            /*
             * After a successful SET_ADDRESS the device leaves default-address
             * stage; clear setup_dev and wait for next port-reset to arm it.
             */
            if (vhub->setup_dev == dev)
                vhub->setup_dev = NULL;
        } else {
            printk("can't find setup dev for addr %d\n", addr);
            return -ENODEV;
        }
    }

    return 0;
}

static int vhub_reset(struct ls_pcie_vusb_dev *vdev)
{
    /* devcie reset signal, if port dev active, reset all port dev? */
    printk("vhub_reset!!\n");
    return 0;
}

static struct ls_pcie_vusb_ops vhub_ops = {
    .set_address = vhub_set_address,
    .setup_packet = vhub_setup_packet,
    .reset = vhub_reset
};

static ssize_t debug_cmd_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count);
static ssize_t debug_cmd_show(struct device *dev, struct device_attribute *attr, char *buf);

static DEVICE_ATTR_RW(debug_cmd);

static int ls_pcie_vhub_ep_init(struct ls_pcie_vhub *vhub)
{
    vhub->ep0.buf = dma_alloc_coherent(vhub->dev.dma_dev, 64, &vhub->ep0.buf_dma, GFP_KERNEL);
    vhub->ep1.buf = dma_alloc_coherent(vhub->dev.dma_dev, 512, &vhub->ep1.buf_dma, GFP_KERNEL);
    if (!vhub->ep0.buf || !vhub->ep1.buf)
        return -ENOMEM;

    vhub->ep0.buf_len = 64;
    vhub->ep1.buf_len = 512;

    vhub->ep0.vhub = vhub;
    vhub->ep1.vhub = vhub;
    refcount_set(&vhub->ep0.ep_req.refcnt, 1);
    refcount_set(&vhub->ep1.ep_req.refcnt, 1);
    atomic_set(&vhub->ep0.ep_req.cancelled, 0);
    atomic_set(&vhub->ep1.ep_req.cancelled, 0);

    return 0;
}

static int ls_pcie_vhub_probe(struct platform_device *pdev)
{
    void *vusb;

    vusb = dev_get_drvdata(pdev->dev.parent);
    if (!vusb) {
        dev_err(&pdev->dev, "parent is null??\n");
        return -EPROBE_DEFER;
    }

    struct ls_pcie_vhub *vhub = devm_kzalloc(&pdev->dev, sizeof(*vhub), GFP_KERNEL);
    vhub->dev.vusb = vusb;
    vhub->pdev = pdev;
    vhub->status = 1 << USB_DEVICE_SELF_POWERED;
    vhub->ports = devm_kzalloc(&pdev->dev, sizeof(*vhub->ports) * 5, GFP_KERNEL);
    vhub->ports_num = 5;
    platform_set_drvdata(pdev, vhub);
    device_create_file(&pdev->dev, &dev_attr_debug_cmd);
    ls_pcie_vusb_add_dev(&vhub->dev, &vhub_ops);

    vhub->ep_pool.eps = devm_kcalloc(&pdev->dev, vhub->ports_num * 5,
                                    sizeof(*vhub->ep_pool.eps), GFP_KERNEL);
    if (!vhub->ep_pool.eps)
        return -ENOMEM;
    ls_pcie_vhub_ep_pool_init(vhub, vhub->ports_num * 5);

    ls_pcie_vhub_ep_init(vhub);
    for (int i = 0; i < vhub->ports_num; i++) {
        ls_pcie_vhub_dev_init(vhub, i);
    }
    printk("ls_pcie_vhub_probe\n");

    return 0;
}

static void ls_pcie_vhub_remove(struct platform_device *pdev)
{
    struct ls_pcie_vhub *vhub =  platform_get_drvdata(pdev);

    printk("ls_pcie_vhub_remove!!\n");

    device_remove_file(&pdev->dev, &dev_attr_debug_cmd);

    /* Stop host-side traffic before teardown. */
    ls_pcie_vusb_disconnect_dev(&vhub->dev);

    for (int i = 0; i < vhub->ports_num; i++) {
        ls_pcie_vhub_dev_deinit(vhub, i);
    }

    if (vhub->ep0.buf)
        dma_free_coherent(vhub->dev.dma_dev, 64, vhub->ep0.buf, vhub->ep0.buf_dma);
    if (vhub->ep1.buf)
        dma_free_coherent(vhub->dev.dma_dev, 512, vhub->ep1.buf, vhub->ep1.buf_dma);

    ls_pcie_vusb_delete_dev(&vhub->dev);
}

static const struct of_device_id ls_pcie_vhub_match_table[] = {
    { .compatible = "linkedsemi,ls-pcie-vhub", .data = NULL},
    { }
};

static struct platform_driver ls_pcie_vhub_driver = {
    .driver = {
        .name = "ls-pcie-vhub",
        .of_match_table = of_match_ptr(ls_pcie_vhub_match_table),
    },
    .probe = ls_pcie_vhub_probe,
    .remove_new = ls_pcie_vhub_remove,
};

static int __init ls_pcie_vhub_init(void)
{
    return platform_driver_register(&ls_pcie_vhub_driver);
}

static void __exit ls_pcie_vhub_exit(void)
{
    platform_driver_unregister(&ls_pcie_vhub_driver);
}

module_init(ls_pcie_vhub_init)
module_exit(ls_pcie_vhub_exit)

MODULE_DEVICE_TABLE(of, ls_pcie_vhub_match_table);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zytang");
MODULE_DESCRIPTION("Linkedsemi PCIe vhub driver");


/* debug commands */
struct vusb_debug_cmd
{
    const char *name;
    int (*handler)(struct ls_pcie_vhub *hub, int argc, char **argv);
    const char *help;
};

static int cmd_vhub_attach(struct ls_pcie_vhub *hub, int argc, char **argv)
{
    ls_pcie_vusb_connect_dev(&hub->dev);
    return 0;
}

static int cmd_port_status(struct ls_pcie_vhub *hub, int argc, char **argv)
{
    int port;

    if (argc < 2)
        return -EINVAL;

    port = simple_strtol(argv[1], NULL, 0);
    if (port < 0 || port >= hub->ports_num)
        return -EINVAL;

    printk("port %d status=0x%x change=0x%x\n", port,
           hub->ports[port].portsc.status,
           hub->ports[port].portsc.change);
    return 0;
}

static int cmd_port_reset(struct ls_pcie_vhub *hub, int argc, char **argv)
{
    int port;

    if (argc < 2)
        return -EINVAL;

    port = simple_strtol(argv[1], NULL, 0);
    if (port < 0 || port >= hub->ports_num)
        return -EINVAL;

    printk("reset port %d\n", port);
    return ls_pcie_vuhub_port_reset(hub, port);
}

static int cmd_port_dump(struct ls_pcie_vhub *hub, int argc, char **argv)
{
    int i;

    for (i = 0; i < hub->ports_num; i++) {
        printk("port %d: status=0x%x change=0x%x connected=%d enabled=%d addr=%d\n",
               i,
               hub->ports[i].portsc.status,
               hub->ports[i].portsc.change,
               hub->ports[i].dev.connected,
               hub->ports[i].dev.enabled,
               hub->ports[i].dev.addr);
    }
    return 0;
}

static struct vusb_debug_cmd debug_cmds[] = {
    {"vhub_attach", cmd_vhub_attach, "vhub_attach" },
    {"port_status", cmd_port_status, "port_status <port>" },
    {"port_reset", cmd_port_reset, "port_reset <port>" },
    {"port_dump", cmd_port_dump, "dump all port state" },
};

static int run_debug_cmd(struct ls_pcie_vhub *vhub, char *buf)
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

    printk("unknown cmd: %s\n", argv[0]);
    return -EINVAL;
}

static ssize_t debug_cmd_store(struct device *dev,
                               struct device_attribute *attr,
                               const char *buf,
                               size_t count)
{
    struct ls_pcie_vhub *vhub = dev_get_drvdata(dev);
    char kbuf[128];

    strncpy(kbuf, buf, sizeof(kbuf));
    kbuf[sizeof(kbuf) - 1] = '\0';

    run_debug_cmd(vhub, kbuf);

    return count;
}

static ssize_t debug_cmd_show(struct device *dev,
                              struct device_attribute *attr,
                              char *buf)
{
    int i;
    int len = 0;

    for (i = 0; i < ARRAY_SIZE(debug_cmds); i++)
        len += sprintf(buf + len, "%s : %s\n",
                       debug_cmds[i].name,
                       debug_cmds[i].help);

    return len;
}

