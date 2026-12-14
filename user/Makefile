CC      ?= gcc
CFLAGS  ?= -O2 -g
CFLAGS  += -Wall -Wextra -std=gnu11 -I../kernel
LDLIBS_THREADS := -pthread

PROGS := cli_semaforo teste_concorrencia

.PHONY: all clean

all: $(PROGS)

cli_semaforo: cli_semaforo.c ../kernel/semaforo_ioctl.h
	$(CC) $(CFLAGS) -o $@ $<

teste_concorrencia: teste_concorrencia.c ../kernel/semaforo_ioctl.h
	$(CC) $(CFLAGS) $(LDLIBS_THREADS) -o $@ $<

clean:
	rm -f $(PROGS)
