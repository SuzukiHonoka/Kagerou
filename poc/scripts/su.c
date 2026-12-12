/*
 * su - client for the root daemon started by root.sh (see sud.c).
 *
 * This is not setuid and needs no privileges: it hands argv to @kagerou_su and
 * streams the result back.  A setuid binary cannot work here -- Android clears
 * the capability bounding set for shell and app processes, so an exec of a
 * setuid-root file gives euid 0 with CapEff=0, which is not enough to do
 * anything useful.  The daemon was started by the exploit's child and keeps the
 * full capability set.
 *
 *   su -c 'id'
 *   echo hi | su -c 'cat'
 *
 * The last four bytes the daemon sends are the child's exit status; everything
 * before them is its output.
 */
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define SOCK_NAME "kagerou_su"
#define MAX_ARGS 64

static int write_full(int fd, const void *buf, size_t len) {
  const char *p = buf;
  while (len) {
    ssize_t n = write(fd, p, len);
    if (n <= 0) {
      return -1;
    }
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

int main(int argc, char **argv) {
  char *cmd[MAX_ARGS + 1] = {0};
  int n = 0;

  if (argc >= 3 && strcmp(argv[1], "-c") == 0) {
    cmd[n++] = "/system/bin/sh";
    cmd[n++] = "-c";
    cmd[n++] = argv[2];
  } else if (argc >= 2 && strcmp(argv[1], "-h") == 0) {
    fprintf(stderr, "usage: su -c 'command'\n"
                    "       (interactive root shell: run root.sh -i)\n");
    return 0;
  } else if (argc > 1) {
    for (int i = 1; i < argc && n < MAX_ARGS; i++) {
      cmd[n++] = argv[i];
    }
  } else {
    fprintf(stderr, "su: no command; use -c 'cmd' or root.sh -i\n");
    return 2;
  }

  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    perror("socket");
    return 1;
  }
  struct sockaddr_un sa = {0};
  sa.sun_family = AF_UNIX;
  memcpy(sa.sun_path + 1, SOCK_NAME, strlen(SOCK_NAME));
  socklen_t slen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 +
                               strlen(SOCK_NAME));
  if (connect(fd, (struct sockaddr *)&sa, slen) != 0) {
    fprintf(stderr, "su: no root daemon (%s); run root.sh first\n",
            strerror(errno));
    return 1;
  }

  unsigned int count = (unsigned int)n;
  if (write_full(fd, &count, sizeof count) != 0) {
    return 1;
  }
  for (int i = 0; i < n; i++) {
    unsigned int len = (unsigned int)strlen(cmd[i]);
    if (write_full(fd, &len, sizeof len) != 0 ||
        write_full(fd, cmd[i], len) != 0) {
      return 1;
    }
  }

  /* Forward our stdin to the command, and close the write side at EOF so a
     command that reads stdin (cat, sh -s) terminates instead of blocking. */
  pid_t pump = fork();
  if (pump == 0) {
    char in[4096];
    ssize_t n;
    while ((n = read(0, in, sizeof in)) > 0) {
      if (write_full(fd, in, (size_t)n) != 0) {
        break;
      }
    }
    shutdown(fd, SHUT_WR);
    _exit(0);
  }

  unsigned char pending[4];
  int held = 0;
  unsigned char buf[8192];
  for (;;) {
    ssize_t got = read(fd, buf, sizeof buf);
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (got == 0) {
      break;
    }
    for (ssize_t i = 0; i < got; i++) {
      if (held < 4) {
        pending[held++] = buf[i];
      } else {
        if (write_full(1, pending, 1) != 0) {
          return 1;
        }
        pending[0] = pending[1];
        pending[1] = pending[2];
        pending[2] = pending[3];
        pending[3] = buf[i];
      }
    }
  }

  if (held != 4) {
    fprintf(stderr, "su: truncated reply from daemon\n");
    return 1;
  }
  int code;
  memcpy(&code, pending, sizeof code);
  if (pump > 0) {
    kill(pump, SIGTERM);
  }
  return code;
}
