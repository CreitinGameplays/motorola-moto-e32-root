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
#include <signal.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>

static void rm(const char *p)
{
	if (unlink(p) == 0) printf("RM: %s\n", p);
	else if (errno != ENOENT) printf("RM: %s: %s\n", p, strerror(errno));
}

static int copydir(const char *src, const char *dst);

static int copy_one(const char *src, const char *dst)
{
	struct stat st;
	if (lstat(src, &st) != 0) return -1;
	if (S_ISDIR(st.st_mode)) {
		mkdir(dst, 0755);
		DIR *d = opendir(src);
		if (!d) return -1;
		struct dirent *e;
		while ((e = readdir(d)) != NULL) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
			char s[1024], t[1024];
			snprintf(s, sizeof(s), "%s/%s", src, e->d_name);
			snprintf(t, sizeof(t), "%s/%s", dst, e->d_name);
			(void)copy_one(s, t);
		}
		closedir(d);
		return 0;
	}
	int in = open(src, O_RDONLY);
	if (in < 0) return -1;
	int out = open(dst, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (out < 0) { close(in); return -1; }
	char buf[8192]; ssize_t n;
	while ((n = read(in, buf, sizeof(buf))) > 0)
		(void)write(out, buf, (size_t)n);
	close(in); close(out);
	return 0;
}

