// SPDX-License-Identifier: GPL-3.0-or-later

// The Dopamine compatibility shim: libjailbreak.dylib and libroot.dylib for iDroid's guest,
// so that packages, tools and tweaks written for a Dopamine-jailbroken device find the calls
// they make.
//
// iDroid is not jailbroken in the Dopamine sense: there is no XNU to patch, so there is no
// kernel read/write, no trust cache and no jbserver behind these calls. What the shim answers
// is the part of the API that describes the environment, which iDroid really does have: a
// rootless root at /var/jb, a boot UUID, a process that is root when its credential says so,
// and code that needs no trust cache because iDroid verifies no signature at all
// (kernel/codesign.cpp: "Nothing is verified").
//
// The calls that would need a kernel answer fail (a negative return, and no output pointer
// written) rather than lying: a caller that checks its result takes its own fallback, as it
// would on a device whose jailbreak is half broken. A call that succeeds with an output
// pointer always fills that pointer, because a caller that trusts the success would use it.
//
// Built without libc headers so the same source compiles with xcrun on a Mac and with the
// NDK's clang on Linux (scripts/build-dopamine.sh). The dylibs are linked with
// -undefined dynamic_lookup and resolve libSystem's symbols at load time.

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// ---- libSystem, declared here (this builds without an SDK's headers) -----------------------
//
// On a host test build (IDROID_SHIM_HOST) the real libc already has these, and the shim's
// answers are what the test checks; there they come from the system's headers instead.

#ifndef IDROID_SHIM_HOST
extern int geteuid(void);
extern int setuid(int);
extern int setgid(int);
extern int sysctlbyname(const char*, void*, size_t*, void*, size_t);
extern char* getenv(const char*);
#else
// The host test build: the real libc has the process calls, and the test provides the one
// Darwin call a Linux host does not have (sysctlbyname).
#include <unistd.h>
#include <stdlib.h>
extern int sysctlbyname(const char*, void*, size_t*, void*, size_t);
#endif

// ---- the jbclient API (Dopamine 3.0.13, BaseBin/libjailbreak/src/jbclient_xpc.h) ----------

// What jbclient_dopamine_is_jailbroken reports as the jailbreak's version. Dopamine's own app
// compares this against "3.0.5" to pick a spawn path, so it is the API level this file
// implements, not a claim that Dopamine's exploit is running.
static const char kApiVersion[] = "3.0.13";

static char gJbRoot[] = "/var/jb";
static char gBootUuid[64];
static int gBootUuidReady = 0;

// gSystemInfo is libjailbreak's global: callers read it through the jbinfo() macros, which
// reach jailbreakInfo.rootPath after 28 words of kernelConstant and usesPACBypass
// (BaseBin/libjailbreak/src/info.h). Only those three fields are filled in; the rest stays
// zero, which is what a caller would read for "no kernel primitives here".
struct system_info {
  uint64_t kernelConstant[28];
  struct {
    uint64_t usesPACBypass;
    const char* rootPath;
    const char* appIdentifier;
  } jailbreakInfo;
  uint8_t rest[1 << 16];
};
struct system_info gSystemInfo;

// libroot's own global: the port jbctl passes in "early boot". There is no jbserver here.
void* gJBServerCustomPort = (void*)0;

static const char* boot_uuid(void) {
  if (!gBootUuidReady) {
    size_t len = sizeof(gBootUuid) - 1;
    // By name: ikernel keeps this one under a synthetic OID, not a two-part kern.* number.
    if (sysctlbyname("kern.bootsessionuuid", gBootUuid, &len, (void*)0, 0) != 0 || len == 0) {
      gBootUuid[0] = 0;
    } else {
      gBootUuid[len < sizeof(gBootUuid) ? len : sizeof(gBootUuid) - 1] = 0;
    }
    gBootUuidReady = 1;
  }
  return gBootUuid;
}

// ---- what the environment is -----------------------------------------------------------------

char* jbclient_get_jbroot(void) { return gJbRoot; }
char* jbclient_get_boot_uuid(void) { return (char*)boot_uuid(); }

// libroot.dylib's own names, for callers that want the prefix rather than the root: a
// rootless jailbreak has no stashed root, so the prefix is empty.
const char* libroot_get_root_prefix(void) { return ""; }
const char* libroot_get_jbroot_prefix(void) { return gJbRoot; }
char* libroot_get_boot_uuid(void) { return (char*)boot_uuid(); }

