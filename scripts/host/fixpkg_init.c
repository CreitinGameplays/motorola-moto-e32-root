/*
 * Wrapper for /init in a 4.14 boot ramdisk.  Forks a root child that waits
 * for init's final root, tries to drop SELinux, then removes a corrupt
 * packages.xml.  Trace is written to the sysdumpdb block device at +7 MiB
 * (readable from adb shell, survives reboot) and to kmsg.
 * NEVER mount /proc here: stock init mounts it and aborts if busy.
 */
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>

#define TRACE_OFF (7ULL * 1024 * 1024)

static void trace(const char *s)
{
	int fd = open("/dev/block/by-name/sysdumpdb", O_WRONLY);
	if (fd >= 0) {
		char b[128];
		int n = snprintf(b, sizeof(b), "H71-FIXPKG: %s\n", s);
		if (n > 0) (void)pwrite(fd, b, n, TRACE_OFF);
		close(fd);
	}
	fd = open("/dev/kmsg", O_WRONLY);
	if (fd >= 0) { dprintf(fd, "<6>H71-FIXPKG: %s\n", s); close(fd); }
}

int main(int argc, char **argv)
{
	(void)argc; (void)argv;
	if (fork() == 0) {
		int fd, i, e;
		trace("child started");
		for (i = 0; i < 120; i++) {
			fd = open("/proc/1/root/system/bin/sh", O_RDONLY);
			if (fd >= 0) { close(fd); break; }
			sleep(1);
		}
		if (i >= 120) { trace("final root never appeared"); _exit(0); }
		trace("final root ready");
		fd = open("/proc/1/root", O_RDONLY | O_DIRECTORY);
		if (fd < 0) { trace("open /proc/1/root failed"); _exit(0); }
		if (fchdir(fd) != 0) { trace("fchdir failed"); _exit(0); }
		if (chroot(".") != 0) { trace("chroot failed"); _exit(0); }
		trace("in final root");
		for (i = 0; i < 120; i++) {
			e = open("/sys/fs/selinux/enforce", O_WRONLY);
			if (e >= 0) {
				ssize_t w = write(e, "0", 1);
				close(e);
				trace(w == 1 ? "selinux permissive" : "enforce write failed");
				break;
			}
			sleep(1);
		}
		for (i = 0; i < 300; i++) {
			if (access("/data/system/packages.xml", F_OK) == 0) {
				if (unlink("/data/system/packages.xml") == 0)
					trace("packages.xml REMOVED");
				else {
					char b[96];
					snprintf(b, sizeof(b), "unlink failed: %s", strerror(errno));
					trace(b);
				}
				(void)unlink("/data/system/packages-backup.xml");
				break;
			}
			sleep(1);
		}
		if (i == 300) trace("packages.xml never appeared");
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
