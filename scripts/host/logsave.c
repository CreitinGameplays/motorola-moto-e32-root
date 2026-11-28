/* logsave - the /init of the 7.1 flash-test initramfs.
 *
 * Boot plan (see docs/23-7.1-flash-bringup.md): the 7.1 kernel is packed
 * into a self-signed AVB boot image, flashed to boot_b with one-attempt
 * slot arming, and the proven boot_a rescue image stands by. If the
 * kernel reaches userspace, this program:
 *
 *   1. waits a few seconds for late initcalls/workqueues (if boot is
 *      going to hang, that is where it hangs),
 *   2. dumps the WHOLE kernel ring into the sysdumpdb partition at a
 *      1 MiB offset (plus a backup copy at 2 MiB) with a magic header,
 *      so the log survives any recovery - including a cold power hold,
 *   3. reboots: the bootloader sees slot b's tries exhausted and boots
 *      the boot_a rescue, which restores the stock boot_b -> Android.
 *
 * Every step is echoed to /dev/kmsg, so the same text also lands in the
 * pstore console ring (0xfff80000) for warm-reboot recoveries. The
 * on-panel status grid (include/linux/diag_stage.h in the 7.1 fork)
 * lights slot 0 when init execs and blinks slot 7 while the scheduler
 * lives, so the panel alone shows how far boot got even if init never
 * runs.
 *
 * Once the kernel's musb + g_serial gadget bind, the whole ring is also
 * dumped to /dev/ttyGS0 (a CDC-ACM port on the PC) and the initramfs'
 * static busybox gets an interactive shell on the same line - the 7.1
 * test boot has no adb, so that shell is the only live debug console.
 *
 * The sysdumpdb node is located by parsing the GPT of /dev/sda (the
 * initramfs devtmpfs has no /dev/block/by-name - those symlinks come
 * from Android's init, which is not running here).
 *
 * Build (static aarch64):
 *   aarch64-linux-gnu-gcc -static -Os -Wall -o init logsave.c
 *   (via scripts/host/build_71_logramfs.sh)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <signal.h>
#include <termios.h>
#include <sys/socket.h>
#include <sys/un.h>

#ifndef BLKSSZGET
#define BLKSSZGET _IO(0x12, 104)
#endif

#define LOG_OFF1	0x100000UL	/* primary copy, 1 MiB in */
#define LOG_OFF2	0x200000UL	/* backup copy, 2 MiB in */
#define LOG_OFF3	0x800000UL	/* merged DTB capture, 8 MiB in */
#define DTB_MAGIC	"H71DTB01"
#define DTB_MAX		0x100000UL	/* 1 MiB cap, the DTB is ~200 KB */
/* Hybrid mode only: append-only PID 1 heartbeat log at 9 MiB (the DTB
 * capture ends at 9 MiB).  The ring blob above is overwritten on every
 * save, so only the LAST PID 1 state survives there; this region keeps
 * the sequence leading up to a silent userspace death. */
#define PID1_LOG_OFF	0x900000UL
#define PID1_REC_MAGIC	"H71P1H01"
#define PID1_REC_SIZE	512
#define WAIT_SECONDS	30
/*
 * In hybrid mode this init runs before the stock first-stage init, which
 * mounts sysfs at /sys and treats EBUSY there as a FATAL error ("Init
 * encountered errors starting first stage, aborting" -> SIGABRT on
 * PID 1, kernel panic, PMIC reset, lost RTC).  Keep our own sysfs at
 * /sys2 and leave /sys an empty directory, which is exactly what the
 * stock init expects.
 */
#ifdef H71_HYBRID
#define SYSFS_ROOT	"/sys2"
#else
#define SYSFS_ROOT	"/sys"
#endif
/* Interval between continuous ring/PID1 saves in the forked saver.  The
 * default (1 s) can miss a userspace death that happens right after the
 * hybrid handover; the diagnostic build lowers it with -DH71_SAVER_US. */
#ifndef H71_SAVER_US
#define H71_SAVER_US	1000000
#endif
/* heartbeat ticks per ring-blob save: always ~1 Hz (min 1 tick) */
#ifndef H71_RING_EVERY
#define H71_RING_EVERY	(H71_SAVER_US >= 1000000 ? 1 : 1000000 / H71_SAVER_US)
#endif

static const char magic[8] = "H71LOG01";

/* USB serial (g_serial gadget): once the musb UDC binds, the PC gets a
 * CDC-ACM port and the whole ring goes over the wire - the panel
 * becomes the backup channel.  Opened lazily: the gadget may bind
 * seconds after /init starts. */
static int ser_fd = -1;
static char *ring_copy;		/* kept copy of the kernel ring */
static int ring_len;
static int ring_save_errno;	/* errno of the last failed flash save */
static int ring_save_phase;	/* 1 pwrite copy1, 2 pwrite copy2, 3 fsync */
static int ring_last_len;	/* size of the last ring actually saved */
static volatile sig_atomic_t save_phase;
static unsigned long irq_last;	/* previous /proc/interrupts sum */

/* SIGALRM just interrupts the blocked write/fsync (EINTR): the second
 * block write to the UFS device wedges the queue (tests 46/47: first
 * save fine, then a hang), and the saver child must survive that to
 * keep reporting - see docs/23-7.1-flash-bringup.md */
static void save_alarm_handler(int sig)
{
	(void)sig;
}

static void kmsg(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int n, fd;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	buf[n++] = '\n';

	fd = open("/dev/kmsg", O_WRONLY);
	if (fd >= 0) {
		write(fd, buf, n);
		close(fd);
	}
	fd = open("/dev/console", O_WRONLY);
	if (fd >= 0) {
		write(fd, buf, n);
		close(fd);
	}
}

static void serial_try(void)
{
	int fd;

	if (ser_fd >= 0)
		return;
	fd = open("/dev/ttyGS0", O_WRONLY | O_NONBLOCK | O_NOCTTY);
	if (fd < 0)
		return;
	ser_fd = fd;
	kmsg("<6>H71-INIT: ttyGS0 open - USB serial live");
	if (ring_copy && ring_len > 0) {
		if (write(ser_fd, "\r\n=== H71 full kernel ring ===\r\n", 31) < 0)
			;
		if (write(ser_fd, ring_copy, ring_len) < 0)
			;
		if (write(ser_fd, "\r\n=== H71 end of ring ===\r\n", 27) < 0)
			;
	}
}

static void serial_printf(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int n;

	if (ser_fd < 0)
		return;
	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
	va_end(ap);
	if (n > 0)
		(void)write(ser_fd, buf, (size_t)n);
}

/*
 * Interactive debug console on the USB serial line: g_serial gives the
 * PC a CDC-ACM port, and busybox (static, in the initramfs) gives us a
 * shell on it.  The 7.1 kernel has no usable reset path and no adb, so
 * this is the only way to poke at a live test boot (mount things, cat
 * /proc/device-tree, read /sys/firmware, poke registers with devmem...).
 * Started lazily: the gadget may bind after /init.
 */
static int shell_started;

/* Called from the late shell after chroot into the final Android root.
 * init's `on late-fs` action exec_start()s wait_for_keymaster, which blocks
 * forever because the vendor keymaster HAL needs Trusty.  Bind-mount a
 * no-op shell script over it so the exec returns 0 and boot continues.
 * The mount lives in init's namespace (shared with us), and only touches a
 * tmpfs-backed bind mount - neither /system nor /vendor is modified. */
static void h71_bypass_keymaster_wait(void)
{
	int fd;
	static const char noop[] = "#!/system/bin/sh\nexit 0\n";

	fd = open("/metadata/h71_noop.sh", O_WRONLY | O_CREAT | O_TRUNC, 0755);
	if (fd >= 0) {
		if (write(fd, noop, sizeof(noop) - 1) != (ssize_t)(sizeof(noop) - 1))
			kmsg("<3>H71-INIT: noop script write failed (%d)", errno);
		close(fd);
	}
	if (mount("/metadata/h71_noop.sh", "/system/bin/wait_for_keymaster",
		  NULL, MS_BIND, NULL) == 0)
		kmsg("<6>H71-INIT: wait_for_keymaster bypassed");
	else
		kmsg("<3>H71-INIT: keymaster bypass mount failed (%d)", errno);
}

/* Kill the hwservicemanager process that floods init with keymaster
 * interface_start requests after the keymaster-wait bypass. */
static void h71_kill_hwservicemanager(void)
{
	int attempt;

	/* /proc/PID/comm is capped at 15 chars: "hwservicemanag". */
	for (attempt = 0; attempt < 10; attempt++) {
		DIR *d = opendir("/proc");
		struct dirent *de;
		char path[64], comm[64];
		int fd, n, pid, done = 0;

		if (!d)
			return;
		while ((de = readdir(d))) {
			if (de->d_name[0] < '0' || de->d_name[0] > '9')
				continue;
			snprintf(path, sizeof(path), "/proc/%s/comm",
				 de->d_name);
			fd = open(path, O_RDONLY);
			if (fd < 0)
				continue;
			n = read(fd, comm, sizeof(comm) - 1);
			close(fd);
			if (n <= 0)
				continue;
			comm[n] = '\0';
			if (strstr(comm, "hwservicemanag")) {
				pid = atoi(de->d_name);
				if (pid > 1 && kill(pid, SIGKILL) == 0) {
					kmsg("<6>H71-INIT: killed "
					     "hwservicemanager %d", pid);
					done = 1;
					break;
				}
			}
		}
		closedir(d);
		if (done)
			return;
		usleep(500000);
	}
	kmsg("<3>H71-INIT: hwservicemanager not found");
}

