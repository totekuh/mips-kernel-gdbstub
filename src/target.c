/* Compile-time target policy and conservative runtime mismatch guard. */
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/utsname.h>
#include <linux/cpumask.h>

#include "kgdbstub.h"

#if KGDBSTUB_TARGET_SMP && !defined(CONFIG_SMP)
#error "SMP target profile compiled against a UP kernel configuration"
#endif

#if !KGDBSTUB_TARGET_SMP && defined(CONFIG_SMP)
#error "UP target profile compiled against an SMP kernel configuration"
#endif

int target_validate(void)
{
	const char *release = init_utsname()->release;

	if (strcmp(release, KGDBSTUB_EXPECTED_RELEASE)) {
		printk(KERN_ERR
		       "kgdbstub: target %s rejects kernel release %s (expected %s)\n",
		       KGDBSTUB_TARGET_NAME, release, KGDBSTUB_EXPECTED_RELEASE);
		return -ENODEV;
	}
#if KGDBSTUB_TARGET_SMP
	if (num_online_cpus() < 2) {
		printk(KERN_ERR
		       "kgdbstub: target %s requires an SMP runtime\n",
		       KGDBSTUB_TARGET_NAME);
		return -ENODEV;
	}
#endif
	printk(KERN_INFO "kgdbstub: target=%s kernel=%s cpus=%u\n",
	       KGDBSTUB_TARGET_NAME, release, num_online_cpus());
	return 0;
}
