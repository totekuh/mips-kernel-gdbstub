#!/bin/sh
set -eu

# Exercise the ASUS Linux-4.4/SMP code path on an emulatable Malta board.
# This is deliberately not presented as an RT-AX53U hardware model.
make ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" malta_defconfig
# Do not link the vendor-only prebuilt fast-path blob into the generic Malta
# test kernel. It expects ASUS runtime glue which QEMU neither has nor needs.
if [ -f net/swrt_fastpath/fast_path.obj ]; then
	mv net/swrt_fastpath/fast_path.obj net/swrt_fastpath/fast_path.obj.qemu-disabled
fi
scripts/config --set-str LOCALVERSION ""
scripts/config --disable LOCALVERSION_AUTO
scripts/config --enable MODULES
scripts/config --enable MODULE_UNLOAD
scripts/config --disable MODULE_FORCE_UNLOAD
scripts/config --disable MODVERSIONS
# The public SWRT snapshot contains an internally inconsistent vendor
# netfilter patch. The stub needs TCP/IP, not that unrelated wreckage.
scripts/config --disable NETFILTER
scripts/config --disable IPV6
scripts/config --disable NFS_FS
scripts/config --disable NFSD
scripts/config --disable EXT2_FS
scripts/config --disable EXT4_FS
scripts/config --disable SCSI
scripts/config --disable ATA
scripts/config --disable MTD
scripts/config --disable WIRELESS
scripts/config --disable WLAN
scripts/config --disable FB
scripts/config --enable SMP
scripts/config --enable MIPS_MT_SMP
scripts/config --disable MIPS_MT_SMTC
scripts/config --disable MIPS_MT_DISABLED
scripts/config --set-val NR_CPUS 2
scripts/config --disable PREEMPT
# QEMU's emulated 34K VPE clock starves the secondary scheduler tick in
# tickless mode on this old kernel.  Periodic ticks keep SMP/RCU deterministic.
scripts/config --disable NO_HZ
scripts/config --disable NO_HZ_IDLE
scripts/config --enable HZ_PERIODIC
scripts/config --disable MIPS_MT_FPAFF
scripts/config --enable CPU_MIPS32_R2
scripts/config --disable CPU_MIPS32_R1
scripts/config --disable 64BIT
scripts/config --enable 32BIT
scripts/config --enable CPU_LITTLE_ENDIAN
scripts/config --disable CPU_BIG_ENDIAN
make ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" olddefconfig
make ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" modules_prepare