/* Host adb public key (~/.android/adbkey.pub).  adbd on the 7.1 port has
 * no /data (dm-default-key needs Trusty), so without this the host would
 * sit at "unauthorized" with no UI to tap Allow.  Public key only. */
#define H71_ADB_PUBKEY \
	"QAAAAEuEnSid2nobaJx/98JzRQsYqj5Cego+i9o2KyysDERzQFJH28hDbz1b7521FkA" \
	"24zZdiJMAFILTv0zrTsOo+DZwAnZTrbgBoCqwD9jxFmiiF1JoYc71cEndb173Ply+J8W" \
	"74DliTiRBy1rtlv1rdB3aZexmvaIT4HXrBzBOtawXVKdF+CLwftZv/R/oUih6tkpnA92D" \
	"qWamB9WuZ5L2+L/QpvwShY8YywjKWqV6Kyc/3VL3YoSM7+4cDFA3+S7idz3YxBF1L7Fwj" \
	"KP9gQ0YEpXoBPKk4Fa2OrnmDon+8Tz4GbT/b8Hv47jXLV3AedqsGs0swqnoaWwq3cp9b" \
	"rqFI/ZQpBXIcvlus6VTuseKlzDJ/73W4a2wXXZgRDF3atLNb0S01vMrLoeSMsQPGXWbVv" \
	"b573AhQYRcTBW4teJl3mudgkV2JvX4Uu+SMOf37PjkIUFmG98X2wZXoZ5dr6vk4uWvA1" \
	"rVLINlpksBirfWp3nwoVJEp1DN1u//JlXhr8zqK0EzQhoIj/ZlIJBRYHgtG5s/vjU+WH" \
	"sDLWUXe0kLRFNmGgurBLDvdbU/aBNIumoe+AzOhobVmSKg+7t7vWXfb0LMbIRpKvhu+zl" \
	"DE3ztm0s0bTHKa27fnuWwQYFBgi2CvR1Jgh++14ELdh9e5wZ4jqSQOK26XyDa8nGDk1s" \
	"qLmpYRH+VEgEAAQA= Creitin@DESKTOP-2US921D"

/* Diagnostics from helper children go to sysdumpdb +7 MiB: unlike
 * /dev/kmsg they are not subject to printk ratelimiting. */
static int h71_diag_fd = -1;

/* Run a program with its stdout/stderr on the diag sink; returns the
 * exit status or -1. */
static int h71_run(char *const argv[])
{
	pid_t pid;
	int st;

	if (h71_diag_fd >= 0) {
		char h[160];
		int m = snprintf(h, sizeof(h), "\n=== H71 diag: %s ===\n",
				 argv[0]);

		if (write(h71_diag_fd, h, m) != m)
			kmsg("<3>H71-INIT: diag header write failed (%d)",
			     errno);
	}
	pid = fork();
	if (pid == 0) {
		int fd = h71_diag_fd >= 0 ? h71_diag_fd :
			open("/dev/kmsg", O_WRONLY);

		if (fd >= 0) {
			dup2(fd, 1);
			dup2(fd, 2);
			if (fd > 2)
				close(fd);
		}
		execv(argv[0], argv);
		_exit(127);
	}
	if (pid < 0)
		return -1;
	if (waitpid(pid, &st, 0) < 0)
		return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Direct property set through init's socket.  toolbox setprop/start from
 * this kernel-labeled, chrooted helper always fails (rc=1); a raw
 * PROP_MSG_SETPROP reports the property service's exact reply. */
static int h71_setprop(const char *key, const char *value)
{
	struct {
		unsigned cmd;
		char name[32];
		char value[92];
	} msg;
	struct sockaddr_un addr;
	unsigned reply = 0xffffffff;
	ssize_t n;
	int fd;

	memset(&msg, 0, sizeof(msg));
	msg.cmd = 1;			/* PROP_MSG_SETPROP */
	strncpy(msg.name, key, sizeof(msg.name) - 1);
	strncpy(msg.value, value, sizeof(msg.value) - 1);

	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		kmsg("<3>H71-INIT: setprop %s: socket failed (%d)", key, errno);
		return -1;
	}
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, "/dev/socket/property_service",
		sizeof(addr.sun_path) - 1);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		kmsg("<3>H71-INIT: setprop %s: connect failed (%d)", key, errno);
		close(fd);
		return -1;
	}
	if (write(fd, &msg, sizeof(msg)) != (ssize_t)sizeof(msg)) {
		kmsg("<3>H71-INIT: setprop %s: write failed (%d)", key, errno);
		close(fd);
		return -1;
	}
	n = read(fd, &reply, sizeof(reply));
	close(fd);
	kmsg("<6>H71-INIT: setprop %s=%s reply=%u n=%zd", key, value,
	     reply, n);
	return n == (ssize_t)sizeof(reply) && reply == 0 ? 0 : -1;
}

static int h71_wait_path(const char *path, int ms)
{
	int i;

	for (i = 0; i < ms / 100; i++) {
		if (access(path, F_OK) == 0)
			return 0;
		usleep(100000);
	}
	return -1;
}

static void h71_udc_name(char *out, size_t n)
{
	DIR *d = opendir("/sys/class/udc");
	struct dirent *de;

	out[0] = '\0';
	if (d) {
		while ((de = readdir(d))) {
			if (de->d_name[0] == '.')
				continue;
			snprintf(out, n, "%s", de->d_name);
			break;
		}
		closedir(d);
	}
	if (!out[0])
		snprintf(out, n, "musb-hdrc.10.auto");
}

/* Seed the host adb key on a tmpfs at /data (the real /data never mounts
 * on 7.1, and adbd only reads /data/misc/adb/adb_keys). */
static void h71_seed_adb_key(void)
{
	int fd;

	if (access("/data/misc/adb", F_OK) != 0) {
		if (mount("tmpfs", "/data", "tmpfs", 0, "mode=0755") != 0 &&
		    errno != EBUSY) {
			kmsg("<3>H71-INIT: adb key: tmpfs /data failed (%d)",
			     errno);
			return;
		}
		mkdir("/data/misc", 0755);
		mkdir("/data/misc/adb", 0750);
	}
	fd = open("/data/misc/adb/adb_keys",
		  O_WRONLY | O_CREAT | O_TRUNC, 0640);
	if (fd < 0) {
		kmsg("<3>H71-INIT: adb key: open failed (%d)", errno);
		return;
	}
	if (write(fd, H71_ADB_PUBKEY "\n", sizeof(H71_ADB_PUBKEY)) !=
	    (ssize_t)sizeof(H71_ADB_PUBKEY))
		kmsg("<3>H71-INIT: adb key: short write (%d)", errno);
	close(fd);
	kmsg("<6>H71-INIT: adb key seeded");
}

/* Kernel ring -> ttyGS0 relay plus an interactive shell on the ACM
 * function added to the stock g1 gadget. */
static void h71_console_start(void)
{
	int fd = -1, kfd, i;
	pid_t pid;

	for (i = 0; i < 50; i++) {
		fd = open("/dev/ttyGS0", O_WRONLY | O_NONBLOCK | O_NOCTTY);
		if (fd >= 0)
			break;
		usleep(100000);
	}
	if (fd < 0) {
		kmsg("<3>H71-INIT: console: /dev/ttyGS0 never appeared (%d)",
		     errno);
		return;
	}
	close(fd);

	kfd = open("/dev/kmsg", O_RDONLY);
	fd = open("/dev/ttyGS0", O_WRONLY);
	if (kfd < 0 || fd < 0) {
		kmsg("<3>H71-INIT: console: relay open failed (%d)", errno);
		if (kfd >= 0)
			close(kfd);
		if (fd >= 0)
			close(fd);
		return;
	}
	pid = fork();
	if (pid == 0) {
		char b[4096];
		int n, w, r;

		for (;;) {
			n = read(kfd, b, sizeof(b));
			if (n <= 0) {
				usleep(10000);
				continue;
			}
			w = 0;
			while (w < n) {
				r = write(fd, b + w, n - w);
				if (r <= 0) {
					usleep(10000);
					continue;
				}
				w += r;
			}
		}
		_exit(0);
	}
	close(kfd);
	close(fd);
	if (pid > 0)
		kmsg("<6>H71-INIT: console: relay pid %d -> ttyGS0",
		     (int)pid);

	pid = fork();
	if (pid == 0) {
		int c;

		setsid();
		c = open("/dev/ttyGS0", O_RDWR);
		if (c >= 0) {
			ioctl(c, TIOCSCTTY, 0);
			dup2(c, 0);
			dup2(c, 1);
			dup2(c, 2);
			if (c > 2)
				close(c);
		}
		setenv("PATH", "/system/bin:/vendor/bin:/sbin:/bin", 1);
		execl("/system/bin/sh", "sh", "-i", (char *)NULL);
		_exit(127);
	}
	if (pid > 0)
		kmsg("<6>H71-INIT: console: shell pid %d", (int)pid);
}

/* Host USB: the vendor rc's "on init" creates /config/usb_gadget/g1 and
 * mounts FunctionFS "adb" at /dev/usb-ffs/adb on 7.1, but the property
 * trigger that binds it needs persist.vendor.sys.modem.diag (stored only
 * in /data/property, which never mounts) and sys.usb.controller (normally
 * set by the USB HAL, which does not run here).  So bind g1 ourselves:
 * ffs.adb for adbd plus an acm function for the console, with the real
 * UDC name. */
