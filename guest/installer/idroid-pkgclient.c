// SPDX-License-Identifier: GPL-3.0-or-later

// Caller-authenticated client helper staged as Sileo.app/giveMeRoot and as the
// direct Sileo reboot/respring helpers (/var/jb/usr/bin/{sbreload,ldrestart,launchctl}
// and /var/jb/sbin/reboot).
//
// When invoked by Sileo.app/Sileo, forwards the request over /private/var/idroid/pkgd.sock
// to root idroid-installd (which independently verifies peer + parent via LOCAL_PEERPID).
// When one of the reboot helpers is invoked by a root process (e.g. a dpkg postinst
// running under idroid-installd), it performs the userspace restart directly.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

// The host test (tests/host/pkgclientcallertest.cpp) compiles this file with its own answers
// for the Darwin calls, so the Apple headers and the libproc declarations are left out there.
#ifndef IDROID_PKGCLIENT_HOST
#include <mach-o/dyld.h>

extern int proc_pidpath(int pid, void *buffer, uint32_t buffersize);
extern int proc_listpids(uint32_t type, uint32_t typeinfo, void *buffer, int buffersize);
#endif

static const char kPkgSock[] = "/private/var/idroid/pkgd.sock";
static const uint32_t kPkgMagic = 0x4944504Bu;  // "IDPK"
static const uint32_t kMaxArgs = 256u;
static const uint32_t kMaxArgLen = 16384u;

