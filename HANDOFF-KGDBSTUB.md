# kgdbstub Fritz!Box 7590 Port — Handoff

## Objective

Port `/home/witchtape/tools/mips-kernel-gdbstub` to Fritz!Box 7590 (AVM7590, GRX550).
Create new target profile `targets/fritzbox-7590/`. Build a loadable .ko that provides
kernel-mode GDB over TCP, same as existing TP-Link and ASUS profiles.

## Target Hardware

| Field | Value |
|-------|-------|
| Device | AVM Fritz!Box 7590 |
| SoC | Lantiq GRX500 rev 1.2 (GRX550, HW226) |
| CPU | MIPS interAptiv (multi) V2.0 |
| ISA | MIPS32r2 |
| Endianness | **Big-endian** |
| Cores | 2 cores, 2 VPEs each = 4 logical CPUs |
| SMP | Yes |
| HW watchpoints | 4 (count: 4, address/irw mask: [0x0ffc, 0x0ffc, 0x0ffb, 0x0ffb]) |
| Kernel | 4.9.337, `#1 SMP 2026-03-03` |
| Vermagic | `4.9.337 SMP mod_unload modversions MIPS32_R2 32BIT` |
| ELF flags | `0x70001001` (noreorder, o32, mips32r2) |
| Libc | musl |
| Kernel cmdline | `console=ttyLTQ0,115200 ... audit=1 slub_debug=fl` |
| ASEs | dsp, mt, eva |

## Critical Difference: Big-Endian

All existing profiles are little-endian. This is the first big-endian target.

### What's endian-neutral (no changes needed)
- `trap_entry.S` — uses kernel macros (`LONG_S`, `LONG_L`, `PTR_LA`) that are endian-agnostic
- `gdb_stub.c` register encoding — `mem2hex((unsigned char *)&value, ...)` serializes native byte order, which is correct for GDB RSP
- `hex2mem` memory writes — same principle, byte-level, endian-correct
- `target_xml` architecture string — `mips:isa32r2` works for both; GDB gets endianness separately

### What MUST be audited for BE assumptions
- `breakpoints.c` — BREAK instruction constant `0x0005000d`. As a 32-bit C value compiled BE, this stores correctly. But verify no byte-level manipulation assumes LE layout.
- `trap_hook.c` `find_exception_table()` — decodes live instructions (LUI/LW/ADDU). Instruction decoding extracts fields via shifts/masks on 32-bit words read by `probe_kernel_read`. On BE, the word is already in native order after the read, so field extraction should be correct. Verify.
- `trace.c` — displaced instruction handling, trampoline patching. Same concern: verify instruction word manipulation is endian-neutral.
- `gdb_stub.c` `handle_read_memory`/`handle_write_memory` — `mem2hex`/`hex2mem` operate byte-level via `probe_kernel_read`. Should be fine. Verify no 32-bit word assumptions.
- Build system — toolchain must produce big-endian ELF. Cross-compiler selection in `target.mk`.

### GDB client-side
Connect with:
```gdb
set architecture mips:isa32r2
set endian big
set mipsfpu none
target remote 192.168.178.1:4447
```

## Kernel Symbols Available (confirmed on live target)

### Present and exported (T/W type)
- `probe_kernel_read` (W), `probe_kernel_write` (W)
- `sock_create_kern` (T), `kernel_bind` (T), `kernel_listen` (T), `kernel_accept` (T)
- `kernel_sock_shutdown` (T)
- `kthread_create_on_node` (T), `kthread_bind` (T)
- `on_each_cpu` (T), `set_cpus_allowed_ptr` (T)
- `synchronize_sched` (T)
- `kmem_cache_alloc` (T)
- `set_except_vector` (T) — at 0x9cb00000
- `except_vec3_generic` (T) — at 0x9cafe8a8

### Needs investigation
- `flush_icache_range` — only `r4k_flush_icache_range` (t, local) and `local_r4k_flush_icache_range` (t, local) found. No exported `flush_icache_range` with T/W type. The ASUS profile requires this for SMP icache sync. Options:
  1. Check if it's exported via `EXPORT_SYMBOL` but shows as `t` due to kallsyms quirk
  2. Use `set_except_vector` approach instead of direct table write (it handles cache internally)
  3. Resolve at runtime from kallsyms address (risky)
  4. Inline MIPS cache ops like TP-Link profile does (but this is SMP)
