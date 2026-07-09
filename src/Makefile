#
# Makefile for building xvcd with wiringPi GPIO bit-bang JTAG
#

O ?= .
OBJ ?= $(O)/obj

CFLAGS = -Werror -Wall -Os
LDFLAGS = -ldl

all: $(O) $(O)/xvcd

.PHONY: $(O) $(OBJ)

$(O):
	mkdir -p $(O)

$(OBJ):
	mkdir -p $(OBJ)

$(O)/xvcd: $(OBJ)/io_wiringpi.o $(OBJ)/xvcd.o
	$(CC) -o $@ $^ $(LDFLAGS)
	strip $@

$(OBJ)/%.o: %.c $(OBJ) io_wiringpi.h
	$(CC) -c $< -o $@ $(CFLAGS)

clean:
	rm -rf $(OBJ) $(O)

.PHONY: clean
