// SPDX-License-Identifier: GPL-3.0-or-later

// Tests the Dopamine compatibility shim (guest/dopamine/libjailbreak.c) on the host: the
// answers it gives for the environment, and the ones it refuses because iDroid has no kernel
// to read or write. The shim is compiled here as the guest builds it (IDROID_SHIM_HOST), with
// a sysctlbyname of the test's own standing in for the guest's.

#include <cstdio>
#include <cstring>
#include <string>

extern "C" {
int sysctlbyname(const char* name, void* oldp, size_t* oldlenp, void* newp, size_t newlen);
}

namespace {

int failures = 0;

void check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  } else {
    printf("ok %s\n", what);
  }
}

}  // namespace

// The guest's kern.bootsessionuuid, as ikernel answers it: an uppercase UUID string.
extern "C" int sysctlbyname(const char* name, void* oldp, size_t* oldlenp, void* newp, size_t newlen) {
  (void)newp;
  (void)newlen;
  if (strcmp(name, "kern.bootsessionuuid") != 0) return -1;
  const char kUuid[] = "7B435715-FB12-41A7-B9FF-50B369D903F7";
  const size_t n = sizeof kUuid - 1;
  if (oldp && oldlenp) {
    if (*oldlenp < n) return -1;
    memcpy(oldp, kUuid, n);
    *oldlenp = n;
  }
  return 0;
}

#include "../../guest/dopamine/libjailbreak.c"

