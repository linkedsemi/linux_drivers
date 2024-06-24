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
#include <linux/sizes.h>
#include "ls_espi_lpc_common.h"
#define DEVICE_NAME	"ls-mmbi"
#define MMBI_DESC_SIGNATURE "#MMBI$"
// #define SET_B_UP(mmbi) set_bit(1,(void *)&((mmbi)->ros.b2h_wp))
// #define CLR_B_UP(mmbi) clear_bit(1,(void *)&((mmbi)->ros.b2h_wp))
// #define SET_B_RST(mmbi) set_bit(0,(void *)&((mmbi)->ros.b2h_wp))
// #define CLR_B_RST(mmbi) clear_bit(0,(void *)&((mmbi)->ros.b2h_wp))


struct host_ros
{
    u32 b2h_wp;
    u32 h2b_rp;
};

struct host_rws
{
    u32 h2b_wp;
    u32 b2h_rp;
};

struct mmbi_desc
{
    u8 signature[6];
    u8 version;
    u8 os_use;
    u32 b2h_ba;
    u32 h2b_ba;
    u32 b2h_l;
    u32 h2b_l;
    u8 buft;
    u8 reserved0[7];
    u32 h_ros_p;
    u32 h_rws_p;
    u8 h_int_t;
    u8 h_int_l;
    u8 reserved1[3];
    u8 h_int_v;
    u8 bmc_int_t;
    u32 bmc_int_l;
    u8 reserved2[4];
    u8 bmc_int_v;
    u8 reserved3[8];
} __attribute__((packed));

struct mmbi_struct
{
    struct mmbi_desc desc;
    struct host_ros ros;
    struct host_rws rws;
    u32 buf[];
};

struct ls_mmbi
{
	struct ls_espi_lpc_struct *parent;
    struct ls_peri_mem mem;
    u32 host_addr;
    u32 size_order;
    u8 vw_idx;
    u8 vw_data;
    struct mmbi_struct *virt;
};

static inline u32 get_mmbi_total_size(struct ls_mmbi *priv)
{
    return PAGE_SIZE * (1<<priv->size_order);
}

static void init_mmbi_mem(struct ls_mmbi *priv,u32 total_size)
{
    struct mmbi_struct *base = priv->virt;
    memcpy(base->desc.signature,MMBI_DESC_SIGNATURE,sizeof(base->desc.signature));
    base->desc.version = 1;
    base->desc.os_use = 0;
    base->desc.b2h_l = (total_size - sizeof(struct mmbi_struct))/2;
    base->desc.h2b_l = (total_size - sizeof(struct mmbi_struct))/2;
    base->desc.b2h_ba = (u32)((u8 *)base->buf - (u8 *)base)/8;
    base->desc.h2b_ba  = (u32)((u8 *)base->buf - (u8 *)base + total_size - base->desc.h2b_l) / 8;
    base->desc.buft = 1;
    base->desc.h_ros_p = (u32)((u8 *)&base->ros - (u8 *)base)/8;
    base->desc.h_rws_p = (u32)((u8 *)&base->rws - (u8 *)base)/8;
    base->desc.h_int_t = 3;
    base->desc.h_int_l = priv->vw_idx;
    base->desc.h_int_v = priv->vw_data;
    base->desc.bmc_int_t = 0;
    base->desc.bmc_int_l = 0;
    base->desc.bmc_int_v = 0;
    //SET_B_UP(base);
}

static bool mmbi_host_read(struct ls_peri_mem *mem,u32 addr, u8 size,void *res)
{
    struct ls_mmbi *priv = mem->ctx;
    if(priv->host_addr > addr || priv->host_addr + get_mmbi_total_size(priv) <= addr)
    {
        return false;
    }
    switch(size)
    {
    case 1:
        *(u8 *)res = *((u8 *)priv->virt + addr - priv->host_addr);
    break;
    case 2:
        *(u16 *)res = *(u16 *)((u8 *)priv->virt + addr - priv->host_addr);
    break;
    case 4:
        *(u32 *)res = *(u32 *)((u8 *)priv->virt + addr - priv->host_addr);
    break;
    default:
        BUG_ON(1);
    break;
    }
    return true;
}

static bool mmbi_host_write(struct ls_peri_mem *mem,u32 addr, u8 size,u8 *data)
{
    struct ls_mmbi *priv = mem->ctx;
    if(priv->host_addr > addr || priv->host_addr + get_mmbi_total_size(priv) <= addr)
    {
        return false;
    }
    switch(size)
    {
    case 1:
        *((u8 *)priv->virt + addr - priv->host_addr) = data[0];
    break;
    case 2:
        *(u16 *)((u8 *)priv->virt + addr - priv->host_addr) = data[1]<<8 | data[0];
    break;
    case 4:
        *(u32 *)((u8 *)priv->virt + addr - priv->host_addr) = data[3]<<24|data[2]<<16|data[1]<<8|data[0];
    break;
    default:
        BUG_ON(1);
    break;
    }
    return true;
}

static int ls_mmbi_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct platform_device *parent_pdev;
	struct ls_espi_lpc_struct *espi_lpc;
    struct ls_mmbi *priv;
	struct device_node *parent = of_get_parent(dev->of_node);
    int rc;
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
	if (!priv){
   		dev_err(dev, "cannot alloc ls_mmbi mem\n");
		return -ENOMEM;
    }
	priv->parent = espi_lpc;
	rc = of_property_read_u32(dev->of_node, "host-addr", &priv->host_addr);
	if (rc) {
		dev_err(dev, "cannot get MMBI host address\n");
		return -ENODEV;
	}
    rc = of_property_read_u32(dev->of_node,"size-order",&priv->size_order);
	if (rc) {
		dev_err(dev, "cannot get MMBI size order\n");
		return -EINVAL;
	}
    priv->virt = (void *)devm_get_free_pages(dev,GFP_KERNEL,priv->size_order);
    if(!priv->virt)
    {
   		dev_err(dev, "cannot alloc mmbi mem\n");
		return -ENOMEM;
    }
    init_mmbi_mem(priv,get_mmbi_total_size(priv));

    espi_lpc_add_mem(espi_lpc,&priv->mem,mmbi_host_read,mmbi_host_write,priv);;

    platform_set_drvdata(pdev,priv);

    return 0;
}

static int ls_mmbi_remove(struct platform_device *pdev)
{
	struct ls_mmbi *priv = platform_get_drvdata(pdev);
    espi_lpc_remove_mem(&priv->mem);

    return 0;
}

static const struct of_device_id ls_mmbi_match[] = {
	{ .compatible = "linkedsemi,ls-mmbi" },
	{ }
};
MODULE_DEVICE_TABLE(of, ls_mmbi_match);

static struct platform_driver ls_mmbi_driver = {
	.driver = {
		.name		= DEVICE_NAME,
		.of_match_table	= ls_mmbi_match,
	},
	.probe	= ls_mmbi_probe,
	.remove	= ls_mmbi_remove,
};
module_platform_driver(ls_mmbi_driver);

MODULE_LICENSE("GPL");