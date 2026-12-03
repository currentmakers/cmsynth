# List the voices in a DX7 .syx file, or dump one voice's parameters.
#
#   make
#   ./syxdump bank.syx          names and checksum
#   ./syxdump bank.syx 11       all parameters of voice 11 (1-32)

SRC = ../../src
CC ?= cc
CFLAGS ?= -O2 -g -Wall -Wextra
CFLAGS += -std=gnu11 -I$(SRC)

syxdump: syxdump.c $(SRC)/dx7.c $(SRC)/dx7.h
	$(CC) $(CFLAGS) -o $@ syxdump.c $(SRC)/dx7.c -lm

clean:
	rm -f syxdump

.PHONY: clean