// Is this a jailbroken device, and under which version? iDroid has the rootless tree and its
// tools, so yes: the answer is the API level the shim implements.
bool jbclient_dopamine_is_jailbroken(char** version) {
  if (version) *version = (char*)kApiVersion;
  return 1;
}

// Become root, and give it back. On a device this steals a root credential from jbserver;
// here a process is root exactly when its own credential says so, so a process that is root
// keeps it, one that is not asks its own credential, and there is nothing to steal.
int jbclient_dopamine_get_root(void) {
  if (geteuid() == 0) return 0;
  if (setuid(0) == 0 && geteuid() == 0) return 0;
  return -1;
}

int jbclient_dopamine_drop_root(void) {
  if (geteuid() != 0) return 0;
  if (setgid(501) != 0) return -1;
  if (setuid(501) != 0) return -1;
  return 0;
}

// The check-in a process makes at start: where the jailbreak root is, which boot this is, and
// whether it may load unsigned code. iDroid verifies no signature, so code is always trusted
// and a process is as debugged as the system lets it be.
int jbclient_process_checkin(char** rootPathOut, char** bootUUIDOut,
                             char** sandboxExtensionsOut, bool* fullyDebuggedOut,
                             bool* forceCSAdhocOut) {
  if (rootPathOut) *rootPathOut = gJbRoot;
  if (bootUUIDOut) *bootUUIDOut = (char*)boot_uuid();
  if (sandboxExtensionsOut) *sandboxExtensionsOut = (char*)0;
  if (fullyDebuggedOut) *fullyDebuggedOut = 1;
  if (forceCSAdhocOut) *forceCSAdhocOut = 0;
  return 0;
}

// Nothing here is verified, so there is nothing to revalidate and nothing to trust.
int jbclient_cs_revalidate(void) { return 0; }
int jbclient_trust_file(int fd, void* siginfo, bool attach) {
  (void)fd; (void)siginfo; (void)attach;
  return 0;
}
int jbclient_trust_file_by_path(const char* path) { (void)path; return 0; }

// A fork needs no fix here: ikernel makes the child and its credentials itself.
int jbclient_fork_fix(uint64_t childPid) { (void)childPid; return 0; }
int jbclient_persona_fix(int childPid, int overwriteUid, int overwriteGid) {
  (void)childPid; (void)overwriteUid; (void)overwriteGid;
  return 0;
}

// Settings a caller reads before deciding what to do. The defaults are Dopamine's own: no
// app is marked debugged, and the jetsam multiplier is 1. The getters that would hand back an
// xpc object fail, because there is no object to hand back.
int jbclient_jbsettings_get(const char* key, void** valueOut) {
  (void)key;
  if (valueOut) *valueOut = (void*)0;
  return -1;
}
bool jbclient_jbsettings_get_bool(const char* key) { (void)key; return 0; }
uint64_t jbclient_jbsettings_get_uint64(const char* key) { (void)key; return 0; }
double jbclient_jbsettings_get_double(const char* key) { (void)key; return 1.0; }

int jbclient_platform_jbsettings_set(const char* key, void* value) {
  (void)key; (void)value;
  return -1;
}
int jbclient_platform_jbsettings_set_bool(const char* key, bool boolValue) {
  (void)key; (void)boolValue;
  return -1;
}
int jbclient_platform_jbsettings_set_uint64(const char* key, uint64_t uint64Value) {
  (void)key; (void)uint64Value;
  return -1;
}
int jbclient_platform_jbsettings_set_double(const char* key, double doubleValue) {
  (void)key; (void)doubleValue;
  return -1;
}

// A process is debugged when the system says so; there is no per-process switch to set, and a
// caller that asks for one is not refused.
int jbclient_platform_set_process_debugged(uint64_t pid, bool fullyDebugged) {
  (void)pid; (void)fullyDebugged;
  return 0;
}

// A jailbreak update would replace a basebin that does not exist here.
int jbclient_platform_stage_jailbreak_update(const char* updateTar) {
  (void)updateTar;
  return -1;
}

int jbclient_platform_set_systemwide_domain_enabled(bool enabled) { (void)enabled; return 0; }

// ---- the root domain: what needs a kernel, and is not answered -------------------------------
//
// iDroid has no kernel to read or write and no trust cache (nothing is verified). Every call
// here that would return kernel-derived data fails and leaves its output alone; a caller that
// checks takes its own fallback, and one that ignores the result has nothing to dereference.

