KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

.PHONY: all module user clean load unload test

all: module user

module:
	$(MAKE) -C $(KDIR) M=$(PWD)/kernel modules

user:
	$(MAKE) -C user

clean:
	$(MAKE) -C $(KDIR) M=$(PWD)/kernel clean
	$(MAKE) -C user clean

load:
	@sudo ./scripts/load.sh

unload:
	@sudo ./scripts/unload.sh

test: all
	@sudo ./scripts/testes.sh
