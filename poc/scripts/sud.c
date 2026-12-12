/*
 * sud - root command daemon for SH-51A (S3290).
 *
 * Started by the exploit's root child, so it inherits uid 0 *and* the full
 * capability set.  That is the part a setuid binary cannot give you: Android
 * clears the capability bounding set for shell and app processes, so an exec
 * of a setuid-root file yields euid 0 with CapEff=0 and nothing works.
 *
 * Listens on the abstract socket "@kagerou_su".  For each connection it checks
 * the peer's uid against the allowlist, then either
 *
 *   - runs the argv it was given (argc > 0), piping stdout/stderr back and
 *     appending a 4-byte exit code, or
 *   - opens a pty and hands the peer an interactive root shell (argc == 0),
 *     which is what a bare `su` asks for.
 *
 * The pty matters for interactive use: with plain pipes there is no line
 * discipline, so the shell gets no SIGINT/SIGTSTP from ^C/^Z and job control
 * does not work.  The client puts its own tty in raw mode, so all the editing
 * and signal generation happens on the remote side, exactly like ssh.
 *
 * Allowlist: /data/adb/su/allowlist, one uid per line.  uid 0, 1000 (system)
 * and 2000 (shell) are always allowed.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define SOCK_NAME "kagerou_su"
#define ALLOWLIST "/data/adb/su/allowlist"
#define MAX_ARGS 64
#define MAX_ARG_LEN 4096

static int uid_allowed(uid_t uid) {
  if (uid == 0 || uid == 1000 || uid == 2000) {
    return 1;
  }
  FILE *f = fopen(ALLOWLIST, "re");
  if (!f) {
    return 0;
  }
  char line[128];
  int ok = 0;
  while (fgets(line, sizeof line, f)) {
    char *p = line;
    while (*p == ' ' || *p == '\t') {
      p++;
    }
    if (*p == '#' || *p == '\n' || *p == '\0') {
      continue;
    }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end != p && (uid_t)v == uid) {
      ok = 1;
      break;
    }
  }
  fclose(f);
  return ok;
}

static int read_full(int fd, void *buf, size_t len) {
  char *p = buf;
  while (len) {
    ssize_t n = read(fd, p, len);
    if (n <= 0) {
      return -1;
    }
    p += n;
    len -= (size_t)n;
  }
  return 0;
}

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

static void send_status(int fd, int status) {
  int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  (void)!write_full(fd, &code, sizeof code);
  close(fd);
}

/* argc == 0: interactive session.  Allocate a pty, run sh -i on the slave,
   and relay bytes between the socket and the master. */
static void serve_pty(int fd) {
  struct winsize ws;
  memset(&ws, 0, sizeof ws);
  if (read_full(fd, &ws, sizeof ws) != 0) {
    close(fd);
    return;
  }

  int master = posix_openpt(O_RDWR | O_NOCTTY);
  if (master < 0) {
    const char *msg = "su: no pty available\n";
    (void)!write_full(fd, msg, strlen(msg));
    send_status(fd, 1 << 8);
    return;
  }
  if (grantpt(master) != 0 || unlockpt(master) != 0) {
    close(master);
    send_status(fd, 1 << 8);
    return;
  }
  char *name = ptsname(master);
  int slave = name ? open(name, O_RDWR | O_NOCTTY) : -1;
  if (slave < 0) {
    close(master);
    send_status(fd, 1 << 8);
    return;
  }
  if (ws.ws_row > 0 && ws.ws_col > 0) {
    ioctl(slave, TIOCSWINSZ, &ws);
  }

  pid_t pid = fork();
  if (pid == 0) {
    close(master);
    setsid();
    ioctl(slave, TIOCSCTTY, 0);
    dup2(slave, 0);
    dup2(slave, 1);
    dup2(slave, 2);
    if (slave > 2) {
      close(slave);
    }
    if (!getenv("TERM")) {
      setenv("TERM", "xterm-256color", 1);
    }
    setenv("USER", "root", 1);
    setenv("LOGNAME", "root", 1);
    execl("/system/bin/sh", "sh", "-i", (char *)NULL);
    _exit(127);
  }
  close(slave);
  if (pid < 0) {
    close(master);
    send_status(fd, 1 << 8);
    return;
  }

  char buf[4096];
  int stdin_open = 1;
  for (;;) {
    struct pollfd p[2];
    p[0].fd = stdin_open ? fd : -1;
    p[0].events = POLLIN;
    p[0].revents = 0;
    p[1].fd = master;
    p[1].events = POLLIN;
    p[1].revents = 0;

    if (poll(p, 2, -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
      ssize_t n = read(fd, buf, sizeof buf);
      if (n <= 0) {
        /* Peer closed its write side: pass an EOT so the shell exits. */
        stdin_open = 0;
        (void)!write_full(master, "\x04", 1);
      } else if (write_full(master, buf, (size_t)n) != 0) {
        break;
      }
    }
    if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
      ssize_t n = read(master, buf, sizeof buf);
      if (n <= 0) {
        break; /* shell exited and the slave side is gone */
      }
      if (write_full(fd, buf, (size_t)n) != 0) {
        break;
      }
    }
  }
  close(master);

  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  send_status(fd, status);
}