int jbclient_root_get_physrw(bool singlePTE, uint64_t* singlePTEAsidPtr) {
  (void)singlePTE;
  if (singlePTEAsidPtr) *singlePTEAsidPtr = 0;
  return -1;
}
int jbclient_root_sign_thread(uint32_t threadPort) { (void)threadPort; return -1; }
int jbclient_root_get_sysinfo(void** sysInfoOut) {
  if (sysInfoOut) *sysInfoOut = (void*)0;
  return -1;
}
int jbclient_root_steal_ucred(uint64_t ucredToSteal, uint64_t* orgUcred) {
  (void)ucredToSteal;
  if (orgUcred) *orgUcred = 0;
  return -1;
}
int jbclient_root_set_mac_label(uint64_t slot, uint64_t label, uint64_t* orgLabel) {
  (void)slot; (void)label;
  if (orgLabel) *orgLabel = 0;
  return -1;
}

// The trust cache: there is none, so the list cannot be produced, and a caller that checks the
// result sees that. Adding and clearing are no-ops, because nothing is ever refused.
int jbclient_root_trustcache_info(void** infoOut) {
  if (infoOut) *infoOut = (void*)0;
  return -1;
}
int jbclient_root_trustcache_add_cdhash(uint8_t* cdhashData, size_t cdhashLen) {
  (void)cdhashData; (void)cdhashLen;
  return 0;
}
int jbclient_root_trustcache_clear(void) { return 0; }

int jbclient_boomerang_done(void) { return 0; }
int jbclient_watchdog_intercept_userspace_panic(const char* panicMessage) {
  (void)panicMessage;
  return -1;
}
int jbclient_watchdog_get_last_userspace_panic(char** panicMessage) {
  if (panicMessage) *panicMessage = (char*)0;
  return -1;
}

// The primitives a kernel exploit would have set up. There is none.
int jbclient_initialize_primitives_internal(bool physrwPTE) { (void)physrwPTE; return -1; }
int jbclient_initialize_primitives(void) { return -1; }
int jbdInitPPLRW(void) { return -1; }

// A caller with a custom jbserver port (jbctl in "early boot") has nothing to send to.
void jbclient_xpc_set_custom_port(uint32_t serverPort) { (void)serverPort; }
void* jbserver_xpc_send_dict(void* xdict) { (void)xdict; return (void*)0; }
void* jbserver_xpc_send(uint64_t domain, uint64_t action, void* xargs) {
  (void)domain; (void)action; (void)xargs;
  return (void*)0;
}

// The mach-port entry points libroot exports for jbctl's "early boot" path: no jbserver.
uint32_t jbclient_mach_get_launchd_port(void) { return 0; }
int jbclient_mach_send_msg(void* hdr, void* reply) {
  (void)hdr; (void)reply;
  return -1;
}
int jbclient_mach_process_checkin(char* jbRootPathOut, char* bootUUIDOut,
                                  char* sandboxExtensionsOut, bool* fullyDebuggedOut,
                                  bool* forceCSAdhocOut) {
  if (jbRootPathOut) jbRootPathOut[0] = 0;
  if (bootUUIDOut) bootUUIDOut[0] = 0;
  if (sandboxExtensionsOut) sandboxExtensionsOut[0] = 0;
  if (fullyDebuggedOut) *fullyDebuggedOut = 1;
  if (forceCSAdhocOut) *forceCSAdhocOut = 0;
  return -1;
}
int jbclient_mach_fork_fix(uint64_t childPid) { (void)childPid; return 0; }
int jbclient_mach_trust_file(int fd, bool attach) { (void)fd; (void)attach; return 0; }
int jbclient_mach_hookd_send_msg(void* hdr, void* reply) {
  (void)hdr; (void)reply;
  return -1;
}

// The kernel read/write entry points a package links against: every one fails, because there
// is no kernel behind them. A caller that checks takes its own path.
int kreadbuf(uint64_t kaddr, void* output, size_t size) {
  (void)kaddr; (void)output; (void)size;
  return -1;
}
int kwritebuf(uint64_t kaddr, const void* input, size_t size) {
  (void)kaddr; (void)input; (void)size;
  return -1;
}
int physreadbuf(uint64_t physaddr, void* output, size_t size) {
  (void)physaddr; (void)output; (void)size;
  return -1;
}
int physwritebuf(uint64_t physaddr, const void* input, size_t size) {
  (void)physaddr; (void)input; (void)size;
  return -1;
}