static void h71_host_adb_helper(void)
{
	pid_t pid = fork();
	char udc[64], script[1600];
	int rfd, n, ffs_ok;

	if (pid != 0)
		return;
	if (pid < 0) {
		kmsg("<3>H71-INIT: host-adb helper fork failed (%d)", errno);
		return;
	}
	/* Full, non-ratelimited command output at sysdumpdb +7 MiB.  Open
	 * before the chroot: stock init remounts /dev without /dev/sda58. */
	h71_diag_fd = open("/dev/sda58", O_WRONLY);
	if (h71_diag_fd >= 0)
		lseek(h71_diag_fd, 0x700000, SEEK_SET);
	else
		kmsg("<3>H71-INIT: diag partition open failed (%d)", errno);

	/* Second stage starts at ~9.6 s, wait_for_keymaster at ~11.2 s. */
	sleep(2);
	rfd = open("/proc/1/root", O_RDONLY | O_DIRECTORY);
	if (rfd < 0 || fchdir(rfd) != 0 || chroot(".") != 0) {
		kmsg("<3>H71-INIT: host-adb helper chroot failed (%d)", errno);
		_exit(0);
	}
	/* The initramfs has no PATH; without it toybox sh cannot find
	 * ln/cat/mkdir, which made the bind script exit 127. */
	setenv("PATH", "/system/bin:/vendor/bin:/sbin:/bin", 1);

	h71_bypass_keymaster_wait();
	h71_kill_hwservicemanager();

	h71_udc_name(udc, sizeof(udc));
	kmsg("<6>H71-INIT: host usb: udc=%s", udc);
	h71_setprop("sys.usb.controller", udc);
	h71_setprop("sys.usb.configfs", "1");

	/* Wait for the vendor rc to create g1/ffs.adb and mount functionfs. */
	if (h71_wait_path("/config/usb_gadget/g1/functions/ffs.adb", 10000))
		kmsg("<3>H71-INIT: host usb: g1/ffs.adb missing");
	if (access("/dev/usb-ffs/adb/ep0", F_OK) != 0) {
		mkdir("/dev/usb-ffs", 0755);
		mkdir("/dev/usb-ffs/adb", 0755);
		if (mount("adb", "/dev/usb-ffs/adb", "functionfs", 0, "") != 0 &&
		    errno != EBUSY)
			kmsg("<3>H71-INIT: host usb: functionfs mount failed (%d)",
			     errno);
		else
			kmsg("<6>H71-INIT: host usb: functionfs mounted");
	}

	/* Seed the key first, then let init start adbd via ctl.start. */
	h71_setprop("ctl.stop", "adbd");
	h71_seed_adb_key();
	h71_setprop("sys.usb.config", "adb");
	h71_setprop("ctl.start", "adbd");
	if (h71_wait_path("/dev/usb-ffs/adb/ep1", 10000)) {
		kmsg("<3>H71-INIT: host usb: no descriptors, retry adbd");
		h71_setprop("ctl.start", "adbd");
		h71_wait_path("/dev/usb-ffs/adb/ep1", 5000);
	}
	if (access("/dev/usb-ffs/adb/ep1", F_OK) != 0)
		kmsg("<3>H71-INIT: host usb: adbd wrote no descriptors");
	else
		kmsg("<6>H71-INIT: host usb: adbd descriptors ready");
	ffs_ok = access("/dev/usb-ffs/adb/ep1", F_OK) == 0;

	n = snprintf(script, sizeof(script),
		"cd /config/usb_gadget/g1 || exit 1; "
		"echo 0x18d1 > idVendor; "
		"echo 0x4EE8 > idProduct; "
		"echo 0x0404 > bcdDevice; "
		"echo 0 > bDeviceClass; "
		"rm -f configs/b.1/f1 configs/b.1/f2 configs/b.1/f3 "
		"configs/b.1/f4 configs/b.1/f5 configs/b.1/f6 "
		"configs/b.1/f7 configs/b.1/f8 configs/b.1/f9 "
		"configs/b.1/f10 configs/b.1/f11; "
		"mkdir functions/acm.h71 2>/dev/null; ");
	if (ffs_ok)
		n += snprintf(script + n, sizeof(script) - n,
			"ln -s /config/usb_gadget/g1/functions/ffs.adb "
			"configs/b.1/f1; ");
	n += snprintf(script + n, sizeof(script) - n,
		"ln -s /config/usb_gadget/g1/functions/acm.h71 "
		"configs/b.1/f2; "
		"if [ ! -e configs/b.1/f1 ] && [ ! -e configs/b.1/f2 ]; then "
		"echo H71-NO-FUNCS; exit 2; fi; "
		"echo %s > UDC; "
		"echo H71-UDC=$(cat UDC)", udc);
	{
		char *sh[] = { "/system/bin/sh", "sh", "-c", script, NULL };

		kmsg("<6>H71-INIT: host usb: binding g1 (%s)",
		     ffs_ok ? "adb+acm" : "acm only");
		n = h71_run(sh);
		kmsg("<6>H71-INIT: host usb: bind rc=%d", n);
	}

	/* Everything the bind script could not say through the ratelimited
	 * kmsg: service state, configfs links, UDC, FunctionFS endpoints. */
	{
		char *ds[] = { "/system/bin/sh", "sh", "-c",
			"echo ===H71-DIAG===; "
			"echo --udc--; cat /config/usb_gadget/g1/UDC; "
			"echo --b1--; ls -l /config/usb_gadget/g1/configs/b.1; "
			"echo --functions--; ls /config/usb_gadget/g1/functions; "
			"echo --ffs--; ls -l /dev/usb-ffs/adb; "
			"echo --adbd--; ps -A | grep adbd; "
			"echo --props--; getprop | grep -E 'usb|adbd'; "
			"echo --tty--; ls -l /dev/ttyGS*; "
			"echo ===END===", NULL };

		h71_run(ds);
	}

	h71_console_start();
	_exit(0);
}

/* Repair helper for a /data left with a truncated packages.xml by a failed
 * boot.  Forked before the handover to stock init; it enters the final
 * Android root through /proc/1/root once init has switched root, waits for
 * vold to mount /data, then removes the corrupt file so PackageManager can
 * rebuild it on the next Android boot.  No interaction / COM6 needed. */
static void fixpkg_try(void)
{
#ifdef H71_HYBRID
	pid_t pid = fork();
	if (pid == 0) {
		int rfd, i;
		sleep(6); /* let init finish SwitchRoot("/system") */
		rfd = open("/proc/1/root", O_RDONLY | O_DIRECTORY);
		if (rfd >= 0 && fchdir(rfd) == 0 && chroot(".") == 0) {
			for (i = 0; i < 300; i++) {
				if (access("/data/system/packages.xml", F_OK) == 0) {
					unlink("/data/system/packages.xml");
					unlink("/data/system/packages-backup.xml");
					kmsg("<6>H71-INIT: fixpkg: removed corrupt packages.xml");
					break;
				}
				sleep(1);
			}
			if (i == 300)
				kmsg("<3>H71-INIT: fixpkg: /data/system/packages.xml never appeared");
		}
		_exit(0);
	}
	if (pid > 0)
		kmsg("<6>H71-INIT: fixpkg helper pid %d", (int)pid);
#endif
}

static void shell_try(void)
{
	pid_t pid;
	int fd;

	if (shell_started || access("/bin/busybox", X_OK) != 0)
		return;
	fd = open("/dev/ttyGS0", O_RDWR | O_NOCTTY);
	if (fd < 0)
		return;
	shell_started = 1;
	pid = fork();
	if (pid == 0) {
		int c, rfd;

		setsid();
		c = open("/dev/ttyGS0", O_RDWR);
		if (c >= 0) {
			ioctl(c, TIOCSCTTY, 0);
			dup2(c, 0);
			dup2(c, 1);
			dup2(c, 2);
			if (c > 2)
				close(c);
		}
		/* Stock first-stage init pivots into /system a moment after the
		 * handover and frees the ramdisk, leaving this child in the old
		 * (empty) root.  Wait for that switch, then enter the Android
		 * root through /proc/1/root so the shell can run real Android
		 * binaries.  The tty fds are already open and survive chroot. */
		/* The ramdisk carries its own /system/bin/sh, so checking for it
		 * succeeds before the switch.  Polling /proc/1/root while init
		 * is moving mounts also deadlocked the boot (live16), so just
		 * wait past the known ~10.9 s SwitchRoot("/system") before
		 * touching the final root. */
		sleep(4);
		rfd = open("/proc/1/root", O_RDONLY | O_DIRECTORY);
		if (rfd >= 0 && fchdir(rfd) == 0 && chroot(".") == 0) {
			setenv("PATH", "/system/bin:/vendor/bin:/sbin:/bin", 1);
			/* ~12.4 s: well before init's ~13.4 s exec_start */
			h71_bypass_keymaster_wait();
			kmsg("<6>H71-INIT: late shell in Android root");
			execl("/system/bin/sh", "sh", "-i", (char *)NULL);
		}
		/* fallback: early ramdisk busybox shell */
		execl("/bin/busybox", "sh", "-i", (char *)NULL);
		_exit(127);
	}
	close(fd);
	if (pid > 0)
		kmsg("<6>H71-INIT: serial shell spawned (pid %d)", (int)pid);
}

