/* GDB Remote Serial Protocol server over a kernel TCP socket. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/net.h>
#include <linux/in.h>
#include <linux/socket.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/version.h>
#include <net/sock.h>
#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 2, 0)
#include <net/net_namespace.h>
#endif
#include <asm/mipsregs.h>

#include "kgdbstub.h"

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MIPS kernel GDB stub over TCP");
MODULE_AUTHOR("totekuh");

#define RSP_BUFSZ 4096
#define NUM_GDB_REGS 72
#define CMD_DISCONNECT 0
#define CMD_WAIT_STOP  1
#define CMD_KEEP_GOING 2

struct kgdb_state kgdb;

static int port = MODULE_PORT;
module_param(port, int, 0444);
MODULE_PARM_DESC(port, "TCP listen port for GDB");

static struct task_struct *server_thread;
static struct socket *listen_sock;
static struct socket *client_sock;
static DEFINE_MUTEX(socket_lock);
static struct completion server_start_event;
static int server_start_result;
static char *rxbuf;
static char *txbuf;

static const char hexchars[] = "0123456789abcdef";

/* GDB currently requires CPU, CP0, and FPU features for a MIPS tdesc. */
static const char target_xml[] =
	"<?xml version=\"1.0\"?>"
	"<!DOCTYPE target SYSTEM \"gdb-target.dtd\">"
	"<target><architecture>mips:isa32r2</architecture>"
	"<feature name=\"org.gnu.gdb.mips.cpu\">"
	"<reg name=\"r0\" bitsize=\"32\" regnum=\"0\"/>"
	"<reg name=\"r1\" bitsize=\"32\"/><reg name=\"r2\" bitsize=\"32\"/>"
	"<reg name=\"r3\" bitsize=\"32\"/><reg name=\"r4\" bitsize=\"32\"/>"
	"<reg name=\"r5\" bitsize=\"32\"/><reg name=\"r6\" bitsize=\"32\"/>"
	"<reg name=\"r7\" bitsize=\"32\"/><reg name=\"r8\" bitsize=\"32\"/>"
	"<reg name=\"r9\" bitsize=\"32\"/><reg name=\"r10\" bitsize=\"32\"/>"
	"<reg name=\"r11\" bitsize=\"32\"/><reg name=\"r12\" bitsize=\"32\"/>"
	"<reg name=\"r13\" bitsize=\"32\"/><reg name=\"r14\" bitsize=\"32\"/>"
	"<reg name=\"r15\" bitsize=\"32\"/><reg name=\"r16\" bitsize=\"32\"/>"
	"<reg name=\"r17\" bitsize=\"32\"/><reg name=\"r18\" bitsize=\"32\"/>"
	"<reg name=\"r19\" bitsize=\"32\"/><reg name=\"r20\" bitsize=\"32\"/>"
	"<reg name=\"r21\" bitsize=\"32\"/><reg name=\"r22\" bitsize=\"32\"/>"
	"<reg name=\"r23\" bitsize=\"32\"/><reg name=\"r24\" bitsize=\"32\"/>"
	"<reg name=\"r25\" bitsize=\"32\"/><reg name=\"r26\" bitsize=\"32\"/>"
	"<reg name=\"r27\" bitsize=\"32\"/><reg name=\"r28\" bitsize=\"32\"/>"
	"<reg name=\"r29\" bitsize=\"32\"/><reg name=\"r30\" bitsize=\"32\"/>"
	"<reg name=\"r31\" bitsize=\"32\"/>"
	"<reg name=\"lo\" bitsize=\"32\" regnum=\"33\"/>"
	"<reg name=\"hi\" bitsize=\"32\" regnum=\"34\"/>"
	"<reg name=\"pc\" bitsize=\"32\" regnum=\"37\" type=\"code_ptr\"/>"
	"</feature><feature name=\"org.gnu.gdb.mips.cp0\">"
	"<reg name=\"status\" bitsize=\"32\" regnum=\"32\"/>"
	"<reg name=\"badvaddr\" bitsize=\"32\" regnum=\"35\"/>"
	"<reg name=\"cause\" bitsize=\"32\" regnum=\"36\"/>"
	"</feature><feature name=\"org.gnu.gdb.mips.fpu\">"
	"<reg name=\"f0\" bitsize=\"32\" regnum=\"38\"/>"
	"<reg name=\"f1\" bitsize=\"32\"/><reg name=\"f2\" bitsize=\"32\"/>"
	"<reg name=\"f3\" bitsize=\"32\"/><reg name=\"f4\" bitsize=\"32\"/>"
	"<reg name=\"f5\" bitsize=\"32\"/><reg name=\"f6\" bitsize=\"32\"/>"
	"<reg name=\"f7\" bitsize=\"32\"/><reg name=\"f8\" bitsize=\"32\"/>"
	"<reg name=\"f9\" bitsize=\"32\"/><reg name=\"f10\" bitsize=\"32\"/>"
	"<reg name=\"f11\" bitsize=\"32\"/><reg name=\"f12\" bitsize=\"32\"/>"
	"<reg name=\"f13\" bitsize=\"32\"/><reg name=\"f14\" bitsize=\"32\"/>"
	"<reg name=\"f15\" bitsize=\"32\"/><reg name=\"f16\" bitsize=\"32\"/>"
	"<reg name=\"f17\" bitsize=\"32\"/><reg name=\"f18\" bitsize=\"32\"/>"
	"<reg name=\"f19\" bitsize=\"32\"/><reg name=\"f20\" bitsize=\"32\"/>"
	"<reg name=\"f21\" bitsize=\"32\"/><reg name=\"f22\" bitsize=\"32\"/>"
	"<reg name=\"f23\" bitsize=\"32\"/><reg name=\"f24\" bitsize=\"32\"/>"
	"<reg name=\"f25\" bitsize=\"32\"/><reg name=\"f26\" bitsize=\"32\"/>"
	"<reg name=\"f27\" bitsize=\"32\"/><reg name=\"f28\" bitsize=\"32\"/>"
	"<reg name=\"f29\" bitsize=\"32\"/><reg name=\"f30\" bitsize=\"32\"/>"
	"<reg name=\"f31\" bitsize=\"32\"/>"
	"<reg name=\"fcsr\" bitsize=\"32\"/><reg name=\"fir\" bitsize=\"32\"/>"
	"</feature></target>";

