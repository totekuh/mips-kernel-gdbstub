# Connecting

## GDB

```gdb
set architecture mips:isa32r2
set endian little              # use "big" for fritzbox-7590
set mipsfpu none
target remote ROUTER_IP:4447
```

Supported operations: registers, memory read/write, software breakpoints (up to
64), instruction stepping, continue, Ctrl-C, detach, reconnect, and CP0
write/read/access watchpoints where the profile and CPU support them.

## pygdbmi-mcp

The stub is compatible with the `pygdbmi-mcp` MCP server for use with
Claude Code or other MCP clients. Connect via `gdb_start` then
`gdb_remote_connect`.

Generated symbol JSON and ELF files (`make symbols`) enable named breakpoints
and symbolized stop context through the MCP tool.

## Targets

| Profile | Endian | GDB `set endian` |
|---------|--------|-------------------|
| `tplink-c20-v6` | little | `set endian little` |
| `asus-rt-ax53u` | little | `set endian little` |
| `fritzbox-7590` | big | `set endian big` |

## Limitations

- No authentication or encryption — lab networks only
- Single synthetic GDB thread exposed; on SMP, one CPU owns the debugger frame
- Other CPUs are not globally stopped (not `stop_machine`)
- Detach before managing or removing the module
- Never reuse a GDB session across module relocation (unload + reload)
