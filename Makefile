ifneq ($(KERNELRELEASE),)
# kbuild part of makefile

obj-m  := ftx232_gpio.o

# Detect Kernel >= 6.17 in order to use new GPIO API which is incompatible with previous versions
ifeq ($(shell test $(VERSION) -gt 6 -o $(VERSION) -eq 6 -a $(PATCHLEVEL) -ge 17 && echo 1), 1)
	CFLAGS_ftx232_gpio.o += -DUSE_NEW_GPIO_API
endif

else
# normal makefile

KDIR ?= /lib/modules/`uname -r`/build

all default:
	$(MAKE) -C $(KDIR) M=$$PWD

install:
	$(MAKE) -C $(KDIR) M=$$PWD modules_install
	echo "blacklist ftdi_sio" > /etc/modprobe.d/ftdi_sio-blacklist.conf
	rmmod ftdi_sio || true
	depmod -a

uninstall:
	rm -f /etc/modprobe.d/ftdi_sio-blacklist.conf
	find /lib/modules/`uname -r` -name "ftx232_gpio.ko.xz" -exec rm {} \;
	rmmod ftx232_gpio || true
	depmod -a

endif