static int copydir(const char *src, const char *dst)
{
	int rc = copy_one(src, dst);
	printf("CPDIR: %s -> %s: %s\n", src, dst, rc == 0 ? "ok" : "failed");
	return rc == 0 ? 0 : 1;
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
		/* /data's dm device changes across boots; take it from /proc/mounts */
		char dev[256] = {};
		FILE *f = fopen("/proc/mounts", "r");
		if (f) {
			char line[1024], d[256], mnt[256];
			while (fgets(line, sizeof(line), f)) {
				if (sscanf(line, "%255s %255s", d, mnt) == 2 &&
				    !strcmp(mnt, "/data")) {
					snprintf(dev, sizeof(dev), "%s", d);
					break;
				}
			}
			fclose(f);
		}
		if (!dev[0]) {
			printf("CKPT: /data not found in /proc/mounts\n");
			return 1;
		}
		if (mount(dev, "/data", "none",
			  MS_REMOUNT | MS_NOATIME | MS_NOSUID | MS_NODEV,
			  "checkpoint=enable") == 0)
			printf("CKPT: committed (%s)\n", dev);
		else
			printf("CKPT: remount %s failed: %s\n", dev, strerror(errno));
		return 0;
	}
	if (argc > 2 && !strcmp(argv[1], "--cat")) {
		int fd = open(argv[2], O_RDONLY);
		if (fd < 0) { printf("CAT: %s: %s\n", argv[2], strerror(errno)); return 1; }
		char buf[4096];
		ssize_t n;
		while ((n = read(fd, buf, sizeof(buf))) > 0)
			(void)write(STDOUT_FILENO, buf, (size_t)n);
		close(fd);
		return 0;
	}
	if (argc > 2 && !strcmp(argv[1], "--mkdirs")) {
		char tmp[512], *p;
		snprintf(tmp, sizeof(tmp), "%s", argv[2]);
		for (p = tmp + 1; *p; p++) {
			if (*p != '/') continue;
			*p = 0;
			if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
				printf("MKDIR: %s: %s\n", tmp, strerror(errno));
			*p = '/';
		}
		if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
			printf("MKDIR: %s: %s\n", tmp, strerror(errno));
		else printf("MKDIR: %s\n", tmp);
		return 0;
	}
	if (argc > 3 && !strcmp(argv[1], "--cp-dir")) {
		/* recursive copy: sets mode, follows symlinks as plain files */
		/* implemented below via helper thread-free recursion */
		return copydir(argv[2], argv[3]);
	}
	if (argc > 3 && !strcmp(argv[1], "--cp")) {
		int in = open(argv[2], O_RDONLY);
		if (in < 0) { printf("CP: src: %s\n", strerror(errno)); return 1; }
		int out = open(argv[3], O_CREAT | O_TRUNC | O_WRONLY, 0755);
		if (out < 0) { printf("CP: dst: %s\n", strerror(errno)); close(in); return 1; }
		char buf[8192]; ssize_t n;
		while ((n = read(in, buf, sizeof(buf))) > 0)
			(void)write(out, buf, (size_t)n);
		close(in); close(out);
		printf("CP: %s -> %s\n", argv[2], argv[3]);
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--gen-restrictions")) {
		int fd = open("/data/system/packages.xml", O_RDONLY);
		if (fd < 0) { printf("GEN: packages.xml: %s\n", strerror(errno)); return 1; }
		size_t cap = 2 << 20, len = 0;
		char *buf = malloc(cap);
		if (!buf) { close(fd); return 1; }
		ssize_t n;
		while ((n = read(fd, buf + len, cap - len - 1)) > 0) len += (size_t)n;
		buf[len] = 0;
		close(fd);
		int out = open("/data/system/users/0/package-restrictions.xml",
				O_CREAT | O_TRUNC | O_WRONLY, 0660);
		if (out < 0) { printf("GEN: restrictions: %s\n", strerror(errno)); free(buf); return 1; }
		const char *head = "<?xml version='1.0' encoding='utf-8' standalone='yes' ?>\n<package-restrictions>\n";
		(void)write(out, head, strlen(head));
		unsigned count = 0;
		char *p = buf;
		while ((p = strstr(p, "<package name=\"")) != NULL) {
			p += strlen("<package name=\"");
			char *end = strchr(p, '"');
			if (!end || end - p > 200) break;
			char line[256];
			int k = snprintf(line, sizeof(line), "    <pkg name=\"%.*s\" />\n", (int)(end - p), p);
			if (k > 0) (void)write(out, line, (size_t)k);
			count++;
			p = end;
		}
		const char *tail = "</package-restrictions>\n";
		(void)write(out, tail, strlen(tail));
		close(out); free(buf);
		static const char *const stale[] = {
			"/data/system/users/0/package-restrictions-backup.xml",
			"/data/system/users/0/package-restrictions.xml.reservecopy",
			"/data/system/users/0/package-restrictions-backup-oplus.xml",
		};
		unsigned i;
		for (i = 0; i < sizeof(stale) / sizeof(stale[0]); i++) rm(stale[i]);
		printf("GEN: %u package restrictions written\n", count);
		return 0;
	}
	if (argc > 4 && !strcmp(argv[1], "--replace")) {
		int fd = open(argv[2], O_RDWR);
		if (fd < 0) { printf("REPLACE: %s\n", strerror(errno)); return 1; }
		size_t cap = 1 << 21, len = 0;
		char *buf = malloc(cap);
		if (!buf) { close(fd); return 1; }
		ssize_t n;
		while ((n = read(fd, buf + len, cap - len - 1)) > 0) {
			len += (size_t)n;
			if (len >= cap - 1) break;
		}
		buf[len] = 0;
		const char *from = argv[3], *to = argv[4];
		size_t fl = strlen(from), tl = strlen(to);
		size_t count = 0, pos = 0;
		while (fl && pos + fl <= len) {
			char *hit = strstr(buf + pos, from);
			if (!hit) break;
			size_t at = (size_t)(hit - buf);
			if (tl != fl && len + tl - fl >= cap) break;
			memmove(buf + at + tl, buf + at + fl, len - at - fl);
			memcpy(buf + at, to, tl);
			len += tl - fl;
			buf[len] = 0;
			pos = at + tl;
			count++;
		}
		lseek(fd, 0, SEEK_SET);
		if (ftruncate(fd, (off_t)len) == 0 && write(fd, buf, len) == (ssize_t)len)
			printf("REPLACE: %zu occurrences\n", count);
		else printf("REPLACE: write failed: %s\n", strerror(errno));
		free(buf); close(fd);
		return 0;
	}
	if (argc > 3 && !strcmp(argv[1], "--write")) {
		int fd = open(argv[2], O_CREAT | O_TRUNC | O_WRONLY, 0755);
		if (fd < 0) { printf("WRITE: %s\n", strerror(errno)); return 1; }
		size_t n = strlen(argv[3]);
		(void)write(fd, argv[3], n);
		close(fd);
		printf("WRITE: %s (%zu bytes)\n", argv[2], n);
		return 0;
	}
	if (argc > 2 && !strcmp(argv[1], "--ls")) {
		DIR *d = opendir(argv[2]);
		if (!d) { printf("LS: %s: %s\n", argv[2], strerror(errno)); return 1; }
		struct dirent *e;
		while ((e = readdir(d)) != NULL) printf("%s\n", e->d_name);
		closedir(d);
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--bind-perms")) {
		const char *src = "/data/local/tmp/ontim_fixed.xml";
		const char *dst = "/system/etc/permissions/privapp-permissions-com.ontim.cit.xml";
		int fd = open(dst, O_RDONLY);
		if (fd < 0) { printf("BIND: open dst failed\n"); return 1; }
		char buf[8192];
		ssize_t n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n <= 0) { printf("BIND: read failed\n"); return 1; }
		buf[n] = 0;
		char *p = NULL, *q = buf;
		while ((q = strstr(q, "</permission>")) != NULL) { p = q; q++; }
		if (p) *p = 0;
		int w = open(src, O_CREAT | O_TRUNC | O_WRONLY, 0644);
		if (w < 0) { printf("BIND: create src failed\n"); return 1; }
		ssize_t keep = p ? (p - buf) : n;
		(void)write(w, buf, keep);
		const char *tail = "\n</permissions>\n";
		(void)write(w, tail, strlen(tail));
		close(w);
		if (mount(src, dst, NULL, MS_BIND, NULL) == 0)
			printf("BIND: fixed XML mounted over vendor file\n");
		else printf("BIND: mount failed: %s\n", strerror(errno));
		const char *jsrc = "/data/local/tmp/services_patched.jar";
		const char *jdst = "/system/framework/services.jar";
		if (mount(jsrc, jdst, NULL, MS_BIND, NULL) == 0)
			printf("BIND: patched services.jar mounted\n");
		else printf("BIND: services.jar mount failed: %s\n", strerror(errno));
		return 0;
	}
	if (argc > 1 && !strcmp(argv[1], "--restart-ss")) {
		DIR *d = opendir("/proc");
		if (d) {
			struct dirent *e;
			while ((e = readdir(d)) != NULL) {
				if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
				char p[64], c[64] = {};
				snprintf(p, sizeof(p), "/proc/%s/comm", e->d_name);
				int fd = open(p, O_RDONLY);
				if (fd >= 0) { ssize_t r = read(fd, c, sizeof(c)-1); close(fd); if (r > 0) c[r] = 0; }
				if (!strcmp(c, "system_server")) {
					printf("RESTART: killing pid %s\n", e->d_name);
					kill(atoi(e->d_name), 9);
				}
			}
			closedir(d);
		}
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
