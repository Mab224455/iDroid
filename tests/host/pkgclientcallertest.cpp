// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host test of idroid-pkgclient's caller verification: who may ask for a respring, and which
// answer (forward to pkgd, or restart the userspace here) each caller gets. The Darwin calls
// it reads (the executable's own path, the parent's path, the effective uid) are supplied by
// this file, so the decision table is exercised without a device. The case it locks in is
// Zebra's: a package manager that is not Sileo runs sbreload from its own bundle, and that has
// to restart the userspace rather than be forwarded to pkgd (which refuses a caller that is
// not Sileo) or be refused.
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// The Darwin calls the client makes, declared here for the host build (the client leaves them
// out under IDROID_PKGCLIENT_HOST) and defined below from the variables this test sets.
int _NSGetExecutablePath(char *buf, uint32_t *size);
int proc_pidpath(int pid, void *buffer, uint32_t buffersize);
int proc_listpids(uint32_t type, uint32_t typeinfo, void *buffer, int buffersize);
extern "C" int kill(int pid, int sig);

// A fake process table for the kill path: the pid the caller is, and the path of every pid
// that has one. kFakePids is past the largest pid a guest process can have.
#define kFakePids 512
extern const char *g_fakePath[kFakePids];
extern int g_selfPid;

// The client's own file, with main() renamed so this test can call the statics.
#define main pkgclient_main
#include "../../guest/installer/idroid-pkgclient.c"
#undef main

// --- the Darwin calls the client makes, answered from the variables below -------------------

static const char *g_self;    // what _NSGetExecutablePath returns
static const char *g_parent;  // what proc_pidpath(getppid()) returns (NULL: no answer)
static int g_euid;            // geteuid()

const char *g_fakePath[kFakePids];
int g_selfPid = 300;
int g_parentPid = 299;

int getppid(void) { return g_parentPid; }

int _NSGetExecutablePath(char *buf, uint32_t *size) {
  size_t n = strlen(g_self) + 1;
  if (*size < n) { *size = (uint32_t)n; return -1; }
  memcpy(buf, g_self, n);
  *size = (uint32_t)n;
  return 0;
}

char *realpath(const char *path, char *resolved) {
  // The client passes copies of the paths, not the pointers this file handed out.
  if (g_self != NULL && strcmp(path, g_self) == 0) {
    strcpy(resolved, g_self);
    return resolved;
  }
  if (g_parent != NULL && strcmp(path, g_parent) == 0) {
    strcpy(resolved, g_parent);
    return resolved;
  }
  return NULL;
}

int proc_pidpath(int pid, void *buffer, uint32_t buffersize) {
  // The caller verification asks for the parent's path (by the pid getppid() gave it); the
  // kill path asks by pid from the fake table. Both are the same call on the device.
  const char *path = NULL;
  if (pid == g_parentPid) path = g_parent;
  else if (pid >= 0 && pid < kFakePids) path = g_fakePath[pid];
  if (path == NULL) return 0;
  size_t n = strlen(path) + 1;
  if (n > buffersize) return 0;
  memcpy(buffer, path, n);
  return (int)n;
}

unsigned geteuid(void) { return (unsigned)g_euid; }

// The whole table, for a root caller: the pids that have a path. A non-root caller gets the
// caller alone, as ikernel answers (bsd_proc.cpp's proc_listpids).
int proc_listpids(uint32_t type, uint32_t typeinfo, void *buffer, int buffersize) {
  (void)typeinfo;
  int32_t pids[kFakePids];
  int n = 0;
  if (type != 1) return 0;
  if (g_euid == 0) {
    for (int i = 2; i < kFakePids; ++i)
      if (g_fakePath[i]) pids[n++] = i;
  } else {
    pids[n++] = g_selfPid;
  }
  if (!buffer) return (n + 20) * (int)sizeof(int32_t);
  int fit = buffersize / (int)sizeof(int32_t);
  if (fit < n) n = fit;
  memcpy(buffer, pids, (size_t)n * sizeof(int32_t));
  return n * (int)sizeof(int32_t);
}

// The signals the client sent, in order.
int g_killed[kFakePids];
int g_killedCount;
int kill(int pid, int sig) {
  if (g_killedCount < kFakePids) g_killed[g_killedCount++] = pid;
  (void)sig;
  return 0;
}

// --- the decision table ---------------------------------------------------------------------

