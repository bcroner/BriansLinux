obj-m += drivers/brians_zero_io.o

KDIR ?= /lib/modules/$(shell uname -r)/build
BPF_CLANG ?= clang
MULTIARCH := $(shell uname -m)-linux-gnu

ifeq ($(KERNELRELEASE),)
all: kmod bpf

kmod:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules

bpf: sched_ext/sched_brians.bpf.o

sched_ext/sched_brians.bpf.o: sched_ext/sched_brians.bpf.c sched_ext/sched_brians.h
	$(BPF_CLANG) -O2 -g -Wall -Werror -target bpf -Isched_ext -I/usr/include/$(MULTIARCH) -c $< -o $@

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -f sched_ext/sched_brians.bpf.o

.PHONY: all kmod bpf clean
endif