/*
 * Feed the Unisoc FIQ watchdog (sprd,wdt-r2p0-fiq) while this boot is
 * alive.  The 4.14 daily driver arms it from hang_debug and feeds it
 * with per-CPU threads; the 7.1 port has neither, so if the bootloader
 * leaves the counter armed nobody would feed it here.  A kernel-side
 * early_initcall (arch/arm64/kernel/diag_wdt.c) prints the state it
 * found at kernel entry; logsave rewrites the original LOAD value every
 * few seconds - alive boots park forever, and a boot that hangs before
 * /init stops feeding, so the bite recovers the phone without a power
 * hold.
 *
 * Register map per 4.14 drivers/watchdog/sprd_wdt_fiq.c; the base is
 * the one of the vendor DTB's watchdog@644e0000 (the kernel-side
 * H71-WDT line cross-checks it at boot).
 */
#define WDT_BASE		0x644e0000UL
#define WDT_LOAD_LOW		0x0
#define WDT_LOAD_HIGH		0x4
#define WDT_CTRL		0x8
#define WDT_INT_CLR		0xc
#define WDT_INT_RAW		0x10
#define WDT_CNT_LOW		0x18
#define WDT_CNT_HIGH		0x1c
#define WDT_LOCK		0x20
#define WDT_LOCK_KEY		0xe551
#define WDT_LDBUSY_BIT		0x10u	/* INT_RAW: load busy */
#define WDT_INT_CLR_BIT		0x1u	/* INT_CLR: clear bark */
#define WDT_RST_CLR_BIT		0x8u	/* INT_CLR: clear bite */

static void wdt_pet(void);

static volatile unsigned int *wdt_regs;

static void wdt_init(void)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);

	if (fd < 0) {
		kmsg("<3>H71-INIT: /dev/mem open failed (%d), "
		     "watchdog not fed", errno);
		return;
	}
	wdt_regs = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED,
			fd, WDT_BASE & ~4095UL);
	close(fd);
	if (wdt_regs == MAP_FAILED) {
		kmsg("<3>H71-INIT: wdt mmap failed (%d)", errno);
		wdt_regs = NULL;
		return;
	}
	wdt_regs += (WDT_BASE & 4095) / 4;
	{
		/* print everything the LK side left behind - test 46's
		 * LOAD value is what the old pet fed back, and it made
		 * the watchdog near-infinite (no bite in 901 s) */
		unsigned int lo = wdt_regs[WDT_LOAD_LOW / 4];
		unsigned int hi = wdt_regs[WDT_LOAD_HIGH / 4];

		kmsg("<6>H71-INIT: wdt ctrl=%#x load=%#x cnt=%#x raw=%#x",
		     wdt_regs[WDT_CTRL / 4], (hi << 16) | lo,
		     wdt_regs[WDT_CNT_LOW / 4] |
			     (wdt_regs[WDT_CNT_HIGH / 4] << 16),
		     wdt_regs[WDT_INT_RAW / 4]);
	}
	wdt_pet();
}


/*
 * Pet: re-arm with a deterministic 30 s timeout (the same protocol the
 * 4.14 hang_debug feed threads use via start(): rewrite LOAD, wait for
 * the load to land, clear pending reset, re-enable counter+reset).
 * The LOAD value LK left behind is NOT reused: test 46 fed it back and
 * the board then survived 901 s frozen with no bite, so whatever was in
 * the register made the timeout near-infinite.  30 s with 1 s pets
 * gives a wide margin while alive and a fast automatic rescue when a
 * freeze stops the feeding (bite -> reset -> SPL slot a -> rescue ->
 * adb back, no power hold needed).
 */
#define WDT_FEED_SECONDS	30u
#define WDT_FEED_STEPS		(WDT_FEED_SECONDS * 32768u)
#define WDT_CTRL_RUN		0xeu	/* CNT_EN | NEW_VER_EN | RST_EN */

static void wdt_pet(void)
{
	unsigned busy = 0;

	if (!wdt_regs)
		return;
	wdt_regs[WDT_LOCK / 4] = WDT_LOCK_KEY;
	wdt_regs[WDT_LOAD_LOW / 4] = WDT_FEED_STEPS & 0xffffu;
	wdt_regs[WDT_LOAD_HIGH / 4] = WDT_FEED_STEPS >> 16;
	while ((wdt_regs[WDT_INT_RAW / 4] & WDT_LDBUSY_BIT) &&
	       busy++ < 1000)
		;
	/* no INT_CLR write: the vendor feed (start()) reloads LOAD and
	 * re-enables CTRL only - test 46 also wrote RST_CLR here and the
	 * board then never bit, so stick to the proven protocol */
	wdt_regs[WDT_CTRL / 4] = WDT_CTRL_RUN;
	wdt_regs[WDT_LOCK / 4] = 0;
}

/* seconds until the bite, for the park heartbeat */
static unsigned wdt_timeleft(void)
{
	unsigned int cnt;

	if (!wdt_regs)
		return 0;
	cnt = wdt_regs[WDT_CNT_LOW / 4] |
	      (wdt_regs[WDT_CNT_HIGH / 4] << 16);
	return cnt / 32768u;
}

/*
 * IRQ-storm detector: sum every numeric field of /proc/interrupts.
 * A level interrupt nobody handles (the LK-armed watchdog's bark, a
 * PMIC line with no irqchip driver) pins the CPU and freezes the boot
 * with no message at all - that is the current best theory for the
 * 7.1 park-screen freeze.  The sum over one 10 s tick tells us: a
 * storm is > 100k interrupts per tick, a quiet park is a few thousand.
 */
static unsigned long irq_sum(void)
{
	static char buf[32768];
	unsigned long sum = 0, v = 0;
	int i, n, fd;

	fd = open("/proc/interrupts", O_RDONLY);
	if (fd < 0)
		return 0;
	n = (int)read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';
	for (i = 0; i < n; i++) {
		if (buf[i] >= '0' && buf[i] <= '9') {
			v = 0;
			while (i < n && buf[i] >= '0' && buf[i] <= '9') {
				v = v * 10 + (unsigned)(buf[i] - '0');
				i++;
			}
			sum += v;
		}
	}
	return sum;
}

/*
 * Collect the whole kernel ring and write it to sysdumpdb (+1 MiB and
 * +2 MiB).  Called once after the wait and then again on every park
 * tick: the re-saves mean the copy on flash holds the LAST state of the
 * ring, so whatever the kernel printed right before a freeze (or the
 * watchdog's bark, or an IRQ-storm message) is on flash even though the
 * phone later reset.
 */
/*
 * Hybrid mode only: Android's init writes its log to logd, *not* to the
 * kernel ring, so the ring alone does not tell us how far the userspace
 * got.  This snapshots what PID 1 (the stock init that replaced us) is
 * doing right now: the syscall it is in, the wait channel and the
 * kernel stack.
 */
#ifdef H71_HYBRID
static char pid1_diag[4096];

/* seconds since boot, from /proc/uptime */
static long uptime_secs(void)
{
	char buf[64];
	int fd, r;
	long v = 0;

	fd = open("/proc/uptime", O_RDONLY);
	if (fd < 0)
		return 0;
	r = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (r <= 0)
		return 0;
	buf[r] = 0;
	v = strtol(buf, NULL, 10);
	return v;
}

static void collect_pid1_state(void)
{
	static const char * const files[] = { "syscall", "wchan", "stack", "stat" };
	unsigned int i;
	int n = 0;

	n += snprintf(pid1_diag + n, sizeof(pid1_diag) - n,
		      "--- H71-PID1 (t=%lds) ---\n", (long)uptime_secs());

	for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		char path[64];
		char buf[1024];
		int fd, r;

		snprintf(path, sizeof(path), "/proc/1/%s", files[i]);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		r = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (r <= 0)
			continue;
		buf[r] = 0;
		n += snprintf(pid1_diag + n, sizeof(pid1_diag) - n,
			      "[%s]\n%s\n", files[i], buf);
		if (n >= (int)sizeof(pid1_diag) - 512)
			break;
	}
}

/* --- append-only PID 1 heartbeat log (sysdumpdb + 9 MiB) --------------- */

static void be32(unsigned char *p, uint32_t v)
{
	p[0] = (v >> 24) & 0xff;
	p[1] = (v >> 16) & 0xff;
	p[2] = (v >> 8) & 0xff;
	p[3] = v & 0xff;
}

static long uptime_ms(void)
{
	char buf[64];
	int fd, r;
	long s, cs = 0;
	char *dot;

	fd = open("/proc/uptime", O_RDONLY);
	if (fd < 0)
		return 0;
	r = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (r <= 0)
		return 0;
	buf[r] = 0;
	s = strtol(buf, NULL, 10);
	dot = strchr(buf, '.');
	if (dot)
		cs = strtol(dot + 1, NULL, 10);
	return s * 1000 + cs * 10;
}

/* read a /proc file, strip the trailing newline, leave "-" if empty */
static void read_trim(const char *path, char *out, int len)
{
	int fd, r = 0, i;

	if (len < 2)
		return;
	fd = open(path, O_RDONLY);
	if (fd >= 0) {
		r = read(fd, out, len - 1);
		close(fd);
	}
	if (r <= 0) {
		out[0] = '-';
		out[1] = 0;
		return;
	}
	out[r] = 0;
	for (i = 0; i < r; i++)
		if (out[i] == '\n' || out[i] == '\r' || out[i] == '\t')
			out[i] = ' ';
	for (i = r - 1; i >= 0 && out[i] == ' '; i--)
		out[i] = 0;
	if (!out[0]) {
		out[0] = '-';
		out[1] = 0;
	}
}

