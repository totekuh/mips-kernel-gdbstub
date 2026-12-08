/* Tiny libc-free init: load the test module, then get out of the way. */
typedef unsigned long size_t;

#define SYS_READ 4003
#define SYS_WRITE 4004
#define SYS_OPEN 4005
#define SYS_CLOSE 4006
#define SYS_MOUNT 4021
#define SYS_PAUSE 4029
#define SYS_INIT_MODULE 4128
#define SYS_DELETE_MODULE 4129
#define SYS_NANOSLEEP 4166
#define O_RDONLY 0
#define O_WRONLY 1
#define O_NONBLOCK 04000

static unsigned char module_image[512 * 1024];
static char command_line[512];
static char status_report[4096];

struct timespec {
	long seconds;
	long nanoseconds;
};

static long syscall3(long number, long arg0, long arg1, long arg2)
{
	register long v0 __asm__("$2") = number;
	register long a0 __asm__("$4") = arg0;
	register long a1 __asm__("$5") = arg1;
	register long a2 __asm__("$6") = arg2;
	register long a3 __asm__("$7");

	__asm__ __volatile__(
		"syscall"
		: "+r" (v0), "=r" (a3)
		: "r" (a0), "r" (a1), "r" (a2)
		: "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15",
		  "$24", "$25", "memory");
	return a3 ? -v0 : v0;
}

static size_t text_length(const char *text)
{
	size_t length = 0;

	while (text[length])
		length++;
	return length;
}

static int text_contains(const char *text, const char *needle)
{
	size_t i, j;

	for (i = 0; text[i]; i++) {
		for (j = 0; needle[j] && text[i + j] == needle[j]; j++)
			;
		if (!needle[j])
			return 1;
	}
	return 0;
}

static void write_text(long descriptor, const char *text)
{
	size_t length = text_length(text);
	size_t offset = 0;

	while (offset < length) {
		size_t chunk = length - offset;
		size_t i;

		if (chunk > 900) {
			chunk = 900;
			for (i = chunk; i > 0; i--) {
				if (text[offset + i - 1] == '\n') {
					chunk = i;
					break;
				}
			}
		}
		if (syscall3(SYS_WRITE, descriptor, (long)(text + offset), chunk) < 0)
			break;
		offset += chunk;
	}
}

static void say(const char *text)
{
	long descriptor;

	descriptor = syscall3(SYS_OPEN, (long)"/dev/kmsg", O_WRONLY | O_NONBLOCK, 0);
	if (descriptor >= 0) {
		write_text(descriptor, text);
		syscall3(SYS_CLOSE, descriptor, 0, 0);
		return;
	}
	descriptor = syscall3(SYS_OPEN, (long)"/dev/ttyS0", O_WRONLY | O_NONBLOCK, 0);
	if (descriptor < 0)
		descriptor = syscall3(SYS_OPEN, (long)"/dev/console", O_WRONLY, 0);
	if (descriptor >= 0) {
		write_text(descriptor, text);
		syscall3(SYS_CLOSE, descriptor, 0, 0);
		return;
	}
	syscall3(SYS_WRITE, 1, (long)text, text_length(text));
}

static void delay(long seconds, long nanoseconds)
{
	struct timespec duration;

	duration.seconds = seconds;
	duration.nanoseconds = nanoseconds;
	syscall3(SYS_NANOSLEEP, (long)&duration, 0, 0);
}

static long mount_proc(void)
{
	register long v0 __asm__("$2") = SYS_MOUNT;
	register long a0 __asm__("$4") = (long)"proc";
	register long a1 __asm__("$5") = (long)"/proc";
	register long a2 __asm__("$6") = (long)"proc";
	register long a3 __asm__("$7") = 0;

	/*
	 * O32 passes mount's fifth argument (flags) on the stack at 16($sp).
	 * Allocate our own 32-byte frame so the write lands inside it, then
	 * tear it down after the syscall.  Without this, the sw lands outside
	 * the compiler-generated frame.
	 */
	__asm__ __volatile__(
		"addiu $sp, $sp, -32\n"
		"sw $0, 16($sp)\n"
		"syscall\n"
		"addiu $sp, $sp, 32"
		: "+r" (v0), "+r" (a3)
		: "r" (a0), "r" (a1), "r" (a2)
		: "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15",
		  "$24", "$25", "memory");
	return a3 ? -v0 : v0;
}

static void read_command_line(void)
{
	long descriptor, count;

	command_line[0] = 0;
	descriptor = syscall3(SYS_OPEN, (long)"/proc/cmdline", O_RDONLY, 0);
	if (descriptor < 0)
		return;
	count = syscall3(SYS_READ, descriptor, (long)command_line,
			 sizeof(command_line) - 1);
	if (count > 0)
		command_line[count] = 0;
	syscall3(SYS_CLOSE, descriptor, 0, 0);
}

static int read_status_report(const char *path)
{
	long descriptor, count;

	descriptor = syscall3(SYS_OPEN, (long)path, O_RDONLY, 0);
	if (descriptor < 0)
		return 0;
	count = syscall3(SYS_READ, descriptor, (long)status_report,
			 sizeof(status_report) - 1);
	syscall3(SYS_CLOSE, descriptor, 0, 0);
	if (count <= 0)
		return 0;
	status_report[count] = 0;
	return 1;
}

static void unload_module(const char *marker)
{
	long ret = syscall3(SYS_DELETE_MODULE, (long)"kgdbstub", 0, 0);

	if (ret < 0)
		say("QEMU_KGDBSTUB_UNLOAD_FAILED\n");
	else
		say(marker);
}

