/*
 * Wrapper for /init in a 4.14 boot ramdisk.  Forks a root child that waits
 * until PID 1 has switched into /system, then deletes a corrupt packages.xml
 * once /data is mounted, and finally execs the real Android init.  Used only
 * from a temporary boot image flashed via BROM to repair PackageManager
 * settings after a bad boot.
 */
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>

static void note(const char *s)
{
	int fd = open("/dev/kmsg", O_WRONLY);
	if (fd >= 0) {
		dprintf(fd, "<6>H71-FIXPKG: %s\n", s);
		close(fd);
	}
}

int main(int argc, char **argv)
{
	(void)argc; (void)argv;
	if (fork() == 0) {
		int fd, i;
		note("child started");
		/* Do not enter /proc/1/root until init's SwitchRoot("/system")
		 * is over; entering early traps us in the ramdisk root. */
		for (i = 0; i < 90; i++) {
			fd = open("/proc/1/root/system/framework", O_RDONLY | O_DIRECTORY);
			if (fd >= 0) { close(fd); break; }
			sleep(1);
		}
		note(i >= 90 ? "final root never appeared" : "final root ready");
		fd = open("/proc/1/root", O_RDONLY | O_DIRECTORY);
		if (fd >= 0 && fchdir(fd) == 0 && chroot(".") == 0) {
			/* Best effort: SELinux may allow the kernel domain to
			 * disable enforcement; ignore failure. */
			int e = open("/sys/fs/selinux/enforce", O_WRONLY);
			if (e >= 0) { (void)write(e, "0", 1); close(e); }
			for (i = 0; i < 300; i++) {
				if (access("/data/system/packages.xml", F_OK) == 0) {
					if (unlink("/data/system/packages.xml") == 0)
						note("packages.xml removed");
					else
						note("unlink failed");
					(void)unlink("/data/system/packages-backup.xml");
					break;
				}
				sleep(1);
			}
			if (i == 300) note("packages.xml never appeared");
		} else note("chroot failed");
		_exit(0);
	}
	{
		char *const av[] = { (char *)"init", (char *)NULL };
		execv("/system/bin/init", av);
		perror("fixpkg-init: execv(/system/bin/init)");
	}
	for (;;)
		sleep(1);
}
