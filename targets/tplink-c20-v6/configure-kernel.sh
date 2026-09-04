#!/bin/sh
set -eu

make ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" malta_defconfig
scripts/config --set-str LOCALVERSION ""
scripts/config --disable LOCALVERSION_AUTO
scripts/config --enable MODULES
scripts/config --enable MODULE_UNLOAD
scripts/config --disable MODULE_FORCE_UNLOAD
scripts/config --disable MODVERSIONS
scripts/config --disable SMP
scripts/config --disable PREEMPT
scripts/config --disable PREEMPT_VOLUNTARY
scripts/config --disable PREEMPT_NONE
scripts/config --disable MIPS_MT_SMP
scripts/config --disable MIPS_MT_SMTC
scripts/config --enable MIPS_MT_DISABLED
scripts/config --enable CPU_MIPS32_R2
scripts/config --disable CPU_MIPS32_R1
scripts/config --disable 64BIT
scripts/config --enable 32BIT
scripts/config --enable CPU_LITTLE_ENDIAN
scripts/config --disable CPU_BIG_ENDIAN
make ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" oldnoconfig
make ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" modules_prepare
