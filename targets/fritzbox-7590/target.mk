TARGET_NAME := AVM Fritz!Box 7590
TARGET_STATUS := live-load-verified
TARGET_OUTDIR := output/fritzbox-7590
IMAGE_TAG := fritzbox-7590-gcc-8.4.0-linux-4.9.337-r1

TARGET_TRIPLE := mips-linux
TARGET_ARCH := interaptiv
TARGET_ENDIAN := big
GCC_VER := 8.4.0
GCC_URL := https://ftp.gnu.org/gnu/gcc/gcc-8.4.0/gcc-8.4.0.tar.xz
GCC_SHA256 := e30a6e52d10e1f27ed55104ad233c30bd1e99cfb5ff98ab022dc941edd1b2dd4
BINUTILS_VER := 2.32
BINUTILS_URL := https://ftp.gnu.org/gnu/binutils/binutils-2.32.tar.xz
BINUTILS_SHA256 := 0ab6c55dd86a92ed561972ba15b9b70a8b9f75557f896446c82e8b36e473ee04

KERNEL_SOURCE_KIND := avm
LINUX_VER := 4.9.337
LINUX_URL := https://osp.avm.de/fritzbox/fritzbox-7590/source-files-FRITZ.Box_7590-grx5-08.25.tar.gz
LINUX_SHA256 := 61e0969cf2c5e4fc3942eeb8da765115f1612fdf11c563428f54f2cfe45bf9dc
LINUX_GIT_URL := unused
LINUX_GIT_COMMIT := unused
LINUX_GIT_SUBDIR := unused
KERNEL_DEFCONFIG := .config.avm
KERNEL_OLD_CONFIG := olddefconfig
KERNEL_BUILD_NAME := fritzbox-7590
KERNEL_SWRT_NAME := avm

EXPECTED_VERMAGIC := 4.9.337 SMP mod_unload modversions MIPS32_R2 32BIT
EXPECTED_ELF_FLAGS := 0x70001001
MODULE_PORT := 4447
QEMU_CPU := 34Kf
QEMU_SMP := 4
QEMU_KCFLAGS := -Wno-unused-but-set-variable -Wno-error=discarded-qualifiers
