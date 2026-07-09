#
# Makefile for building xvcd with wiringPi GPIO bit-bang JTAG
#
# GPIO pins can be overridden on the command line:
#
#    make GPIO_TCK=11 GPIO_TDI=10 GPIO_TDO=9 GPIO_TMS=25
#

O ?= .
OBJ ?= $(O)/obj

CFLAGS = -Werror -Wall -Os
LDFLAGS = -ldl

ifdef GPIO_TCK
   CFLAGS += -DGPIO_TCK=$(GPIO_TCK)
endif
ifdef GPIO_TDI
   CFLAGS += -DGPIO_TDI=$(GPIO_TDI)
endif
ifdef GPIO_TDO
   CFLAGS += -DGPIO_TDO=$(GPIO_TDO)
endif
ifdef GPIO_TMS
   CFLAGS += -DGPIO_TMS=$(GPIO_TMS)
endif

all: $(O) $(O)/xvcd

.PHONY: $(O) $(OBJ)

$(O):
	mkdir -p $(O)

$(OBJ):
	mkdir -p $(OBJ)

$(O)/xvcd: $(OBJ)/io_wiringpi.o $(OBJ)/xvcd.o
	$(CC) -o $@ $^ $(LDFLAGS)

$(OBJ)/%.o: %.c $(OBJ) io_wiringpi.h
	$(CC) -c $< -o $@ $(CFLAGS)

clean:
	rm -rf $(OBJ) $(O)/xvcd

.PHONY: clean
