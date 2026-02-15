#include <linux/module.h>
#include <linux/io.h>
#include <linux/firmware.h>
#include <linux/dma-mapping.h>
#include <linux/pci_ids.h>
#include <linux/pci-epc.h>
#include <linux/pci-epf.h>
#include <linux/pci_regs.h>
#include <linux/of_reserved_mem.h>
#include "pcie-ls.h"
#define VGA_VENDOR_ID 0x2222
#define VGA_DEVICE_ID 0x1111
#define FRAME_BUFFER_BAR BAR_2
#define FRAME_BUFFER_SIZE (16*1024*1024)
#define VBIOS_FIRMWARE_FILE_NAME "vbios_fw.bin"
#define VBIOS_BUF_SIZE (1*1024*1024)
struct pci_epf_vga{
	struct pci_epf		*epf;
	const struct firmware *vbios_fw;
	dma_addr_t vbios_dma_addr;
	void *vbios_buf;
};

static struct pci_epf_header vga_header = {
	.vendorid	= VGA_VENDOR_ID,
	.deviceid	= VGA_DEVICE_ID,
	.baseclass_code = PCI_BASE_CLASS_DISPLAY,
	.subclass_code = PCI_CLASS_DISPLAY_VGA & 0xff,
	.interrupt_pin	= PCI_INTERRUPT_UNKNOWN,
};

static int pci_epf_vga_epc_init(struct pci_epf *epf)
{
	dev_info(&epf->dev, "pci_epf_vga_epc_init called\n");
    return 0;
}

static void pci_epf_vga_epc_deinit(struct pci_epf *epf)
{
	dev_info(&epf->dev, "pci_epf_vga_epc_deinit called\n");
}

static int pci_epf_vga_link_up(struct pci_epf *epf)
{
	dev_info(&epf->dev, "pci_epf_vga_link_up called\n");
	return 0;
}

static int pci_epf_vga_link_down(struct pci_epf *epf)
{
	dev_info(&epf->dev, "pci_epf_vga_link_down called\n");
	return 0;
}

static const struct pci_epc_event_ops pci_epf_vga_event_ops = {
	.epc_init = pci_epf_vga_epc_init,
	.epc_deinit = pci_epf_vga_epc_deinit,
	.link_up = pci_epf_vga_link_up,
	.link_down = pci_epf_vga_link_down,
};

static int pci_epf_vga_probe(struct pci_epf *epf,
			      const struct pci_epf_device_id *id)
{
	struct pci_epf_vga *epf_vga;
	struct device *dev = &epf->dev;

	epf_vga = devm_kzalloc(dev, sizeof(*epf_vga), GFP_KERNEL);
	if (!epf_vga)
		return -ENOMEM;
    epf->header = &vga_header;
    epf->event_ops = &pci_epf_vga_event_ops;
    epf_vga->epf = epf;
    epf_set_drvdata(epf,epf_vga);
    return 0;
}

static void pci_epf_vga_unbind(struct pci_epf *epf)
{
	struct pci_epf_vga *epf_vga = epf_get_drvdata(epf);
	struct pci_epc *epc = epf->epc;
	struct ls_pcie *ls_pcie = dev_get_drvdata(epc->dev.parent);
	dev_info(&epf->dev, "pci_epf_vga_unbind called\n");
	ls_pcie_ep_clear_rom_bar(ls_pcie,epf->func_no);
	pci_epc_clear_bar(epc, epf->func_no, epf->vfunc_no,&epf->bar[FRAME_BUFFER_BAR]);
	pci_epf_free_space(epf, epf->bar[FRAME_BUFFER_BAR].addr, FRAME_BUFFER_BAR,PRIMARY_INTERFACE);
	release_firmware(epf_vga->vbios_fw);
	dma_free_coherent(&epf->dev,VBIOS_BUF_SIZE,epf_vga->vbios_buf,epf_vga->vbios_dma_addr);
}