static int fails;
static void want(const char *self, const char *parent, int euid, int expect_auth,
                 int expect_direct, const char *what) {
  g_self = self;
  g_parent = parent;
  g_euid = euid;
  char self_real[PATH_MAX];
  int direct = -1;
  int auth = verify_caller(self_real, sizeof self_real, &direct);
  int ok = auth == expect_auth && direct == expect_direct;
  if (!ok) ++fails;
  printf("%s auth=%d direct=%d want auth=%d direct=%d  %s\n",
         ok ? "ok  " : "FAIL", auth, direct, expect_auth, expect_direct, what);
}

int main(void) {
  const char *sbreload = "/private/var/jb/usr/bin/sbreload";
  const char *launchctl = "/private/var/jb/usr/bin/launchctl";
  const char *zebra = "/private/var/jb/Applications/Zebra.app/Zebra";
  const char *sileo = "/private/var/jb/Applications/Sileo.app/Sileo";
  const char *other = "/private/var/jb/Applications/NewTerm.app/NewTerm";
  const char *nobody = "/usr/libexec/somethingd";

  // Sileo keeps the pkgd round-trip (auth 1: forward the request to installd).
  want(sbreload, sileo, 501, 1, 1, "Sileo's sbreload is forwarded to pkgd");
  want(launchctl, sileo, 501, 1, 1, "Sileo's launchctl is forwarded to pkgd");

  // Zebra's "Restart SpringBoard": this is the bug. It must be answered here (auth 2), not
  // forwarded (pkgd would refuse a caller that is not Sileo), and not refused (auth 0).
  want(sbreload, zebra, 501, 2, 1, "Zebra's sbreload restarts the userspace here");
  want(launchctl, zebra, 501, 2, 1, "Zebra's launchctl restarts the userspace here");

  // Any other jailbreak app asking for a respring, and a container app.
  want(sbreload, other, 501, 2, 1, "another jb app's sbreload restarts the userspace here");
  want(sbreload, "/private/var/containers/Bundle/Application/X/Some.app/Some", 501, 2, 1,
       "a container app's sbreload restarts the userspace here");

  // Root (a dpkg postinst under installd) still restarts the userspace directly.
  want(sbreload, nobody, 0, 2, 1, "root's sbreload restarts the userspace here");
  want(launchctl, nobody, 0, 2, 1, "root's launchctl restarts the userspace here");

  // A process that is not a jb app, not root, is still refused.
  want(sbreload, nobody, 501, 0, 1, "a non-app, non-root caller is refused");
  want(sbreload, "/Applications/Preferences.app/Preferences", 501, 0, 1,
       "a system app's sbreload is refused");
  // No parent answer at all: only root gets through.
  want(sbreload, NULL, 501, 0, 1, "a caller whose parent cannot be read is refused");
  want(sbreload, NULL, 0, 2, 1, "root without a readable parent still restarts");

  // giveMeRoot stays Sileo-only: package operations are not opened up to other apps.
  const char *give = "/private/var/jb/Applications/Sileo.app/giveMeRoot";
  want(give, sileo, 501, 1, 0, "Sileo's giveMeRoot is accepted");
  want(give, zebra, 501, 0, 0, "Zebra's giveMeRoot is refused");
  want(give, nobody, 0, 0, 0, "root's giveMeRoot is refused (it is not a reboot helper)");

  // A helper path that is not one of the four is refused outright.
  want("/private/var/jb/usr/bin/apt-get", sileo, 501, 0, 0, "a non-helper path is refused");

  // --- the kill path: finding the process to end, and ending it ---------------------------
  //
  // A non-root caller is given itself alone by proc_listpids (as ikernel answers on iOS), so
  // the target has to be found another way. proc_pidpath answers for any pid, and the pid
  // range is small, so the scan finds SpringBoard and the kill goes through. This is the case
  // that was broken: the respring did nothing because the table had nothing but the caller.
  g_fakePath[26] = "/System/Library/CoreServices/SpringBoard.app/SpringBoard";
  g_fakePath[40] = "/usr/libexec/backboardd";
  g_fakePath[55] = "/var/jb/Applications/Sileo.app/Sileo";
  g_fakePath[77] = "/var/jb/Applications/Zebra.app/Zebra";

  g_euid = 501;  // the app's user, as Zebra runs sbreload
  g_killedCount = 0;
  kill_userspace_as_root();
  {
    bool sawSpringBoard = false, sawBackboardd = false, sawZebra = false;
    for (int i = 0; i < g_killedCount; ++i) {
      if (g_killed[i] == 26) sawSpringBoard = true;
      if (g_killed[i] == 40) sawBackboardd = true;
      if (g_killed[i] == 77) sawZebra = true;
    }
    if (!sawSpringBoard) ++fails;
    printf("%s non-root: SpringBoard (pid 26) is killed by the scan\n",
           sawSpringBoard ? "ok  " : "FAIL");
    if (sawZebra) ++fails;
    printf("%s non-root: an unrelated app is left alone\n", sawZebra ? "FAIL" : "ok  ");
    if (sawBackboardd) ++fails;
    printf("%s non-root: a respring does not kill backboardd\n",
           sawBackboardd ? "FAIL" : "ok  ");
  }

  // kickstart backboardd ends that one process only (Zebra's other spelling of a respring).
  g_killedCount = 0;
  kill_backboardd();
  {
    bool sawBackboardd = false, sawSpringBoard = false;
    for (int i = 0; i < g_killedCount; ++i) {
      if (g_killed[i] == 40) sawBackboardd = true;
      if (g_killed[i] == 26) sawSpringBoard = true;
    }
    if (!sawBackboardd || sawSpringBoard) ++fails;
    printf("%s kickstart backboardd kills backboardd alone\n",
           (sawBackboardd && !sawSpringBoard) ? "ok  " : "FAIL");
  }

  // Root still takes the whole table it is given, without the scan.
  g_euid = 0;
  g_killedCount = 0;
  kill_userspace_as_root();
  {
    bool sawSpringBoard = false;
    for (int i = 0; i < g_killedCount; ++i)
      if (g_killed[i] == 26) sawSpringBoard = true;
    if (!sawSpringBoard) ++fails;
    printf("%s root: SpringBoard is killed from the whole table\n",
           sawSpringBoard ? "ok  " : "FAIL");
  }

  // --- launchctl: what it can answer, and what it says it cannot --------------------------
  //
  // The firmware's launchd reads its jobs from its cache at boot only, so there is no
  // launchctl here that can load one into the running system. A package's postinst runs
  // `launchctl load` and ignores the result, but an app that reads it (TrollRecorder) was
  // told the job loaded and then had a daemon that never started. It says so now.
  {
    const char *ctl = "/private/var/jb/usr/bin/launchctl";
    char arg0[] = "launchctl";
    char load[] = "load";
    char plist[] = "/var/jb/Library/LaunchDaemons/wiki.qaq.trservices.plist";
    char *loadArgv[] = {arg0, load, plist, NULL};
    g_killedCount = 0;
    int rc = run_direct_reboot_as_root(ctl, 3, loadArgv);
    if (rc == 0) ++fails;
    printf("%s launchctl load fails rather than reporting a job that never ran\n",
           rc != 0 ? "ok  " : "FAIL");

    char reboot[] = "reboot";
    char *rebootArgv[] = {arg0, reboot, NULL};
    g_killedCount = 0;
    rc = run_direct_reboot_as_root(ctl, 2, rebootArgv);
    if (rc != 0) ++fails;
    printf("%s launchctl reboot still restarts the userspace\n", rc == 0 ? "ok  " : "FAIL");

    char kick[] = "kickstart";
    char sb[] = "-k";
    char sbjob[] = "system/com.apple.SpringBoard";
    char *kickArgv[] = {arg0, kick, sb, sbjob, NULL};
    g_killedCount = 0;
    rc = run_direct_reboot_as_root(ctl, 4, kickArgv);
    bool sawSpringBoard = false;
    for (int i = 0; i < g_killedCount; ++i)
      if (g_killed[i] == 26) sawSpringBoard = true;
    if (rc != 0 || !sawSpringBoard) ++fails;
    printf("%s launchctl kickstart SpringBoard still resprings\n",
           (rc == 0 && sawSpringBoard) ? "ok  " : "FAIL");

    // A kickstart of some other service is not a respring: it is refused, not silently ok.
    char otherjob[] = "system/com.apple.securityd";
    char *otherArgv[] = {arg0, kick, sb, otherjob, NULL};
    g_killedCount = 0;
    rc = run_direct_reboot_as_root(ctl, 4, otherArgv);
    if (rc == 0 || g_killedCount != 0) ++fails;
    printf("%s launchctl kickstart of another service is refused\n",
           (rc != 0 && g_killedCount == 0) ? "ok  " : "FAIL");

    // No subcommand at all is refused too.
    char *noneArgv[] = {arg0, NULL};
    g_killedCount = 0;
    rc = run_direct_reboot_as_root(ctl, 1, noneArgv);
    if (rc == 0) ++fails;
    printf("%s launchctl with no subcommand is refused\n", rc != 0 ? "ok  " : "FAIL");
  }

  printf(fails ? "\n%d FAILED\n" : "\nall passed\n", fails);  return fails != 0;
}
