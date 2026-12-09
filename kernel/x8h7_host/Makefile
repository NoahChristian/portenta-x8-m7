# SPDX-License-Identifier: MIT
#
# The host's bridge modules. Built out of tree against the image's kernel,
# by bitbake through the x8h7 recipe or by kernel/build_x8h7_host.sh.

obj-m += x8h7_drv.o
obj-m += x8h7_ui.o
obj-m += x8h7_h7.o
obj-m += x8h7_adc.o
obj-m += x8h7_gpio.o
obj-m += x8h7_pwm.o
obj-m += x8h7_rtc.o
obj-m += x8h7_uart.o
obj-m += x8h7_can.o

SRC := $(shell pwd)

all:
	$(MAKE) -C $(KERNEL_SRC) M=$(SRC) modules

modules_install:
	$(MAKE) -C $(KERNEL_SRC) M=$(SRC) modules_install

clean:
	rm -f *.o *~ core .depend .*.cmd *.ko *.mod *.mod.c Module.symvers modules.order
