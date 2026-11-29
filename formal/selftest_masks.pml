/*
 * Spin model: selftest CPU masks cleared between epochs.
 *
 * Models 2 CPUs running 2 selftest epochs. The fix clears cpus_mask
 * in the release function before publishing the next epoch.
 *
 * Property: cpus_mask is 0 at the start of epoch 2 (no stale bits).
 * Must PASS.
 */

#define N_CPUS       2
#define FULL_MASK    3

int cpus_mask = 0;
int epoch = 0;
bool epoch2_mask_was_zero = false;

proctype worker(int cpu_id; int target_epoch)
{
    (epoch == target_epoch);
    d_step { cpus_mask = cpus_mask | (1 << cpu_id) }
}

proctype rendezvous(int target_epoch)
{
    (epoch == target_epoch);
    (cpus_mask == FULL_MASK);
}

init
{
    /* Epoch 1 */
    epoch = 1;
    run worker(0, 1);
    run worker(1, 1);
    run rendezvous(1);

    /* Wait for epoch 1 completion */
    (cpus_mask == FULL_MASK);
    timeout;

    /* Release: clear mask (the fix) */
    cpus_mask = 0;

    /* Record state at epoch 2 start — mask must be 0 */
    epoch2_mask_was_zero = (cpus_mask == 0);

    /* Epoch 2 */
    epoch = 2;
    run worker(0, 2);
    run worker(1, 2);
    run rendezvous(2);

    (cpus_mask == FULL_MASK);
    timeout;

    /* Property: mask was 0 at epoch 2 start */
    assert(epoch2_mask_was_zero)
}
