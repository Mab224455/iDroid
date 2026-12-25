// SPDX-License-Identifier: GPL-3.0-or-later

// jbctl for iDroid's guest: the command-line front end of the Dopamine shim
// (guest/dopamine/libjailbreak.c). A package's script or a tool that runs
// /var/jb/usr/bin/jbctl finds the commands it expects; the ones that only describe the
// environment answer for the environment iDroid really has, and the ones that would need a
// kernel (a trust cache, a kernel read/write) fail instead of pretending.
//
// The commands that do something real hand off to the helpers iDroid already has under
// /var/jb: sbreload and ldrestart restart SpringBoard, and a userspace reboot writes the
// marker the Android app watches (/private/var/idroid/reboot-request), the same one
// idroid-installd writes for Sileo's reboot.
//
// Built without libc headers, like the shim, so one source builds on a Mac and on Linux
// (scripts/build-dopamine.sh).

#include <stdint.h>
#include <stddef.h>

typedef unsigned long size_t;

// ---- libSystem, declared here ----------------------------------------------------------------

extern int printf(const char*, ...);
extern int snprintf(char*, size_t, const char*, ...);
extern int write(int, const void*, size_t);
extern int read(int, const void*, size_t);
extern int open(const char*, int, ...);
extern int close(int);
extern int unlink(const char*);
extern int rename(const char*, const char*);
extern int access(const char*, int);
extern int getuid(void);
extern int geteuid(void);
extern int setuid(int);
extern int setgid(int);
extern int strcmp(const char*, const char*);
extern int strncmp(const char*, const char*, size_t);
extern size_t strlen(const char*);
extern int atoi(const char*);
extern char* strerror(int);
extern int* __error(void);
extern char** environ;
extern int fork(void);
extern int execve(const char*, char* const[], char* const[]);
extern int waitpid(int, int*, int);
extern void _exit(int);

// The shim's own API, resolved at load time from libjailbreak.dylib in the same directory.
extern int jbclient_dopamine_is_jailbroken(char**);
extern char* jbclient_get_jbroot(void);
extern int jbclient_root_trustcache_info(void**);
extern int jbclient_root_trustcache_add_cdhash(uint8_t*, size_t);
extern int jbclient_root_trustcache_clear(void);
extern int jbclient_platform_set_process_debugged(uint64_t, int);

#define O_WRONLY 1
#define O_CREAT 0x200
#define O_TRUNC 0x400
#define F_OK 0

static const char kSbreload[] = "/var/jb/usr/bin/sbreload";

static void usage(void) {
  printf("Usage: jbctl <command> [args]\n"
         "Available commands:\n"
         " proc_set_debugged <pid>\tMarks the process with the given pid as being debugged\n"
         " trustcache info\t\tPrint info about the jailbreak's trustcache\n"
         " trustcache clear\t\tClears the jailbreak's trustcache\n"
         " trustcache add <cdhash>\tAdds a cdhash to the jailbreak's trustcache\n"
         " respring\t\t\tRestarts SpringBoard\n"
         " reboot_userspace\t\tReboots the guest's userspace\n"
         " rebuild_icon_cache\t\tRebuilds LaunchServices' application records\n"
         " version\t\t\tPrints the jailbreak version the shim reports\n");
}

// The marker the Android app watches: written whole, then renamed into place, so the app
// never sees a half-written request (the same one idroid-installd writes, "restart\n").
static int request_userspace_reboot(void) {
  const char* tmp = "/private/var/idroid/reboot-request.tmp";
  const char* marker = "/private/var/idroid/reboot-request";
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) return -1;
  const char req[] = "restart\n";
  int ok = write(fd, req, sizeof(req) - 1) == (int)(sizeof(req) - 1);
  if (close(fd) != 0) ok = 0;
  if (!ok || rename(tmp, marker) != 0) {
    unlink(tmp);
    return -1;
  }
  return 0;
}

// Restart SpringBoard through iDroid's own helper, the one Sileo's respring uses.
static int respring(void) {
  if (access(kSbreload, F_OK) != 0) return -1;
  int pid = fork();
  if (pid < 0) return -1;
  if (pid == 0) {
    char* argv[] = {(char*)kSbreload, (char*)0};
    execve(kSbreload, argv, environ);
    _exit(127);
  }
  int st = 0;
  waitpid(pid, &st, 0);
  return 0;
}

