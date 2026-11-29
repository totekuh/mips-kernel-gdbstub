/*
 * Low-level MIPS exception entries for module-installed Break and Watch
 * vectors.  set_except_vector() takes one of these, not a C function.
 *
 * SAVE_ALL from stackframe.h references the unexported kernelsp symbol even
 * when an exception came from kernel mode.  This stub only permits kernel
 * addresses, so use a kernel-only SAVE_SOME variant and avoid that relocation.
 */
#include <asm/asm.h>
#include <asm/asmmacro.h>
#include <asm/mipsregs.h>
#include <asm/regdef.h>
#include <asm/stackframe.h>
#include <asm/asm-offsets.h>
#include <asm/thread_info.h>

	.macro KGDB_SAVE_SOME
	.set push
	.set noat
	.set noreorder
	move k1, sp
	PTR_SUBU sp, k1, PT_SIZE
	LONG_S k1, PT_R29(sp)
	LONG_S $0, PT_R0(sp)
	LONG_S $2, PT_R2(sp)
	LONG_S $3, PT_R3(sp)
	LONG_S $4, PT_R4(sp)
	LONG_S $5, PT_R5(sp)
	LONG_S $6, PT_R6(sp)
	LONG_S $7, PT_R7(sp)
#ifdef CONFIG_64BIT
	LONG_S $8, PT_R8(sp)
	LONG_S $9, PT_R9(sp)
#endif
	LONG_S $25, PT_R25(sp)
	LONG_S $28, PT_R28(sp)
	LONG_S $31, PT_R31(sp)
	LONG_S $0, PT_R26(sp)
	LONG_S $0, PT_R27(sp)
	mfc0 k0, CP0_STATUS
	LONG_S k0, PT_STATUS(sp)
	mfc0 k0, CP0_CAUSE
	LONG_S k0, PT_CAUSE(sp)
	MFC0 k0, CP0_EPC
	LONG_S k0, PT_EPC(sp)
	MFC0 k0, CP0_BADVADDR
	LONG_S k0, PT_BVADDR(sp)
	/* Kernel-only vector: preserve the interrupted thread_info in $28. */
	.set pop
	.endm

	.macro KGDB_SAVE_ALL
	KGDB_SAVE_SOME
	SAVE_AT
	SAVE_TEMP
	SAVE_STATIC
	.endm

	.macro KGDB_CHAIN vector_symbol
	RESTORE_TEMP
	RESTORE_STATIC
	RESTORE_AT
	RESTORE_SOME
	RESTORE_SP
	.set push
	.set noat
	PTR_LA k1, \vector_symbol
	LONG_L k0, 0(k1)
	jr k0
	 nop
	.set pop
	.endm

	.macro KGDB_EXCEPTION_ENTRY name, exception_code, original_vector
	.align 5
	NESTED(\name, PT_SIZE, sp)
	.set noat
	KGDB_SAVE_ALL
	.set at
	STI
	move a0, sp
	li a1, \exception_code
	jal kgdbstub_trace_exception
	 nop
	bnez v0, 2f
	 nop
	move a0, sp
	li a1, \exception_code
	jal kgdbstub_exception
	 nop
	beqz v0, 1f
	 nop
2:
	.set noat
	RESTORE_ALL_AND_RET
1:
	CLI
	.set noat
	KGDB_CHAIN \original_vector
	END(\name)
	.endm

	.text
	KGDB_EXCEPTION_ENTRY kgdbstub_bp_entry, 9, kgdbstub_orig_bp_vector
	KGDB_EXCEPTION_ENTRY kgdbstub_watch_entry, 23, kgdbstub_orig_watch_vector

	/* Private landing pad used after emulating a control transfer. */
	.align 2
	LEAF(kgdbstub_step_trampoline)
	.word 0x0005000d
	END(kgdbstub_step_trampoline)

	/* Fixed instruction shapes for one-shot trace regression coverage.
	 * A NOP guard separates the trampoline BREAK from the trace target so
	 * trace_init's delay-slot rejection check does not see a control insn
	 * at trace_addr - 4. */
	nop
	.align 2
	LEAF(kgdbstub_trace_test_ordinary)
	.set push
	.set noreorder
	addiu v0, a0, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_trace_test_ordinary)

	.align 2
	LEAF(kgdbstub_trace_test_branch)
	.set push
	.set noreorder
	beqz a0, 1f
	 nop
	addiu v0, a0, 2
	jr ra
	 nop
