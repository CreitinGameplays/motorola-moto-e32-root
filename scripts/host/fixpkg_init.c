/*
 * Wrapper for /init in a 4.14 boot ramdisk.  Forks a root child that waits
 * for /data to be mounted, deletes a corrupt packages.xml, then execs the
 * real Android init.  Used only from a temporary boot image flashed via
 * BROM to repair PackageManager settings after a bad boot.
 */
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>

int main(int argc, char **argv)
{
	(void)argc; (void)argv;
	if (fork() == 0) {
		int fd, i;
		sleep(8); /* let first-stage init mount partitions and switch root */
		fd = open("/proc/1/root", O_RDONLY | O_DIRECTORY);
		if (fd >= 0 && fchdir(fd) == 0 && chroot(".") == 0) {
			for (i = 0; i < 300; i++) {
				if (access("/data/system/packages.xml", F_OK) == 0) {
					unlink("/data/system/packages.xml");
					unlink("/data/system/packages-backup.xml");
					break;
				}
				sleep(1);
			}
		}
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
