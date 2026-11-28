/* Tiny helper for the temporary 4.14 repair kernel: call setuid(0), which
 * that kernel allows for AID_SHELL, then either run --fixpkg (unlink the
 * corrupt XML while caps are still live) or exec a shell.
 */
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/mount.h>
int main(int argc, char **argv)
{
	if (setgid(0) != 0) perror("setgid");
	if (setuid(0) != 0) { perror("setuid"); return 1; }
	if (argc > 1 && !strcmp(argv[1], "--commit-ckpt")) {
		if (mount("/dev/block/dm-7", "/data", "none",
			  MS_REMOUNT | MS_NOATIME | MS_NOSUID | MS_NODEV,
			  "checkpoint=enable") == 0)
			printf("CKPT: committed\n");
		else
			printf("CKPT: remount failed: %s\n", strerror(errno));
		return 0;
	}
	if (argc > 2 && !strcmp(argv[1], "--unlink")) {
		if (unlink(argv[2]) == 0)
			printf("UNLINK: removed %s\n", argv[2]);
		else
			printf("UNLINK: %s: %s\n", argv[2], strerror(errno));
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--fixpkg")) {
		if (unlink("/data/system/packages.xml") == 0)
			printf("FIXPKG: packages.xml removed\n");
		else
			printf("FIXPKG: unlink failed: %s\n", strerror(errno));
		if (unlink("/data/system/packages-backup.xml") != 0)
			printf("FIXPKG: backup unlink: %s\n", strerror(errno));
		return 0;
	}
	argv[0] = (char *)"sh";
	execv("/system/bin/sh", argv);
	perror("execv");
	return 1;
}
