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
#include <linux/of_platform.h>
#include "kcs_bmc_device.h"
#include "ls_espi_lpc_common.h"
#define DEVICE_NAME	"ls-kcs-bmc"

#define IDR 0x10
#define ODR 0x14
#define STR 0x18

struct kcs_regs {
	spinlock_t lock;
	uint8_t status;
	uint8_t data_out;
	uint8_t data_in;
};

struct ls_kcs_bmc {
	struct kcs_bmc_device kcs_bmc;
	struct ls_espi_lpc_struct *parent;
	struct ls_peri_ioport io_data;
	struct ls_peri_ioport io_cmd_stt;
	struct ls_upstream_irq up_irq;
	struct kcs_regs reg;
	u8 event_mask;
};

static inline struct ls_kcs_bmc *to_ls_kcs_bmc(struct kcs_bmc_device *kcs_bmc)
{
	return container_of(kcs_bmc, struct ls_kcs_bmc, kcs_bmc);
}

static u8 ls_kcs_inb(struct kcs_bmc_device *kcs_bmc, u32 reg)
{
	struct ls_kcs_bmc *ls_kcs = to_ls_kcs_bmc(kcs_bmc);
	unsigned long flags;
	u8 ret = 0;
	if(reg == IDR)
	{
		spin_lock_irqsave(&ls_kcs->reg.lock,flags);
		ls_kcs->reg.status &= ~KCS_BMC_STR_IBF;
		ret = ls_kcs->reg.data_in;
		spin_unlock_irqrestore(&ls_kcs->reg.lock,flags);
	}else if(reg == STR)
	{
		ret = ls_kcs->reg.status;
	}else{
		dev_err(kcs_bmc->dev, "ls_kcs_inb error\n");
		while(1);
	}
	return ret;
	
}

static void ls_kcs_outb(struct kcs_bmc_device *kcs_bmc, u32 reg, u8 data)
{
	struct ls_kcs_bmc *ls_kcs = to_ls_kcs_bmc(kcs_bmc);
	unsigned long flags;
	if(reg == ODR)
	{
		spin_lock_irqsave(&ls_kcs->reg.lock,flags);
		ls_kcs->reg.status |= KCS_BMC_STR_OBF;
		ls_kcs->reg.data_out = data;
		spin_unlock_irqrestore(&ls_kcs->reg.lock,flags);
		if(ls_kcs->up_irq.type & IRQ_TYPE_EDGE_BOTH)
		{
			espi_lpc_raise_edge_irq(ls_kcs->parent,ls_kcs->up_irq.id);
		}else if(ls_kcs->up_irq.type & IRQ_TYPE_LEVEL_MASK)
		{
			espi_lpc_set_level_irq(ls_kcs->parent,ls_kcs->up_irq.id,1);
		}
	}else
	{
		dev_err(kcs_bmc->dev, "ls_kcs_outb error\n");
		while(1);
	}

}

static void ls_kcs_updateb(struct kcs_bmc_device *kcs_bmc, u32 reg, u8 mask, u8 data)
{
	struct ls_kcs_bmc *ls_kcs = to_ls_kcs_bmc(kcs_bmc);
	unsigned long flags;
	if(reg == STR)
	{
		spin_lock_irqsave(&ls_kcs->reg.lock,flags);
		ls_kcs->reg.status = (ls_kcs->reg.status & ~mask) | data;
		spin_unlock_irqrestore(&ls_kcs->reg.lock,flags);
	}else{
		dev_err(kcs_bmc->dev, "ls_kcs_updateb error\n");
		while(1);
	}
}

static void ls_kcs_irq_mask_update(struct kcs_bmc_device *kcs_bmc, u8 mask, u8 state)
{
	struct ls_kcs_bmc *ls_kcs = to_ls_kcs_bmc(kcs_bmc);
	ls_kcs->event_mask = (ls_kcs->event_mask & ~mask) | state;
}

