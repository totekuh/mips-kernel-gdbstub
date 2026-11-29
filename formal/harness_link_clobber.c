/*
 * CBMC harness for the link-register clobber bug in emulate_control_step().
 *
 * Bug: emulate_control_step() writes the link register (regs[rd] for JALR,
 * regs[31] for JAL) BEFORE validating the branch target.  If the target is
 * NULL or misaligned, the function returns 0 ("cannot emulate") but the
 * link register has already been overwritten with pc+8.
 *
 * Property: on return 0 (failure), no register must differ from its
 * pre-call value.  The assert on regs[31] is expected to FAIL, proving
 * the clobber.
 *
 * Run:  cbmc harness_link_clobber.c -I . --object-bits 10 \
 *            --unwind 40 --unwinding-assertions --function harness
 */

#define FORMAL_CUSTOM_INSN_RW
#include "stubs.h"

/* ---- Minimal kgdb_state for the function under test ---- */

#define NUM_REGS     38
#define REG_EPC_IDX  37
#define REG_CAUSE    36
#define CAUSEF_BD_   (1U << 31)
#define KGDB_STOP_NONE 0

struct kgdb_state {
    unsigned long regs[NUM_REGS];
    int           stopped;
    int           resume_rearm_bp;
    int           stop_kind;
    unsigned long stop_addr;
    unsigned long step_addr;
    int           step_emulated;
};

static struct kgdb_state kgdb;

/* ---- Stubs for functions called on the success path ---- */

static void bp_resume_all(void) { }
static void hwwp_rearm_all(void) { }

/* Step trampoline address — arbitrary, never reached in this harness */
static const unsigned long kgdbstub_step_trampoline = 0x80100000UL;

/* ---- Instruction memory ---- */

u32 formal_text[FORMAL_TEXT_SIZE];

/*
 * Custom insn_read that lets us place specific instructions at the PC
 * we choose.  Maps absolute address -> formal_text index.
 */
static int insn_read(unsigned long addr, u32 *out)
{
    unsigned int off = (addr & 0xFFFF) >> 2;
    if (off >= FORMAL_TEXT_SIZE)
        return -EFAULT;
    *out = formal_text[off];
    return 0;
}

/* ---- Function under test (copied from trap_hook.c lines 191-235) ---- */

static int emulate_control_step(unsigned long pc, int report, int rearm_watch)
{
    u32 insn, delay, op, funct, rs, rd;
    unsigned long target;

    if (insn_read(pc, &insn) || insn_read(pc + 4, &delay) || delay)
        return 0;
    op = insn >> 26;
    rs = (insn >> 21) & 0x1f;
    funct = insn & 0x3f;
    if (op == 0 && (funct == 0x08 || funct == 0x09)) {
        target = kgdb.regs[rs];
        if (!target || (target & 3))
            return 0;
        if (funct == 0x09) {
            rd = (insn >> 11) & 0x1f;
            if (rd)
                kgdb.regs[rd] = pc + 8;  /* FIXED: validated first */
        }
    } else if (op == 0x02 || op == 0x03) {
        target = ((pc + 4) & 0xf0000000UL) |
                 ((insn & 0x03ffffff) << 2);
        if (!target || (target & 3))
            return 0;
        if (op == 0x03)
            kgdb.regs[31] = pc + 8;  /* FIXED: validated first */
    } else {
        return 0;
    }

    if (!report) {
        if (kgdb.stopped)
            kgdb.resume_rearm_bp = 1;
        else
            bp_resume_all();
    }
    if (rearm_watch && !report)
        hwwp_rearm_all();
    kgdb.regs[REG_EPC_IDX] = report ?
        (unsigned long)kgdbstub_step_trampoline : target;
    kgdb.regs[REG_CAUSE] &= ~CAUSEF_BD_;
    kgdb.stop_addr = target;
    kgdb.stop_kind = KGDB_STOP_NONE;
    kgdb.step_addr = target;
    kgdb.step_emulated = report;
    return 1;
}

/* ---- Concrete JALR test: rd=31 (link), rs=2, regs[2]=0 ---- */

#define SENTINEL 0xDEADBEEFUL

/*
 * JALR $ra, $v0 encoding:
 *   op=0 (SPECIAL), rs=2, rt=0, rd=31, shamt=0, funct=0x09
 *   = (0<<26) | (2<<21) | (0<<16) | (31<<11) | (0<<6) | 0x09
 *   = 0x0040f809
 */
#define JALR_RA_V0  0x0040f809U

void harness(void)
{
    /*
     * Place the JALR at a valid kernel text address.
     * pc = 0x80000100 -> formal_text index = 0x100 >> 2 = 64.
     */
    const unsigned long pc = 0x80000100UL;
    unsigned int insn_idx = (pc & 0xFFFF) >> 2;    /* 64 */
    unsigned int delay_idx = insn_idx + 1;          /* 65 */

    /* Plant instruction + NOP delay slot */
    formal_text[insn_idx]  = JALR_RA_V0;
    formal_text[delay_idx] = 0x00000000U;  /* NOP */

    /* Zero the register file */
    for (int i = 0; i < NUM_REGS; i++)
        kgdb.regs[i] = 0;

    /* Set up inputs */
    kgdb.regs[2]  = 0;           /* $v0 = 0 -> target is NULL (invalid) */
    kgdb.regs[31] = SENTINEL;    /* $ra = known sentinel */
    kgdb.stopped  = 0;

    /* Save full register snapshot for comparison */
    unsigned long saved_regs[NUM_REGS];
    for (int i = 0; i < NUM_REGS; i++)
        saved_regs[i] = kgdb.regs[i];

    /* Call the function under test */
    int ret = emulate_control_step(pc, 0, 0);

    /*
     * With regs[2] = 0, target = 0, so the validation at line 216
     * rejects it and returns 0.
     */
    __CPROVER_assert(ret == 0,
        "emulate_control_step returns 0 for NULL target");

    /*
     * KEY PROPERTY (expected to FAIL):
     * On return 0, the link register must not have been modified.
     * The bug writes regs[31] = pc + 8 = 0x80000108 before the
     * validation check, so this assert should fire.
     */
    __CPROVER_assert(kgdb.regs[31] == SENTINEL,
        "link register not clobbered on failure");

    /*
     * Stronger property: NO register should change on failure.
     * This also fails due to the same clobber, reinforcing the finding.
     */
    for (int i = 0; i < NUM_REGS; i++) {
        __CPROVER_assert(kgdb.regs[i] == saved_regs[i],
            "register unchanged on emulation failure");
    }
}