- `kernel_sendmsg` / `kernel_recvmsg` — not found in initial search. `sock_recvmsg` (T) exists. May need to use lower-level `sock_sendmsg`/`sock_recvmsg` instead, or the symbols exist but weren't found (grep over nc is unreliable). **Pull full kallsyms on first live session and resolve definitively.**
- `kmalloc_caches` — not confirmed. Linux 4.9 uses it; search full kallsyms.
- `init_uts_ns`, `init_net` — not confirmed yet. Search full kallsyms.

### First live session: pull full kallsyms
```bash
# From attack machine (after inetd shell is up on port 2323):
# Save complete kallsyms for offline analysis
(echo "cat /proc/kallsyms"; sleep 8) | nc 192.168.178.1 2323 > /tmp/fritzbox-kallsyms.txt

# Then diff against required_exports.txt:
# for sym in $(cat targets/fritzbox-7590/required_exports.txt); do
#   grep -q " $sym$" /tmp/fritzbox-kallsyms.txt && echo "OK: $sym" || echo "MISSING: $sym"
# done
```

## Exception Vector Architecture

- `exception_handlers[]` table — `find_exception_table()` in `trap_hook.c` derives this by decoding the EBase+0x180 general exception handler. Key symbols present:
  - `except_vec3_generic` at `0x9cafe8a8`
  - `except_vec3_r4000` at `0x9cafe8e8`
  - `set_except_vector` at `0x9cb00000`
- Break = exception code 9, Watch = exception code 23 (same as other MIPS targets)
- `ejtag_exception_handler` present — EJTAG debug interface exists
- The instruction patterns decoded by `find_exception_table()` may differ from MediaTek. The function searches for LUI+ADDU+LW patterns loading from the table. **This is the highest-risk porting item** — if AVM/Lantiq kernel uses a different dispatcher structure, this function will fail to find the table and module load will abort safely (returns -ENOENT).

## SMP Considerations

- 4 VPEs, same as ASUS RT-AX53U — `KGDBSTUB_TARGET_SMP 1` applies
- Need `on_each_cpu` for Watch register fan-out (confirmed present)
- Need `flush_icache_range` or equivalent for cross-CPU icache sync after breakpoint patching (status: TBD, see above)
- `kthread_bind` present for CPU pinning

## Build Environment