static int hex(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static int mem2hex(const unsigned char *mem, char *buf, int len)
{
	int i;

	for (i = 0; i < len; i++) {
		*buf++ = hexchars[(mem[i] >> 4) & 0xf];
		*buf++ = hexchars[mem[i] & 0xf];
	}
	return len * 2;
}

static int hex2mem(const char *buf, unsigned char *mem, int len)
{
	int i, hi, lo;

	for (i = 0; i < len; i++) {
		hi = hex(*buf++);
		lo = hex(*buf++);
		if (hi < 0 || lo < 0)
			return -EINVAL;
		mem[i] = (hi << 4) | lo;
	}
	return len;
}

static int parse_hex(const char **cursor, unsigned long *value)
{
	const char *p = *cursor;
	unsigned long v = 0;
	int digit, count = 0;

	while ((digit = hex(*p)) >= 0) {
		if (v > (~0UL >> 4))
			return -ERANGE;
		v = (v << 4) | digit;
		p++;
		count++;
	}
	if (!count)
		return -EINVAL;
	*cursor = p;
	*value = v;
	return 0;
}

static int socket_send_all(const void *data, size_t len)
{
	const char *p = data;
	int ret;

	while (len) {
		struct msghdr msg;
		struct kvec iov;

		memset(&msg, 0, sizeof(msg));
		msg.msg_flags = MSG_NOSIGNAL;
		iov.iov_base = (void *)p;
		iov.iov_len = len;
		ret = kernel_sendmsg(client_sock, &msg, &iov, 1, len);
		if (ret <= 0)
			return ret ? ret : -EPIPE;
		p += ret;
		len -= ret;
	}
	return 0;
}

static int socket_recv_byte(char *byte)
{
	struct msghdr msg;
	struct kvec iov;
	int ret;

	memset(&msg, 0, sizeof(msg));
	iov.iov_base = byte;
	iov.iov_len = 1;
	ret = kernel_recvmsg(client_sock, &msg, &iov, 1, 1, 0);
	if (ret == 1)
		return 0;
	return ret ? ret : -ECONNRESET;
}

static int socket_try_recv_byte(char *byte)
{
	struct msghdr msg;
	struct kvec iov;
	int ret;

	memset(&msg, 0, sizeof(msg));
	iov.iov_base = byte;
	iov.iov_len = 1;
	ret = kernel_recvmsg(client_sock, &msg, &iov, 1, 1, MSG_DONTWAIT);
	if (ret == 1)
		return 1;
	return ret ? ret : -ECONNRESET;
}

static int rsp_recv(char *buf, int bufsize)
{
	unsigned int sum, sent_sum;
	char c, check[2], ack;
	int len, ret, digit;

	for (;;) {
		do {
			ret = socket_recv_byte(&c);
			if (ret)
				return ret;
		} while (c != '$');

		sum = 0;
		len = 0;
		for (;;) {
			ret = socket_recv_byte(&c);
			if (ret)
				return ret;
			if (c == '#')
				break;
			if (len >= bufsize) {
				ack = '-';
				socket_send_all(&ack, 1);
				return -EMSGSIZE;
			}
			buf[len++] = c;
			sum = (sum + (unsigned char)c) & 0xff;
		}

		if (socket_recv_byte(&check[0]) || socket_recv_byte(&check[1]))
			return -ECONNRESET;
		digit = hex(check[0]);
		if (digit < 0)
			sent_sum = 0x100;
		else {
			sent_sum = digit << 4;
			digit = hex(check[1]);
			if (digit < 0)
				sent_sum = 0x100;
			else
				sent_sum |= digit;
		}

		ack = sent_sum == sum ? '+' : '-';
		ret = socket_send_all(&ack, 1);
		if (ret)
			return ret;
		if (ack == '+')
			return len;
	}
}

static int rsp_send(const char *payload, int len)
{
	unsigned int sum = 0;
	char trailer[3], start = '$', ack;
	int i, ret, retries;

	for (i = 0; i < len; i++)
		sum = (sum + (unsigned char)payload[i]) & 0xff;
	trailer[0] = '#';
	trailer[1] = hexchars[sum >> 4];
	trailer[2] = hexchars[sum & 0xf];

	for (retries = 0; retries < 3; retries++) {
		ret = socket_send_all(&start, 1);
		if (!ret && len)
			ret = socket_send_all(payload, len);
		if (!ret)
			ret = socket_send_all(trailer, sizeof(trailer));
		if (ret)
			return ret;
		ret = socket_recv_byte(&ack);
		if (ret)
			return ret;
		if (ack == '+')
			return 0;
	}
	return -EIO;
}

static int rsp_reply(const char *s)
{
	return rsp_send(s, strlen(s));
}

static int handle_stop_reason(void)
{
	const char *watch_kind;
	int ret;

	/* A remote attach promises GDB a stopped target, not a frame of zeroes. */
	if (!kgdb.stopped) {
		/* No previous session's notification may satisfy this attach. */
		while (try_wait_for_completion(&kgdb.stop_event))
			;
		if (!kgdb.stopped) {
			ret = kgdbstub_request_interrupt();
			if (ret && !kgdb.stopped) {
				rsp_reply("E05");
				return 0;
			}
			if (!kgdb.stopped &&
			    !wait_for_completion_timeout(&kgdb.stop_event, 2 * HZ)) {
				rsp_reply("E05");
				return 0;
			}
		}
	}
	if (!kgdb.stopped) {
		rsp_reply("E05");
		return 0;
	}
	if (kgdb.stop_kind == KGDB_STOP_WATCH) {
		/* The trap owner can only disable its local CP0 registers. */
		hwwp_disable_cpus();
		watch_kind = kgdb.watch_type == 2 ? "rwatch" :
			     kgdb.watch_type == 3 ? "awatch" : "watch";
		snprintf(txbuf, RSP_BUFSZ, "T%02x%s:%lx;thread:1;",
			 kgdb.signal, watch_kind, kgdb.stop_addr);
		return rsp_reply(txbuf);
	} else {
		snprintf(txbuf, RSP_BUFSZ, "T%02xthread:1;", kgdb.signal);
		return rsp_reply(txbuf);
	}
}

static u32 gdb_reg_value(int regno)
{
	if (regno < 32)
		return (u32)kgdb.regs[regno];
	switch (regno) {
	case 32: return (u32)kgdb.regs[REG_SR];
	case 33: return (u32)kgdb.regs[REG_LO];
	case 34: return (u32)kgdb.regs[REG_HI];
	case 35: return (u32)kgdb.regs[REG_BADVADDR];
	case 36: return (u32)kgdb.regs[REG_CAUSE];
	case 37: return (u32)kgdb.regs[REG_EPC];
	default: return 0;
	}
}

static int set_gdb_reg_value(int regno, u32 value)
{
	if (regno < 0 || regno >= NUM_GDB_REGS)
		return -EINVAL;
	if (regno >= NUM_REGS)
		return 0; /* Soft-float target: accept writes to synthetic FPU regs. */
	if (regno < 32) {
		if (regno)
			kgdb.regs[regno] = value;
		return 0;
	}
	switch (regno) {
	case 32: kgdb.regs[REG_SR] = value; break;
	case 33: kgdb.regs[REG_LO] = value; break;
	case 34: kgdb.regs[REG_HI] = value; break;
	case 35: kgdb.regs[REG_BADVADDR] = value; break;
	case 36: kgdb.regs[REG_CAUSE] = value; break;
	case 37: kgdb.regs[REG_EPC] = value; break;
	}
	return 0;
}

static void handle_read_regs(void)
{
	u32 value;
	int i, pos = 0;

	for (i = 0; i < NUM_GDB_REGS; i++) {
		value = gdb_reg_value(i);
		pos += mem2hex((unsigned char *)&value, txbuf + pos, sizeof(value));
	}
	rsp_send(txbuf, pos);
}

static void handle_write_regs(const char *data)
{
	u32 value;
	int i;

	if (strlen(data) != NUM_GDB_REGS * sizeof(value) * 2) {
		rsp_reply("E01");
		return;
	}
	for (i = 0; i < NUM_GDB_REGS; i++) {
		if (hex2mem(data + i * 8, (unsigned char *)&value, sizeof(value)) < 0) {
			rsp_reply("E01");
			return;
		}
		set_gdb_reg_value(i, value);
	}
	rsp_reply("OK");
}

static void handle_read_reg(const char *args)
{
	unsigned long regno;
	const char *p = args;
	u32 value;

	if (parse_hex(&p, &regno) || *p || regno >= NUM_GDB_REGS) {
		rsp_reply("E01");
		return;
	}
	value = gdb_reg_value(regno);
	rsp_send(txbuf, mem2hex((unsigned char *)&value, txbuf, sizeof(value)));
}

static void handle_write_reg(const char *args)
{
	unsigned long regno;
	const char *p = args;
	u32 value;

	if (parse_hex(&p, &regno) || *p++ != '=' || regno >= NUM_GDB_REGS ||
	    strlen(p) != 8 || hex2mem(p, (unsigned char *)&value, sizeof(value)) < 0) {
		rsp_reply("E01");
		return;
	}
	set_gdb_reg_value(regno, value);
	rsp_reply("OK");
}

static int kernel_range_ok(unsigned long addr, unsigned long len)
{
	return addr >= 0x80000000UL && len && addr + len >= addr;
}

static void handle_read_mem(const char *args)
{
	const char *p = args;
	unsigned long addr, len;

	if (parse_hex(&p, &addr) || *p++ != ',' || parse_hex(&p, &len) || *p ||
	    !kernel_range_ok(addr, len) || len > (RSP_BUFSZ - 1) / 2) {
		rsp_reply("E01");
		return;
	}
	if (probe_kernel_read(rxbuf, (void *)addr, len)) {
		rsp_reply("E14");
		return;
	}
	rsp_send(txbuf, mem2hex((unsigned char *)rxbuf, txbuf, len));
}

static void handle_write_mem(const char *args)
{
	const char *p = args;
	unsigned long addr, len, offset;

	if (parse_hex(&p, &addr) || *p++ != ',' || parse_hex(&p, &len) ||
	    *p++ != ':' || !kernel_range_ok(addr, len) || len > RSP_BUFSZ / 2 ||
	    strlen(p) != len * 2 || hex2mem(p, (unsigned char *)txbuf, len) < 0) {
		rsp_reply("E01");
		return;
	}
	if (probe_kernel_write((void *)addr, txbuf, len)) {
		rsp_reply("E14");
		return;
	}
	/* Conservative: GDB may be writing code across several cache lines. */
	for (offset = 0; offset < len; offset += sizeof(u32))
		flush_insn(addr + offset);
	rsp_reply("OK");
}

static int parse_resume_address(const char *args, unsigned long *addr,
				int *present)
{
	const char *p = args;

	*present = 0;
	if (!*p)
		return 0;
	if (parse_hex(&p, addr) || *p || (*addr & 3) ||
	    *addr < 0x80000000UL)
		return -EINVAL;
	*present = 1;
	return 0;
}

static int handle_resume(const char *args, int step)
{
	unsigned long resume_addr = 0;
	int address_present, ret, defer_watch, sync_watch;

	if (!READ_ONCE(kgdb.stopped) ||
	    atomic_read(&kgdb.resume_owner) != KGDB_RESUME_WAITING) {
		if (step) {
			rsp_reply("E01");
			return CMD_KEEP_GOING;
		}
		/* Test rendezvous can be prepared while the target is running. */
		selftest_release_break_workers();
		selftest_release_trace_workers();
		selftest_release_watch_workers();
		return CMD_WAIT_STOP;
	}
	ret = parse_resume_address(args, &resume_addr, &address_present);
	if (ret) {
		rsp_reply("E01");
		return CMD_KEEP_GOING;
	}
	if (atomic_cmpxchg(&kgdb.resume_owner, KGDB_RESUME_WAITING,
			   KGDB_RESUME_GDB) != KGDB_RESUME_WAITING) {
		if (step)
			rsp_reply("E01");
		return step ? CMD_KEEP_GOING : CMD_WAIT_STOP;
	}
	if (address_present) {
		kgdb.regs[REG_EPC] = resume_addr;
		kgdb.regs[REG_CAUSE] &= ~CAUSEF_BD;
	}
	defer_watch = step && kgdb.stop_kind == KGDB_STOP_WATCH;
	kgdb.resume_step = 0;
	kgdb.resume_step_report = 0;
	kgdb.resume_step_rearm_watch = 0;
	kgdb.resume_rearm_bp = 0;
	kgdb.resume_rearm_watch = 0;

	if (step || kgdb.stop_kind == KGDB_STOP_SWBP) {
		/* The exception owner installs the temp BP with IRQs disabled. */
		kgdb.resume_step = 1;
		kgdb.resume_step_report = step;
		kgdb.resume_step_rearm_watch = defer_watch;
	} else {
		kgdb.resume_rearm_bp = 1;
	}
	/* The trapped task, not the server task, activates CPU-global WatchLo. */
	if (!defer_watch && hwwp_any_active())
		kgdb.resume_rearm_watch = 1;
	/* UP targets retain the original exception-owner-only activation path. */
	sync_watch = KGDBSTUB_TARGET_SMP && kgdb.resume_rearm_watch;
	if (sync_watch) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(3, 13, 0)
		reinit_completion(&kgdb.resumed_event);
#else
		INIT_COMPLETION(kgdb.resumed_event);
#endif
	}
	/*
	 * A breakpoint/watchpoint can fire after GDB installs it but before GDB
	 * sends its resume packet.  In that case the target is already sleeping
	 * here and its stop notification is still queued.  Consume that old
	 * notification before waking the target, otherwise the server reports the
	 * same stop a second time and GDB's software single-step state machine can
	 * plant a breakpoint in unrelated hot kernel code.
	 */
	try_wait_for_completion(&kgdb.stop_event);
	smp_wmb();
	complete(&kgdb.resume_event);
	if (sync_watch) {
		if (!wait_for_completion_timeout(&kgdb.resumed_event, 2 * HZ)) {
			printk(KERN_ERR
			       "kgdbstub: target did not publish watchpoint resume\n");
			hwwp_disable_cpus();
			kgdbstub_request_interrupt();
		} else if (READ_ONCE(kgdb.stopped)) {
			/* It hit again before fan-out; keep every other CPU disabled. */
			hwwp_disable_cpus();
		} else {
			ret = hwwp_sync_cpus();
			if (ret) {
				printk(KERN_ERR
				       "kgdbstub: failed to arm watchpoints on all CPUs\n");
				hwwp_disable_cpus();
				kgdbstub_request_interrupt();
			} else
				selftest_release_watch_workers();
		}
	}
	return CMD_WAIT_STOP;
}

