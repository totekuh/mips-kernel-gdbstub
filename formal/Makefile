.PHONY: all spin cbmc clean trap_ownership trace_fsm trace_fsm_up \
       parse_hex next_pc bp_table

all: spin cbmc

spin: trap_ownership trace_fsm trace_fsm_up

cbmc: parse_hex next_pc bp_table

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
	@echo "=== Spin: trace DISARMING deadlock on UP (expect FAIL) ==="
	spin -a trace_fsm_up.pml
	gcc -DMEMLIM=4096 -DSAFETY -O2 -w -o pan_up pan.c
	./pan_up -m10000000 2>&1 | tee /dev/stderr | grep -q 'assertion violated'
	@echo "CONFIRMED: UP DISARMING deadlock is reachable (bug #2)"
	@rm -f pan.* pan_up *.trail

parse_hex:
	@echo "=== CBMC: parse_hex ==="
	cbmc harness_parse_hex.c \
		-I . --object-bits 8 --unwind 11 --unwinding-assertions \
		--function harness

next_pc:
	@echo "=== CBMC: compute_next_pc (expect FAIL on COP1/COP2) ==="
	cbmc harness_next_pc.c \
		-I . --object-bits 8 --unwind 4 --unwinding-assertions \
		--function harness 2>&1 | tee /dev/stderr | grep -q 'VERIFICATION FAILED'
	@echo "CONFIRMED: COP1/COP2 branch decoder gap exists"

bp_table:
	@echo "=== CBMC: bp_set/bp_remove ==="
	cbmc harness_bp_table.c \
		-I . --object-bits 10 --unwind 6 --unwinding-assertions \
		--function harness

clean:
	rm -f pan.* pan_trap pan_trace pan_up *.trail