/*
 * Append one compact heartbeat record: monotonic time, PID 1 state char,
 * comm, the syscall it is in and its wait channel.  Records wrap inside
 * the free 9..10 MiB region (256 records, ~2 min at 2 Hz), so the last
 * record on flash is the closest we get to the moment the phone died.
 * pwrite() is used (not the saver's cached offset) so nothing in this
 * path depends on the ring blob's size.
 */
static void append_pid1_state(int logfd)
{
	unsigned char rec[PID1_REC_SIZE];
	char stat[256], sysc[64], wch[64], comm[32], text[460];
	static off_t part_size;
	static unsigned long seq;
	long ms;
	uint64_t slots, off;
	int n, st = '?';

	if (logfd < 0)
		return;
	ms = uptime_ms();
	read_trim("/proc/1/stat", stat, sizeof(stat));
	{
		char *p = strrchr(stat, ')');
		if (p && p[1] == ' ' && p[2])
			st = p[2];
	}
	read_trim("/proc/1/syscall", sysc, sizeof(sysc));
	read_trim("/proc/1/wchan", wch, sizeof(wch));
	read_trim("/proc/1/comm", comm, sizeof(comm));

	n = snprintf(text, sizeof(text),
		     "t=%ld.%03ld st=%c comm=%s sysc=%s wchan=%s",
		     ms / 1000, ms % 1000, st, comm, sysc, wch);
	if (n < 0)
		return;
	if (n > (int)sizeof(text) - 1)
		n = sizeof(text) - 1;
	if (n > PID1_REC_SIZE - 20)
		n = PID1_REC_SIZE - 20;

	if (!part_size)
		part_size = lseek(logfd, 0, SEEK_END);
	if (part_size <= (off_t)PID1_LOG_OFF)
		return;
	slots = ((uint64_t)part_size - PID1_LOG_OFF) / PID1_REC_SIZE;
	if (!slots)
		return;
	off = PID1_LOG_OFF + (uint64_t)(seq % slots) * PID1_REC_SIZE;

	memset(rec, 0, sizeof(rec));
	memcpy(rec, PID1_REC_MAGIC, 8);
	be32(rec + 8, (uint32_t)seq);
	be32(rec + 12, (uint32_t)ms);
	be32(rec + 16, (uint32_t)n);
	memcpy(rec + 20, text, n);
	(void)pwrite(logfd, rec, sizeof(rec), (off_t)off);
	seq++;
}
#endif

static int save_ring(int logfd, int verbose)
{
	unsigned char hdr[16];
	unsigned char *blob;
	char *buf = NULL;
	size_t total;
	int len = 0, size, n, ok = 0;
#ifdef H71_HYBRID
	int diag_len = 0;
#endif

	ring_save_errno = 0;
	size = klogctl(10 /* size of the ring */, NULL, 0);
	if (size > 0)
		buf = malloc(size + 1);
	if (buf) {
		n = klogctl(3 /* read all */, buf, size);
		if (n > 0) {
			len = n;
			if (verbose)
				kmsg("<6>H71-INIT: ring is %d bytes", len);
			if (!ring_copy) {
				ring_copy = buf;
				ring_len = len;
				buf = NULL;	/* kept for the serial dump */
			}
		} else {
			free(buf);
			buf = NULL;
		}
	} else if (verbose) {
		kmsg("<3>H71-INIT: ring read failed (%d)", errno);
	}
	/* write the FRESHEST read: the kept first snapshot is only a
	 * fallback for the serial dump (test 54's live shell showed
	 * every flash copy stuck at the boot snapshot - the old code
	 * rewrote ring_copy forever) */
	if (!buf) {
		buf = ring_copy;
		len = ring_len;
	}
	if (!buf) {
		ring_save_errno = errno ? errno : EIO;
		return 0;
	}

	/* one sector-aligned write per copy: the header (16 B) and the
	 * ring together, zero-padded to a 4096 multiple - valid on 512-
	 * and 4096-byte disks alike (LOG_OFF1/2 are 1/2 MiB, aligned) */
	total = ((size_t)len + sizeof(hdr) + 4095) & ~(size_t)4095;
#ifdef H71_HYBRID
	/* append the PID 1 state: it says what the userspace is doing,
	 * which the kernel ring does not (Android's init logs to logd) */
	collect_pid1_state();
	diag_len = (int)strlen(pid1_diag);
	total = ((size_t)(len + diag_len) + sizeof(hdr) + 4095) & ~(size_t)4095;
#endif
	blob = calloc(1, total);
	if (!blob) {
		if (verbose)
			kmsg("<3>H71-INIT: blob alloc failed");
		if (buf != ring_copy)
			free(buf);
		return 0;
	}
	memcpy(hdr, magic, 8);
	hdr[8] = (len >> 24) & 0xff;
	hdr[9] = (len >> 16) & 0xff;
	hdr[10] = (len >> 8) & 0xff;
	hdr[11] = len & 0xff;
	hdr[12] = hdr[13] = hdr[14] = hdr[15] = 0;
	memcpy(blob, hdr, sizeof(hdr));
	memcpy(blob + sizeof(hdr), buf, len);
#ifdef H71_HYBRID
	if (diag_len > 0)
		memcpy(blob + sizeof(hdr) + len, pid1_diag, diag_len);
#endif
	if (buf != ring_copy)
		free(buf);
	save_phase = 1;
	alarm(5);
	if (pwrite(logfd, blob, total, LOG_OFF1) != (off_t)total) {
		alarm(0);
		save_phase = 0;
		ring_save_errno = errno ? errno : EIO;
		ring_save_phase = 1;
		if (verbose)
			kmsg("<3>H71-INIT: sysdumpdb write 1 failed (%d)",
			     errno);
		free(blob);
		return 0;
	}
	save_phase = 2;
	alarm(5);
	if (pwrite(logfd, blob, total, LOG_OFF2) != (off_t)total) {
		alarm(0);
		save_phase = 0;
		ring_save_errno = errno ? errno : EIO;
		ring_save_phase = 2;
		if (verbose)
			kmsg("<3>H71-INIT: sysdumpdb write 2 failed (%d)",
			     errno);
		free(blob);
		return 0;
	}
	save_phase = 3;
	alarm(5);
	if (fsync(logfd) != 0) {
		alarm(0);
		save_phase = 0;
		ring_save_errno = errno ? errno : EIO;
		ring_save_phase = 3;
		if (verbose)
			kmsg("<3>H71-INIT: sysdumpdb fsync failed (%d)", errno);
		free(blob);
		return 0;
	}
	alarm(0);
	save_phase = 0;
	ok = 1;
	ring_last_len = len;
	if (verbose)
		kmsg("<6>H71-INIT: saved %d bytes to sysdumpdb "
		     "+0x%x and +0x%x", len,
		     (unsigned)LOG_OFF1, (unsigned)LOG_OFF2);
	free(blob);
	return ok;
}

/*
 * The 7.1 reboot paths are all broken on this phone (the ADI SC2730
 * sequence powers it OFF, PSCI SYSTEM_RESET darkens it), so logsave
 * never reboots: it parks with a heartbeat and the user power-holds
 * (slot b's try is spent, the SPL takes slot a, the rescue restores
 * Android).  While parked the panel keeps showing the log tail.
 *
 * When the ring could not be saved to flash, echo the LAST storage-
 * related ring lines (ufs/scsi/blk) back to /dev/kmsg so they land at
 * the PANEL TAIL - otherwise the UFS probe story has already scrolled
 * off the 39-row text area.
 */
/* does this ring line belong to the storage/UFS story? */
static int interesting(const char *line)
{
	if (strstr(line, "H71-"))
		return 0;
	return strstr(line, "ufs") || strstr(line, "UFS") ||
	       strstr(line, "scsi") || strstr(line, "SCSI") ||
	       strstr(line, "blk") || strstr(line, "sysdumpdb") ||
	       strstr(line, "deferred probe pending") ||
	       strstr(line, "error -517") ||
	       strstr(line, "ap-clk") || strstr(line, "apapb-gate") ||
	       strstr(line, "regulator") || strstr(line, "clk");
}

/*
 * Live ring monitor for the wait window.  A one-shot scan at the end
 * of the wait lost everything: the ring is only 128 KB and the 12 s
 * boot messages were evicted by 32 s (measured on tests 37-39: a scan
 * right after the wait found "0 matching ring lines" while the panel's
 * own history still showed the deferred-probe messages).  Reading as
 * they arrive has no eviction window.
 */
static int monitor_ring(int seconds, int logfd)
{
	char line[512];
	int fd, n = 0, t;
	ssize_t r;

	fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		kmsg("<3>H71-INIT: /dev/kmsg open failed (%d)", errno);
		return 0;
	}
	/* replay what is already buffered */
	lseek(fd, 0, SEEK_SET);
	for (t = 0; t < seconds * 5; t++) {
		while ((r = read(fd, line, sizeof(line) - 1)) > 0) {
			line[r] = '\0';
			if (interesting(line)) {
				n++;
				kmsg("<6>H71-UFS[%d]: %.*s", n, (int)r, line);
			}
		}
		/* no flash saves inside the wait: the second block write to
		 * the UFS device wedges its queue (tests 46-51), so the
		 * first save after the boot dump must be the park snapshot
		 * - the most valuable one */
		usleep(200000);
	}
	close(fd);
	kmsg("<6>H71-UFS: %d matching lines during the wait", n);
	return n;
}

