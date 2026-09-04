#!/bin/sh
set -eu

# Recreate the same UP Malta configuration used to compile the TP-Link module.
exec sh /build/targets/tplink-c20-v6/configure-kernel.sh
