#include <linux/module.h>
#include <linux/io.h>
#include <linux/firmware.h>
#include <linux/dma-mapping.h>
#include <linux/pci_ids.h>
#include <linux/pci-epc.h>
#include <linux/pci-epf.h>
#include <linux/pci_regs.h>
#include "pcie-ls.h"
#define VHUB_VENDOR_ID 0x2222
#define VHUB_DEVICE_ID 0x3333

struct pci_epf_vhub{
	struct pci_epf		*epf;
};

static struct pci_epf_header vhub_header = {
	.vendorid	= VHUB_VENDOR_ID,
	.deviceid	= VHUB_DEVICE_ID,
	.baseclass_code = PCI_BASE_CLASS_SERIAL,
	.subclass_code = PCI_CLASS_SERIAL_USB & 0xff,
	.progif_code = PCI_CLASS_SERIAL_USB_EHCI & 0xff,
    .interrupt_pin	= PCI_INTERRUPT_UNKNOWN,
};

static int pci_epf_vhub_bind(struct pci_epf *epf)
{
	struct pci_epc *epc = epf->epc;
	struct pci_epf_header *header = epf->header;
	struct device *dev = &epf->dev;
	struct resource *res;
	// const struct pci_epc_features *epc_features;
	struct ls_pcie *ls_pcie = dev_get_drvdata(epc->dev.parent);
	struct platform_device *pdev = to_platform_device(ls_pcie->pci.dev);
	int ret;
    dev_info(&epf->dev, "pci_epf_vhub_bind called\n");

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "vhub");
	if(!res){
		dev_err(dev, "Failed to get \"vhub\" resource\n");
		return -ENODEV;
	}

	ret = pci_epc_write_header(epc, epf->func_no, epf->vfunc_no, header);
	if (ret) {
		dev_err(dev, "Configuration header write failed\n");
		return ret;
	}  

	epf->bar[BAR_0].size = resource_size(res);
	epf->bar[BAR_0].barno = BAR_0;
	epf->bar[BAR_0].flags |= PCI_BASE_ADDRESS_MEM_TYPE_32;
	epf->bar[BAR_0].phys_addr = res->start;
	epf->bar[BAR_0].addr = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(epf->bar[BAR_0].addr)) {
		dev_err(dev, "Failed to ioremap vhub ehci memory\n");
		return PTR_ERR(epf->bar[BAR_0].addr);
	}

	ret = pci_epc_set_bar(epc, epf->func_no, epf->vfunc_no,&epf->bar[BAR_0]);
	if (ret) {
		dev_err(dev, "Failed to set vhub ehci BAR0\n");
		return ret;
	}
  
	ret = pci_epc_set_msi(epc, epf->func_no, epf->vfunc_no, 1);
	if (ret) {
		dev_err(dev, "Failed to set MSI\n");
		return ret;
	}
	return 0;
}

static void pci_epf_vhub_unbind(struct pci_epf *epf)
{
    dev_info(&epf->dev, "pci_epf_vhub_unbind called\n");
}


static const struct pci_epf_ops ops = {
	.unbind	= pci_epf_vhub_unbind,
	.bind	= pci_epf_vhub_bind,
};

static const struct pci_epf_device_id pci_epf_vhub_ids[] = {
	{
		.name = "pci_epf_vhub",
	},
	{},
};

static int pci_epf_vhub_epc_init(struct pci_epf *epf)
{
	dev_info(&epf->dev, "pci_epf_vhub_epc_init called\n");
    return 0;
}

static void pci_epf_vhub_epc_deinit(struct pci_epf *epf)
{
	dev_info(&epf->dev, "pci_epf_vhub_epc_deinit called\n");
}

static int pci_epf_vhub_link_up(struct pci_epf *epf)
{
	dev_info(&epf->dev, "pci_epf_vhub_link_up called\n");
	return 0;
}

static int pci_epf_vhub_link_down(struct pci_epf *epf)
{
	dev_info(&epf->dev, "pci_epf_vhub_link_down called\n");
	return 0;
}

static const struct pci_epc_event_ops pci_epf_vhub_event_ops = {
	.epc_init = pci_epf_vhub_epc_init,
	.epc_deinit = pci_epf_vhub_epc_deinit,
	.link_up = pci_epf_vhub_link_up,
	.link_down = pci_epf_vhub_link_down,
};

static int pci_epf_vhub_probe(struct pci_epf *epf,
	const struct pci_epf_device_id *id)
{
	struct pci_epf_vhub *epf_vhub;
	struct device *dev = &epf->dev;
    dev_info(&epf->dev, "pci_epf_vhub_probe called\n");
	epf_vhub = devm_kzalloc(dev, sizeof(*epf_vhub), GFP_KERNEL);
	if (!epf_vhub)
		return -ENOMEM;
    epf->header = &vhub_header;
    epf->event_ops = &pci_epf_vhub_event_ops;
    epf_vhub->epf = epf;
    epf_set_drvdata(epf,epf_vhub);
	return 0;
}

static struct pci_epf_driver pci_epf_vhub_driver = {
	.driver.name	= "pci_epf_vhub",
	.probe		= pci_epf_vhub_probe,
	.id_table	= pci_epf_vhub_ids,
	.ops		= &ops,
	.owner		= THIS_MODULE,
};

static int __init pci_epf_vhub_init(void)
{
	int ret;


	ret = pci_epf_register_driver(&pci_epf_vhub_driver);
	if (ret) {
		pr_err("Failed to register pci epf vhub driver --> %d\n", ret);
		return ret;
	}

	return 0;
}

module_init(pci_epf_vhub_init);

static void __exit pci_epf_vhub_exit(void)
{
	pci_epf_unregister_driver(&pci_epf_vhub_driver);
}
module_exit(pci_epf_vhub_exit);

MODULE_DESCRIPTION("PCI EPF VHUB DRIVER");
MODULE_LICENSE("GPL v2");
