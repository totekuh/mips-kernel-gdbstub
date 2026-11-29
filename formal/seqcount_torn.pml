/*
 * Spin/Promela model of the trace ring seqcount torn-read.
 *
 * Tests whether smp_wmb() placement in trace_capture() prevents
 * a reader (trace_snapshot) from observing a valid seqcount with
 * data belonging to a different write epoch.
 *
 * Scenario: writer fills a ring slot twice (epochs 1 and 2).
 * Reader attempts to snapshot epoch 1.  Under weak memory ordering,
 * epoch-2 data stores can reach shared memory before the sequence=0
 * invalidation if the barrier after the zeroing is missing.
 *
 * Models trace.c lines 406-431 (writer) and 218-231 (reader).
 *
 * Store-buffer approach: writer stores go to per-variable buffers.
 * A nondeterministic drain process flushes them to shared memory
 * in arbitrary order, modelling store-buffer reordering between
 * different cache lines.  smp_wmb() flushes all pending stores
 * atomically.  smp_rmb() on the read side is implicit in Spin's
 * sequential consistency within a single process.
 *
 * Run:
 *   spin -a seqcount_torn.pml
 *   gcc -DMEMLIM=4096 -O2 -o pan pan.c
 *   ./pan -m10000000
 *
 * Two scenarios:
 *   BARRIER_AFTER_ZERO=1  ->  no violations (PASS: barrier prevents torn read)
 *   BARRIER_AFTER_ZERO=0  ->  assertion violation (FAIL: torn read found)
 *
 * To test without the barrier, change the define to 0 and re-verify.
 */

/* 1 = barrier present (safe), 0 = barrier absent (torn read possible) */
#ifndef BARRIER_AFTER_ZERO
#define BARRIER_AFTER_ZERO  1
#endif

/* Data values to distinguish epochs */
#define EPOCH1_DATA  42
#define EPOCH2_DATA  99

/*
 * Shared memory -- globally visible state of the ring slot.
 * Corresponds to struct trace_record fields in trace.c.
 */
int mem_seq  = 0;       /* record->sequence */
int mem_data = 0;       /* record payload (all fields collapsed to one int) */

/*
 * Writer CPU store buffer.
 * -1 = no pending store for this address.
 *
 * Models the MIPS store buffer: stores to different addresses
 * (sequence vs. payload) can become visible out of program order.
 * Stores to the same address remain ordered (guaranteed by the
 * smp_wmb between each pair of same-address writes).
 */
int wb_seq  = -1;
int wb_data = -1;

/* Process coordination */
bool writer_done = false;
bool reader_done = false;

/* Reader outcome -- checked by the final assertion */
bool reader_valid    = false;
int  reader_snapshot = 0;

/*
 * smp_wmb(): flush all pending writer stores to shared memory.
 * After this barrier, every prior store is globally visible.
 * Uses d_step (deterministic, non-interruptible).
 */
inline smp_wmb()
{
    d_step {
        if :: wb_seq  != -1 -> mem_seq  = wb_seq;  wb_seq  = -1
           :: else -> skip
        fi;
        if :: wb_data != -1 -> mem_data = wb_data; wb_data = -1
           :: else -> skip
        fi
    }
}

/*
 * Store buffer drain: nondeterministically makes pending writer
 * stores globally visible, one at a time, in any order.
 *
 * When both wb_seq and wb_data hold pending stores, Spin explores
 * both flush orderings.  This is where cross-address reordering
 * enters the model: the drain can make epoch-2 data visible
 * while the sequence=0 invalidation stays buffered.
 *
 * Between drain steps, the writer and reader can execute multiple
 * steps, modelling variable store-buffer latency.
 */
proctype drain()
{
    do
    :: atomic { wb_seq  != -1 -> mem_seq  = wb_seq;  wb_seq  = -1 }
    :: atomic { wb_data != -1 -> mem_data = wb_data; wb_data = -1 }
    :: (writer_done && reader_done && wb_seq == -1 && wb_data == -1) ->
        break
    od
}

