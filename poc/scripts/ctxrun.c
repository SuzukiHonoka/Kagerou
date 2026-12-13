// ctxrun - write /proc/self/attr/current, then exec, in one task.
//
// The shell cannot do this: toybox forks for the redirection target, and
// proc_pid_attr_write() rejects any task that is not the writer
// (`current != task` -> EACCES).  Doing open+write+execve in a single process
// is the only shape that works.
//
// Usage: ctxrun <context> <prog> [args...]
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	int fd;
	ssize_t n;

	if (argc < 3) {
		fprintf(stderr, "usage: %s <context> <prog> [args...]\n", argv[0]);
		return 2;
	}

	fd = open("/proc/self/attr/current", O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "ctxrun: open attr/current: %s\n", strerror(errno));
		return 1;
	}
	n = write(fd, argv[1], strlen(argv[1]));
	if (n < 0) {
		fprintf(stderr, "ctxrun: setcon %s: %s (errno=%d)\n", argv[1],
			strerror(errno), errno);
		close(fd);
		return 1;
	}
	close(fd);
	fprintf(stderr, "ctxrun: ctx=%s uid=%d\n", argv[1], getuid());

	execv(argv[2], &argv[2]);
	fprintf(stderr, "ctxrun: exec %s: %s\n", argv[2], strerror(errno));
	return 1;
}
