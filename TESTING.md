# Building and testing on the Archer C20 V6

## Lab map

| Endpoint | Address | Purpose |
|---|---:|---|
| Router LAN | `192.168.1.1` | Archer C20 V6 EU, firmware 251031 |
| Host `eth1` | `192.168.1.103` | Build/test workstation |
| Router TCP/4445 | | BPA root BusyBox shell |
| Router TCP/4446 | | optional `kpoked` |
| Router TCP/4447 | | `kgdbstub` RSP listener |
| Host TCP/8877 | | temporary module HTTP server |

Both router LAN and WAN cabling must remain connected. The BPA payload starts
`telnetd -l ash -p 4445` after WAN configuration on boot.

```bash
nc -z -w 2 192.168.1.1 4445 && echo UP
nc 192.168.1.1 4445
```

The target BusyBox lacks `uname`, `modinfo`, `head`, `tail`, normal SSH tools,
and `/tmp`. Use `/var/tmp` and `curl`.

## Build and verify

```bash
cd /home/witchtape/tools/mips-kernel-gdbstub
make extract
make verify
modinfo output/kgdbstub.ko
```

Required metadata:

```text
ELF 32-bit LSB relocatable, MIPS, MIPS32 rel2
vermagic: 2.6.36 mod_unload MIPS32_R2 32BIT
```

The complete cross-toolchain build is cached by Docker after the first run.

## Upload and load

The Make targets use the tested host address, shell port, and `/var/tmp` path:

```bash
make deploy
make load                 # production mode, selftest=0
make load SELFTEST=1      # lab test target enabled
```

Manual equivalent:

```bash
# Host
python3 -m http.server 8877 --bind 192.168.1.103 --directory output

# Router shell
curl -fsS -o /var/tmp/kgdbstub.ko \
  http://192.168.1.103:8877/kgdbstub.ko
insmod /var/tmp/kgdbstub.ko port=4447 selftest=1
lsmod | grep kgdbstub
dmesg | grep kgdbstub
```

Expected final load messages resemble:

```text
kgdbstub: vectors hooked table=8034ab2c bp=80008fc0 watch=800096e0
kgdbstub: selftest point=c1xxxxxx watch=c1yyyyyy (test thread active)
kgdbstub: listening on TCP/4447
kgdbstub: loaded (port=4447)
```

Use the last self-test line in `dmesg`; old lines survive unload/reload.

## Normal GDB session

```bash
gdb-multiarch -q
```

```gdb
set architecture mips:isa32r2
set endian little
set mipsfpu none
set confirm off
target remote 192.168.1.1:4447
info registers
x/8i $pc
```

Connecting performs a real stop in the module's private interrupt kthread, so
the initial PC/SP are valid. `continue` resumes it. Ctrl-C requests another safe
kernel-thread stop and works with both the CLI and MI async mode.

### Self-test breakpoint and memory

Substitute the current `point=` and `watch=` addresses from `dmesg`:

```gdb
break *0xc1xxxxxx
continue
info registers
x/5i $pc
stepi
set {unsigned int}0xc1yyyyyy = 0xdeadbeef
x/wx 0xc1yyyyyy
delete breakpoints
detach
```

### Hardware watchpoint

```gdb
watch *(unsigned int *)0xc1yyyyyy
continue
stepi
delete breakpoints
detach
```

The target's first two CP0 slots reject IRW bits. Seeing warnings for watch0 and
watch1 followed by a successful `watch2 ...` message is expected.

### Real vendor-kernel debugging

Load symbols if available, or use a verified runtime address:

```gdb
add-symbol-file /path/to/mt_wifi.ko 0xc0656000
break *RTMPDeFragmentDataFrame
continue
```

The historical `RTMPDeFragmentDataFrame` address `0xc0688924` is only valid when
the `mt_wifi` load base matches the analyzed boot. Re-resolve it after reboot.
Traps taken in atomic driver paths are deliberately auto-continued because a
single-core TCP debugger cannot sleep there without deadlocking the network stack.

## Automated live tests

With the module loaded:

```bash
make rsp-smoke
make mcp-smoke POINT=0xc1xxxxxx WATCH=0xc1yyyyyy
```

`rsp-smoke` checks checksum rejection, retransmission, feature negotiation,
register and memory packet sizes, malformed/range errors, an oversized-packet
disconnect, reconnect, and detach.

`mcp-smoke` launches the actual
`/home/witchtape/tools/pygdbmi-mcp/.venv/bin/pygdbmi-mcp` executable and drives
it as a black-box MCP client over stdio. It validates the live tool catalog and
then exercises:

- `gdb_connect_profile` with MIPS32r2/little-endian settings
- register read and disassembly
- breakpoint, continue/wait, memory write/read, and instruction-step
- write, read, and access hardware watchpoints plus instruction-step
- asynchronous interrupt and target-aware detach

No mocked controller, direct Python-function call, or raw-pygdbmi shortcut is
used.

## Unload and rapid-reload checks

Always detach GDB first, then:

```bash
make unload
```

Expected log tail:

```text
kgdbstub: original exception vectors restored
kgdbstub: unloaded
```

Immediate reloading on TCP/4447 is supported through `SO_REUSEADDR`. A useful
stress loop from the host is:

```bash
for n in $(seq 1 10); do
  make load SELFTEST=0
  nc -z -w 2 192.168.1.1 4447
  make unload
  ! nc -z -w 1 192.168.1.1 4447
done
```

The Make targets use `tests/router_shell.py` because piping a command directly
into this telnetd can close stdin before `ash` runs it. The helper waits for a
remote exit-status marker, so upload/load/unload failures reach `make` instead
of being printed as counterfeit success.

Afterward verify `lsmod`, `dmesg | grep kgdbstub`, shell responsiveness, and that
TCP/4447 is closed.

## Recovery with the USB relay

The module is volatile and never writes flash. If the kernel wedges:

```bash
usbrelay BITFT_1=0
sleep 5
usbrelay BITFT_1=1
usbrelay
```

Wait roughly 45–70 seconds for TCP/4445. After a reboot, re-upload the module and
restart `kpoked` if needed. Relay channel `BITFT_1` must finish at `1`.

Optional kpoke payloads are served from:

```text
/home/witchtape/bug-bounty/tp-link-router/bin/kernel/
```

Do not use a forced module unload after an exception-path failure. Power-cycle;
executing freed trap-handler text is a remarkably efficient way to make the test
less boring.
