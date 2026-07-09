O=$(shell pwd)/bin

all:
	$(MAKE) -C src O=$(O)

clean:
	$(MAKE) -C src O=$(O) clean