/* exists? */
static int have(const char *path)
{
	return access(path, F_OK) == 0;
}

static void write_file(const char *path, const char *value)
{
	int fd = open(path, O_WRONLY);
	int n = strlen(value);

	if (fd < 0) {
		kmsg("<3>H71-INIT: write %s failed (%d)", path, errno);
		return;
	}
	if (write(fd, value, n) != n)
		kmsg("<3>H71-INIT: write %s short (%d)", path, errno);
	close(fd);
}

/*
 * Build the debug gadget from configfs: the legacy composite gadget
 * (g_acm_ms) fails to bind on this UDC (-22, its mass-storage function
 * wants a backing file) and the vendor-class g_serial never gets a
 * Windows driver.  configfs + the acm function give a real class-
 * compliant CDC-ACM port the PC enumerates natively, and logsave can
 * do the whole dance with plain syscalls.  The UDC is bound LAST, so
 * the host sees the device only when everything is in place.
 */
#define CFG_ROOT	SYSFS_ROOT "/kernel/config"
#define CFG_BASE	CFG_ROOT "/usb_gadget/h71"

/* bind written without the verbose error log: gadget_setup retries it */
static int udc_bind(const char *path, const char *udc)
{
	int fd = open(path, O_WRONLY);
	int n = strlen(udc);
	int rc;

	if (fd < 0)
		return -1;
	rc = (write(fd, udc, n) == n) ? 0 : -1;
	close(fd);
	return rc;
}

static void gadget_setup(void)
{
	char base[64] = CFG_BASE;
	char path[128];
	char name[64];
	char udc[64];
	int i;
	struct dirent *de;
	DIR *d;

	/* the mount point does not exist until we make it */
	mkdir(CFG_ROOT, 0755);
	if (mount("configfs", CFG_ROOT, "configfs", 0, "")) {
		if (errno != EBUSY) {
			kmsg("<3>H71-INIT: configfs mount failed (%d)", errno);
			return;
		}
	}
	if (mkdir(base, 0755)) {
		kmsg("<3>H71-INIT: gadget mkdir failed (%d)", errno);
		return;
	}
	/* Stock VID/PID so Windows binds its existing ADB driver to the
	 * ffs.adb function while the ACM function stays a COM port. */
	write_file(CFG_BASE "/idVendor", "0x18d1");
	write_file(CFG_BASE "/idProduct", "0x4ee8");
	write_file(CFG_BASE "/bcdUSB", "0x0200");
	write_file(CFG_BASE "/bcdDevice", "0x0100");
	snprintf(path, sizeof(path), "%s/strings/0x409", base);
	mkdir(path, 0755);
	write_file(CFG_BASE "/strings/0x409/product",
		   "H71 7.1 debug console");
	write_file(CFG_BASE "/strings/0x409/serialnumber",
		   "h71serial0");
	snprintf(path, sizeof(path), "%s/functions/acm.0", base);
	if (mkdir(path, 0755)) {
		kmsg("<3>H71-INIT: acm.0 mkdir failed (%d)", errno);
		return;
	}
	snprintf(path, sizeof(path), "%s/configs/c.1", base);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/configs/c.1/MaxPower", base);
	write_file(path, "100");
	snprintf(path, sizeof(path), "%s/functions/acm.0", base);
	snprintf(name, sizeof(name), "%s/configs/c.1/acm0", base);
	if (symlink(path, name)) {
		kmsg("<3>H71-INIT: function symlink failed (%d)", errno);
		return;
	}
	/* The H71_LIVE path does not use this gadget: it binds the stock
	 * vendor g1 gadget instead (ffs.adb + acm.h71), so adbd and the
	 * console share the vendor's already-mounted FunctionFS. */
	snprintf(path, sizeof(path), "%s/UDC", base);
	udc[0] = '\0';
	snprintf(name, sizeof(name), "%s/class/udc", SYSFS_ROOT);
	d = opendir(name);
	if (d) {
		while ((de = readdir(d))) {
			if (de->d_name[0] == '.')
				continue;
			snprintf(udc, sizeof(udc), "%s", de->d_name);
			break;
		}
		closedir(d);
	}
	if (!udc[0])
		snprintf(udc, sizeof(udc), "musb-hdrc.10.auto");
	/* the UDC appears a moment after musb probes: retry the bind */
	for (i = 0; i < 50; i++) {
		if (udc_bind(path, udc) == 0) {
			kmsg("<6>H71-INIT: gadget bound to UDC %s - CDC-ACM live",
			     udc);
			return;
		}
		usleep(100000);
	}
	kmsg("<3>H71-INIT: UDC %s bind failed (%d)", udc, errno);
}

/*
 * USB bring-up forensics: dump the musb controller, the ANLG phy and the
 * AON APB OTG registers right after the gadget binds, so the exact
 * electrical state reaches the ring (save #1 fires a second later).
 * Comparison reference on the vendor side: 4.14 musb_sprd.c +
 * drivers/usb/phy/phy-sprd-qogirl6.c (vddusb33 LDO 0x19e8 via the PMIC
 * regmap - the one thing the 7.1 stack cannot reach yet).
 */
static void dump_region(const char *tag, unsigned long addr,
			unsigned off, unsigned len)
{
	volatile unsigned char *map;
	unsigned char buf[128];
	char line[64];
	unsigned i, n, span;
	int fd, p;

	if (len > sizeof(buf))
		len = sizeof(buf);
	span = (unsigned)(((addr + off + len) + 4095) & ~4095UL) -
	       (unsigned)(addr & ~4095UL);
	fd = open("/dev/mem", O_RDONLY | O_SYNC);
	if (fd < 0) {
		kmsg("<3>H71-INIT: %s /dev/mem open failed (%d)", tag, errno);
		return;
	}
	/* mmap, not pread: pread on /dev/mem fails on this kernel while
	 * the WDT feed proves the mmap path works (test 50) */
	{
		void *m = mmap(NULL, span, PROT_READ, MAP_SHARED, fd,
				addr & ~4095UL);

		close(fd);
		if (m == MAP_FAILED) {
			kmsg("<3>H71-INIT: %s mmap failed (%d)", tag, errno);
			return;
		}
		map = (volatile unsigned char *)m + (addr & 4095) + off;
		for (i = 0; i < len; i++)
			buf[i] = map[i];
		munmap(m, span);
	}
	for (i = 0; i < len; i += 16) {
		p = 0;
		for (n = 0; n < 16 && i + n < len; n++)
			p += snprintf(line + p, sizeof(line) - p, "%02x ",
				      buf[i + n]);
		kmsg("<6>H71-INIT: %s+%02x %s", tag, off + i, line);
	}
}

static void usb_regs_dump(void)
{
	/* musb-hdrc common regs: POWER at +0x01, DEVCTL at +0x60 */
	dump_region("musb", 0x64900000UL, 0, 0x80);
	/* ANLG PHY G2 USB20: utmi_ctl1 +4, pd +8, utmi_ctl2 +0xc,
	 * trimming +0x10, pll +0x1c, reg_sel +0x20 */
	dump_region("anlg", 0x64570000UL, 0, 0x30);
	/* AON APB OTG: otg_test +0x204, otg_ctrl +0x208, and CGM_REG1
	 * +0x138 (OTG_REF_EN bit 12 - the phy reference clock) */
	dump_region("aonapb", 0x64000000UL, 0x130, 0x10);
	dump_region("aonapb", 0x64000000UL, 0x200, 0x10);
}

/*
 * Print the musb interrupt line from /proc/interrupts: test 51 proved
 * the bus comes up (POWER.HSMODE set - the host reset us and the
 * high-speed chirp succeeded) yet no COM port appears, which points at
 * EP0 control transfers never being answered - a dead musb IRQ shows
 * here as a zero/stuck counter.
 */
static void print_musb_irq(void)
{
	static char buf[32768];
	char line[256];
	int fd, n, i = 0, j;

	fd = open("/proc/interrupts", O_RDONLY);
	if (fd < 0)
		return;
	n = (int)read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = '\0';
	while (i < n) {
		j = 0;
		while (i < n && buf[i] != '\n' && j < (int)sizeof(line) - 1)
			line[j++] = buf[i++];
		line[j] = '\0';
		if (i < n)
			i++;
		if (strstr(line, "musb") || strstr(line, "64900000") ||
		    strstr(line, "ufshcd") || strstr(line, "20200000"))
			kmsg("<6>H71-INIT: irqs: %s", line);
	}
}

/*
 * Hardware X-ray: facts straight from sysfs instead of log archaeology.
 * Answers "did the UFS device probe and bind" without depending on
 * printk at all.
 */