1:
	addiu v0, zero, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_trace_test_branch)

	/* Patched at module load: load return PC, execute displaced word, jump.
	 * IE is masked by trace_redirect() so no interrupt can clobber k0/k1.
	 * We re-enable IE in the delay slot of jr k0 as we leave. */
	.align 2
	LEAF(kgdbstub_trace_resume)
	lui k0, 0
	ori k0, k0, 0
	.word 0
	mfc0 k1, CP0_STATUS
	ori k1, k1, 0x1
	jr k0
	 mtc0 k1, CP0_STATUS
	END(kgdbstub_trace_resume)

/* ---- Branch decoder coverage targets for stepi regression ---- */

/* BLTZ: branch if rs < 0 */
	.align 2
	LEAF(kgdbstub_test_bltz)
	.set push
	.set noreorder
	bltz a0, 1f
	 nop
	li v0, 0
	jr ra
	 nop
1:
	li v0, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_test_bltz)

/* BGEZ: branch if rs >= 0 */
	.align 2
	LEAF(kgdbstub_test_bgez)
	.set push
	.set noreorder
	bgez a0, 1f
	 nop
	li v0, 0
	jr ra
	 nop
1:
	li v0, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_test_bgez)

/* BEQ: branch if rs == rt */
	.align 2
	LEAF(kgdbstub_test_beq)
	.set push
	.set noreorder
	beq a0, zero, 1f
	 nop
	li v0, 0
	jr ra
	 nop
1:
	li v0, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_test_beq)

/* BNE: branch if rs != rt */
	.align 2
	LEAF(kgdbstub_test_bne)
	.set push
	.set noreorder
	bne a0, zero, 1f
	 nop
	li v0, 0
	jr ra
	 nop
1:
	li v0, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_test_bne)

/* BLEZ: branch if rs <= 0 */
	.align 2
	LEAF(kgdbstub_test_blez)
	.set push
	.set noreorder
	blez a0, 1f
	 nop
	li v0, 0
	jr ra
	 nop
1:
	li v0, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_test_blez)

/* BGTZ: branch if rs > 0 */
	.align 2
	LEAF(kgdbstub_test_bgtz)
	.set push
	.set noreorder
	bgtz a0, 1f
	 nop
	li v0, 0
	jr ra
	 nop
1:
	li v0, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_test_bgtz)

/* J: unconditional jump */
	.align 2
	LEAF(kgdbstub_test_j)
	.set push
	.set noreorder
	j 1f
	 nop
	li v0, 0
	jr ra
	 nop
1:
	li v0, 1
	jr ra
	 nop
	.set pop
	END(kgdbstub_test_j)

/* JAL: jump and link (saves/restores ra around the call) */
	.align 2
	LEAF(kgdbstub_test_jal)
	.set push
	.set noreorder
	move v1, ra
	jal 1f
	 nop
	move ra, v1
	jr ra
	 nop
1:
	li v0, 1
	jr v1
	 nop
	.set pop
	END(kgdbstub_test_jal)

/* JR+NOP: emulate_control_step target (register indirect jump, NOP delay) */
	.align 2
	LEAF(kgdbstub_test_jr_nop)
	.set push
	.set noreorder
	jr ra
	 nop
	.set pop
	END(kgdbstub_test_jr_nop)

/* JALR+NOP: emulate_control_step target (jump-and-link register, NOP delay) */
	.align 2
	LEAF(kgdbstub_test_jalr_nop)
	.set push
	.set noreorder
	move v1, ra
	la t0, 1f
	jalr t0
	 nop
	move ra, v1
	jr ra
	 nop
1:
	jr v1
	 nop
	.set pop
	END(kgdbstub_test_jalr_nop)