static const struct kcs_bmc_device_ops ls_kcs_ops = {
	.irq_mask_update = ls_kcs_irq_mask_update,
	.io_inputb = ls_kcs_inb,
	.io_outputb = ls_kcs_outb,
	.io_updateb = ls_kcs_updateb,
};

static int ls_kcs_of_get_channel(struct platform_device *pdev)
{
	struct device_node *np;
	u32 channel;
	int rc;

	np = pdev->dev.of_node;

	rc = of_property_read_u32(np, "kcs_chan", &channel);
	if ((rc != 0) || channel == 0) {
		dev_err(&pdev->dev, "no valid 'kcs_chan' configured\n");
		return -EINVAL;
	}

	return channel;
}

static int ls_kcs_of_get_io_address(struct platform_device *pdev, u32 addrs[2])
{
	int rc;

	rc = of_property_read_u32(pdev->dev.of_node, "kcs_addr", addrs);
	if (rc || addrs[0] > 0xffff) {
		dev_err(&pdev->dev, "no valid 'kcs_addr' configured\n");
		return -EINVAL;
	}
	addrs[1] = addrs[0] + 1;
	return 2;
}

static void data_cmd_stt_iowr(struct ls_kcs_bmc *ls_kcs,u8 size,u8 *data,bool is_data)
{
	unsigned long flags;
	spin_lock_irqsave(&ls_kcs->reg.lock,flags);
	ls_kcs->reg.data_in = data[0];
	ls_kcs->reg.status |= KCS_BMC_STR_IBF;
	if(is_data)
	{
		ls_kcs->reg.status &= ~KCS_BMC_STR_CMD_DAT;
	}else
	{
		ls_kcs->reg.status |= KCS_BMC_STR_CMD_DAT;
	}
	spin_unlock_irqrestore(&ls_kcs->reg.lock,flags);
	if(ls_kcs->event_mask&KCS_BMC_EVENT_TYPE_IBF)
	{
		kcs_bmc_handle_event(&ls_kcs->kcs_bmc);
	}
}

static void data_io_read(struct ls_peri_ioport *ioport,u8 size,void *res)
{
	u8 *val=res;
	struct ls_kcs_bmc *ls_kcs = ioport->ctx;
	unsigned long flags;
	spin_lock_irqsave(&ls_kcs->reg.lock,flags);
	*val = ls_kcs->reg.data_out;
	ls_kcs->reg.status &= ~KCS_BMC_STR_OBF;
	spin_unlock_irqrestore(&ls_kcs->reg.lock,flags);
	if(ls_kcs->up_irq.type & IRQ_TYPE_LEVEL_MASK)
	{
		espi_lpc_set_level_irq(ls_kcs->parent,ls_kcs->up_irq.id,0);
	}
	if(ls_kcs->event_mask&KCS_BMC_EVENT_TYPE_OBE)
	{
		kcs_bmc_handle_event(&ls_kcs->kcs_bmc);
	}
}

static void data_io_write(struct ls_peri_ioport *ioport,u8 size,u8 *data)
{
	struct ls_kcs_bmc *ls_kcs = ioport->ctx;
	data_cmd_stt_iowr(ls_kcs,size,data,true);
}

static void cmd_stt_io_read(struct ls_peri_ioport *ioport,u8 size,void *res)
{
	struct ls_kcs_bmc *ls_kcs = ioport->ctx;
	unsigned long flags;
	u8 *val = res;
	spin_lock_irqsave(&ls_kcs->reg.lock,flags);
	*val = ls_kcs->reg.status;
	spin_unlock_irqrestore(&ls_kcs->reg.lock,flags);
}

static void cmd_stt_io_write(struct ls_peri_ioport *ioport,u8 size,u8 *data)
{
	struct ls_kcs_bmc *ls_kcs = ioport->ctx;
	data_cmd_stt_iowr(ls_kcs,size,data,false);
}


