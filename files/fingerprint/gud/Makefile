# Trustonic TEE driver (GPL-2.0), FF-A variant
obj-m := mcDrvModule-ffa.o
mcDrvModule-ffa-y := admin.o client.o clientlib.o clock.o fastcall.o ffa.o iwp.o logging.o main.o mcp.o mmu.o nq.o protocol.o protocol_be.o protocol_fe.o session.o teeclientapi.o user.o vlx_be.o vlx_common.o vlx_fe.o xen_be.o xen_common.o xen_fe.o raite_be.o raite_common.o raite_fe.o
ccflags-y += -DNDEBUG -DMTK_ADAPTED -DCONFIG_ARM_FFA_TRANSPORT_MODULE=1 -DCONFIG_ARM_FFA_SMCCC=1 -I$(src)