static void handle_breakpoint(const char *pkt)
{
	const char *p = pkt + 2;
	unsigned long addr, kind;
	int insert = pkt[0] == 'Z';
	int type = pkt[1] - '0';
	int ret;

	if (pkt[1] < '0' || pkt[1] > '4' || *p++ != ',' ||
	    parse_hex(&p, &addr) || *p++ != ',' || parse_hex(&p, &kind) || *p) {
		rsp_reply("E01");
		return;
	}
	(void)kind;

	if (type == 0 || type == 1)
		ret = insert ? bp_set(addr) : bp_remove(addr);
	else
		ret = insert ? hwwp_add(addr, type == 2 ? 1 : type == 3 ? 2 : 3) :
			hwwp_remove(addr, type == 2 ? 1 : type == 3 ? 2 : 3);
	if (!insert && ret == -ENOENT)
		ret = 0;
	if (ret == -ENOSPC)
		rsp_reply("E1C");
	else if (ret == -EBUSY)
		rsp_reply("E10");
	else if (ret == -EOPNOTSUPP)
		rsp_reply("E5F");
	else
		rsp_reply(ret ? "E01" : "OK");
}

static void claim_cleanup_resume(void)
{
	if (!READ_ONCE(kgdb.stopped))
		return;
	if (atomic_cmpxchg(&kgdb.resume_owner, KGDB_RESUME_WAITING,
			   KGDB_RESUME_GDB) != KGDB_RESUME_WAITING)
		return;
	kgdb.resume_step = 0;
	kgdb.resume_step_report = 0;
	kgdb.resume_step_rearm_watch = 0;
	kgdb.resume_rearm_bp = 0;
	kgdb.resume_rearm_watch = 0;
	smp_wmb();
	complete(&kgdb.resume_event);
}

