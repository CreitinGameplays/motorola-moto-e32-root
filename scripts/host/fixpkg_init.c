/*
 * Wrapper for /init in a 4.14 boot ramdisk.  Forks a root child that waits
 * until PID 1 has switched into /system and /data is mounted, writes a
 * trace to /data/local/tmp/h71_fixpkg.log, drops SELinux to permissive if
 * possible, then deletes a corrupt packages.xml.  Execs real init after.
 */
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>

static void mark(const char *s)
{
	int fd = open("/data/local/tmp/h71_fixpkg.log",
		      O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd >= 0) {
		dprintf(fd, "%s\n", s);
		close(fd);
	}
}

int main(int argc, char **argv)
{
	(void)argc; (void)argv;
	if (fork() == 0) {
		int fd, i, e;
		mark("child started");
		for (i = 0; i < 90; i++) {
			fd = open("/proc/1/root/system/framework", O_RDONLY | O_DIRECTORY);
			if (fd >= 0) { close(fd); break; }
			sleep(1);
		}
		mark(i >= 90 ? "final root never appeared" : "final root ready");
		fd = open("/proc/1/root", O_RDONLY | O_DIRECTORY);
		if (fd >= 0 && fchdir(fd) == 0 && chroot(".") == 0) {
			/* SELinux policy is loaded later in boot; wait for the
			 * enforce node and try to disable enforcement first. */
			for (i = 0; i < 120; i++) {
				e = open("/sys/fs/selinux/enforce", O_WRONLY);
				if (e >= 0) {
					ssize_t w = write(e, "0", 1);
					close(e);
					mark(w == 1 ? "selinux permissive" : "enforce write failed");
					break;
				}
				sleep(1);
			}
			if (i == 120) mark("no enforce node");
			for (i = 0; i < 300; i++) {
				if (access("/data/system/packages.xml", F_OK) == 0) {
					if (unlink("/data/system/packages.xml") == 0)
						mark("packages.xml REMOVED");
					else {
						char b[96];
						snprintf(b, sizeof(b), "unlink failed: %s", strerror(errno));
						mark(b);
					}
					(void)unlink("/data/system/packages-backup.xml");
					break;
				}
				sleep(1);
			}
			if (i == 300) mark("packages.xml never appeared");
		} else mark("chroot failed");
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