static void xray(void)
{
	char buf[256];
	int fd, n;

	kmsg("<6>H71-XRAY: platform 20200000.ufs %s",
	     have("/sys/bus/platform/devices/20200000.ufs") ? "EXISTS" : "absent");
	kmsg("<6>H71-XRAY: driver bound %s",
	     have("/sys/bus/platform/devices/20200000.ufs/driver") ? "YES" : "NO");
	kmsg("<6>H71-XRAY: ufshcd-sprd driver dir %s",
	     have("/sys/bus/platform/drivers/ufshcd-sprd") ? "EXISTS" : "absent");
	n = 0;
	fd = open("/sys/bus/platform/drivers/ufshcd-sprd", O_RDONLY);
	if (fd >= 0) {
		while ((n = read(fd, buf, sizeof(buf) - 1)) > 0) {
			buf[n] = '\0';
			kmsg("<6>H71-XRAY: ufshcd-sprd binds: %s", buf);
			break;
		}
		close(fd);
	}
	kmsg("<6>H71-XRAY: /dev/sda %s, /dev/block %s",
	     have("/dev/sda") ? "EXISTS" : "absent",
	     have("/dev/block") ? "EXISTS" : "absent");
	kmsg("<6>H71-XRAY: scsi_host %s, block class %s",
	     have("/sys/class/scsi_host") ? "EXISTS" : "absent",
	     have("/sys/class/block") ? "EXISTS" : "absent");
}

/* Find the sysdumpdb partition by parsing the GPT of the first SCSI
 * disk (the UFS device, /dev/sda). Returns an open O_WRONLY fd, or -1.
 *
 * UFS disks have 4096-byte logical sectors: every access on the raw
 * block device must be sector-aligned in offset AND length, or it
 * fails outright (test 41: the 512-byte read at byte offset 512 died
 * and the save failed with the partition plainly there - the X-ray
 * showed /dev/sda EXISTS while this function returned -1). */
static int open_log_partition(void)
{
	static const unsigned char zero[16];
	unsigned char hdr[4096];
	unsigned char *ents;
	uint64_t ent_lba, first_lba, last_lba;
	uint32_t nent, esz;
	size_t total;
	unsigned int ssize;
	int fd, i, n, out = -1;
	char name[40];

	fd = open("/dev/sda", O_RDONLY);
	if (fd < 0) {
		kmsg("<3>H71-INIT: open /dev/sda failed (%d)", errno);
		return -1;
	}
	if (ioctl(fd, BLKSSZGET, &ssize) != 0 || ssize < 512 ||
	    ssize > sizeof(hdr)) {
		kmsg("<3>H71-INIT: BLKSSZGET failed (%d), assuming 512",
		     errno);
		ssize = 512;
	}
	/* GPT header is LBA 1 - one sector-aligned read */
	if (pread(fd, hdr, ssize, (off_t)ssize) != (off_t)ssize ||
	    memcmp(hdr, "EFI PART", 8)) {
		kmsg("<3>H71-INIT: GPT header read failed (%d)", errno);
		close(fd);
		return -1;
	}
	memcpy(&ent_lba, hdr + 72, 8);
	memcpy(&nent, hdr + 80, 4);
	memcpy(&esz, hdr + 84, 4);
	if (!nent || esz < 128 || esz > sizeof(hdr) || nent > 512) {
		kmsg("<3>H71-INIT: GPT shape invalid (nent %u esz %u)",
		     nent, esz);
		close(fd);
		return -1;
	}
	total = ((size_t)nent * esz + ssize - 1) & ~(size_t)(ssize - 1);
	ents = malloc(total);
	if (!ents) {
		close(fd);
		return -1;
	}
	/* the whole entry array in one sector-aligned read */
	if (pread(fd, ents, total, (off_t)ent_lba * ssize) != (off_t)total) {
		kmsg("<3>H71-INIT: GPT entries read failed (%d)", errno);
		free(ents);
		close(fd);
		return -1;
	}
	for (i = 0; i < (int)nent; i++) {
		const unsigned char *ent = ents + (size_t)i * esz;

		if (!memcmp(ent, zero, 16))	/* unused entry */
			continue;
		memcpy(&first_lba, ent + 32, 8);
		memcpy(&last_lba, ent + 40, 8);
		for (n = 0; n < 36; n++) {
			unsigned char lo = ent[56 + n * 2];
			unsigned char hi = ent[57 + n * 2];

			if (!lo && !hi)
				break;
			name[n] = lo;		/* UTF16LE, ASCII names */
		}
		name[n] = '\0';
		while (n > 0 && name[n - 1] == ' ')	/* GPT space padding */
			name[--n] = '\0';
		if (!strcmp(name, "sysdumpdb") && last_lba > first_lba) {
			char node[32];

			snprintf(node, sizeof(node), "/dev/sda%d", i + 1);
			out = open(node, O_WRONLY);
			if (out >= 0)
				kmsg("<6>H71-INIT: sysdumpdb is %s "
				     "(%llu blocks)", node,
				     (unsigned long long)(last_lba -
							 first_lba + 1));
			else
				kmsg("<3>H71-INIT: open %s failed (%d)",
				     node, errno);
			break;
		}
	}
	free(ents);
	close(fd);
	return out;
}

/*
 * Continuous saver: a forked child re-saves the ring every second so
 * the copy on flash holds the LAST second of kernel output before any
 * freeze.  It is a separate process on purpose - test 46 showed a
 * re-save failing once and the boot freezing shortly after; if the UFS
 * write itself hangs, the parent keeps petting the watchdog, painting
 * the park screen and serving the serial shell, and the failure mode
 * (kernel-wide freeze vs. storage wedge) becomes distinguishable.
 * Prints only on state change, so a healthy saver is silent.
 */
static void run_saver(int logfd)
{
	int ok = -1;
	int tick = 0;

	for (;;) {
#ifdef H71_HYBRID
		/* cheap, append-only heartbeat on every tick: the ring
		 * blob below is overwritten, this keeps the sequence */
		collect_pid1_state();
		append_pid1_state(logfd);
#endif
		if (++tick >= H71_RING_EVERY) {
			int now = save_ring(logfd, 0);

			tick = 0;
			if (now != ok) {
				if (now)
					kmsg("<6>H71-INIT: saver ok (%d B)",
					     ring_last_len);
				else
					kmsg("<3>H71-INIT: saver FAILING "
					     "(errno %d at phase %d: 1 pwrite, "
					     "2 pwrite2, 3 fsync)",
					     ring_save_errno, ring_save_phase);
				ok = now;
			}
		}
		usleep(H71_SAVER_US);
	}
}

/*
 * The pseudo filesystems both modes need: the ring saver writes to
 * /dev/kmsg and to the sysdumpdb block device, the debug shell wants
 * /proc and /sys.
 */
static void mount_pseudo(void)
{
	char p[64];

	/* mounts first: the monitor's 1 s ring saves and the watchdog
	 * feed both need them */
	if (access("/dev/sda", F_OK) != 0) {
		if (mount("devtmpfs", "/dev", "devtmpfs", 0, "") == 0)
			kmsg("<6>H71-INIT: devtmpfs mounted on /dev");
		else
			kmsg("<3>H71-INIT: devtmpfs mount failed (%d), "
			     "trying anyway", errno);
	}
	/* sysfs for the X-ray.  In hybrid mode it lives at /sys2: the
	 * stock first-stage init mounts its own sysfs at /sys and treats
	 * EBUSY there as FATAL ("Init encountered errors starting first
	 * stage, aborting"), so /sys must be left empty for it. */
	mkdir(SYSFS_ROOT, 0755);
	snprintf(p, sizeof(p), "%s/bus", SYSFS_ROOT);
	if (access(p, F_OK) != 0) {
		if (mount("sysfs", SYSFS_ROOT, "sysfs", 0, "") == 0)
			kmsg("<6>H71-INIT: sysfs mounted on %s", SYSFS_ROOT);
		else
			kmsg("<3>H71-INIT: sysfs mount on %s failed (%d)",
			     SYSFS_ROOT, errno);
	}
	/* /proc for the serial debug shell (dmesg, cmdline, partitions) */
	if (access("/proc/cmdline", F_OK) != 0 &&
	    mount("proc", "/proc", "proc", 0, "") == 0)
		kmsg("<6>H71-INIT: proc mounted on /proc");
}

/*
 * Hybrid mode (built with -DH71_HYBRID): this binary is the /init of a
 * ramdisk that also carries the *stock* Android ramdisk.  We mount the
 * pseudo filesystems, fork a ring-saver child that keeps the kernel
 * ring in the sysdumpdb partition (so an Android boot that dies
 * before adbd still leaves evidence - the kernel ring carries the
 * first-stage init's own kmsg output), and then exec the stock Android
 * init, which becomes PID 1 and takes the boot over.
 */
#ifdef H71_HYBRID
/*
 * Live mode: append the kernel ring to sysdumpdb +3 MiB and sync on every
 * record.  The USB relay above dies with the cable/gadget; this one does not:
 * whatever the kernel printed just before a power-off is on eMMC and can be
 * read back from stock with `dd`.  A 1 Hz "H71PID1 ..." line carries the
 * userspace state (PID 1 comm/state/syscall/wchan) even when the kernel
 * itself stays quiet; the 4 MiB window ends before the 8 MiB DTB capture.
 */
#define LIVE_LOG_OFF	0x300000UL
#define LIVE_LOG_MAX	0x400000UL

