/* Tiny helper for the temporary 4.14 repair kernel: call setuid(0), which
 * that kernel allows for AID_SHELL, then perform the repair in-process
 * (capabilities are lost on exec) before optionally exec'ing a shell.
 */
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/mount.h>
#include <sys/reboot.h>

static void rm(const char *p)
{
	if (unlink(p) == 0) printf("RM: %s\n", p);
	else if (errno != ENOENT) printf("RM: %s: %s\n", p, strerror(errno));
}

int main(int argc, char **argv)
{
	if (setgid(0) != 0) perror("setgid");
	if (setuid(0) != 0) { perror("setuid"); return 1; }

	if (argc > 1 && !strcmp(argv[1], "--purge-pm")) {
		static const char *const files[] = {
			"/data/system/packages.xml",
			"/data/system/packages-backup.xml",
			"/data/system/package-cstats.list",
			"/data/system/package-usage.list",
			"/data/system/package-dex-usage.list",
			"/data/system/install_sessions.xml",
			"/data/system/package-restrictions.xml",
			"/metadata/vold/checkpoint",
		};
		unsigned i;
		for (i = 0; i < sizeof(files)/sizeof(files[0]); i++) rm(files[i]);
		int dfd = open("/data/system/package_cache", O_RDONLY | O_DIRECTORY);
		if (dfd >= 0) {
			DIR *d = fdopendir(dfd);
			if (d) {
				struct dirent *e;
				while ((e = readdir(d)) != NULL) {
					if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
					if (unlinkat(dfd, e->d_name, 0) == 0)
						printf("RM: package_cache/%s\n", e->d_name);
				}
				closedir(d);
			} else close(dfd);
		}
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--commit-ckpt")) {
		if (mount("/dev/block/dm-7", "/data", "none",
			  MS_REMOUNT | MS_NOATIME | MS_NOSUID | MS_NODEV,
			  "checkpoint=enable") == 0)
			printf("CKPT: committed\n");
		else
			printf("CKPT: remount failed: %s\n", strerror(errno));
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--fix-perms")) {
		const char *path = "/system/etc/permissions/privapp-permissions-com.ontim.cit.xml";
		if (mount("/dev/block/dm-5", "/", "ext4", MS_REMOUNT,
			  "rw,seclabel,relatime") != 0)
			printf("PERMS: remount / rw failed: %s\n", strerror(errno));
		int fd = open(path, O_RDWR);
		if (fd < 0) { printf("PERMS: open failed: %s\n", strerror(errno)); return 1; }
		char buf[8192];
		ssize_t n = read(fd, buf, sizeof(buf) - 1);
		if (n <= 0) { printf("PERMS: read failed\n"); close(fd); return 1; }
		buf[n] = 0;
		char *p = NULL, *q = buf;
		while ((q = strstr(q, "</permission>")) != NULL) { p = q; q++; }
		if (p) {
			*p = 0;
			if (ftruncate(fd, p - buf) == 0)
				printf("PERMS: truncated stray tag at %d\n", (int)(p - buf));
			else printf("PERMS: truncate failed: %s\n", strerror(errno));
		} else printf("PERMS: no stray tag found\n");
		close(fd);
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--reboot")) {
		printf("REBOOT\n");
		(void)reboot(0x1234567);
		return 0;
	}
	if (argc > 2 && !strcmp(argv[1], "--unlink")) {
		rm(argv[2]);
		return 0;
	}
	argv[0] = (char *)"sh";
	execv("/system/bin/sh", argv);
	perror("execv");
	return 1;
}