static int ls_kcs_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ls_kcs_bmc *priv;
	struct kcs_bmc_device *kcs_bmc;
	struct platform_device *parent_pdev;
	struct ls_espi_lpc_struct *espi_lpc;
	u32 addrs[2],chan;
	int nr_addrs;
	int rc;

	struct device_node *parent = of_get_parent(dev->of_node);
	if(!parent)
	{
		dev_err(dev, "cannot get parent node\n");
		return -ENODEV;
	}
	parent_pdev = of_find_device_by_node(parent);
	if(!parent_pdev)
	{
		dev_err(dev, "cannot get parent device\n");
		return -ENODEV;
	}
	espi_lpc = platform_get_drvdata(parent_pdev);
	if(!espi_lpc)
	{
		dev_err(dev, "espi lpc not inited\n");
		return -EPROBE_DEFER;
	}

	priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	priv->parent = espi_lpc;

	chan = ls_kcs_of_get_channel(pdev);
	if(chan < 0)
		return chan;

	nr_addrs = ls_kcs_of_get_io_address(pdev,addrs);
	if(nr_addrs < 0 )
		return nr_addrs;

	rc = of_property_read_u32_array(pdev->dev.of_node, "kcs_upstream_irq", (u32 *)&priv->up_irq, 2);
	if(rc)
	{
		priv->up_irq.type = IRQ_TYPE_NONE;
	}

	espi_lpc_add_ioport(espi_lpc,&priv->io_data,data_io_read,data_io_write,addrs[0],priv);

	espi_lpc_add_ioport(espi_lpc,&priv->io_cmd_stt,cmd_stt_io_read,cmd_stt_io_write,addrs[1],priv);

	spin_lock_init(&priv->reg.lock);

	kcs_bmc = &priv->kcs_bmc;
	kcs_bmc->dev = &pdev->dev;
	kcs_bmc->channel = chan;
	kcs_bmc->ioreg.idr = IDR;
	kcs_bmc->ioreg.odr = ODR;
	kcs_bmc->ioreg.str = STR;
	kcs_bmc->ops = &ls_kcs_ops;

	platform_set_drvdata(pdev, priv);

	// npcm7xx_kcs_irq_mask_update(kcs_bmc, (KCS_BMC_EVENT_TYPE_IBF | KCS_BMC_EVENT_TYPE_OBE), 0);
	// npcm7xx_kcs_enable_channel(kcs_bmc, true);

	rc = kcs_bmc_add_device(kcs_bmc);
	if (rc) {
		dev_warn(&pdev->dev, "Failed to register channel %d: %d\n", kcs_bmc->channel, rc);
		return rc;
	}
	
	// pr_info("channel=%u idr=0x%x odr=0x%x str=0x%x\n",
	// 	chan,
	// 	kcs_bmc->ioreg.idr, kcs_bmc->ioreg.odr, kcs_bmc->ioreg.str);

	return 0;
}

static int ls_kcs_remove(struct platform_device *pdev)
{
	struct ls_kcs_bmc *priv = platform_get_drvdata(pdev);
	struct kcs_bmc_device *kcs_bmc = &priv->kcs_bmc;

	kcs_bmc_remove_device(kcs_bmc);
	espi_lpc_remove_ioport(&priv->io_data);
	espi_lpc_remove_ioport(&priv->io_cmd_stt);
	// npcm7xx_kcs_enable_channel(kcs_bmc, false);
	// npcm7xx_kcs_irq_mask_update(kcs_bmc, (KCS_BMC_EVENT_TYPE_IBF | KCS_BMC_EVENT_TYPE_OBE), 0);

	return 0;
}

static const struct of_device_id ls_kcs_bmc_match[] = {
	{ .compatible = "linkedsemi,ls-kcs-bmc" },
	{ }
};
MODULE_DEVICE_TABLE(of, ls_kcs_bmc_match);

static struct platform_driver ls_kcs_bmc_driver = {
	.driver = {
		.name		= DEVICE_NAME,
		.of_match_table	= ls_kcs_bmc_match,
	},
	.probe	= ls_kcs_probe,
	.remove	= ls_kcs_remove,
};
module_platform_driver(ls_kcs_bmc_driver);

MODULE_LICENSE("GPL");
