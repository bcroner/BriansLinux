obj-m += drivers/brians_zero_io.o

KDIR ?= /lib/modules/$(shell uname -r)/build
BPF_CLANG ?= clang

all: kmod bpf

kmod:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

bpf:
	$(BPF_CLANG) -O2 -g -target bpf -Isched_ext -c sched_ext/sched_brians.bpf.c -o sched_ext/sched_brians.bpf.o

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
	rm -f sched_ext/sched_brians.bpf.o