static int write_all(int fd, const void *buf, size_t len) {
  const uint8_t *p = (const uint8_t *)buf;
  while (len > 0) {
    ssize_t n = write(fd, p, len);
    if (n < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    p += (size_t)n;
    len -= (size_t)n;
  }
  return 0;
}

static int read_all(int fd, void *buf, size_t len) {
  uint8_t *p = (uint8_t *)buf;
  while (len > 0) {
    ssize_t n = read(fd, p, len);
    if (n < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (n == 0) return -1;
    p += (size_t)n;
    len -= (size_t)n;
  }
  return 0;
}

static int is_sileo_app_parent(const char *parent_real) {
  static const char kContainerPrefix[] = "/private/var/containers/Bundle/Application/";
  static const char kJbAppsPrefix[] = "/private/var/jb/Applications/";
  static const char kSileoSuffix[] = "/Sileo.app/Sileo";
  size_t len = strlen(parent_real);
  size_t slen = sizeof(kSileoSuffix) - 1;
  if (len <= slen || strcmp(parent_real + len - slen, kSileoSuffix) != 0) return 0;
  return strncmp(parent_real, kContainerPrefix, sizeof(kContainerPrefix) - 1) == 0 ||
         strncmp(parent_real, kJbAppsPrefix, sizeof(kJbAppsPrefix) - 1) == 0;
}

// Any app installed under /var/jb/Applications or in a container may ask for a respring: the
// package managers besides Sileo (Zebra runs /var/jb/usr/bin/sbreload) and an app whose tweak
// asks to reload SpringBoard. The caller must be the bundle's own executable
// (<Name>.app/<Name>), and only the reboot helpers take this path: a request to install or
// remove packages still needs Sileo (see verify_caller).
static int is_jb_app_parent(const char *parent_real) {
  static const char kContainerPrefix[] = "/private/var/containers/Bundle/Application/";
  static const char kJbAppsPrefix[] = "/private/var/jb/Applications/";
  if (strncmp(parent_real, kContainerPrefix, sizeof(kContainerPrefix) - 1) != 0 &&
      strncmp(parent_real, kJbAppsPrefix, sizeof(kJbAppsPrefix) - 1) != 0)
    return 0;
  const char *slash = strrchr(parent_real, '/');
  if (!slash || slash == parent_real) return 0;
  const char *base = slash + 1;
  const char *prev = slash - 1;
  while (prev > parent_real && *prev != '/') --prev;
  const char *app = prev == parent_real ? prev : prev + 1;  // "<Name>.app"
  size_t app_len = (size_t)(slash - app);
  static const char kAppExt[] = ".app";
  if (app_len <= sizeof(kAppExt) - 1 ||
      strncmp(app + app_len - (sizeof(kAppExt) - 1), kAppExt, sizeof(kAppExt) - 1) != 0)
    return 0;
  size_t name_len = app_len - (sizeof(kAppExt) - 1);
  return strlen(base) == name_len && strncmp(base, app, name_len) == 0;
}

static int is_direct_reboot_helper(const char *self_real) {
  return strcmp(self_real, "/private/var/jb/usr/bin/sbreload") == 0 ||
         strcmp(self_real, "/private/var/jb/usr/bin/ldrestart") == 0 ||
         strcmp(self_real, "/private/var/jb/usr/bin/launchctl") == 0 ||
         strcmp(self_real, "/private/var/jb/sbin/reboot") == 0;
}

// The highest pid a guest process can have (kernel/proc.h's kMaxProcs: the process table
// holds no more, and pids are handed out from 100). A scan past it finds nothing.
#define PKGCLIENT_MAX_PID 512

// Kills the process whose executable is `target` (a guest path).
//
// proc_listpids answers with the whole process table only for root: on iOS a non-root
// caller is given itself alone, and the same holds for KERN_PROC (bsd_proc.cpp's
// proc_listpids, bsd_sysctl.cpp's kern_proc_list, tests/guest/fork.c). This runs as the
// app's user, so the table is not the way to find the process. proc_pidpath is: the path of
// another pid is answered for any caller (bsd_proc.cpp's PROC_PIDPATHINFO has no can_inspect
// check), and the pid range is small (PKGCLIENT_MAX_PID), so the scan is a few hundred calls.
//
// Signalling it is allowed: SpringBoard, Preferences and Sileo run as mobile, as this does,
// and proc.cpp's may_signal_locked lets a process signal one of its own uid.
static void kill_userspace_target(const char *target, int exact) {
  // Root still has the whole table, and asks for it first: the scan is the fallback.
  int bytes = proc_listpids(1 /* PROC_ALL_PIDS */, 0, NULL, 0);
  if (bytes > 0) {
    size_t count = (size_t)bytes / sizeof(int32_t) + 32;
    int32_t *pids = (int32_t *)calloc(count, sizeof(int32_t));
    if (pids) {
      int got = proc_listpids(1, 0, pids, (int)(count * sizeof(int32_t)));
      size_t n = got > 0 ? (size_t)got / sizeof(int32_t) : 0;
      for (size_t i = 0; i < n; ++i) {
        if (pids[i] <= 1) continue;
        char p[4096];
        if (proc_pidpath(pids[i], p, (uint32_t)sizeof p) > 0 &&
            (exact ? strcmp(p, target) == 0 : strstr(p, target) != NULL)) {
          kill(pids[i], SIGKILL);
        }
      }
      free(pids);
      if (n > 1) return;  // the table was ours: nothing was hidden from it
    }
  }
  for (int pid = 2; pid < PKGCLIENT_MAX_PID; ++pid) {
    char p[4096];
    if (proc_pidpath(pid, p, (uint32_t)sizeof p) <= 0) continue;
    if (exact ? strcmp(p, target) == 0 : strstr(p, target) != NULL) kill(pid, SIGKILL);
  }
}

static void kill_userspace_as_root(void) {
  kill_userspace_target("/Applications/Preferences.app/Preferences", 1);
  kill_userspace_target("/System/Library/CoreServices/SpringBoard.app/SpringBoard", 1);
  kill_userspace_target("/Sileo.app/Sileo", 0);
}

static void kill_backboardd(void) {
  kill_userspace_target("/usr/libexec/backboardd", 1);
}

// What a launchctl subcommand this cannot do is told: a package that loads its daemon
// through launchctl gets the reason, not a silent success. launchd here is the firmware's,
// unpatched: it reads its jobs from /System/Library/xpc/launchd.plist only and has no
// bootstrap domain for /var/jb, so a job a package has put in LaunchDaemons cannot be
// loaded into the running system. fwprep job -packages puts it in that cache for the next
// boot (tools/fwprep/pkgjobs.go, docs/development.md).
static int launchctl_unsupported(const char *sub) {
  fprintf(stderr,
          "launchctl: %s is not supported here: launchd loads its jobs from its cache at boot,\n"
          "  so a job in /var/jb/Library/LaunchDaemons starts at the next boot, not now\n",
          sub);
  return 1;
}

static int run_direct_reboot_as_root(const char *self_real, int argc, char **argv) {
  const char *base = strrchr(self_real, '/');
  base = base ? base + 1 : self_real;
  if (strcmp(base, "launchctl") == 0) {
    if (argc < 2) return launchctl_unsupported("(no subcommand)");
    if (strcmp(argv[1], "reboot") == 0) {
      kill_userspace_as_root();
      return 0;
    }
    if (strcmp(argv[1], "kickstart") == 0 || strcmp(argv[1], "stop") == 0) {
      for (int i = 2; i < argc; ++i) {
        // SpringBoard is what a respring restarts. backboardd is the same request written
        // another way (Zebra's fallback): it draws the screen and launchd keeps it alive, so
        // ending it reloads the UI just as sbreload does. Only that one process is ended
        // then, not the userspace kill SpringBoard's own name asks for.
        if (strcasestr(argv[i], "SpringBoard") != NULL) {
          kill_userspace_as_root();
          return 0;
        }
        if (strcasestr(argv[i], "backboardd") != NULL) {
          kill_backboardd();
          return 0;
        }
      }
      // A kickstart or stop of some other service: nothing here can do it.
      return launchctl_unsupported(argv[1]);
    }
    // load, unload, bootstrap, bootout, enable, disable, list, print: none of these can be
    // answered by a launchctl that is not launchd's own. Saying so beats returning 0, which
    // reads to the caller as a job that loaded and then never ran.
    return launchctl_unsupported(argv[1]);
  }
  kill_userspace_as_root();
  return 0;
}

static int verify_caller(char *self_real, size_t self_cap, int *out_direct_helper) {
  *out_direct_helper = 0;
  char self_raw[PATH_MAX];
  uint32_t sz = (uint32_t)sizeof self_raw;
  if (_NSGetExecutablePath(self_raw, &sz) != 0) return 0;

  char resolved[PATH_MAX];
  if (!realpath(self_raw, resolved)) return 0;
  if (strlen(resolved) >= self_cap) return 0;
  strcpy(self_real, resolved);

  char parent_raw[PATH_MAX];
  char parent_real[PATH_MAX];
  int have_parent = (proc_pidpath(getppid(), parent_raw, (uint32_t)sizeof parent_raw) > 0 &&
                     realpath(parent_raw, parent_real) != NULL);

  if (is_direct_reboot_helper(self_real)) {
    *out_direct_helper = 1;
    // Sileo keeps the pkgd round-trip it has always had. Any other app asking for a
    // respring (Zebra's sbreload, a tweak's app) is answered here, the same as the
    // euid 0 case: the request is only a restart, and pkgd's own peer check would
    // refuse a caller that is not Sileo.
    if (have_parent && is_sileo_app_parent(parent_real)) return 1;
    if (geteuid() == 0) return 2;
    if (have_parent && is_jb_app_parent(parent_real)) return 2;
    return 0;
  }

  const char *slash = strrchr(self_real, '/');
  if (!slash || strcmp(slash + 1, "giveMeRoot") != 0) return 0;

  size_t dir_len = (size_t)(slash - self_real);
  static const char kAppSuffix[] = "/Sileo.app";
  size_t suffix_len = sizeof(kAppSuffix) - 1;
  if (dir_len < suffix_len || memcmp(self_real + dir_len - suffix_len, kAppSuffix, suffix_len) != 0)
    return 0;

  if (!have_parent) return 0;

  char expected_parent[PATH_MAX];
  if (dir_len + 7 >= sizeof expected_parent) return 0;
  memcpy(expected_parent, self_real, dir_len);
  memcpy(expected_parent + dir_len, "/Sileo", 7);

  return strcmp(parent_real, expected_parent) == 0 ? 1 : 0;
}

int main(int argc, char **argv) {
  char self_real[PATH_MAX];
  int direct_helper = 0;
  int auth = verify_caller(self_real, sizeof self_real, &direct_helper);
  if (auth == 0) {
    fprintf(stderr, "idroid-pkgclient: unauthorized caller\n");
    return 1;
  }
  if (auth == 2 && direct_helper) {
    return run_direct_reboot_as_root(self_real, argc, argv);
  }

  uint32_t send_argc = direct_helper ? (uint32_t)argc : (uint32_t)(argc > 0 ? argc - 1 : 0);
  if (send_argc == 0 || send_argc > kMaxArgs) {
    fprintf(stderr, "idroid-pkgclient: invalid arguments\n");
    return 1;
  }

  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    perror("idroid-pkgclient: socket");
    return 1;
  }

  struct sockaddr_un addr;
  memset(&addr, 0, sizeof addr);
  addr.sun_family = AF_UNIX;
  snprintf(addr.sun_path, sizeof addr.sun_path, "%s", kPkgSock);
  if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
    perror("idroid-pkgclient: connect");
    close(fd);
    return 1;
  }

  uint32_t header[2] = {kPkgMagic, send_argc};
  if (write_all(fd, header, sizeof header) != 0) {
    close(fd);
    return 1;
  }
  for (uint32_t i = 0; i < send_argc; ++i) {
    const char *arg = (direct_helper && i == 0) ? self_real : argv[direct_helper ? (int)i : (int)(i + 1)];
    size_t len = strlen(arg);
    if (len > kMaxArgLen) {
      fprintf(stderr, "idroid-pkgclient: argument too long\n");
      close(fd);
      return 1;
    }
    uint32_t n = (uint32_t)len;
    if (write_all(fd, &n, sizeof n) != 0 || (n > 0 && write_all(fd, arg, n) != 0)) {
      close(fd);
      return 1;
    }
  }
  shutdown(fd, SHUT_WR);

  int has_fd5 = (fcntl(5, F_GETFD) != -1);
  int has_fd6 = (fcntl(6, F_GETFD) != -1);

  int exit_code = 1;
  uint8_t buf[4096];
  for (;;) {
    uint8_t frame[5];
    if (read_all(fd, frame, sizeof frame) != 0) break;
    uint8_t tag = frame[0];
    uint32_t len = 0;
    memcpy(&len, frame + 1, sizeof len);
    if (tag == 'X') {
      if (len == sizeof(int32_t)) {
        int32_t st = 1;
        if (read_all(fd, &st, sizeof st) == 0) exit_code = (int)st;
      }
      break;
    }
    int out_fd = STDERR_FILENO;
    if (tag == 'O') out_fd = STDOUT_FILENO;
    else if (tag == '5') out_fd = has_fd5 ? 5 : -1;
    else if (tag == '6') out_fd = has_fd6 ? 6 : -1;
    uint32_t rem = len;
    while (rem > 0) {
      uint32_t chunk = rem > sizeof buf ? (uint32_t)sizeof buf : rem;
      if (read_all(fd, buf, chunk) != 0) {
        close(fd);
        return exit_code;
      }
      if (out_fd >= 0) (void)write_all(out_fd, buf, chunk);
      rem -= chunk;
    }
  }

  close(fd);
  return exit_code;
}
