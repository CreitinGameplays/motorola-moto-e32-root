/* kexecback - the 7.1 test kernel's self-recovery (runs as /init).
 *
 * The problem: no reset mechanism on this board is reliable from a kexec'd
 * test kernel - the AON watchdog's reset output does not reset the SoC
 * (measured), PSCI SYSTEM_RESET hangs the secure monitor when called from
 * a kexec'd context (measured), and the ADI/PMIC reset depends on drivers
 * that may not have probed yet.  A hung test kernel used to cost a power
 * hold, which wipes DRAM - and with it the pstore log we wanted to read.
 *
 * The fix: this program, packed as /init of a tiny initramfs next to the
 * known-good 4.14 kernel.  It waits for the test kernel to finish its
 * probing (init runs after all initcalls, so whatever is going to hang has
 * already hung by then - and if the kernel hangs earlier this never runs,
 * which is itself diagnostic), then kexecs *back* into the working 4.14
 * Android kernel:  a purely software, fully warm return.  The next boot's
 * pstore then serves the test kernel's log.
 *
 * Every step is echoed to /dev/kmsg so it lands in the ramoops console
 * ring and is readable after the return.  If kexec fails, fall back to a
 * plain reboot(2) (the kernel's restart handlers) as a last resort.
 *
 * Build (static, from the initramfs builder):
 *   aarch64-linux-gnu-gcc -static -Os -o init kexecback.c
 *   (or via scripts/host/build_71_testramfs.sh)
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/reboot.h>

/* the wait gives late initcalls/workqueues time to finish (and to hang) */
#define WAIT_SECONDS 45

/* STOCK_CMDLINE is filled in by the build script from stock_cmdline.txt
 * (the proven cmdline of the running 4.14 - see the kexec self-test). */
#define VERSION "1.0"
static char *load_argv[] = {
	"/kexec", "kexec", "-l", "/Image_414",
	"--dtb=/fdt_live.dtb",
	"--initrd=/ramdisk.bin",
	"--command-line=" STOCK_CMDLINE,
	NULL,
};

static int run(char *const argv[]);

static void kmsg(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int fd, n;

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

static int run(char *const argv[])
{
	pid_t pid;
	int status;

	pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		execv(argv[0], argv);
		_exit(126);
	}
	if (waitpid(pid, &status, 0) < 0)
		return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int main(void)
{
	int rc, i;
	char *const *load = load_argv;

	kmsg("<6>HAWAII-INIT: kexecback " VERSION " up, waiting %d s",
	     WAIT_SECONDS);
	sleep(WAIT_SECONDS);
	kmsg("<6>HAWAII-INIT: wait done, loading the 4.14 rescue image");

	rc = run(load);
	if (rc != 0) {
		kmsg("<3>HAWAII-INIT: kexec -l failed rc=%d errno=%d", rc,
		     errno);
	} else {
		kmsg("<6>HAWAII-INIT: rescue image loaded, jumping back");
	}

	{
		char *exec_argv[] = { "/kexec", "kexec", "-e", NULL };
		rc = run(exec_argv);
		kmsg("<3>HAWAII-INIT: kexec -e failed rc=%d", rc);
	}

	/* last resort: ask the kernel to restart (its restart handlers
	 * include the ADI/PMIC soft reset) */
	kmsg("<3>HAWAII-INIT: falling back to reboot(2)");
	reboot(RB_AUTOBOOT);

	/* nothing worked: park so the log at least stays in DRAM */
	for (i = 0;; i++) {
		sleep(60);
		kmsg("<3>HAWAII-INIT: parked, minute %d", i);
	}
}