static void detach_target(void)
{
	unsigned long deadline;

	if (READ_ONCE(kgdb.stopped)) {
		claim_cleanup_resume();
		/* Do not let the next client inherit the previous client's frame. */
		deadline = jiffies + 2 * HZ;
		while (READ_ONCE(kgdb.stopped) && time_before(jiffies, deadline))
			msleep(1);
		if (READ_ONCE(kgdb.stopped))
			printk(KERN_ERR
			       "kgdbstub: target did not resume during detach\n");
	}
	cancel_step();
	kgdb.resume_step = 0;
	kgdb.resume_step_report = 0;
	kgdb.resume_step_rearm_watch = 0;
	kgdb.resume_rearm_bp = 0;
	kgdb.resume_rearm_watch = 0;
	bp_remove_all();
	hwwp_clear_all();
	while (try_wait_for_completion(&kgdb.stop_event))
		;
}

static void handle_qxfer_features(const char *packet)
{
	static const char prefix[] = "qXfer:features:read:target.xml:";
	const char *p = packet + sizeof(prefix) - 1;
	unsigned long offset, requested, available, count;
	size_t xml_len = strlen(target_xml);

	if (strncmp(packet, prefix, sizeof(prefix) - 1) ||
	    parse_hex(&p, &offset) || *p++ != ',' ||
	    parse_hex(&p, &requested) || *p) {
		rsp_reply("E01");
		return;
	}
	if (offset >= xml_len) {
		rsp_reply("l");
		return;
	}
	available = xml_len - offset;
	count = requested < available ? requested : available;
	if (count > RSP_BUFSZ - 2)
		count = RSP_BUFSZ - 2;
	txbuf[0] = count == available ? 'l' : 'm';
	memcpy(txbuf + 1, target_xml + offset, count);
	rsp_send(txbuf, count + 1);
}

