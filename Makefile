KDIR ?= /home/wsl/zynq/z7p/build/tmp/work/zynqmp_generic_xczu19eg-amd-linux/linux-xlnx/6.12.10+git/linux-xlnx-6.12.10+git

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean