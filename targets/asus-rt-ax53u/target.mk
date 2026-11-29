TARGET_NAME := ASUS RT-AX53U
TARGET_STATUS := live-verified
TARGET_OUTDIR := output/asus-rt-ax53u
IMAGE_TAG := asus-rt-ax53u-gcc-5.4.0-linux-4.4.198-r1

TARGET_TRIPLE := mipsel-linux
TARGET_ARCH := mips32r2
TARGET_ENDIAN := little
GCC_VER := 5.4.0
GCC_URL := http://ftp.gnu.org/gnu/gcc/gcc-5.4.0/gcc-5.4.0.tar.bz2
GCC_SHA256 := 608df76dec2d34de6558249d8af4cbee21eceddbcb580d666f7a5a583ca3303a
BINUTILS_VER := 2.22
BINUTILS_URL := http://ftp.gnu.org/gnu/binutils/binutils-2.22.tar.bz2
BINUTILS_SHA256 := 6c7af8ed1c8cf9b4b9d6e6fe09a3e1d3d479fe63984ba8b9b26bf356b6313ca9

# Closest public SWRT source immediately preceding ASUS build 69061.  This is
# an offline build scaffold, not proof that ASUS shipped this exact tree.
KERNEL_SOURCE_KIND := git
LINUX_VER := 4.4.198
LINUX_URL := unused
LINUX_SHA256 := unused
LINUX_GIT_URL := https://github.com/SWRT-dev/swrt-gpl.git
LINUX_GIT_COMMIT := 6f3dc9471e88b645d1236c0414e0669827599f51
LINUX_GIT_SUBDIR := release/linux/mtk/linux-4.4.198
KERNEL_DEFCONFIG := mt7621_defconfig
KERNEL_OLD_CONFIG := olddefconfig
KERNEL_BUILD_NAME := RT-AX53U
KERNEL_SWRT_NAME := ASUSWRT

EXPECTED_VERMAGIC := 4.4.198 SMP mod_unload MIPS32_R2 32BIT
EXPECTED_ELF_FLAGS := 0x70001001
MODULE_PORT := 4447
QEMU_CPU := 34Kf
QEMU_SMP := 2
QEMU_KCFLAGS := -Wno-unused-but-set-variable -Wno-error=discarded-qualifiers