static int gdb_command_loop(void)
{
	int len, action;

	while (!kthread_should_stop()) {
		len = rsp_recv(rxbuf, RSP_BUFSZ - 1);
		if (len < 0)
			return CMD_DISCONNECT;
		rxbuf[len] = '\0';

		switch (rxbuf[0]) {
		case '?': handle_stop_reason(); break;
		case 'g': handle_read_regs(); break;
		case 'G': handle_write_regs(rxbuf + 1); break;
		case 'p': handle_read_reg(rxbuf + 1); break;
		case 'P': handle_write_reg(rxbuf + 1); break;
		case 'm': handle_read_mem(rxbuf + 1); break;
		case 'M': handle_write_mem(rxbuf + 1); break;
		case 'c':
			action = handle_resume(rxbuf + 1, 0);
			if (action != CMD_KEEP_GOING)
				return action;
			break;
		case 's':
			action = handle_resume(rxbuf + 1, 1);
			if (action != CMD_KEEP_GOING)
				return action;
			break;
		case 'Z': case 'z': handle_breakpoint(rxbuf); break;
		case 'k':
			return CMD_DISCONNECT;
		case 'D':
			rsp_reply("OK");
			return CMD_DISCONNECT;
		case 'H': case 'T': rsp_reply("OK"); break;
		case '!': rsp_reply(""); break;
		case 'v':
			if (!strcmp(rxbuf, "vCont?"))
				rsp_reply("vCont;c;C;s;S");
			else if (!strncmp(rxbuf, "vCont;c", 7) ||
				 !strncmp(rxbuf, "vCont;C", 7))
				return handle_resume("", 0);
			else if (!strncmp(rxbuf, "vCont;s", 7) ||
				 !strncmp(rxbuf, "vCont;S", 7)) {
				action = handle_resume("", 1);
				if (action != CMD_KEEP_GOING)
					return action;
			} else
				rsp_reply("");
			break;
		case 'q':
			if (!strncmp(rxbuf, "qSupported", 10))
				rsp_reply("PacketSize=fff;swbreak+;vContSupported+;"
					  "qXfer:features:read+");
			else if (!strncmp(rxbuf, "qXfer:features:read:target.xml:", 31))
				handle_qxfer_features(rxbuf);
			else if (!strcmp(rxbuf, "qC"))
				rsp_reply("QC1");
			else if (!strncmp(rxbuf, "qAttached", 9))
				rsp_reply("1");
			else if (!strcmp(rxbuf, "qfThreadInfo"))
				rsp_reply("m1");
			else if (!strcmp(rxbuf, "qsThreadInfo"))
				rsp_reply("l");
			else if (!strncmp(rxbuf, "qSymbol", 7))
				rsp_reply("OK");
			else
				rsp_reply("");
			break;
		default: rsp_reply(""); break;
		}
	}
	return CMD_DISCONNECT;
}

