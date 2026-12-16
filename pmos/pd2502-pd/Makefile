ifneq ($(KERNELRELEASE),)
obj-m := mt6379_pd.o sc8550v_monitor.o
else
KDIR ?= $(HOME)/kernel-build-vivo
all:
	$(MAKE) -C $(KDIR) ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- M=$(CURDIR) W=1 modules
test:
	$(CC) -Wall -Wextra -Werror -std=c11 test.c -o test-policy
	./test-policy
	python3 test-frames.py
	$(CC) -Wall -Wextra -Werror -std=c11 test-9v.c -o test-9v
	./test-9v
clean:
	$(MAKE) -C $(KDIR) ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- M=$(CURDIR) clean
	rm -f test-policy test-frames test-9v test.pp test.dtb
.PHONY: all test clean
endif

.PHONY: dt-check
dt-check:
	cpp -nostdinc -undef -D__DTS__ -x assembler-with-cpp -I$(KDIR)/include -I$(KDIR)/arch/arm64/boot/dts/mediatek -I$(KDIR)/scripts/dtc/include-prefixes pd2502-test.dts > test.pp
	$(KDIR)/scripts/dtc/dtc -I dts -O dtb -o test.dtb test.pp
	python3 check-dt.py
