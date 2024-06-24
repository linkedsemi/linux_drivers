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
#include <linux/workqueue.h>
#include "ls_espi_lpc_common.h"
#define DEVICE_NAME	"ls-host-dev"

struct ls_host_dev
{
	struct ls_espi_lpc_struct *parent;
    void __iomem *base;
    struct work_struct irq_work;
	struct ls_upstream_irq up_irq;
    struct ls_host_reg host_reg;
    int local_irq;
    bool irq_need_report;
    struct ls_peri_ioport ioport[];
};

static void host_dev_up_irq_handle(struct work_struct *work)
{
    struct ls_host_dev *priv = container_of(work,struct ls_host_dev,irq_work);
    bool pending,ret;
    if(priv->irq_need_report)
    {
        priv->irq_need_report = false;
        if(priv->up_irq.type & IRQ_TYPE_LEVEL_MASK)
        {
            espi_lpc_set_level_irq(priv->parent,priv->up_irq.id,1);
        }else
        {
            espi_lpc_raise_edge_irq(priv->parent,priv->up_irq.id);
        }
    }
    ret = irq_get_irqchip_state(priv->local_irq,IRQCHIP_STATE_PENDING,&pending);
    BUG_ON(ret);
    if(pending)
    {
        ret = irq_set_irqchip_state(priv->local_irq,IRQCHIP_STATE_PENDING,false);
        BUG_ON(ret);
        schedule_work(&priv->irq_work);
    }else
    {
        if(priv->up_irq.type & IRQ_TYPE_LEVEL_MASK)
        {
            espi_lpc_set_level_irq(priv->parent,priv->up_irq.id,0);
        }
        enable_irq(priv->local_irq);
    }
}

static irqreturn_t ls_host_dev_irq(int irq, void *arg)
{
    struct ls_host_dev *priv = arg;
    disable_irq_nosync(irq);
    priv->irq_need_report = true;
    schedule_work(&priv->irq_work);
    return IRQ_HANDLED;
}

static void host_reg_read(struct ls_peri_ioport *ioport,u8 size,void *res)
{
    struct ls_host_dev *priv = ioport->ctx;
    u8 *val = res;
    u8 offset = ioport->addr - priv->host_reg.base;
    *val = ioread32(priv->base + sizeof(int)*offset);
}

static void host_reg_write(struct ls_peri_ioport *ioport,u8 size,u8 *data)
{
    struct ls_host_dev *priv = ioport->ctx;
    u8 offset = ioport->addr - priv->host_reg.base;
    iowrite32(*data,priv->base + sizeof(int)*offset);
}

static int ls_host_dev_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct platform_device *parent_pdev;
	struct ls_espi_lpc_struct *espi_lpc;
    struct ls_host_dev *priv;
	struct device_node *parent = of_get_parent(dev->of_node);
    struct resource *res;
    struct ls_host_reg host_reg;
    int rc,i;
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

	rc = of_property_read_u32_array(pdev->dev.of_node, "host_reg", (u32 *)&host_reg, 2);
    if(rc<0)
    {
		dev_err(dev, "no valid 'host_reg' configured\n");
        return rc;
    }

	priv = devm_kzalloc(&pdev->dev, sizeof(*priv) + host_reg.range * sizeof(*priv->ioport), GFP_KERNEL);
	if (!priv){
   		dev_err(dev, "cannot alloc ls_host_dev mem\n");
		return -ENOMEM;
    }
	priv->parent = espi_lpc;
    priv->host_reg = host_reg;

    rc = of_property_read_u32_array(pdev->dev.of_node, "upstream_irq", (u32 *)&priv->up_irq, 2);
    if(rc<0)
    {
		dev_err(dev, "no valid 'upstream_irq' configured\n");
        return rc;
    }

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
	priv->local_irq = platform_get_irq(pdev, 0);
    if(priv->local_irq<0) {
		dev_err(dev, "cannot get irq\n");
        return priv->local_irq;
    }

    for(i=0;i<priv->host_reg.range;++i)
    {
        espi_lpc_add_ioport(espi_lpc,&priv->ioport[i],host_reg_read,
            host_reg_write,priv->host_reg.base + i,priv);
    }

    rc = devm_request_irq(dev, priv->local_irq, ls_host_dev_irq, IRQF_SHARED,dev_name(dev), priv);
    if(rc<0) {
		dev_err(dev, "cannot request irq\n");
        return rc;
    }
    INIT_WORK(&priv->irq_work,host_dev_up_irq_handle);
	platform_set_drvdata(pdev, priv);

    return 0;
}

static int ls_host_dev_remove(struct platform_device *pdev)
{
    int i;
	struct ls_host_dev *priv = platform_get_drvdata(pdev);
    for(i=0;i<priv->host_reg.range;++i)
    {
        espi_lpc_remove_ioport(&priv->ioport[i]);
    }
    return 0;
}

static const struct of_device_id ls_host_dev_match[] = {
	{ .compatible = "linkedsemi,ls-host-dev" },
	{ }
};
MODULE_DEVICE_TABLE(of, ls_host_dev_match);

static struct platform_driver ls_host_dev_driver = {
	.driver = {
		.name		= DEVICE_NAME,
		.of_match_table	= ls_host_dev_match,
	},
	.probe	= ls_host_dev_probe,
	.remove	= ls_host_dev_remove,
};
module_platform_driver(ls_host_dev_driver);

MODULE_LICENSE("GPL");