static int pci_epf_vga_bind(struct pci_epf *epf)
{
	struct pci_epf_vga *epf_vga = epf_get_drvdata(epf);
    size_t vga_fb_size = FRAME_BUFFER_SIZE;
	struct pci_epc *epc = epf->epc;
	const struct pci_epc_features *epc_features;
	struct device *dev = &epf->dev;
	struct pci_epf_header *header = epf->header;
	struct ls_pcie *ls_pcie = dev_get_drvdata(epc->dev.parent);
	int ret;
	dev_info(&epf->dev, "pci_epf_vga_bind called\n");
	ret = pci_epc_write_header(epc, epf->func_no, epf->vfunc_no, header);
	if (ret) {
		dev_err(dev, "Configuration header write failed\n");
		return ret;
	}
	epc_features = pci_epc_get_features(epc, epf->func_no, epf->vfunc_no);
	if (!epc_features) {
		dev_err(dev, "epc_features not implemented\n");
		return -EOPNOTSUPP;
	}

	ret = of_reserved_mem_device_init(ls_pcie->pci.dev);
	if (ret) {
		dev_err(dev, "Failed to init vga reserved memory\n");
		return ret;
	}

    epf_vga->vbios_buf = dma_alloc_coherent(ls_pcie->pci.dev,VBIOS_BUF_SIZE,&epf_vga->vbios_dma_addr, GFP_KERNEL);
	if(!epf_vga->vbios_buf)
	{
		dev_err(ls_pcie->pci.dev, "vbios dma buf alloc fail\n");
		return -ENOMEM;
	}
	dev_info(dev, "vbios_buf virt addr: %p, dma addr: %pad\n", epf_vga->vbios_buf, &epf_vga->vbios_dma_addr);

	ret = ls_pcie_ep_set_rom_bar(ls_pcie,epf->func_no,epf_vga->vbios_dma_addr,VBIOS_BUF_SIZE);
	if(ret)
	{
		dev_err(dev, "Failed to set rom bar,%d\n", ret);
		return ret;
	}

	ret = request_firmware_into_buf(&epf_vga->vbios_fw,VBIOS_FIRMWARE_FILE_NAME,dev,epf_vga->vbios_buf,VBIOS_BUF_SIZE);
	if(ret)
	{
        dev_err(dev, "Failed to load vbios firmware,%d\n", ret);
		goto free_vbios_buf;
	}

	if(!pci_epf_alloc_space(epf, vga_fb_size, FRAME_BUFFER_BAR,
				   epc_features, PRIMARY_INTERFACE))
	{
		ret = -ENOMEM;
        dev_err(dev, "Failed to alloc bar space\n");
		goto release_fw;
	}

	dev_info(dev, "fb_base addr: 0x%p, phys addr: 0x%llx\n", epf->bar[FRAME_BUFFER_BAR].addr,epf->bar[FRAME_BUFFER_BAR].phys_addr);

	ret = pci_epc_set_bar(epc, epf->func_no, epf->vfunc_no,&epf->bar[FRAME_BUFFER_BAR]);
    if (ret) {
        dev_err(dev, "Failed to set BAR0\n");
		goto free_epf_space;
    }
    return ret;

free_epf_space:
    pci_epf_free_space(epf, epf->bar[FRAME_BUFFER_BAR].addr, FRAME_BUFFER_BAR,PRIMARY_INTERFACE);
release_fw:
	release_firmware(epf_vga->vbios_fw);
free_vbios_buf:
	dma_free_coherent(ls_pcie->pci.dev,VBIOS_BUF_SIZE,epf_vga->vbios_buf,epf_vga->vbios_dma_addr);
	return ret;
}

static const struct pci_epf_ops ops = {
	.unbind	= pci_epf_vga_unbind,
	.bind	= pci_epf_vga_bind,
};

static const struct pci_epf_device_id pci_epf_vga_ids[] = {
	{
		.name = "pci_epf_vga",
	},
	{},
};

static struct pci_epf_driver pci_epf_vga_driver = {
	.driver.name	= "pci_epf_vga",
	.probe		= pci_epf_vga_probe,
	.id_table	= pci_epf_vga_ids,
	.ops		= &ops,
	.owner		= THIS_MODULE,
};

static int __init pci_epf_vga_init(void)
{
	int ret;


	ret = pci_epf_register_driver(&pci_epf_vga_driver);
	if (ret) {
		pr_err("Failed to register pci epf test driver --> %d\n", ret);
		return ret;
	}

	return 0;
}

module_init(pci_epf_vga_init);

static void __exit pci_epf_vga_exit(void)
{
	pci_epf_unregister_driver(&pci_epf_vga_driver);
}
module_exit(pci_epf_vga_exit);

MODULE_DESCRIPTION("PCI EPF VGA DRIVER");
MODULE_LICENSE("GPL v2");
