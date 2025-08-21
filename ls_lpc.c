#include <linux/init.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/platform_device.h>
#include <linux/irq.h>
#include <linux/interrupt.h>
#include <linux/mfd/syscon.h>
#include <linux/atomic.h>
#include <linux/list.h>
#include <linux/stdarg.h>
#include "ls_espi_lpc_common.h"
#define DEVICE_NAME "ls-lpc"

#define LPC_CTRL0                       0x000
#define     LPC_SERIRQ_STOP_TO_MASK         GENMASK(27,20)
#define     LPC_SERIRQ_STOP_TO_SHIFT        20
#define     LPC_SYNC_TO_MASK                GENMASK(19,4)
#define     LPC_SYNC_TO_SHIFT               4
#define     LPC_CLK_PH                      BIT(1)
#define     LPC_ICAP_MODE                   BIT(0)
#define LPC_CTRL1                       0x004
#define     LPC_SYNC_MASK                   GENMASK(11,8)
#define     LPC_SYNC_SHIFT                  8
#define     LPC_DATA_UP_MASK                GENMASK(7,0)
#define     LPC_DATA_UP_SHIFT               0
#define LPC_CTRL2_SERIRQ_SRC            0x008
#define LPC_CTRL3                       0x00c
#define     LPC_INTR_SEND_CLR               BIT(2)
#define     LPC_SERIRQ_SEND                 BIT(1)
#define     LPC_SYNC_VALID                  BIT(0)
#define LPC_INT_MSK                     0x010
#define LPC_INT_CLR                     0x014
#define LPC_INT_STT                     0x018
#define     LPC_INT_SERIRQ_STOP_INVALID     BIT(4)
#define     LPC_INT_SERIRQ_STOP_TO          BIT(3)
#define     LPC_INT_SERIRQ_STOP             BIT(2)
#define     LPC_INT_SYNC_TO                 BIT(1)
#define     LPC_INT_CMD_VALID               BIT(0)
#define LPC_INT_RAW                     0x01c
#define LPC_SERIRQ_SENT                 0x020
#define LPC_SERIRQ_MODE                 0x024
#define LPC_ADDR                        0x028
#define LPC_RX                          0x02c
#define     LPC_DATA_DN_MASK                GENMASK(15,8)
#define     LPC_DATA_DN_SHIFT               8
#define     LPC_IDCYC_MASK                  GENMASK(7,4)
#define     LPC_IDCYC_SHIFT                 4
#define     LPC_START_MASK                  GENMASK(3,0)
#define     LPC_START_SHIFT                 0
#define LPC_FSM                         0x030

#define LPC_TYPE_IO_READ                0x00
#define LPC_TYPE_IO_WRITE               0x20
#define LPC_TYPE_MEM_READ               0x40
#define LPC_TYPE_MEM_WRITE              0x60

static void serirq_int_set(struct ls_espi_lpc_struct *lpc,bool unmask)
{
    u32 int_msk;
    unsigned long flags;
    spin_lock_irqsave(&lpc->u.lpc.int_msk_lock,flags);
    int_msk = ioread32(lpc->base+LPC_INT_MSK);
    if(!unmask)
    {
        int_msk &= ~LPC_INT_SERIRQ_STOP;
    }else
    {
        int_msk |= LPC_INT_SERIRQ_STOP;
    }
    iowrite32(int_msk,lpc->base+LPC_INT_MSK);
    spin_unlock_irqrestore(&lpc->u.lpc.int_msk_lock,flags);
}

static irqreturn_t ls_lpc_irq(int irq, void *arg)
{
	struct ls_espi_lpc_struct *lpc = arg;
	unsigned int_stt = ioread32(lpc->base+LPC_INT_STT);
    if(int_stt & LPC_INT_CMD_VALID)
    {
        u32 addr = ioread32(lpc->base+LPC_ADDR);
        u32 rx = ioread32(lpc->base+LPC_RX);
        u8 start_cycle_dir = rx & 0xff;
        u8 data = rx >> 8;
        u32 res = 0;
        iowrite32(LPC_INT_CMD_VALID,lpc->base+LPC_INT_CLR);
        switch(start_cycle_dir)
        {
        case LPC_TYPE_IO_READ:
            iord_short(lpc,1,addr,&res);
        break;
        case LPC_TYPE_IO_WRITE:
            iowr_short(lpc,1,addr,&data);
        break;
        case LPC_TYPE_MEM_READ:
            memrd_short(lpc,1,addr,&res);
        break;
        case LPC_TYPE_MEM_WRITE:
            memwr_short(lpc,1,addr,&data);
        break;
        default:
            BUG_ON(1);
            while(1);
        break;
        }
        iowrite32(res,lpc->base+LPC_CTRL1);
        iowrite32(LPC_SYNC_VALID,lpc->base+LPC_CTRL3);

    }
    if(int_stt & LPC_INT_SYNC_TO)
    {
        iowrite32(LPC_INT_SYNC_TO,lpc->base+LPC_INT_CLR);
        BUG_ON(1);
        while(1);
    }
    if(int_stt & LPC_INT_SERIRQ_STOP)
    {
        u32 serirq_sent = ioread32(lpc->base+LPC_SERIRQ_SENT);
        u32 serirq_src;
        unsigned long flags;
        spin_lock_irqsave(&lpc->u.lpc.serirq_src_lock,flags);
        serirq_src = ioread32(lpc->base+LPC_CTRL2_SERIRQ_SRC);
        serirq_src ^= (serirq_sent & lpc->u.lpc.serirq_edge_mask);
        iowrite32(serirq_src,lpc->base+LPC_CTRL2_SERIRQ_SRC);
        spin_unlock_irqrestore(&lpc->u.lpc.serirq_src_lock,flags);
        iowrite32(LPC_INT_SERIRQ_STOP,lpc->base+LPC_INT_CLR);
        if(!(serirq_src & lpc->u.lpc.serirq_edge_mask))
        {
            serirq_int_set(lpc,false);
        }
    }
    if(int_stt & LPC_INT_SERIRQ_STOP_TO)
    {
        iowrite32(LPC_INT_SERIRQ_STOP_TO,lpc->base+LPC_INT_CLR);
        BUG_ON(1);
        while(1);
    }
    if(int_stt & LPC_INT_SERIRQ_STOP_INVALID)
    {
        iowrite32(LPC_INT_SERIRQ_STOP_INVALID,lpc->base+LPC_INT_CLR);
        BUG_ON(1);
        while(1);
    }
    return IRQ_HANDLED;
}

