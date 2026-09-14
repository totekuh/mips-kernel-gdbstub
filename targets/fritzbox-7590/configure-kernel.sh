#!/bin/sh
set -eu

cp .config.avm .config
scripts/config --set-str LOCALVERSION ""
scripts/config --disable LOCALVERSION_AUTO
make ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" olddefconfig
make ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" modules_prepare