static void live_log_start(int logfd)
{
	pid_t pid;
	int kfd;

	if (logfd < 0) {
		kmsg("<3>H71-INIT: live log: no partition");
		return;
	}
	kfd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);
	if (kfd < 0) {
		kmsg("<3>H71-INIT: live log: kmsg open failed (%d)", errno);
		return;
	}

	pid = fork();
	if (pid == 0) {
		char b[2048];
		char hb[512];
		loff_t pos = LIVE_LOG_OFF;
		long next_hb = 0;
		int n, m;

		for (;;) {
			n = read(kfd, b, sizeof(b) - 1);
			if (n > 0) {
				if (pos + n > (loff_t)(LIVE_LOG_OFF + LIVE_LOG_MAX))
					pos = LIVE_LOG_OFF;
				(void)pwrite(logfd, b, n, pos);
				pos += n;
				(void)fdatasync(logfd);
			}

			m = 0;
			if (uptime_ms() >= next_hb) {
				collect_pid1_state();
				m = snprintf(hb, sizeof(hb), "%s\n", pid1_diag);
				next_hb = uptime_ms() + 1000;
			}
			if (m > 0) {
				if (pos + m > (loff_t)(LIVE_LOG_OFF + LIVE_LOG_MAX))
					pos = LIVE_LOG_OFF;
				(void)pwrite(logfd, hb, m, pos);
				pos += m;
				(void)fdatasync(logfd);
			}
			if (n <= 0)
				usleep(20000);
		}
		_exit(0);
	}
	if (pid > 0)
		kmsg("<6>H71-INIT: live: eMMC log pid %d at +0x%x",
		     (int)pid, (unsigned)LIVE_LOG_OFF);
}

static void hybrid_main(void)
{
	char *const av[] = { (char *)"init", NULL };
	int logfd = -1, sp = 0;
	extern char **environ;

#ifdef H71_LIVE
	kmsg("<6>H71-INIT: hybrid up (pid %d) - live serial, one eMMC snapshot",
	     (int)getpid());
#else
	kmsg("<6>H71-INIT: hybrid up (pid %d) - ring saver + stock android init",
	     (int)getpid());
#endif

	mount_pseudo();

#ifdef H71_LIVE
	/* One pre-handover snapshot, then a line-by-line eMMC log that also
	 * survives a hard power-off (the USB relay cannot). */
	logfd = open_log_partition();
	if (logfd >= 0)
		save_ring(logfd, 0);
	/* No custom gadget: the helper binds the stock vendor g1 gadget
	 * (ffs.adb + acm.h71) once adbd and FunctionFS are up. */
	live_log_start(logfd);
	h71_host_adb_helper();
	kmsg("<6>H71-INIT: live: HANDOVER NOW");
#else
	logfd = open_log_partition();
	if (logfd < 0) {
		logfd = open("/dev/block/by-name/sysdumpdb", O_WRONLY);
		if (logfd < 0)
			kmsg("<3>H71-INIT: hybrid: sysdumpdb not found - "
			     "the ring will not be saved");
	}

	sp = fork();
	if (sp == 0) {
		run_saver(logfd);
		_exit(0);
	}
	if (sp > 0)
		kmsg("<6>H71-INIT: hybrid: saver pid %d, handing over to "
		     "the stock init", (int)sp);
#endif

	/* Stock first-stage init's SwitchRoot() moves every mount in
	 * /proc/mounts into the new root.  Our /sys2 (and its configfs child)
	 * has no /system/sys2 target - /system is a read-only ext4 - so the
	 * MS_MOVE fails ENOENT and init LOG(FATAL)s into reboot("bootloader")
	 * (live9 logged: H71-MOUNT dev='/sys2' dir='/system/sys2'
	 * flags=0x2000 ret=-2).  Detach it before the handover: the USB
	 * gadget is already bound and stock init mounts its own /sys. */
	if (umount2(SYSFS_ROOT, MNT_DETACH) != 0)
		kmsg("<3>H71-INIT: live: unmount %s failed (%d)",
		     SYSFS_ROOT, errno);
	else
		kmsg("<6>H71-INIT: live: detached %s before handover",
		     SYSFS_ROOT);

	fixpkg_try();
	execve("/system/bin/init", av, environ);
	kmsg("<3>H71-INIT: hybrid: execve(/system/bin/init) failed (%d)",
	     errno);

	for (;;)
		sleep(1);
}
#endif

int main(void)
{
	struct sigaction sa;

	/* SIGALRM interrupts a wedged UFS write instead of hanging the
	 * (parent or child) caller for ever - the second block write to
	 * the device reliably wedges the queue (tests 46/47) */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = save_alarm_handler;
	sigaction(SIGALRM, &sa, NULL);

#ifdef H71_HYBRID
	hybrid_main();
	return 0;
#else

	kmsg("<6>H71-INIT: logsave up (pid %d, waiting %d s, ring monitor on)",
	     (int)getpid(), WAIT_SECONDS);

	mount_pseudo();
	wdt_init();

	{
	int logfd;
	gadget_setup();
	usb_regs_dump();
	print_musb_irq();
	logfd = open_log_partition();
	if (logfd < 0)
		logfd = open("/dev/block/by-name/sysdumpdb", O_WRONLY);
	if (logfd < 0)
		kmsg("<3>H71-INIT: sysdumpdb not found - ring not saved "
		     "to flash");

	monitor_ring(WAIT_SECONDS, logfd);
	kmsg("<6>H71-INIT: wait done, collecting the kernel ring");
	if (logfd >= 0) {
		save_ring(logfd, 1);
		/* ground truth for every DT question: the merged DTB
		 * exactly as the kernel consumed it (the LK dtbo merge
		 * output), from /sys/firmware/fdt -> sysdumpdb +8 MiB */
		{
			int ffd = open("/sys/firmware/fdt", O_RDONLY);
			struct stat st;

			if (ffd < 0) {
				kmsg("<3>H71-INIT: /sys/firmware/fdt open "
				     "failed (%d)", errno);
			} else if (fstat(ffd, &st) != 0 || st.st_size <= 0 ||
				   st.st_size > (off_t)DTB_MAX) {
				kmsg("<3>H71-INIT: fdt stat failed (%d, %ld)",
				     errno, ffd >= 0 ? (long)st.st_size : -1);
				close(ffd);
			} else {
				size_t dtotal = ((size_t)st.st_size + 16 + 4095) &
					~(size_t)4095;
				unsigned char *dblb = calloc(1, dtotal);

				if (!dblb) {
					close(ffd);
				} else {
					/* sysfs bin attributes return
					 * PAGE_SIZE at a time - loop until
					 * the whole fdt is read (test 54:
					 * the one-shot read came up short
					 * with a stale errno) */
					size_t done = 0;

					while (done < (size_t)st.st_size) {
						ssize_t r = read(ffd,
							dblb + 16 + done,
							(size_t)st.st_size -
								done);

						if (r < 0) {
							kmsg("<3>H71-INIT: "
							     "fdt read failed "
							     "(%d, %zu/%ld)",
							     errno, done,
							     (long)st.st_size);
							break;
						}
						if (r == 0)
							break;
						done += (size_t)r;
					}
					if (done == (size_t)st.st_size) {
						memcpy(dblb, DTB_MAGIC, 8);
						dblb[8] = (st.st_size >> 24) & 0xff;
						dblb[9] = (st.st_size >> 16) & 0xff;
						dblb[10] = (st.st_size >> 8) & 0xff;
						dblb[11] = st.st_size & 0xff;
						dblb[12] = dblb[13] = dblb[14] =
							dblb[15] = 0;
						if (pwrite(logfd, dblb, dtotal,
							   LOG_OFF3) == (off_t)dtotal) {
							kmsg("<6>H71-INIT: merged dtb "
							     "%ld bytes to sysdumpdb "
							     "+0x%x",
							     (long)st.st_size,
							     (unsigned)LOG_OFF3);
						} else {
							kmsg("<3>H71-INIT: fdt write "
							     "failed (%d)", errno);
						}
					} else {
						kmsg("<3>H71-INIT: fdt short read "
						     "(%zu of %ld)",
						     done, (long)st.st_size);
					}
					free(dblb);
					close(ffd);
				}
			}
		}
	}

	/* no reboot: every 7.1 reset path on this phone is broken (ADI
	 * powers it off, PSCI darkens it).  Keep the LK-armed watchdog
	 * fed while parked; if the kernel freezes the bite resets the
	 * board, the SPL takes slot a and the rescue restores Android
	 * without a power hold. */
	xray();
	usb_regs_dump();
	print_musb_irq();
	kmsg("<6>H71-INIT: PARKED - power-hold to recover");
	serial_try();
	shell_try();
	if (logfd >= 0) {
		pid_t sp = fork();

		if (sp == 0) {
			if (ser_fd >= 0)
				close(ser_fd);
			run_saver(logfd);
			_exit(0);
		}
		if (sp > 0)
			kmsg("<6>H71-INIT: saver pid %d (1 s ring saves)",
			     (int)sp);
	}
	for (;;) {
		int tick;

		for (tick = 0; tick < 10; tick++) {
			unsigned long isum;

			sleep(1);
			serial_try();	/* the gadget may bind late */
			shell_try();
			wdt_pet();
			isum = irq_sum();
			if (isum && irq_last && isum > irq_last + 100000)
				kmsg("<3>H71-INIT: IRQ STORM +%lu in 1 s",
				     isum - irq_last);
			irq_last = isum;
		}
		kmsg("<4>H71-INIT: parked, wdt %u s left", wdt_timeleft());
		/* once the shell runs, keep the wire quiet for it */
		if (!shell_started)
			serial_printf("H71-INIT: parked, wdt %u s left\r\n",
				      wdt_timeleft());
	}
	} /* logfd */
#endif /* H71_HYBRID */
	return 0;
}