static void lpc_reg_init(void __iomem *base)
{
    iowrite32(LPC_INT_CMD_VALID|LPC_INT_SYNC_TO|LPC_INT_SERIRQ_STOP|LPC_INT_SERIRQ_STOP_TO|LPC_INT_SERIRQ_STOP_INVALID,base+LPC_INT_CLR);
    iowrite32(LPC_INT_SYNC_TO|LPC_INT_SERIRQ_STOP_INVALID|LPC_INT_SERIRQ_STOP_TO|LPC_INT_CMD_VALID,base+LPC_INT_MSK);
}

static void lpc_send_edge_int_evt(struct ls_espi_lpc_struct *lpc,u8 idx)
{
    u32 serirq;
    unsigned long flags;
    lpc->u.lpc.serirq_edge_mask |= 1<<idx;
    spin_lock_irqsave(&lpc->u.lpc.serirq_src_lock,flags);
    serirq = ioread32(lpc->base+LPC_CTRL2_SERIRQ_SRC);
    serirq |= 1<<idx;
    iowrite32(serirq,lpc->base+LPC_CTRL2_SERIRQ_SRC);
    serirq_int_set(lpc,true);
    spin_unlock_irqrestore(&lpc->u.lpc.serirq_src_lock,flags);
}

static void lpc_send_level_int_evt(struct ls_espi_lpc_struct *lpc,u8 idx,u8 active)
{
    unsigned long flags;
    u32 serirq;
    spin_lock_irqsave(&lpc->u.lpc.serirq_src_lock,flags);
    serirq = ioread32(lpc->base+LPC_CTRL2_SERIRQ_SRC);
    if(active)
    {
        serirq |= 1<<idx;
    }else
    {
        serirq &= ~1<<idx;
    }
    iowrite32(serirq,lpc->base+LPC_CTRL2_SERIRQ_SRC);
    spin_unlock_irqrestore(&lpc->u.lpc.serirq_src_lock,flags);
}

static int ls_lpc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
    struct ls_espi_lpc_struct *priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
    struct resource *res;
	int irq,rc;
	if (!priv)
		return -ENOMEM;

	priv->raise_edge_irq = lpc_send_edge_int_evt;
	priv->set_level_irq = lpc_send_level_int_evt;
	
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res) {
		dev_err(dev, "cannot get resource\n");
		return -ENODEV;
	}
    priv->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(priv->base)) {
		dev_err(dev, "cannot map registers\n");
		return PTR_ERR(priv->base);
	}
	irq = platform_get_irq(pdev, 0);
    if(irq<0) {
		dev_err(dev, "cannot get irq\n");
        return irq;
    }
    rc = devm_request_irq(dev, irq, ls_lpc_irq, IRQF_SHARED,
				dev_name(dev), priv);
    if(rc<0) {
		dev_err(dev, "cannot request irq\n");
        return rc;
    }

	INIT_LIST_HEAD(&priv->peri_io_list);
	INIT_LIST_HEAD(&priv->peri_mem_list);
	spin_lock_init(&priv->u.lpc.serirq_src_lock);
	spin_lock_init(&priv->u.lpc.int_msk_lock);

	platform_set_drvdata(pdev, priv);

    lpc_reg_init(priv->base);

    return 0;
}

static int ls_lpc_remove(struct platform_device *pdev)
{

    return 0;
}

static const struct of_device_id ls_lpc_match[] = {
	{ .compatible = "linkedsemi,ls-lpc" },
	{ }
};
MODULE_DEVICE_TABLE(of, ls_lpc_match);

static struct platform_driver ls_lpc_driver = {
	.driver = {
		.name		= DEVICE_NAME,
		.of_match_table	= ls_lpc_match,
	},
	.probe	= ls_lpc_probe,
	.remove	= ls_lpc_remove,
};
module_platform_driver(ls_lpc_driver);

MODULE_LICENSE("GPL");

