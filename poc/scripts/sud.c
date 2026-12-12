/*
 * sud - root command daemon for SH-51A (S3290).
 *
 * Started by the exploit's root child, so it inherits uid 0 *and* the full
 * capability set.  That is the part a setuid binary cannot give you: Android
 * clears the capability bounding set for shell and app processes, so an exec
 * of a setuid-root file yields euid 0 with CapEff=0 and nothing works.
 *
 * Listens on the abstract socket "@kagerou_su".  For each connection it checks
 * the peer's uid against the allowlist, then runs the argv it was given with
 * full privileges, piping stdout/stderr back and appending a 4-byte exit code.
 *
 * Allowlist: /data/adb/su/allowlist, one uid per line.  uid 0, 1000 (system)
 * and 2000 (shell) are always allowed.
 */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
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

static void serve(int fd) {
  struct ucred cred = {0};
  socklen_t clen = sizeof cred;
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0) {
    close(fd);
    return;
  }

  unsigned int argc = 0;
  if (read_full(fd, &argc, sizeof argc) != 0 || argc == 0 || argc > MAX_ARGS) {
    close(fd);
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

  if (!uid_allowed(cred.uid)) {
    const char *msg = "su: uid is not on the allowlist\n";
    (void)!write(fd, msg, strlen(msg));
    int code = 1;
    (void)!write(fd, &code, sizeof code);
    close(fd);
    return;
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
  int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  (void)!write(fd, &code, sizeof code);
  close(fd);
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
