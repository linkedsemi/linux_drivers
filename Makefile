KDIR ?= /home/wsl/zynq/ax_peta/build/tmp/work/zynq_generic-xilinx-linux-gnueabi/linux-xlnx/5.15.36+git999-r0/linux-xlnx-5.15.36+git999/ 

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean