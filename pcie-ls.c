#include "pcie-ls.h"

struct ls_pcie_of_data {
    enum dw_pcie_device_mode mode;
};
#define NUM_DMA_WR_CHAN 8
#define NUM_DMA_RD_CHAN 8
#define ATU_ROM_BAR_IDX 6

int ls_pcie_ep_set_rom_bar(struct ls_pcie *pcie,u8 func_no,dma_addr_t vbios_addr,u32 size)
{
	struct dw_pcie *pci = &pcie->pci;
    struct dw_pcie_ep *ep = &pci->ep;
	u32 free_win = find_first_zero_bit(ep->ib_window_map, pci->num_ib_windows);
    dev_info(pci->dev, "Set ROM BAR: func_no=%d, atu_win=%d, vbios_addr=0x%llx, size=0x%x\n", func_no, free_win, vbios_addr, size);

	int ret = dw_pcie_prog_ep_inbound_atu(pci,func_no,free_win,PCIE_ATU_TYPE_MEM,vbios_addr,ATU_ROM_BAR_IDX);
    
    if (ret) {
        dev_err(pci->dev, "Failed to program inbound ATU\n");
        return ret;
    }
    pcie->rom_bar_atu[func_no] = free_win + 1;
	set_bit(free_win, ep->ib_window_map);

    dw_pcie_dbi_ro_wr_en(pci);
	dw_pcie_ep_writel_dbi2(&pci->ep, func_no, PCI_ROM_ADDRESS, PCI_ROM_ADDRESS_ENABLE);
	dw_pcie_ep_writel_dbi2(&pci->ep, func_no, PCI_ROM_ADDRESS, lower_32_bits(size - 1));
	dw_pcie_ep_writel_dbi(&pci->ep, func_no, PCI_ROM_ADDRESS, PCI_ROM_ADDRESS_ENABLE);

	dw_pcie_dbi_ro_wr_dis(pci);
    return 0;
}
EXPORT_SYMBOL(ls_pcie_ep_set_rom_bar);

void ls_pcie_ep_clear_rom_bar(struct ls_pcie *pcie,u8 func_no)
{
    struct dw_pcie *pci = &pcie->pci;
    struct dw_pcie_ep *ep = &pci->ep;

    dw_pcie_dbi_ro_wr_en(pci);

    dw_pcie_ep_writel_dbi2(&pci->ep, func_no, PCI_ROM_ADDRESS, 0x0);
    dw_pcie_ep_writel_dbi(&pci->ep, func_no, PCI_ROM_ADDRESS, 0x0);

    dw_pcie_dbi_ro_wr_dis(pci);

    if(pcie->rom_bar_atu[func_no])
    {
        dev_info(pci->dev, "Clear ROM BAR: func_no=%d, atu_win=%d\n", func_no, pcie->rom_bar_atu[func_no] - 1);
    	dw_pcie_disable_atu(pci, PCIE_ATU_REGION_DIR_IB, pcie->rom_bar_atu[func_no] - 1);
        clear_bit(pcie->rom_bar_atu[func_no] - 1, ep->ib_window_map);
        pcie->rom_bar_atu[func_no] = 0;
    }
}
EXPORT_SYMBOL(ls_pcie_ep_clear_rom_bar);

static void ls_pcie_remove(struct platform_device *pdev)
{
	struct ls_pcie *ls_pcie = platform_get_drvdata(pdev);
    pci_epc_deinit_notify(ls_pcie->pci.ep.epc);
    dw_pcie_ep_deinit(&ls_pcie->pci.ep);
}

static void ls_pcie_ep_init(struct dw_pcie_ep *ep)
{
	struct dw_pcie *pci = to_dw_pcie_from_ep(ep);
	enum pci_barno bar;

	for (bar = 0; bar < PCI_STD_NUM_BARS; bar++)
		dw_pcie_ep_reset_bar(pci, bar);
}

static int ls_pcie_ep_raise_irq(struct dw_pcie_ep *ep, u8 func_no,
				unsigned int type, u16 interrupt_num)
{
	struct dw_pcie *pci = to_dw_pcie_from_ep(ep);

	switch (type) {
	case PCI_IRQ_INTX:
		return dw_pcie_ep_raise_intx_irq(ep, func_no);
	case PCI_IRQ_MSI:
		return dw_pcie_ep_raise_msi_irq(ep, func_no, interrupt_num);
	case PCI_IRQ_MSIX:
		return dw_pcie_ep_raise_msix_irq(ep, func_no, interrupt_num);
	default:
		dev_err(pci->dev, "UNKNOWN IRQ type\n");
	}

	return 0;
}

static const struct pci_epc_features ls_pcie_epc_features = {
	.linkup_notifier = false,
	.msi_capable = true,
	.msix_capable = false,
};