static int gdb_server_thread(void *data)
{
	struct sockaddr_in addr;
	struct socket *listener = NULL, *accepted, *dead;
	int ret, action, reuse = 1, started = 0;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(4, 2, 0)
	ret = sock_create_kern(&init_net, AF_INET, SOCK_STREAM, IPPROTO_TCP,
			       &listener);
#else
	ret = sock_create_kern(AF_INET, SOCK_STREAM, IPPROTO_TCP, &listener);
#endif
	if (ret < 0)
		goto out;
	ret = kernel_setsockopt(listener, SOL_SOCKET, SO_REUSEADDR,
				(char *)&reuse, sizeof(reuse));
	if (ret < 0)
		goto out_listen;
	mutex_lock(&socket_lock);
	if (kgdb.shutting_down) {
		mutex_unlock(&socket_lock);
		ret = -ESHUTDOWN;
		goto out_listen;
	}
	listen_sock = listener;
	mutex_unlock(&socket_lock);
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons(port);
	ret = kernel_bind(listener, (struct sockaddr *)&addr, sizeof(addr));
	if (ret < 0)
		goto out_listen;
	ret = kernel_listen(listener, 1);
	if (ret < 0)
		goto out_listen;

	server_start_result = 0;
	started = 1;
	complete(&server_start_event);
	printk(KERN_INFO "kgdbstub: listening on TCP/%d\n", port);
	while (!kthread_should_stop()) {
		accepted = NULL;
		ret = kernel_accept(listener, &accepted, 0);
		if (ret < 0) {
			if (kthread_should_stop())
				break;
			if (ret == -EAGAIN || ret == -ERESTARTSYS ||
			    ret == -EINTR || ret == -ECONNABORTED)
				continue;
			break;
		}
		mutex_lock(&socket_lock);
		if (kgdb.shutting_down) {
			mutex_unlock(&socket_lock);
			sock_release(accepted);
			break;
		}
		client_sock = accepted;
		mutex_unlock(&socket_lock);
		{
			struct timeval tv;
			tv.tv_sec = 30;
			tv.tv_usec = 0;
			kernel_setsockopt(accepted, SOL_SOCKET, SO_RCVTIMEO,
					  (char *)&tv, sizeof(tv));
		}

		printk(KERN_INFO "kgdbstub: GDB connected\n");
		if (kgdb.stopped)
			try_wait_for_completion(&kgdb.stop_event);
		action = gdb_command_loop();
		while (action == CMD_WAIT_STOP && !kthread_should_stop()) {
			char interrupt;

			if (!wait_for_completion_timeout(&kgdb.stop_event,
						 HZ / 10 ?: 1)) {
				flush_deferred_insns();
				ret = socket_try_recv_byte(&interrupt);
				if (ret == 1) {
					if (interrupt == 3)
						kgdbstub_request_interrupt();
					continue;
				} else if (ret != -EAGAIN && ret != -EWOULDBLOCK) {
					break;
				}
				continue;
			}
			if (kthread_should_stop())
				break;
			if (!kgdb.stopped)
				continue;
			if (handle_stop_reason())
				break;
			action = gdb_command_loop();
		}
		detach_target();
		mutex_lock(&socket_lock);
		dead = client_sock;
		client_sock = NULL;
		mutex_unlock(&socket_lock);
		if (dead)
			sock_release(dead);
		printk(KERN_INFO "kgdbstub: GDB disconnected\n");
	}
	ret = 0;

out_listen:
	mutex_lock(&socket_lock);
	if (listen_sock == listener)
		listen_sock = NULL;
	dead = listener;
	mutex_unlock(&socket_lock);
	if (dead)
		sock_release(dead);
out:
	if (!started) {
		server_start_result = ret;
		complete(&server_start_event);
	}
	if (ret < 0)
		printk(KERN_ERR "kgdbstub: server failed: %d\n", ret);
	/* Keep the task_struct valid until gdb_server_stop() joins this kthread. */
	while (!kthread_should_stop()) {
		set_current_state(TASK_INTERRUPTIBLE);
		schedule_timeout(HZ / 10 ?: 1);
	}
	__set_current_state(TASK_RUNNING);
	return ret;
}

