#ifndef PCIE_LS_H_
#define PCIE_LS_H_

#include <linux/clk.h>
#include <linux/compiler.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/of_pci.h>
#include <linux/phy/phy.h>
#include <linux/pci.h>
#include <linux/pci_regs.h>
#include <linux/platform_device.h>
#include <linux/dmaengine.h>
#include <linux/resource.h>
#include <linux/types.h>
#include "pcie-designware.h"
#include "dw-edma-core.h"

#define LS_PCIE_MAX_FUNC 8
struct ls_pcie {
    struct dw_pcie pci;
    u8 rom_bar_atu[LS_PCIE_MAX_FUNC];
};
struct dma_chan *ls_pcie_request_dma_chan(struct ls_pcie *priv, bool write);
void ls_pcie_dma_release_chan(struct dma_chan *chan);
int ls_pcie_dma_read_write(struct dma_chan *chan, phys_addr_t dst, phys_addr_t src, size_t len,
        dma_async_tx_callback callback,void *callback_param,bool read);
int ls_pcie_set_msgd_outbound_atu(struct ls_pcie *pcie);
void ls_pcie_clear_msgd_outbound_atu(struct ls_pcie *pcie);
int ls_pcie_ep_set_rom_bar(struct ls_pcie *pcie,u8 func_no,dma_addr_t vbios_addr,u32 size);
void ls_pcie_ep_clear_rom_bar(struct ls_pcie *pcie,u8 func_no);

#endif

