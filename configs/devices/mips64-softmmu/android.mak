# Bionic's <sys/endian.h> defines __LITTLE_ENDIAN_BITFIELD, which the CAN FD
# controller's header redefines.
include default.mak

CONFIG_CAN_CTUCANFD=n
CONFIG_CAN_CTUCANFD_PCI=n
