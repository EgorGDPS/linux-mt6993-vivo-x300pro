# Mainline FF-A as modules: build.sh copies the unchanged sources from drivers/firmware/arm_ffa here
obj-m := ffa-core.o ffa-module.o
ffa-core-y := bus.o
ffa-module-y := driver.o smccc.o
ccflags-y += -DCONFIG_ARM_FFA_TRANSPORT_MODULE=1 -DCONFIG_ARM_FFA_SMCCC=1
