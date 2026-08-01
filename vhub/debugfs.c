
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/debugfs.h>
#include <linux/kernel.h>
#include <linux/usb.h>
#include "debugfs.h"
#include "vhub.h"

/*
    /sys/kernel/debug/usb/<vhub_name>/
    ├── event_buf          # vhub 级别：事件缓冲区
    ├── fifo               # vhub 级别：FIFO 空间
    ├── regdump            # vhub 级别：寄存器集
    ├── vhub_ep            # vhub 级别：端口操作
    |    |-- ep0
    |    |-- ep1
    |    |-- ep2
    │
    ├── udc.0/             # per-UDC：端口 0
    │   ├── ep0_state
    │   ├── req_list
    │   └── ...
    ├── udc.1/             # per-UDC：端口 1
    │   └── ...
*/

#define dump_register(nm)               \
{                           \
    .name	= __stringify(nm),          \
    .offset	= DWC3_ ##nm,               \
}

static const struct debugfs_reg32 dwc3_regs[] = {
    dump_register(GSBUSCFG0),
    dump_register(GSBUSCFG1),
    dump_register(GTXTHRCFG),
    dump_register(GRXTHRCFG),
    dump_register(GCTL),
    dump_register(GPMSTS),
    dump_register(GSTS),
    dump_register(GUCTL1),
    dump_register(GSNPSID),
    dump_register(GGPIO),
    dump_register(GUID),
    dump_register(GUCTL),
    dump_register(GBUSERRADDRLO),
    dump_register(GBUSERRADDRHI),
    dump_register(GPRTBIMAP0),
    dump_register(GPRTBIMAP1),
    dump_register(GHWPARAMS0),
    dump_register(GHWPARAMS1),
    dump_register(GHWPARAMS2),
    dump_register(GHWPARAMS3),
    dump_register(GHWPARAMS4),
    dump_register(GHWPARAMS5),
    dump_register(GHWPARAMS6),
    dump_register(GHWPARAMS7),
    dump_register(GDBGFIFOSPACE),
    dump_register(GDBGLTSSM),
    dump_register(GDBGBMU),
    dump_register(GPRTBIMAP_HS0),
    dump_register(GPRTBIMAP_HS1),
    dump_register(GPRTBIMAP_FS0),
    dump_register(GPRTBIMAP_FS1),
    dump_register(GUCTL2),
    dump_register(VER_NUMBER),
    dump_register(VER_TYPE),

	dump_register(GUSB2PHYCFG(0)),
	dump_register(GUSB2PHYCFG(1)),
	dump_register(GUSB2PHYCFG(2)),
	dump_register(GUSB2PHYCFG(3)),
	dump_register(GUSB2PHYCFG(4)),
	dump_register(GUSB2PHYCFG(5)),
	dump_register(GUSB2PHYCFG(6)),
	dump_register(GUSB2PHYCFG(7)),
	dump_register(GUSB2PHYCFG(8)),
	dump_register(GUSB2PHYCFG(9)),
	dump_register(GUSB2PHYCFG(10)),
	dump_register(GUSB2PHYCFG(11)),
	dump_register(GUSB2PHYCFG(12)),
	dump_register(GUSB2PHYCFG(13)),
	dump_register(GUSB2PHYCFG(14)),
	dump_register(GUSB2PHYCFG(15)),

	dump_register(GUSB2I2CCTL(0)),
	dump_register(GUSB2I2CCTL(1)),
	dump_register(GUSB2I2CCTL(2)),
	dump_register(GUSB2I2CCTL(3)),
	dump_register(GUSB2I2CCTL(4)),
	dump_register(GUSB2I2CCTL(5)),
	dump_register(GUSB2I2CCTL(6)),
	dump_register(GUSB2I2CCTL(7)),
	dump_register(GUSB2I2CCTL(8)),
	dump_register(GUSB2I2CCTL(9)),
	dump_register(GUSB2I2CCTL(10)),
	dump_register(GUSB2I2CCTL(11)),
	dump_register(GUSB2I2CCTL(12)),
	dump_register(GUSB2I2CCTL(13)),
	dump_register(GUSB2I2CCTL(14)),
	dump_register(GUSB2I2CCTL(15)),

	dump_register(GUSB2PHYACC(0)),
	dump_register(GUSB2PHYACC(1)),
	dump_register(GUSB2PHYACC(2)),
	dump_register(GUSB2PHYACC(3)),
	dump_register(GUSB2PHYACC(4)),
	dump_register(GUSB2PHYACC(5)),
	dump_register(GUSB2PHYACC(6)),
	dump_register(GUSB2PHYACC(7)),
	dump_register(GUSB2PHYACC(8)),
	dump_register(GUSB2PHYACC(9)),
	dump_register(GUSB2PHYACC(10)),
	dump_register(GUSB2PHYACC(11)),
	dump_register(GUSB2PHYACC(12)),
	dump_register(GUSB2PHYACC(13)),
	dump_register(GUSB2PHYACC(14)),
	dump_register(GUSB2PHYACC(15)),

	dump_register(GTXFIFOSIZ(0)),
	dump_register(GTXFIFOSIZ(1)),
	dump_register(GTXFIFOSIZ(2)),
	dump_register(GTXFIFOSIZ(3)),
	dump_register(GTXFIFOSIZ(4)),
	dump_register(GTXFIFOSIZ(5)),
	dump_register(GTXFIFOSIZ(6)),
	dump_register(GTXFIFOSIZ(7)),
	dump_register(GTXFIFOSIZ(8)),
	dump_register(GTXFIFOSIZ(9)),
	dump_register(GTXFIFOSIZ(10)),
	dump_register(GTXFIFOSIZ(11)),
	dump_register(GTXFIFOSIZ(12)),
	dump_register(GTXFIFOSIZ(13)),
	dump_register(GTXFIFOSIZ(14)),
	dump_register(GTXFIFOSIZ(15)),
	dump_register(GTXFIFOSIZ(16)),
	dump_register(GTXFIFOSIZ(17)),
	dump_register(GTXFIFOSIZ(18)),
	dump_register(GTXFIFOSIZ(19)),
	dump_register(GTXFIFOSIZ(20)),
	dump_register(GTXFIFOSIZ(21)),
	dump_register(GTXFIFOSIZ(22)),
	dump_register(GTXFIFOSIZ(23)),
	dump_register(GTXFIFOSIZ(24)),
	dump_register(GTXFIFOSIZ(25)),
	dump_register(GTXFIFOSIZ(26)),
	dump_register(GTXFIFOSIZ(27)),
	dump_register(GTXFIFOSIZ(28)),
	dump_register(GTXFIFOSIZ(29)),
	dump_register(GTXFIFOSIZ(30)),
	dump_register(GTXFIFOSIZ(31)),

	dump_register(GRXFIFOSIZ(0)),
	dump_register(GRXFIFOSIZ(1)),
	dump_register(GRXFIFOSIZ(2)),
	dump_register(GRXFIFOSIZ(3)),
	dump_register(GRXFIFOSIZ(4)),
	dump_register(GRXFIFOSIZ(5)),
	dump_register(GRXFIFOSIZ(6)),
	dump_register(GRXFIFOSIZ(7)),
	dump_register(GRXFIFOSIZ(8)),
	dump_register(GRXFIFOSIZ(9)),
	dump_register(GRXFIFOSIZ(10)),
	dump_register(GRXFIFOSIZ(11)),
	dump_register(GRXFIFOSIZ(12)),
	dump_register(GRXFIFOSIZ(13)),
	dump_register(GRXFIFOSIZ(14)),
	dump_register(GRXFIFOSIZ(15)),
	dump_register(GRXFIFOSIZ(16)),
	dump_register(GRXFIFOSIZ(17)),
	dump_register(GRXFIFOSIZ(18)),
	dump_register(GRXFIFOSIZ(19)),
	dump_register(GRXFIFOSIZ(20)),
	dump_register(GRXFIFOSIZ(21)),
	dump_register(GRXFIFOSIZ(22)),
	dump_register(GRXFIFOSIZ(23)),
	dump_register(GRXFIFOSIZ(24)),
	dump_register(GRXFIFOSIZ(25)),
	dump_register(GRXFIFOSIZ(26)),
	dump_register(GRXFIFOSIZ(27)),
	dump_register(GRXFIFOSIZ(28)),
	dump_register(GRXFIFOSIZ(29)),
	dump_register(GRXFIFOSIZ(30)),
	dump_register(GRXFIFOSIZ(31)),

	dump_register(GEVNTADRLO(0)),
	dump_register(GEVNTADRHI(0)),
	dump_register(GEVNTSIZ(0)),
	dump_register(GEVNTCOUNT(0)),

	dump_register(GHWPARAMS8),
	dump_register(GUCTL3),
	dump_register(GFLADJ),
	dump_register(DCFG),
	dump_register(DCTL),
	dump_register(DEVTEN),
	dump_register(DSTS),
	dump_register(DGCMDPAR),
	dump_register(DGCMD),
	dump_register(DALEPENA),
};

