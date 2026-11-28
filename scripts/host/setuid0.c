/* Tiny helper for the temporary 4.14 repair kernel: call setuid(0), which
 * that kernel allows for AID_SHELL, then exec a shell.  Not for normal boots.
 */
#include <unistd.h>
#include <stdio.h>
int main(int argc, char **argv)
{
	if (setgid(0) != 0) perror("setgid");
	if (setuid(0) != 0) { perror("setuid"); return 1; }
	argv[0] = (char *)"sh";
	execv("/system/bin/sh", argv);
	perror("execv");
	return 1;
}