// The trust cache does not exist here: everything is accepted, so there is nothing to list,
// nothing to add and nothing to clear. "info" says so rather than inventing entries.
static int trustcache_cmd(const char* sub, const char* arg) {
  if (strcmp(sub, "info") == 0) {
    int count = 0;
    void* info = (void*)0;
    if (jbclient_root_trustcache_info(&info) != 0 || !info) {
      printf("No jailbreak trustcache on this system (iDroid verifies no code signature).\n");
      return 0;
    }
    (void)count;
    return 0;
  }
  if (strcmp(sub, "clear") == 0) {
    if (jbclient_root_trustcache_clear() != 0) {
      printf("Failed to clear the trustcache.\n");
      return 1;
    }
    printf("Cleared the trustcache.\n");
    return 0;
  }
  if (strcmp(sub, "add") == 0) {
    if (!arg || strlen(arg) != 40) {
      printf("ERROR: passed cdhash has wrong length\n");
      return 2;
    }
    uint8_t cdhash[20];
    for (int i = 0; i < 20; i++) {
      int hi = arg[i * 2], lo = arg[i * 2 + 1];
      int h = hi >= '0' && hi <= '9' ? hi - '0' : hi >= 'a' && hi <= 'f' ? hi - 'a' + 10
            : hi >= 'A' && hi <= 'F' ? hi - 'A' + 10 : -1;
      int l = lo >= '0' && lo <= '9' ? lo - '0' : lo >= 'a' && lo <= 'f' ? lo - 'a' + 10
            : lo >= 'A' && lo <= 'F' ? lo - 'A' + 10 : -1;
      if (h < 0 || l < 0) {
        printf("ERROR: passed cdhash is malformed\n");
        return 2;
      }
      cdhash[i] = (uint8_t)((h << 4) | l);
    }
    if (jbclient_root_trustcache_add_cdhash(cdhash, sizeof(cdhash)) != 0) {
      printf("Failed to add cdhash to the trustcache.\n");
      return 1;
    }
    printf("Added cdhash to the trustcache.\n");
    return 0;
  }
  printf("ERROR: unknown trustcache subcommand.\n");
  return 2;
}

int main(int argc, char** argv) {
  // Dopamine's app spawns jbctl with "--waitfor FD" and writes a byte to that descriptor
  // once its own credentials are cleaned up. Waiting for it costs nothing and keeps the
  // handshake working for a caller that does it.
  if (argc > 2 && strcmp(argv[argc - 2], "--waitfor") == 0) {
    int fd = atoi(argv[argc - 1]);
    int r = 0;
    if (fd >= 0) {
      (void)read(fd, &r, sizeof(r));
      close(fd);
    }
    argc -= 2;
  }

  if (argc < 2) {
    usage();
    return 1;
  }

  // A caller that needs root asks for it: as on a device, jbctl sets its own ids where its
  // credential allows, and a process that is not root stays what it is.
  if (getuid() != 0 && geteuid() == 0) setuid(0);

  const char* cmd = argv[1];
  if (strcmp(cmd, "proc_set_debugged") == 0) {
    if (argc != 3) {
      usage();
      return 1;
    }
    int pid = atoi(argv[2]);
    if (jbclient_platform_set_process_debugged((uint64_t)pid, 1) == 0) {
      printf("Successfully marked proc of pid %d as debugged\n", pid);
      return 0;
    }
    printf("Failed to mark proc of pid %d as debugged\n", pid);
    return 1;
  }
  if (strcmp(cmd, "trustcache") == 0) {
    if (argc < 3) {
      usage();
      return 2;
    }
    return trustcache_cmd(argv[2], argc > 3 ? argv[3] : (const char*)0);
  }
  if (strcmp(cmd, "respring") == 0) {
    if (respring() != 0) {
      printf("Could not restart SpringBoard: %s is not there.\n", kSbreload);
      return 1;
    }
    return 0;
  }
  if (strcmp(cmd, "reboot_userspace") == 0) {
    if (request_userspace_reboot() != 0) {
      printf("Could not request a userspace reboot.\n");
      return 1;
    }
    printf("Requested a userspace reboot.\n");
    return 0;
  }
  if (strcmp(cmd, "rebuild_icon_cache") == 0) {
    // iDroid's idroid-installd rebuilds LaunchServices' records when a package is installed
    // and when uicache runs; the helper to ask it for one is uicache, which the bootstrap
    // provides. There is no separate call to make here.
    printf("LaunchServices' records are rebuilt by uicache on this system.\n");
    return 0;
  }
  if (strcmp(cmd, "version") == 0) {
    char* v = (char*)0;
    jbclient_dopamine_is_jailbroken(&v);
    printf("iDroid Dopamine compatibility shim, API %s, root %s\n", v ? v : "?", jbclient_get_jbroot());
    return 0;
  }
  if (strcmp(cmd, "internal") == 0) {
    printf("ERROR: this command needs a jbserver, and iDroid has none.\n");
    return 1;
  }
  if (strcmp(cmd, "update") == 0) {
    printf("ERROR: there is no Dopamine basebin to update on this system.\n");
    return 1;
  }

  usage();
  return 1;
}
