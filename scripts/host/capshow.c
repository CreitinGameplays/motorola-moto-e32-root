#include <stdio.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/capability.h>
int main(void)
{
	struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct d[2] = {};
	if (syscall(SYS_capget, &h, d)) { perror("capget"); return 1; }
	printf("eff=%08x,%08x perm=%08x,%08x inh=%08x,%08x\n",
	       d[0].effective, d[1].effective, d[0].permitted, d[1].permitted,
	       d[0].inheritable, d[1].inheritable);
	printf("uid=%d gid=%d\n", getuid(), getgid());
	return 0;
}