void _start(void)
{
	static const char normal_parameters[] = "port=4447 selftest=1";
	static const char ordinary_parameters[] =
		"port=4447 selftest=1 trace_once=1 trace_selftest=1";
	static const char branch_parameters[] =
		"port=4447 selftest=1 trace_once=1 trace_selftest=2";
	static const char multishot_parameters[] =
		"port=4447 selftest=1 trace_count=4 trace_selftest=1 "
		"trace_deref_reg=29 trace_deref_size=4";
	static const char timeout_parameters[] =
		"port=4447 selftest=1 stop_timeout_ms=300";
	static const char bad_selftest_parameters[] =
		"port=4447 selftest=1 trace_selftest=5";
	static const char bad_count_parameters[] =
		"port=4447 selftest=1 trace_count=100";
	static const char bad_delay_parameters[] =
		"port=4447 selftest=1 trace_selftest=1 trace_once=1 trace_restore_delay_ms=99999";
	static const char bad_conflict_parameters[] =
		"port=4447 selftest=1 trace_once=1 trace_count=4 trace_selftest=1";
	static const char bad_deref_parameters[] =
		"port=4447 selftest=1 trace_once=1 trace_selftest=1 "
		"trace_deref_reg=40 trace_deref_size=4";
	static const char bad_align_parameters[] =
		"port=4447 selftest=1 trace_addr=0x80000001 trace_once=1";
	const char *parameters = normal_parameters;
	long descriptor, count;
	size_t used = 0;
	int trace_mode = 0;

	if (mount_proc() < 0) {
		say("QEMU_KGDBSTUB_PROC_MOUNT_FAILED\n");
		goto idle;
	}
	read_command_line();
	if (text_contains(command_line, "kgdbstub.trace_test=ordinary")) {
		trace_mode = 1;
		parameters = ordinary_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=branch")) {
		trace_mode = 2;
		parameters = branch_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=multishot")) {
		trace_mode = 5;
		parameters = multishot_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=nohit")) {
		trace_mode = 3;
		parameters = ordinary_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=timeout")) {
		trace_mode = 4;
		parameters = timeout_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=bad_selftest")) {
		parameters = bad_selftest_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=bad_count")) {
		parameters = bad_count_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=bad_delay")) {
		parameters = bad_delay_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=bad_conflict")) {
		parameters = bad_conflict_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=bad_deref")) {
		parameters = bad_deref_parameters;
	} else if (text_contains(command_line, "kgdbstub.trace_test=bad_align")) {
		parameters = bad_align_parameters;
	}

	descriptor = syscall3(SYS_OPEN, (long)"/kgdbstub.ko", O_RDONLY, 0);
	if (descriptor < 0) {
		say("QEMU_KGDBSTUB_OPEN_FAILED\n");
		goto idle;
	}
	while (used < sizeof(module_image)) {
		count = syscall3(SYS_READ, descriptor, (long)(module_image + used),
				 sizeof(module_image) - used);
		if (count <= 0)
			break;
		used += count;
	}
	if (!used || used == sizeof(module_image)) {
		say("QEMU_KGDBSTUB_READ_FAILED\n");
		goto idle;
	}
	if (syscall3(SYS_INIT_MODULE, (long)module_image, used,
		     (long)parameters) < 0) {
		say("QEMU_KGDBSTUB_LOAD_FAILED\n");
		goto idle;
	}
	say("QEMU_KGDBSTUB_READY\n");
	if (trace_mode == 3) {
		delay(2, 0);
		if (read_status_report("/proc/kgdbstub_trace")) {
			say("QEMU_KGDBSTUB_TRACE_BEGIN\n");
			say(status_report);
			say("QEMU_KGDBSTUB_TRACE_END\n");
		}
		unload_module("QEMU_KGDBSTUB_TRACE_UNLOAD_BEFORE_HIT\n");
		goto idle;
	}
	if (trace_mode == 4) {
		int polls;
		for (polls = 0; polls < 600; polls++) {
			if (read_status_report("/proc/kgdbstub_timeout") &&
			    text_contains(status_report, "record_valid: 1")) {
				say("QEMU_KGDBSTUB_TIMEOUT_BEGIN\n");
				say(status_report);
				say("QEMU_KGDBSTUB_TIMEOUT_END\n");
				delay(3, 0);
				unload_module("QEMU_KGDBSTUB_TIMEOUT_UNLOAD\n");
				goto idle;
			}
			delay(0, 100000000);
		}
		say("QEMU_KGDBSTUB_TIMEOUT_POLL_EXHAUSTED\n");
		goto idle;
	}
	if (trace_mode == 1 || trace_mode == 2 || trace_mode == 5) {
		int polls;
		for (polls = 0; polls < 600; polls++) {
			if (read_status_report("/proc/kgdbstub_trace") &&
			    text_contains(status_report, "state: complete")) {
				delay(1, 0);
				read_status_report("/proc/kgdbstub_trace");
				say("QEMU_KGDBSTUB_TRACE_BEGIN\n");
				say(status_report);
				say("QEMU_KGDBSTUB_TRACE_END\n");
				delay(2, 0);
				unload_module("QEMU_KGDBSTUB_TRACE_UNLOAD_AFTER_HIT\n");
				goto idle;
			}
			delay(0, 100000000);
		}
		say("QEMU_KGDBSTUB_TRACE_POLL_EXHAUSTED\n");
		goto idle;
	}

idle:
	for (;;)
		syscall3(SYS_PAUSE, 0, 0, 0);
}
