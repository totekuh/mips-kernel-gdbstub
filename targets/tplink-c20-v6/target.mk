TARGET_NAME := TP-Link Archer C20 V6 EU
TARGET_STATUS := live-verified
TARGET_OUTDIR := output
IMAGE_TAG := tplink-c20-v6-gcc-4.6.4-linux-2.6.36-r2

TARGET_TRIPLE := mipsel-linux
TARGET_ARCH := mips32r2
TARGET_ENDIAN := little
GCC_VER := 4.6.4
GCC_URL := https://ftp.gnu.org/gnu/gcc/gcc-4.6.4/gcc-4.6.4.tar.bz2
GCC_SHA256 := 35af16afa0b67af9b8eb15cafb76d2bc5f568540552522f5dc2c88dd45d977e8
BINUTILS_VER := 2.22
BINUTILS_URL := https://ftp.gnu.org/gnu/binutils/binutils-2.22.tar.bz2
BINUTILS_SHA256 := 6c7af8ed1c8cf9b4b9d6e6fe09a3e1d3d479fe63984ba8b9b26bf356b6313ca9

KERNEL_SOURCE_KIND := tar
LINUX_VER := 2.6.36
LINUX_URL := http://cdn.kernel.org/pub/linux/kernel/v2.6/linux-2.6.36.tar.xz
LINUX_SHA256 := 8feffb29ad70eadcac9ae70f19f455a12c58b166f82e5cac4b62fff57fc0a9f0
LINUX_GIT_URL := unused
LINUX_GIT_COMMIT := unused
LINUX_GIT_SUBDIR := unused
KERNEL_DEFCONFIG := malta_defconfig
KERNEL_OLD_CONFIG := oldnoconfig
KERNEL_BUILD_NAME := tplink-c20-v6
KERNEL_SWRT_NAME := upstream

EXPECTED_VERMAGIC := 2.6.36 mod_unload MIPS32_R2 32BIT
EXPECTED_ELF_FLAGS := 0x70001001
MODULE_PORT := 4447
QEMU_CPU := 34Kf
QEMU_SMP := 1
QEMU_KCFLAGS := -Wno-unused-but-set-variable