int gdb_server_start(int p)
{
	port = p;
	rxbuf = kmalloc(RSP_BUFSZ, GFP_KERNEL);
	txbuf = kmalloc(RSP_BUFSZ, GFP_KERNEL);
	if (!rxbuf || !txbuf) {
		kfree(rxbuf);
		kfree(txbuf);
		rxbuf = txbuf = NULL;
		return -ENOMEM;
	}
	init_completion(&server_start_event);
	server_start_result = -EINPROGRESS;
	server_thread = kthread_run(gdb_server_thread, NULL, "kgdbstub");
	if (IS_ERR(server_thread)) {
		int ret = PTR_ERR(server_thread);
		server_thread = NULL;
		kfree(rxbuf);
		kfree(txbuf);
		rxbuf = txbuf = NULL;
		return ret;
	}
	if (!wait_for_completion_timeout(&server_start_event, 5 * HZ))
		server_start_result = -ETIMEDOUT;
	if (server_start_result) {
		int ret = server_start_result;

		kthread_stop(server_thread);
		server_thread = NULL;
		kfree(rxbuf);
		kfree(txbuf);
		rxbuf = txbuf = NULL;
		return ret;
	}
	return 0;
}

void gdb_server_stop(void)
{
	kgdb.shutting_down = 1;
	mutex_lock(&socket_lock);
	if (listen_sock)
		kernel_sock_shutdown(listen_sock, SHUT_RDWR);
	if (client_sock)
		kernel_sock_shutdown(client_sock, SHUT_RDWR);
	mutex_unlock(&socket_lock);
	claim_cleanup_resume();
	complete(&kgdb.stop_event);
	if (server_thread) {
		kthread_stop(server_thread);
		server_thread = NULL;
	}
	while (READ_ONCE(kgdb.stopped))
		msleep(1);
	while (kgdb.step_emulated)
		msleep(1);
	cancel_step();
	kgdb.resume_step = 0;
	kgdb.resume_step_report = 0;
	kgdb.resume_step_rearm_watch = 0;
	kgdb.resume_rearm_bp = 0;
	kgdb.resume_rearm_watch = 0;
	bp_remove_all();
	hwwp_clear_all();
	kfree(rxbuf);
	kfree(txbuf);
	rxbuf = txbuf = NULL;
}

