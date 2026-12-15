# Diretório dos headers do kernel e raiz do projeto
KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

CC       ?= gcc
CFLAGS   ?= -Wall -Wextra -Werror -O2
USER_SRC := user/semaforo_cli.c
USER_BIN := user/semaforo_cli

.PHONY: all module user clean load unload

all: module user

# Compila o módulo do kernel via Kbuild
module:
	$(MAKE) -C $(KDIR) M=$(PWD)/kernel modules

# Compila a aplicação CLI em espaço de usuário
user: $(USER_BIN)

$(USER_BIN): $(USER_SRC) kernel/semaforo_ioctl.h
	$(CC) $(CFLAGS) -I$(PWD)/kernel -o $@ $(USER_SRC)

clean:
	$(MAKE) -C $(KDIR) M=$(PWD)/kernel clean
	rm -f $(USER_BIN)

load:
	@sudo ./scripts/load.sh

unload:
	@sudo ./scripts/unload.sh
