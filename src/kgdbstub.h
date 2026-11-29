/*
 * kgdbstub.h — shared definitions for the MIPS kernel GDB stub module.
 *
 * Target-specific policy lives in target_config.h; protocol and trap code are
 * shared by all supported MIPS32r2 profiles.
 *
 * Three source files implement the stub:
 *   gdb_stub.c    — TCP server, GDB RSP packet parser, main command loop
 *   trap_hook.c   — Break exception handler, register save/restore, step emulation
 *   breakpoints.c — software breakpoint table, instruction patching, cache flush
 */
#ifndef KGDBSTUB_H
#define KGDBSTUB_H

#include <linux/types.h>
#include <linux/spinlock.h>
#include <linux/completion.h>

#include "target_config.h"

struct pt_regs;

/* Linux 2.6.36 predates the READ_ONCE/WRITE_ONCE spellings. */
#ifndef READ_ONCE
#define READ_ONCE(x) (*(volatile typeof(x) *)&(x))
#endif
#ifndef WRITE_ONCE
#define WRITE_ONCE(x, val) \
	do { (*(volatile typeof(x) *)&(x)) = (val); } while (0)
#endif

/* MIPS32 register file — 32 GPRs + HI, LO, Status, BadVAddr, Cause, PC. */
#define NUM_GPR    32
#define REG_HI     32
#define REG_LO     33
#define REG_SR     34   /* CP0 Status */
#define REG_BADVADDR 35
#define REG_CAUSE  36
#define REG_EPC    37   /* = PC at break */
#define NUM_REGS   38

/* GDB's MIPS register ordering is 32 GPRs, SR, LO, HI, BadVAddr, Cause, PC. */
#define GDB_FR_PC  37

#define KGDB_STOP_NONE  0
#define KGDB_STOP_SWBP  1
#define KGDB_STOP_STEP  2
#define KGDB_STOP_WATCH 3
#define KGDB_STOP_INTERRUPT 4

#define KGDB_RESUME_IDLE     0
#define KGDB_RESUME_WAITING  1
#define KGDB_RESUME_GDB      2
#define KGDB_RESUME_TIMEOUT  3

struct kgdb_state {
	unsigned long regs[NUM_REGS];
	int           stopped;          /* 1 = waiting for GDB command */
	int           signal;           /* POSIX signal to report (SIGTRAP=5) */
	struct completion stop_event;   /* trap handler -> gdb thread */
	struct completion resume_event; /* gdb thread -> trap handler */
	struct completion resumed_event; /* trap handler -> gdb thread */
	int           step_active;      /* single-step temp breakpoint is set */
	int           step_emulated;    /* stepping through the private trampoline */
	unsigned long step_addr;        /* address of temp breakpoint */
	unsigned long step_saved_insn;  /* original instruction at step_addr */
	int           step_report;      /* report temp BP instead of auto-resume */
	int           step_uses_bp;     /* temp address already has a user BP */
	int           step_rearm_watch; /* re-enable watch regs after one insn */
	int           resume_step;      /* exception owner must prepare a step */
	int           resume_step_report;
	int           resume_step_rearm_watch;
	int           resume_rearm_bp; /* target handler reinstalls BPs on exit */
	int           resume_rearm_watch; /* target handler arms WatchLo on exit */
	unsigned long step_from_addr;   /* suspended user BP to reinstall */
	int           stop_kind;
	unsigned long stop_addr;
	atomic_t      resume_owner;     /* exactly one GDB/timeout wake owner */
	unsigned long stop_epoch;
	int           watch_type;       /* 1=write, 2=read, 3=access */
	int           shutting_down;
};

extern struct kgdb_state kgdb;

/* ---- trap_hook.c ---- */
int  trap_hook_init(void);
void trap_hook_cleanup(void);

/* ---- target.c ---- */
int target_validate(void);

/* ---- breakpoints.c ---- */
#define MAX_BREAKPOINTS 64
#define MIPS_BREAK_INSN 0x0005000d  /* break 5,0 — code[25:16]=5; not GAS 'break 5' (0x14d) */

int  bp_init(void);
void bp_cleanup(void);
int  bp_set(unsigned long addr);
int  bp_remove(unsigned long addr);
void bp_remove_all(void);
int  bp_is_ours(unsigned long addr);
int  bp_is_registered(unsigned long addr);
int  bp_suspend(unsigned long addr);
void bp_suspend_all(void);
void bp_resume_all(void);
int  insn_read(unsigned long addr, u32 *insn);
int  insn_write(unsigned long addr, u32 insn);

/* Hardware watchpoints (MIPS CP0 WatchLo/WatchHi, 4 slots on 24Kc) */
int  hwwp_set(int slot, unsigned long addr, int type); /* type: 1=write 2=read 3=access */
void hwwp_clear(int slot);
int  hwwp_add(unsigned long addr, int type);
int  hwwp_remove(unsigned long addr, int type);
int  hwwp_any_active(void);
unsigned long hwwp_hit_addr(void);
int  hwwp_hit_type(void);
void hwwp_disable_all(void);
void hwwp_rearm_all(void);
void hwwp_clear_all(void);
int  hwwp_sync_cpus(void);
void hwwp_disable_cpus(void);

/* Cache flush after instruction patching */
void flush_insn(unsigned long addr);
void flush_deferred_insns(void);

/* ---- non-blocking tracepoint and bounded capture ring ---- */
int  trace_init(void);
int  trace_cleanup(void);
int  trace_handle_break(struct pt_regs *regs, unsigned long addr);
int  trace_is_registered(unsigned long addr);
asmlinkage int kgdbstub_trace_exception(struct pt_regs *regs,
					int exception_code);

/* ---- trap-local ordinary-stop timeout ---- */
int  stop_timeout_init(void);
void stop_timeout_cleanup(void);
unsigned long stop_timeout_ticks(void);
void stop_timeout_record(unsigned long epoch, int cleanup_error);

/* ---- step/trap internals ---- */
unsigned long compute_next_pc(unsigned long addr, unsigned long *regs);
int setup_step(int report, int rearm_watch);
void cancel_step(void);

/* Assembly-only trace targets used by deterministic selftest coverage. */
unsigned long kgdbstub_trace_test_ordinary(unsigned long value);
unsigned long kgdbstub_trace_test_branch(unsigned long value);
void kgdbstub_trace_resume(void);

/* Branch decoder and control-step coverage targets in trap_entry.S */
int kgdbstub_test_bltz(long value);
int kgdbstub_test_bgez(long value);
int kgdbstub_test_beq(long value);
int kgdbstub_test_bne(long value);
int kgdbstub_test_blez(long value);
int kgdbstub_test_bgtz(long value);
int kgdbstub_test_j(void);
int kgdbstub_test_jal(void);
int kgdbstub_test_jr_nop(void);
int kgdbstub_test_jalr_nop(void);

/* ---- gdb_stub.c ---- */
int  gdb_server_start(int port);
void gdb_server_stop(void);

/* ---- optional on-device test target ---- */
int selftest_start(void);
void selftest_stop(void);
int kgdbstub_request_interrupt(void);
int kgdbstub_claim_interrupt(unsigned long addr);
void selftest_record_break(unsigned long addr);
void selftest_record_trace(unsigned long addr);
void selftest_record_watch(unsigned long addr);
void selftest_release_break_workers(void);
void selftest_release_trace_workers(void);
void selftest_release_watch_workers(void);

#endif /* KGDBSTUB_H */
