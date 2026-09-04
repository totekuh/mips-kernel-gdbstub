/* Tiny libc-free init: load the test module, then get out of the way. */
typedef unsigned long size_t;

#define SYS_READ 4003
#define SYS_WRITE 4004
#define SYS_OPEN 4005
#define SYS_PAUSE 4029
#define SYS_INIT_MODULE 4128
#define O_RDONLY 0

static unsigned char module_image[512 * 1024];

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

static void say(const char *text)
{
	syscall3(SYS_WRITE, 1, (long)text, text_length(text));
}

void _start(void)
{
	static const char parameters[] = "port=4447 selftest=1";
	long descriptor, count;
	size_t used = 0;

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

idle:
	for (;;)
		syscall3(SYS_PAUSE, 0, 0, 0);
}
