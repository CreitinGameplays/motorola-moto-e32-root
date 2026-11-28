/*
 * Wrapper for /init in a 4.14 boot ramdisk.  Forks a root child that waits
 * for init to mount proc and switch into /system, then removes a corrupt
 * packages.xml.  Traces go to kmsg until the final root is reachable.
 * NEVER mount /proc here: stock init mounts it and aborts if it is busy.
 */
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <errno.h>

static void note(const char *s)
{
	int fd = open("/dev/kmsg", O_WRONLY);
	if (fd >= 0) { dprintf(fd, "<6>H71-FIXPKG: %s\n", s); close(fd); }
}
static void mark(const char *s)
{
	int fd = open("/data/local/tmp/h71_fixpkg.log",
		      O_WRONLY | O_CREAT | O_APPEND, 0666);
	if (fd >= 0) { dprintf(fd, "%s\n", s); close(fd); }
	note(s);
}

int main(int argc, char **argv)
{
	(void)argc; (void)argv;
	if (fork() == 0) {
		int fd, i, e;
		note("child started");
		/* Wait until init has mounted proc and SwitchRoot("/system")
		 * has completed; do not touch mounts ourselves. */
		for (i = 0; i < 120; i++) {
			fd = open("/proc/1/root/system/bin/sh", O_RDONLY);
			if (fd >= 0) { close(fd); break; }
			sleep(1);
		}
		if (i >= 120) { note("final root never appeared"); _exit(0); }
		note("final root ready");
		fd = open("/proc/1/root", O_RDONLY | O_DIRECTORY);
		if (fd >= 0 && fchdir(fd) == 0 && chroot(".") == 0) {
			mark("in final root");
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