static void serve(int fd) {
  struct ucred cred = {0};
  socklen_t clen = sizeof cred;
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0) {
    close(fd);
    return;
  }

  unsigned int argc = 0;
  if (read_full(fd, &argc, sizeof argc) != 0 || argc > MAX_ARGS) {
    close(fd);
    return;
  }

  if (!uid_allowed(cred.uid)) {
    const char *msg = "su: uid is not on the allowlist\n";
    (void)!write_full(fd, msg, strlen(msg));
    send_status(fd, 1 << 8);
    return;
  }

  if (argc == 0) {
    serve_pty(fd);
    return;
  }

  char *argv[MAX_ARGS + 1] = {0};
  for (unsigned int i = 0; i < argc; i++) {
    unsigned int len = 0;
    if (read_full(fd, &len, sizeof len) != 0 || len >= MAX_ARG_LEN) {
      close(fd);
      return;
    }
    argv[i] = malloc(len + 1);
    if (!argv[i] || (len && read_full(fd, argv[i], len) != 0)) {
      close(fd);
      return;
    }
    argv[i][len] = '\0';
  }

  pid_t pid = fork();
  if (pid == 0) {
    dup2(fd, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2) {
      close(fd);
    }
    execvp(argv[0], argv);
    _exit(127);
  }

  int status = 0;
  if (pid > 0) {
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
  }
  send_status(fd, status);
  for (unsigned int i = 0; i < argc; i++) {
    free(argv[i]);
  }
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  signal(SIGHUP, SIG_IGN);

  /* One daemon per boot: if the name is taken, an earlier instance is alive. */
  int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (s < 0) {
    perror("socket");
    return 1;
  }
  struct sockaddr_un sa = {0};
  sa.sun_family = AF_UNIX;
  memcpy(sa.sun_path + 1, SOCK_NAME, strlen(SOCK_NAME));
  socklen_t slen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 +
                               strlen(SOCK_NAME));
  if (bind(s, (struct sockaddr *)&sa, slen) != 0) {
    fprintf(stderr, "sud: bind: %s (already running?)\n", strerror(errno));
    return 1;
  }
  if (listen(s, 16) != 0) {
    perror("listen");
    return 1;
  }

  pid_t d = fork();
  if (d < 0) {
    perror("fork");
    return 1;
  }
  if (d > 0) {
    return 0; /* parent returns so the exploit's child can exit */
  }
  setsid();
  int devnull = open("/dev/null", O_RDWR);
  if (devnull >= 0) {
    dup2(devnull, 0);
    dup2(devnull, 1);
    dup2(devnull, 2);
    if (devnull > 2) {
      close(devnull);
    }
  }

  for (;;) {
    int c = accept4(s, NULL, NULL, SOCK_CLOEXEC);
    if (c < 0) {
      if (errno == EINTR) {
        continue;
      }
      return 1;
    }
    if (fork() == 0) {
      close(s);
      serve(c);
      _exit(0);
    }
    close(c);
  }
}
