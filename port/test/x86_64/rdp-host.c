/* Run the real MEECHO server as a non-root user in the disposable guest. */
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int
main(void)
{
	if (setgroups(0, NULL) || setgid(1001) || setuid(1001) ||
	    setenv("HOME", "/tmp", 1)) {
		perror("rdp-host");
		return 1;
	}
	execl("/usr/bin/rdp", "rdp", "--serve", "127.0.0.1:3389",
	    "/test.pem", "/test.key", "/account", (char *)NULL);
	perror("exec rdp");
	return 1;
}