/*
 * Writer: two trace_capture() calls to the same ring slot.
 * Models trace.c lines 406-431.
 *
 * Epoch 1 establishes (seq=1, data=EPOCH1_DATA).
 * Epoch 2 overwrites  (seq=2, data=EPOCH2_DATA).
 *
 * The spin_lock serialises writers; we model only one writer.
 * The spin_unlock acts as a release barrier (modelled as a final wmb).
 */
proctype writer()
{
    /* ---- Epoch 1: initial write ---- */

    /* WRITE_ONCE(record->sequence, 0)             [trace.c:408] */
    wb_seq = 0;
    smp_wmb();                                     /* [trace.c:409] */
    /* record->cpu = ...; record->epc = ...; ...   [trace.c:410-427] */
    wb_data = EPOCH1_DATA;
    smp_wmb();                                     /* [trace.c:428] */
    /* WRITE_ONCE(record->sequence, 1)             [trace.c:429] */
    wb_seq = 1;
    smp_wmb();                                     /* spin_unlock release */

    /* ---- Epoch 2: overwrite same slot ---- */

    /* WRITE_ONCE(record->sequence, 0)             [trace.c:408] */
    wb_seq = 0;
#if BARRIER_AFTER_ZERO
    smp_wmb();                     /* <-- barrier under test [trace.c:409] */
#endif
    /* record->cpu = ...; record->epc = ...; ...   [trace.c:410-427] */
    wb_data = EPOCH2_DATA;
    smp_wmb();                                     /* [trace.c:428] */
    /* WRITE_ONCE(record->sequence, 2)             [trace.c:429] */
    wb_seq = 2;
    smp_wmb();                                     /* spin_unlock release */

    writer_done = true
}

/*
 * Reader: attempts to snapshot epoch 1.
 * Models trace_snapshot() with sequence=0 (expects marker == 0+1 == 1).
 * See trace.c lines 218-231.
 *
 * Loops until it either captures a valid snapshot or the writer
 * finishes.  Spin's exhaustive search explores all interleavings,
 * including the one where the reader races epoch 2's stores.
 *
 * smp_rmb() on the read side is a no-op here: Spin already orders
 * reads within a single process (sequential consistency per process).
 */
proctype reader()
{
    int marker;
    int d;
    int check;

    do
    :: true ->
        /* marker = READ_ONCE(record->sequence)        [trace.c:225] */
        marker = mem_seq;

        if
        :: marker == 1 ->
            /* if (marker != sequence+1) return 0      [trace.c:226-227] */
            /* smp_rmb()                               [trace.c:228] */
            /* memcpy(snapshot, record, ...)            [trace.c:229] */
            d = mem_data;
            /* smp_rmb()                               [trace.c:230] */
            /* return READ_ONCE(record->sequence)==marker [trace.c:231] */
            check = mem_seq;

            if
            :: check == marker ->
                /* Reader believes it has a valid epoch-1 snapshot */
                reader_valid = true;
                reader_snapshot = d;
                reader_done = true;
                break
            :: check != marker ->
                /* Seqcount mismatch -- concurrent write detected, retry */
                skip
            fi
        :: else ->
            /* Sequence not yet published or already overwritten */
            skip
        fi

    :: writer_done ->
        /* Writer finished without a successful capture */
        reader_done = true;
        break
    od
}

init
{
    run drain();
    run writer();
    run reader();

    /* Wait for all processes to complete */
    (reader_done && writer_done);

    /*
     * PROPERTY: if the reader claims a valid snapshot of epoch 1,
     * the data must actually be epoch 1's data -- not epoch 2's.
     *
     * With BARRIER_AFTER_ZERO=1: holds for all interleavings (PASS).
     *   The wmb after sequence=0 forces mem_seq=0 to be visible
     *   before any epoch-2 field stores, so the reader sees
     *   marker=0 (invalid) whenever epoch-2 data is in flight.
     *
     * With BARRIER_AFTER_ZERO=0: violated (FAIL).
     *   The drain can flush epoch-2 data before sequence=0,
     *   leaving mem_seq=1 (from epoch 1) while mem_data already
     *   holds EPOCH2_DATA.  The reader sees a consistent seqcount
     *   (1==1) with wrong data -- a torn read.
     */
    assert(!reader_valid || reader_snapshot == EPOCH1_DATA)
}