int main() {
  // The environment answers.
  check(strcmp(jbclient_get_jbroot(), "/var/jb") == 0, "jbroot is /var/jb");
  check(strcmp(jbclient_get_boot_uuid(), "7B435715-FB12-41A7-B9FF-50B369D903F7") == 0,
        "boot uuid comes from kern.bootsessionuuid");
  check(strcmp(libroot_get_jbroot_prefix(), "/var/jb") == 0, "libroot prefix is /var/jb");
  check(strcmp(libroot_get_root_prefix(), "") == 0, "libroot root prefix is empty (rootless)");
  check(strcmp(libroot_get_boot_uuid(), jbclient_get_boot_uuid()) == 0,
        "libroot's boot uuid is the same one");

  char* version = nullptr;
  check(jbclient_dopamine_is_jailbroken(&version) == true, "is_jailbroken is true");
  check(version && strcmp(version, "3.0.13") == 0, "the version is the API level the shim answers");
  // A caller that passes no version pointer is not dereferenced.
  check(jbclient_dopamine_is_jailbroken(nullptr) == true, "is_jailbroken without a version out");

  // The check-in fills what it is asked for, and leaves what it is not.
  char* root = nullptr;
  char* uuid = nullptr;
  char* ext = nullptr;
  bool debugged = false;
  bool adhoc = false;
  check(jbclient_process_checkin(&root, &uuid, &ext, &debugged, &adhoc) == 0, "process_checkin succeeds");
  check(root && strcmp(root, "/var/jb") == 0, "checkin names the root");
  check(uuid && strcmp(uuid, jbclient_get_boot_uuid()) == 0, "checkin names the boot");
  check(ext == nullptr, "checkin names no sandbox extensions");
  check(debugged == true, "checkin says code is as trusted as it can be");
  check(adhoc == false, "checkin does not force ad-hoc signing");
  // Nulls are allowed for every out.
  check(jbclient_process_checkin(nullptr, nullptr, nullptr, nullptr, nullptr) == 0,
        "checkin with no outputs");

  // Nothing is verified, so trusting and revalidating are no-ops that succeed.
  check(jbclient_cs_revalidate() == 0, "cs_revalidate succeeds");
  check(jbclient_trust_file_by_path("/var/jb/usr/bin/anything") == 0, "trust_file_by_path succeeds");
  check(jbclient_fork_fix(1234) == 0, "fork_fix succeeds");
  check(jbclient_persona_fix(1234, 501, 501) == 0, "persona_fix succeeds");

  // Settings defaults.
  check(jbclient_jbsettings_get_bool("anything") == false, "jbsettings bool defaults to false");
  check(jbclient_jbsettings_get_uint64("anything") == 0, "jbsettings uint64 defaults to 0");
  check(jbclient_jbsettings_get_double("anything") == 1.0, "jbsettings double defaults to 1");
  void* value = (void*)1;
  check(jbclient_jbsettings_get("anything", &value) == -1 && value == nullptr,
        "jbsettings_get fails and clears the out pointer");
  check(jbclient_platform_set_process_debugged(1, true) == 0, "set_process_debugged succeeds");

  // The root domain has no kernel behind it: every call fails, and no out pointer is left
  // pointing at something a caller might dereference.
  uint64_t asid = 12345;
  check(jbclient_root_get_physrw(false, &asid) == -1 && asid == 0,
        "get_physrw fails and clears its out");
  check(jbclient_root_get_physrw(true, nullptr) == -1, "get_physrw without an out fails");
  void* sysinfo = (void*)1;
  check(jbclient_root_get_sysinfo(&sysinfo) == -1 && sysinfo == nullptr,
        "get_sysinfo fails and clears its out");
  uint64_t org = 1;
  check(jbclient_root_steal_ucred(0xfffffff007123456ull, &org) == -1 && org == 0,
        "steal_ucred fails and clears its out");
  org = 1;
  check(jbclient_root_set_mac_label(0, 0, &org) == -1 && org == 0,
        "set_mac_label fails and clears its out");
  void* tc = (void*)1;
  check(jbclient_root_trustcache_info(&tc) == -1 && tc == nullptr,
        "trustcache_info fails: there is no trust cache");
  uint8_t cdhash[20] = {};
  check(jbclient_root_trustcache_add_cdhash(cdhash, sizeof cdhash) == 0,
        "trustcache_add_cdhash succeeds (nothing is refused)");
  check(jbclient_root_trustcache_clear() == 0, "trustcache_clear succeeds");
  check(jbclient_root_sign_thread(0) == -1, "sign_thread fails");
  check(jbclient_watchdog_get_last_userspace_panic(nullptr) == -1, "watchdog panic read fails");
  check(jbclient_initialize_primitives() == -1, "initialize_primitives fails");
  check(jbdInitPPLRW() == -1, "jbdInitPPLRW fails");

  // The kernel read/write entry points fail, and the typed readers give zero.
  check(kreadbuf(0xfffffff007123456ull, nullptr, 0) == -1, "kreadbuf fails");
  check(kwritebuf(0xfffffff007123456ull, nullptr, 0) == -1, "kwritebuf fails");
  check(physreadbuf(0x1000, nullptr, 0) == -1, "physreadbuf fails");
  check(physwritebuf(0x1000, nullptr, 0) == -1, "physwritebuf fails");
  check(kread64(0xfffffff007123456ull) == 0, "kread64 gives zero");
  check(kread32(0xfffffff007123456ull) == 0, "kread32 gives zero");
  check(kread8(0xfffffff007123456ull) == 0, "kread8 gives zero");
  check(kwrite64(0xfffffff007123456ull, 1) == -1, "kwrite64 fails");
  check(physread64(0x1000) == 0, "physread64 gives zero");

  // No jbserver to send to.
  check(jbclient_mach_get_launchd_port() == 0, "no launchd port");
  check(jbserver_xpc_send(1, 1, nullptr) == nullptr, "jbserver_xpc_send gives nothing");
  check(jbclient_get_fugu14_kcall() == 0, "no fugu14 kcall");
  check(boot_manifest_hash() == nullptr, "no boot manifest hash");

  // gSystemInfo is filled in: a caller reading it through the jbinfo() macros finds the root
  // after 28 words of kernelConstant and usesPACBypass.
  idroid_dopamine_shim_init();
  const char* rootPath = *reinterpret_cast<const char* const*>(
      reinterpret_cast<const char*>(&gSystemInfo) + 28 * 8 + 8);
  check(rootPath && strcmp(rootPath, "/var/jb") == 0, "gSystemInfo.jailbreakInfo.rootPath is /var/jb");
  check(gSystemInfo.jailbreakInfo.usesPACBypass == 0, "no PAC bypass is claimed");

  // libroot's global is a null port: there is no jbserver behind it.
  check(gJBServerCustomPort == nullptr, "no custom jbserver port");

  if (failures) {
    fprintf(stderr, "dopamineshimtest: %d failed\n", failures);
    return 1;
  }
  printf("dopamineshimtest: all ok\n");
  return 0;
}