static const struct pci_epc_features*
ls_pcie_ep_get_features(struct dw_pcie_ep *ep)
{
    return &ls_pcie_epc_features;
}

static const struct dw_pcie_ep_ops pcie_ep_ops = {
	.init = ls_pcie_ep_init,
	.raise_irq = ls_pcie_ep_raise_irq,
	.get_features = ls_pcie_ep_get_features,
};

static int ls_pcie_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
    const struct ls_pcie_of_data *of_data = of_device_get_match_data(dev);
    dev_info(dev, "ls pcie probe entry,platform_device %px\n",pdev);
    int ret = 0;
    if(!of_data){
		dev_err(dev, "of_device_get_match_data fail\n");
        return -EINVAL;
    }

    struct ls_pcie *ls_pcie = devm_kzalloc(dev,sizeof(*ls_pcie),GFP_KERNEL);
    if(!ls_pcie){
		dev_err(dev, "ls pcie devm_kzalloc fail\n");
        return -ENOMEM;
    }
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(64));
    if(ret)
    {
        dev_err(dev, "dma_set_mask_and_coherent fail,%d\n",ret);
        return ret;
    }
    ls_pcie->pci.dev = dev;
    platform_set_drvdata(pdev,ls_pcie);
    switch(of_data->mode)
    {
    case DW_PCIE_RC_TYPE:
		dev_err(dev, "ls pcie rc not supported\n");
        ret = -EINVAL;
    break;
    case DW_PCIE_EP_TYPE:
        ls_pcie->pci.ep.ops = &pcie_ep_ops;
        dev_info(dev, "dw_pcie_ep_init\n");
        ls_pcie->pci.edma.nr_irqs = 1;
        ls_pcie->pci.edma.ll_wr_cnt = NUM_DMA_WR_CHAN;
        ls_pcie->pci.edma.ll_rd_cnt = NUM_DMA_RD_CHAN;
        ls_pcie->pci.edma.mf = EDMA_MF_HDMA_NATIVE;
        ret = dw_pcie_ep_init(&ls_pcie->pci.ep);
        if(ret){
			dev_err(dev, "dw_pcie_ep_init fail,%d\n",ret);
            return ret;
        }

        dev_info(dev,"pci->dbi_base=0x%px\n",ls_pcie->pci.dbi_base);
        dev_info(dev,"pci->dbi_base2=0x%px\n",ls_pcie->pci.dbi_base2);
        dev_info(dev,"pci->atu_base=0x%px\n",ls_pcie->pci.atu_base);
        dev_info(dev,"pci->atu_size=0x%lx\n",ls_pcie->pci.atu_size);
        dev_info(dev,"pci->atu_phys_addr=0x%llx\n",ls_pcie->pci.atu_phys_addr);
        dev_info(dev,"pci->dbi_phys_addr=0x%llx\n",ls_pcie->pci.dbi_phys_addr);
        dev_info(dev,"pci->edma.reg_base=0x%px\n",ls_pcie->pci.edma.reg_base);
        
        dev_info(dev, "dw_pcie_ep_init_registers\n");

        ret = dw_pcie_ep_init_registers(&ls_pcie->pci.ep);
        if(ret) {
			dev_err(dev, "dw_pcie_ep_init_registers fail,%d\n",ret);
            dw_pcie_ep_deinit(&ls_pcie->pci.ep);
        }
        dev_info(dev, "pci_epc_init_notify\n");
        
		pci_epc_init_notify(ls_pcie->pci.ep.epc);
    break;
    default:
		dev_err(dev, "INVALID device type %d\n", of_data->mode);

        ret = -EINVAL;
    break;
    }
    return ret;
}

static const struct ls_pcie_of_data ls_pcie_rc_of_data = {
    .mode = DW_PCIE_RC_TYPE,
};

static const struct ls_pcie_of_data ls_pcie_ep_of_data = {
    .mode = DW_PCIE_EP_TYPE,
};

static const struct of_device_id ls_pcie_of_match[] = {
	{ .compatible = "linkedsemi,ls-pcie-rc",.data = &ls_pcie_rc_of_data },
	{ .compatible = "linkedsemi,ls-pcie-ep",.data = &ls_pcie_ep_of_data },
	{},
};
MODULE_DEVICE_TABLE(of, ls_pcie_of_match);

static struct platform_driver ls_pcie_driver = {
    .probe = ls_pcie_probe,
    .remove_new = ls_pcie_remove,
    .driver = {
        .name = "ls-pcie",
        .of_match_table = ls_pcie_of_match,
    },
};
module_platform_driver(ls_pcie_driver);
MODULE_DESCRIPTION("PCIe controller driver for Linkedsemi SOCs");
MODULE_LICENSE("GPL v2");


