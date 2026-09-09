obj-m := \
	ls_kcs.o \
	ls_vuart.o \
	pci-epf-vga.o \
	pcie-ls.o \
	pci-epf-xhci.o \
	ls_pcie_mctp.o \
	mailbox-ls.o \
	lock_free_fifo.o \
	ls_pcie_vusb.o \
	ls_jtag.o

obj-m += pcie-vhub.o
pcie-vhub-objs :=  pcie_vhub/vhub.o pcie_vhub/dev.o pcie_vhub/ep.o

obj-m += ls-vhub.o
ls-vhub-objs :=  vhub/vhub.o vhub/dev.o vhub/ep_pool.o vhub/ep0.o vhub/epn.o vhub/debugfs.o vhub/trace.o

ccflags-y := \
	-I$(srctree)/drivers/char/ipmi/ \
	-I$(srctree)/drivers/pci/controller/dwc/ \
	-I$(srctree)/drivers/dma/dw-edma/

subdir-ccflags-y += -I$(src)