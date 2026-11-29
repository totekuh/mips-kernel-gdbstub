.PHONY: all spin cbmc clean \
       trap_ownership trace_fsm trace_fsm_up watch_livelock \
       atomic_deadlock hwwp_smp break_at_unload seqcount_with_barrier \
       seqcount_without_barrier \
       parse_hex next_pc bp_table k0_clobber link_clobber

all: spin cbmc

# --- Spin models ---

spin: trap_ownership trace_fsm trace_fsm_up watch_livelock \
      atomic_deadlock hwwp_smp break_at_unload \
      seqcount_with_barrier seqcount_without_barrier

trap_ownership:
	@echo "=== Spin: trap ownership protocol (SMP, 4 CPUs) ==="
	spin -a trap_ownership.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_trap pan.c
	./pan_trap -m10000000
	@rm -f pan.* pan_trap

trace_fsm:
	@echo "=== Spin: trace state machine (SMP, 4 CPUs) ==="
	spin -a trace_fsm.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_trace pan.c
	./pan_trace -m10000000
	@rm -f pan.* pan_trace

trace_fsm_up:
	@echo "=== Spin: trace DISARMING on UP (FIXED — expect PASS) ==="
	spin -a trace_fsm_up.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_up pan.c
	./pan_up -m10000000
	@rm -f pan.* pan_up

watch_livelock:
	@echo "=== Spin: watch auto-continue livelock (FIXED — expect PASS) ==="
	spin -a watch_livelock.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_wl pan.c
	./pan_wl -m10000000
	@rm -f pan.* pan_wl

atomic_deadlock:
	@echo "=== Spin: allow_atomic deadlock (FIXED — expect PASS) ==="
	spin -a atomic_deadlock.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_ad pan.c
	./pan_ad -m10000000
	@rm -f pan.* pan_ad

hwwp_smp:
	@echo "=== Spin: hwwp SMP disable/rearm (FIXED — expect PASS) ==="
	spin -a hwwp_smp.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_hwwp pan.c
	./pan_hwwp -m10000000
	@rm -f pan.* pan_hwwp

break_at_unload:
	@echo "=== Spin: BREAK survives module unload (expect FAIL) ==="
	spin -a break_at_unload.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_bu pan.c
	./pan_bu -m10000000 2>&1 | tee /dev/stderr | grep -q 'assertion violated'
	@echo "CONFIRMED: BREAK in text after module unload (data integrity bug)"
	@rm -f pan.* pan_bu *.trail

seqcount_with_barrier:
	@echo "=== Spin: seqcount WITH smp_wmb (expect PASS) ==="
	spin -a -DBARRIER_AFTER_ZERO=1 seqcount_torn.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_seq pan.c
	./pan_seq -m10000000
	@rm -f pan.* pan_seq

seqcount_without_barrier:
	@echo "=== Spin: seqcount WITHOUT smp_wmb (expect FAIL — torn read) ==="
	spin -a -DBARRIER_AFTER_ZERO=0 seqcount_torn.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_seq pan.c
	./pan_seq -m10000000 2>&1 | tee /dev/stderr | grep -q 'assertion violated'
	@echo "CONFIRMED: seqcount torn read without barrier"
	@rm -f pan.* pan_seq *.trail

# --- CBMC harnesses ---

cbmc: parse_hex next_pc bp_table k0_clobber link_clobber

parse_hex:
	@echo "=== CBMC: parse_hex (expect PASS) ==="
	cbmc harness_parse_hex.c \
		-I . --object-bits 8 --unwind 11 --unwinding-assertions \
		--function harness

next_pc:
	@echo "=== CBMC: compute_next_pc (FIXED — expect PASS) ==="
	cbmc harness_next_pc.c \
		-I . --object-bits 8 --unwind 4 --unwinding-assertions \
		--function harness

bp_table:
	@echo "=== CBMC: bp_set/bp_remove (expect PASS) ==="
	cbmc harness_bp_table.c \
		-I . --object-bits 10 --unwind 6 --unwinding-assertions \
		--function harness

k0_clobber:
	@echo "=== CBMC: k0 trampoline clobber (expect FAIL — bug #3) ==="
	cbmc harness_k0_clobber.c \
		-I . --object-bits 8 --unwind 4 --unwinding-assertions \
		--function harness 2>&1 | tee /dev/stderr | grep -q 'VERIFICATION FAILED'
	@echo "CONFIRMED: k0 clobbered by interrupt in trampoline (bug #3)"

link_clobber:
	@echo "=== CBMC: emulate_control_step link clobber (FIXED — expect PASS) ==="
	cbmc harness_link_clobber.c \
		-I . --object-bits 10 --unwind 40 --unwinding-assertions \
		--function harness

clean:
	rm -f pan.* pan_trap pan_trace pan_up pan_wl pan_ad pan_hwwp pan_bu pan_seq *.trail
