MODULE = page-walker-kmod
ccflags-y += -Wno-unused-variable -Wno-unused-function -Wmissing-prototypes -w
obj-m += $(MODULE).o
KERNELDIR ?= /lib/modules/$(shell uname -r)/build
PWD := $(shell pwd)
LLVM = 1

all: $(MODULE)

%.o: %.c
	@echo "  CC      $<"
	@$(CC) -c $< -o $@

$(MODULE):
	$(MAKE) -C $(KERNELDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KERNELDIR) M=$(PWD) clean