// The typed forms of the same calls (BaseBin/libjailbreak/src/primitives.c). Each returns 0 or a
// zero pointer, which is what a caller of a read that failed would have got anyway; there is no
// kernel to read from, so the value is never a real one.
uint8_t kread8(uint64_t kaddr) { (void)kaddr; return 0; }
uint16_t kread16(uint64_t kaddr) { (void)kaddr; return 0; }
uint32_t kread32(uint64_t kaddr) { (void)kaddr; return 0; }
uint64_t kread64(uint64_t kaddr) { (void)kaddr; return 0; }
uint64_t kread_ptr(uint64_t kaddr) { (void)kaddr; return 0; }
uint64_t kread_smrptr(uint64_t kaddr) { (void)kaddr; return 0; }
int kwrite8(uint64_t kaddr, uint8_t v) { (void)kaddr; (void)v; return -1; }
int kwrite16(uint64_t kaddr, uint16_t v) { (void)kaddr; (void)v; return -1; }
int kwrite32(uint64_t kaddr, uint32_t v) { (void)kaddr; (void)v; return -1; }
int kwrite64(uint64_t kaddr, uint64_t v) { (void)kaddr; (void)v; return -1; }
int kwrite_ptr(uint64_t kaddr, uint64_t v) { (void)kaddr; (void)v; return -1; }
int kwrite1_bits(uint64_t kaddr, uint32_t off, uint32_t bits, uint32_t mask) {
  (void)kaddr; (void)off; (void)bits; (void)mask;
  return -1;
}
uint8_t physread8(uint64_t pa) { (void)pa; return 0; }
uint16_t physread16(uint64_t pa) { (void)pa; return 0; }
uint32_t physread32(uint64_t pa) { (void)pa; return 0; }
uint64_t physread64(uint64_t pa) { (void)pa; return 0; }
uint64_t physread_ptr(uint64_t pa) { (void)pa; return 0; }
int physwrite8(uint64_t pa, uint8_t v) { (void)pa; (void)v; return -1; }
int physwrite16(uint64_t pa, uint16_t v) { (void)pa; (void)v; return -1; }
int physwrite32(uint64_t pa, uint32_t v) { (void)pa; (void)v; return -1; }
int physwrite64(uint64_t pa, uint64_t v) { (void)pa; (void)v; return -1; }

// The trust cache helpers (BaseBin/libjailbreak/src/trustcache.c). There is no trust cache to
// add to or to read, so the ones that would report on it fail and the ones that would change
// it do nothing: nothing here is refused for want of a signature.
int jb_trustcache_add_entry(void* entry) { (void)entry; return -1; }
int jb_trustcache_add_entries(void* entries, uint32_t entryCount) {
  (void)entries; (void)entryCount;
  return -1;
}
int jb_trustcache_add_cdhashes(void* hashes, uint32_t hashCount) {
  (void)hashes; (void)hashCount;
  return -1;
}
int jb_trustcache_add_file(const char* path) { (void)path; return -1; }
int jb_trustcache_add_directory(const char* path, int recursive) {
  (void)path; (void)recursive;
  return -1;
}
void* jb_trustcache_info(void) { return (void*)0; }
void jb_trustcache_clear(void) {}
void jb_trustcache_debug_print(void* f) { (void)f; }

// The kcall primitives a PAC bypass would have set up: there is none.
uint64_t jbclient_get_fugu14_kcall(void) { return 0; }

// The boot manifest hash names the preboot directory a jailbreak root would live in. iDroid's
// device tree has no such property and its root is /var/jb, so there is no hash to give.
char* boot_manifest_hash(void) { return (char*)0; }

// The jbserver's own entry points: there is no jbserver to receive a message.
int jbserver_received_xpc_message(void* server, void* xmsg, void* clientToken) {
  (void)server; (void)xmsg; (void)clientToken;
  return -1;
}
int jbserver_received_boomerang_xpc_message(void* server, void* xmsg, void* clientToken) {
  (void)server; (void)xmsg; (void)clientToken;
  return -1;
}

// A constructor keeps the globals a caller may read through jbinfo() pointing at the root the
// guest really has, and names the process's bundle where the system gives one.
__attribute__((constructor)) static void idroid_dopamine_shim_init(void) {
  gSystemInfo.jailbreakInfo.rootPath = gJbRoot;
  gSystemInfo.jailbreakInfo.appIdentifier = getenv("__CFBundleIdentifier");
  gSystemInfo.jailbreakInfo.usesPACBypass = 0;
}