int ls_vhub_debugfs_init(struct ls_vhub *vhub)
{
    struct dentry *root;

    vhub->regset = kzalloc(sizeof(*vhub->regset), GFP_KERNEL);

    if (!vhub->regset)
        return -ENOMEM;

    vhub->regset->regs = dwc3_regs;
    vhub->regset->nregs = ARRAY_SIZE(dwc3_regs);
    vhub->regset->base = vhub->regs - DWC3_GLOBALS_REGS_START;
    vhub->regset->dev = &vhub->pdev->dev;

    root = debugfs_create_dir(dev_name(&vhub->pdev->dev), usb_debug_root);
    vhub->debugfs_root = root;
    debugfs_create_regset32("regdump", 0444, root, vhub->regset);

    return 0;
}

void ls_vhub_debugfs_exit(struct ls_vhub *vhub)
{

}

// 具体设备挂到 vhub 上
int ls_vhub_dev_debugfs_init(struct ls_vhub_dev *dev)
{
    return 0;
}

void ls_vhub_dev_debugfs_exit(struct ls_vhub_dev *dev)
{

}

// ep 挂到具体设备身上
int ls_vhub_ep_debugfs_create_dir(struct ls_vhub_ep *ep)
{
    return 0;
}

void ls_vhub_ep_debugfs_remove_dir(struct ls_vhub_ep *ep)
{

}