static int __init kgdbstub_init(void)
{
	int ret;

	if (port <= 0 || port > 65535)
		return -EINVAL;
	ret = target_validate();
	if (ret)
		return ret;
	memset(&kgdb, 0, sizeof(kgdb));
	init_completion(&kgdb.stop_event);
	init_completion(&kgdb.resume_event);
	init_completion(&kgdb.resumed_event);
	atomic_set(&kgdb.resume_owner, KGDB_RESUME_IDLE);
	kgdb.signal = 5;
	ret = stop_timeout_init();
	if (ret)
		return ret;
	ret = bp_init();
	if (ret)
		goto out_timeout;
	ret = trap_hook_init();
	if (ret)
		goto out_bp;
	ret = trace_init();
	if (ret)
		goto out_hook;
	ret = selftest_start();
	if (ret)
		goto out_trace;
	ret = gdb_server_start(port);
	if (ret)
		goto out_selftest;
	printk(KERN_INFO "kgdbstub: loaded (port=%d)\n", port);
	return 0;

out_selftest:
	selftest_stop();
out_trace:
	trace_cleanup();
out_hook:
	trap_hook_cleanup();
out_bp:
	bp_cleanup();
out_timeout:
	stop_timeout_cleanup();
	return ret;
}

static void __exit kgdbstub_exit(void)
{
	/* Restore the private trace BREAK while its vector is still live. */
	if (trace_cleanup())
		printk(KERN_CRIT
		       "kgdbstub: BREAK instruction remains in kernel text"
		       " (trace restore failed)\n");
	gdb_server_stop();
	selftest_stop();
	synchronize_sched();
	trap_hook_cleanup();
	synchronize_sched();
	bp_cleanup();
	stop_timeout_cleanup();
	printk(KERN_INFO "kgdbstub: unloaded\n");
}

module_init(kgdbstub_init);
module_exit(kgdbstub_exit);