### Toolchain
- Need **big-endian** MIPS32r2 cross-compiler
- AVM uses GCC for kernel modules. Check AVM GPL release or use OpenWrt/Lantiq SDK
- Target triple: likely `mips-linux-musl` or `mips-linux-gnu` (musl is userspace; kernel modules don't link libc)
- Binutils must produce ELF with flags `0x70001001`

### Kernel source scaffold
- Need Linux 4.9.337 kernel headers with AVM/Lantiq config for module build
- Options:
  1. **AVM GPL source** — check ftp.avm.de for Fritz!Box 7590 GPL release
  2. **OpenWrt Linux 4.9 for GRX500** — may have matching config
  3. **Vanilla Linux 4.9.337** with manual config to match vermagic
- Must match: `4.9.337 SMP mod_unload modversions MIPS32_R2 32BIT`
- `modversions` means CRC checksums on exported symbols must match — wrong kernel headers = module load refusal

### Suggested target.mk skeleton
```makefile
TARGET_NAME := AVM Fritz!Box 7590
TARGET_STATUS := untested
TARGET_OUTDIR := output/fritzbox-7590
IMAGE_TAG := fritzbox-7590-gcc-X.X.X-linux-4.9.337-r1

TARGET_TRIPLE := mips-linux
TARGET_ARCH := mips32r2
# GCC version TBD — match AVM's toolchain
# Kernel source TBD — AVM GPL or OpenWrt scaffold

EXPECTED_VERMAGIC := 4.9.337 SMP mod_unload modversions MIPS32_R2 32BIT
EXPECTED_ELF_FLAGS := 0x70001001
MODULE_PORT := 4447
QEMU_CPU := 34Kf
QEMU_SMP := 4
```

### Suggested target_config.h
```c
#ifndef KGDBSTUB_TARGET_CONFIG_H
#define KGDBSTUB_TARGET_CONFIG_H

#define KGDBSTUB_TARGET_NAME "AVM Fritz!Box 7590"
#define KGDBSTUB_EXPECTED_RELEASE "4.9.337"
#define KGDBSTUB_TARGET_SMP 1
#define KGDBSTUB_GLOBAL_ICACHE_FLUSH 1  /* TBD: depends on flush_icache_range export */
#define KGDBSTUB_HW_WATCHPOINTS 1

#endif
```

## How to Access the Live Target

### Per-boot setup (from UART console)
```bash
# 1. Start inetd root shell
echo '2323 stream tcp nowait root /bin/sh sh -i' >> /var/tmp/inetd.conf
kill -HUP $(pidof inetd)

# 2. From attack machine
nc 192.168.178.1 2323
```

### UART console
- Serial adapter connected, TX confirmed bidirectional (2026-09-13)
- 115200 baud, ttyLTQ0
- MCP tool: `mcp__uart-mcp__uart_exec`

### Upload module
No `scp`/`wget` on target. Options:
1. FTP — Fritz!Box runs ftpd on port 21, auth with `ftpuser` / known password
2. TFTP — if busybox has tftp client
3. Base64 over shell — `printf` + `base64 -d` (if busybox has base64)
4. Write via `/dev/mtdblockX` — dangerous, avoid

Check what's available:
```bash
busybox --list | grep -E "tftp|wget|ftpget|base64"
```

FTP is most likely — Fritz!Box FTP is known working from previous sessions.

### Test the module
```bash
# Upload kgdbstub.ko to /tmp on target (via FTP or other method)

# Load with selftest
insmod /tmp/kgdbstub.ko port=4447 selftest=1

# Check dmesg for success/failure
dmesg | tail -20
# Expect: "kgdbstub: vectors hooked table=... bp=... watch=..."
# Expect: "kgdbstub: loaded (port=4447)"
# Selftest should report breakpoint and watchpoint results

# From attack machine, connect GDB:
mips-linux-gnu-gdb  # or gdb-multiarch
(gdb) set architecture mips:isa32r2
(gdb) set endian big
(gdb) set mipsfpu none
(gdb) target remote 192.168.178.1:4447
# Should get register dump and stop reason

# Basic verification:
(gdb) info registers
(gdb) x/10i $pc
(gdb) bt
(gdb) c
# Ctrl-C should re-stop
(gdb) detach

# Or use pygdbmi-mcp:
# gdb_start → gdb_remote_connect → gdb_context → gdb_continue → gdb_interrupt

# Unload
rmmod kgdbstub
dmesg | tail -5
# Expect: "kgdbstub: original exception vectors restored"
# Expect: "kgdbstub: unloaded"
```

### Recovery if module wedges the router
```bash
# Power cycle via USB relay (if available):
usbrelay BITFT_1=0; sleep 5; usbrelay BITFT_1=1
# Boot takes 75-90 seconds
# Module lives in /tmp, gone after reboot — upload again
```

### Test checklist
1. [ ] Module loads without oops
2. [ ] Selftest breakpoint fires and reports
3. [ ] Selftest watchpoint fires and reports (4 HW slots available)
4. [ ] GDB connects and reads registers
5. [ ] Memory read/write works
6. [ ] Software breakpoint set/hit/remove cycle
7. [ ] Single-step works
8. [ ] Ctrl-C async interrupt works
9. [ ] HW watchpoint set/hit/remove
10. [ ] Detach and reconnect works
11. [ ] Module unloads cleanly, vectors restored
12. [ ] No kernel oops/warning in dmesg after unload
13. [ ] Router still functional after unload (ping, web UI)
14. [ ] Repeat across module relocation (unload + reload at different address)
15. [ ] SMP collision test — set breakpoint on hot path, verify contained
16. [ ] Trace mode — `insmod kgdbstub.ko trace_addr=<ADDR> trace_once=1`, verify `/proc/kgdbstub_trace`

## Risk Assessment

| Risk | Severity | Mitigation |
|------|----------|------------|
| Exception table format differs from MediaTek | HIGH | `find_exception_table()` returns NULL → module load fails safely |
| `flush_icache_range` not exported | MEDIUM | May need local cache ops or resolve from kallsyms |
| `modversions` CRC mismatch | HIGH | Must use exact matching kernel headers |
| Big-endian instruction decode bug | MEDIUM | Instruction field extraction uses shifts, should be OK |
| `kernel_sendmsg`/`kernel_recvmsg` missing | LOW | Likely present; use `sock_sendmsg`/`sock_recvmsg` as fallback |
| SLUB debug catches heap corruption | LOW | kgdbstub doesn't use heap after init |

## Files to Read First

1. `README.md` — usage, module params, trace mode, timeout
2. `HANDOFF.md` — engineering design, all implementation details
3. `TESTING.md` — test contract, what must pass
4. `targets/asus-rt-ax53u/` — closest reference (Linux 4.4, SMP, 4 CPUs)
5. `src/target_config.h` — config defines
6. `src/trap_hook.c` — exception vector hooking (highest porting risk)
7. `src/gdb_stub.c` — RSP server, register encoding
8. `src/trap_entry.S` — low-level exception entries
