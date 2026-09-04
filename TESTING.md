# Live regression tests

Runtime testing is optional and intentionally separate from the build. Build the
module with `make`, deploy it using your own transport, and load it with
`selftest=1` as described in [README.md](README.md).

Run the offline symbol-converter regression tests with:

```sh
python3 -m unittest -v tests.test_kallsyms_to_elf
```

The newest `dmesg` self-test line provides two relocated addresses:

```text
kgdbstub: selftest point=c1xxxxxx watch=c1yyyyyy (test thread active)
```

Use those values below. Old kernel log lines may survive a module reload, so use
the most recent pair.

## Raw RSP smoke test

```sh
python3 tests/rsp_smoke.py --host ROUTER_IP --port 4447
```

This checks checksum rejection, retransmission, feature negotiation, register
and memory packet sizes, malformed and out-of-range requests, oversized-packet
disconnect, reconnect, and detach.

## Normal GDB session

```sh
gdb-multiarch -q --nx
```

```gdb
set architecture mips:isa32r2
set endian little
set mipsfpu none
set confirm off
target remote ROUTER_IP:4447
info registers
x/8i $pc
break *0xc1xxxxxx
continue
stepi
set {unsigned int}0xc1yyyyyy = 0xdeadbeef
x/wx 0xc1yyyyyy
delete breakpoints
watch *(unsigned int *)0xc1yyyyyy
continue
stepi
delete breakpoints
detach
```

On the tested MT7628, CP0 watch slots 0 and 1 reject the requested IRW bits.
Warnings for those slots followed by a working slot 2 are expected.

## pygdbmi-mcp smoke test

Install `pygdbmi-mcp` and its Python MCP dependency in the active environment,
then run:

```sh
python3 tests/pygdbmi_mcp_smoke.py \
  --host ROUTER_IP \
  --port 4447 \
  --point 0xc1xxxxxx \
  --watch 0xc1yyyyyy \
  --mcp-executable pygdbmi-mcp \
  --gdb gdb-multiarch \
  --symbols-json output/kernel-symbols.json \
  --symbols-elf output/kernel-symbols.elf
```

The test launches the actual MCP stdio server, validates its live tool catalog,
requires every JSON symbol to import without rejection, sets a breakpoint by
its imported name, verifies a symbolized stop context, and exercises register
reads, disassembly, memory access, watchpoints, stepping, asynchronous
interrupt, and target-aware detach.

## Repetition and recovery

Useful stress cases include repeated attach/detach, abrupt GDB termination while
running and stopped, simultaneous clients, breakpoint-capacity exhaustion, all
three watch modes, fragmented RSP packets, bad checksums, and repeated clean
module insertion/removal.

Always detach the client before removing the module. Verify that the kernel log
reports `original exception vectors restored` after removal. The module never
writes flash; if the kernel wedges, power-cycle the target using your own lab
setup and deploy it again.
