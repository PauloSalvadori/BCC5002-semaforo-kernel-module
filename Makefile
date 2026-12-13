KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

.PHONY: all clean load unload

all:
	$(MAKE) -C $(KDIR) M=$(PWD)/kernel modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD)/kernel clean

load:
	@sudo ./scripts/load.sh

unload:
	@sudo ./scripts/unload.sh
