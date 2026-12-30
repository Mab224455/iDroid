// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of identity::configure_display and identity::configure_pad_display (built for
// Android, run on the device): every mode the app's PhoneDisplay or PadDisplay can pass as
// --phone-display or --pad-display is one ikernel accepts, so no choice in Settings stops
// iOS from booting, and modes it cannot make are refused.
//   scripts/test-host.sh
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../kernel/identity.h"
#include "../../kernel/launch_services.h"
#include "../../kernel/path.h"

namespace idroid {
uint32_t g_log_mask = 0;
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc(10, stderr);
}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  abort();
}
}  // namespace idroid

using namespace idroid;

static int failures;

// PhoneDisplay.WIDTHS, in app/src/dev/idroid/panel/PhoneDisplay.java.
static const int kWidths[] = {320, 346, 360, 390, 406, 460, 520};

// PadDisplay.WIDTHS, in app/src/dev/idroid/panel/PadDisplay.java.
static const int kPadPoints[] = {744, 810, 834, 1024};

// The mode PhoneDisplay makes for these points and scale on a panel of shortSide x longSide
// (0 x 0: no panel known), as its constructor works it out.
static std::string phone_display(int points, int scale, int shortSide, int longSide,
                                 bool fillTall = false) {
  float ratio = shortSide > 0 ? static_cast<float>(longSide) / shortSide : 0;
  if (fillTall && ratio > 21.0f / 9) ratio = std::fmin(ratio, 5.0f / 2);
  else if (ratio < 844.0f / 390 || ratio > 21.0f / 9) ratio = 844.0f / 390;
  int height = 2 * static_cast<int>(std::lround(points * ratio / 2)) * scale;
  char spec[32];
  snprintf(spec, sizeof spec, "%dx%d@%d", points * scale, height, scale);
  return spec;
}

// The mode PadDisplay makes for these points: the real iPad's own width and height in
// points (PadDisplay.HEIGHTS), at its 2x backing scale (PadDisplay.SCALE).
static std::string pad_display(int points) {
  static const int kPadHeights[] = {1133, 1080, 1194, 1366};
  int height = 0;
  for (size_t i = 0; i < sizeof kPadPoints / sizeof *kPadPoints; ++i)
    if (kPadPoints[i] == points) height = kPadHeights[i];
  char spec[32];
  snprintf(spec, sizeof spec, "%dx%d@2", points * 2, height * 2);
  return spec;
}

static std::string make_root(const char* machine) {
  const char* tmp = getenv("TMPDIR");
  if (!tmp || !*tmp) tmp = access("/data/local/tmp", W_OK) == 0 ? "/data/local/tmp" : "/tmp";
  char root[256];
  snprintf(root, sizeof root, "%s/identitytest.XXXXXX", tmp);
  char* dir = mkdtemp(root);
  if (!dir) {
    perror("mkdtemp");
    exit(1);
  }
  std::string caches = std::string(dir) + "/System/Library/Caches/idroid";
  for (const char* sub : {"/System", "/System/Library", "/System/Library/Caches", "/System/Library/Caches/idroid"})
    mkdir((std::string(dir) + sub).c_str(), 0755);
  if (FILE* f = fopen((caches + "/identity").c_str(), "w")) {
    fprintf(f, "machine=%s\n", machine);
    fclose(f);
  }
  path::set_root(dir);
  return dir;
}

static void expect(const std::string& spec, bool want, bool (*configure)(const char*)) {
  bool got = configure(spec.c_str());
  if (got != want) {
    fprintf(stderr, "FAIL %s: %s, want %s\n", spec.c_str(), got ? "accepted" : "refused",
            want ? "accepted" : "refused");
    ++failures;
  } else {
    printf("ok %s %s\n", spec.c_str(), got ? "accepted" : "refused");
  }
}

static int phone_tests(const std::string& dir) {
  // Every width at both backing scales: the stock aspect (no panel), the Galaxy A56's
  // 1080 x 2340 (19.5:9), a 20:9 phone and the 21:9 limit.
  const int panels[][2] = {{0, 0}, {1080, 2340}, {1080, 2400}, {1080, 2520}};
  for (int points : kWidths)
    for (int scale = 2; scale <= 3; ++scale)
      for (const auto& p : panels) expect(phone_display(points, scale, p[0], p[1]), true, identity::configure_display);

  // Immersive tall-phone layout: the unfolded Razr is 1224 x 2992.
  for (int points : kWidths)
    for (int scale = 2; scale <= 3; ++scale)
      expect(phone_display(points, scale, 1224, 2992, true), true, identity::configure_display);
  if (phone_display(390, 3, 1224, 2992, true) != "1170x2862@3") {
    fprintf(stderr, "FAIL Razr 390 pt at 3x: %s\n",
            phone_display(390, 3, 1224, 2992, true).c_str());
    ++failures;
  }
  if (phone_display(390, 2, 1224, 2992, true) != "780x1908@2") {
    fprintf(stderr, "FAIL Razr 390 pt at 2x: %s\n",
            phone_display(390, 2, 1224, 2992, true).c_str());
    ++failures;
  }

  // 360 pt at 3x on a 1080 x 2340 panel is the panel's own pixels.
  if (phone_display(360, 3, 1080, 2340) != "1080x2340@3") {
    fprintf(stderr, "FAIL 360 pt on 1080 x 2340: %s\n", phone_display(360, 3, 1080, 2340).c_str());
    ++failures;
  }
  if (!identity::configure_display("1080x2340@3") || identity::display_scale() != 3 ||
      identity::get().panel_width != 1080 || identity::get().panel_height != 2340) {
    fprintf(stderr, "FAIL 1080x2340@3 does not set the panel\n");
    ++failures;
  }

  // What PhoneDisplay never makes.
  expect("1080x2340@4", false, identity::configure_display);   // no 4x
  expect("1083x2340@3", false, identity::configure_display);   // not a width it offers
  expect("1110x2406@3", false, identity::configure_display);   // 370 pt: not offered
  expect("1080x2342@3", false, identity::configure_display);   // an odd height in points
  expect("1080x2334@3", false, identity::configure_display);   // shorter than the stock aspect
  expect("1080x2526@3", true, identity::configure_display);    // inside the 22.5:9 ceiling
  expect("1080x2700@3", true, identity::configure_display);    // 360 pt at the 22.5:9 ceiling
  expect("1080x2706@3", false, identity::configure_display);   // past the 22.5:9 ceiling
  expect("1080x02340@3", false, identity::configure_display);  // not written as PhoneDisplay writes it

  // --pad-display is an iPad's option: refused on a phone, valid iPad mode or not.
  expect("1488x2266@2", false, identity::configure_pad_display);
  expect("1620x2468@2", false, identity::configure_pad_display);

  // Device model identifier override validation and minimal field preservation checks.
  auto expect_model_refused = [&](const char* model) {
    if (identity::configure_device_model(model)) {
      fprintf(stderr, "FAIL model %s: accepted, want refused\n", model ? model : "(null)");
      ++failures;
    } else {
      printf("ok model %s refused\n", model ? model : "(null)");
    }
  };
  expect_model_refused(nullptr);
  expect_model_refused("");
  expect_model_refused("MacBookAir10,1");
  expect_model_refused("Watch7,1");
  expect_model_refused("iPhone19");
  expect_model_refused("iPhone01,2");
  expect_model_refused("iPhone0,1");
  expect_model_refused("iPhone100,1");
  expect_model_refused("iPhone19,2 ");

  for (const char* model : {"iPhone16,2", "iPhone19,2", "iPad17,3", "iPod9,1", "iPhone20,1"}) {
    if (!identity::configure_device_model(model)) {
      fprintf(stderr, "FAIL model %s: refused\n", model);
      ++failures;
      continue;
    }
    const auto& id = identity::get();
    if (strcmp(id.machine, model) != 0 || strcmp(id.board, "D27AP") != 0 ||
        strcmp(id.target_type, "D27") != 0 || strcmp(id.hostname, "iPhone") != 0 ||
        !identity::model_overridden()) {
      fprintf(stderr, "FAIL model %s: got machine='%s' board='%s' target='%s' host='%s'\n",
              model, id.machine, id.board, id.target_type, id.hostname);
      ++failures;
    } else {
      printf("ok model %s\n", model);
    }
  }

  // Spoofing an iPhone root as an iPad keeps root-firmware phone() classification true.
  if (!identity::configure_device_model("iPad17,3") || !identity::phone() || identity::pad() || !identity::ios()) {
    fprintf(stderr, "FAIL root classification after iPad override\n");
    ++failures;
  }

  // The mark an lsd that was ended while it loaded its database leaves: gone as the next boot
  // begins, but not at two boots in a row, and nothing else is.
  {
    const std::filesystem::path base = std::filesystem::path(dir) / "ls";
    const std::filesystem::path daemons = base / "private/var/mobile/Containers/Data/InternalDaemon";
    const auto check = [&](const char* what, bool ok) {
      if (!ok) ++failures;
      (ok ? printf("ok %s\n", what) : fprintf(stderr, "FAIL %s\n", what));
    };
    const auto touch = [](const std::filesystem::path& p) {
      if (FILE* f = fopen(p.c_str(), "w")) fclose(f);
      return std::filesystem::exists(p);
    };
    check("no daemons' containers", launch_services::forget_interrupted_load(base.c_str()) == 0);
    const auto lsd = daemons / "3D32" / "Library/Caches", other = daemons / "77AA" / "Library";
    std::filesystem::create_directories(lsd);
    std::filesystem::create_directories(other);
    check("no mark", launch_services::forget_interrupted_load(base.c_str()) == 0);
    const auto mark = lsd / "com.apple.LaunchServices.error";
    const auto store = lsd / "com.apple.LaunchServices-1-v2.csstore";
    const auto away = base / "away";
    std::filesystem::create_directories(away);
    std::filesystem::create_directory_symlink(away, other / "Caches");
    check("mark made", touch(mark) && touch(store) && touch(away / "com.apple.LaunchServices.error"));
    check("mark removed", launch_services::forget_interrupted_load(base.c_str()) == 1 &&
                              !std::filesystem::exists(mark));
    check("mark of the next boot kept",
          touch(mark) && launch_services::forget_interrupted_load(base.c_str()) == 0 &&
              std::filesystem::exists(mark));
    check("mark after that removed", launch_services::forget_interrupted_load(base.c_str()) == 1 &&
                                         !std::filesystem::exists(mark));
    check("a boot without one", launch_services::forget_interrupted_load(base.c_str()) == 0);
    check("mark after it removed",
          touch(mark) && launch_services::forget_interrupted_load(base.c_str()) == 1);
    check("database kept", std::filesystem::exists(store));
    check("link not followed", std::filesystem::exists(away / "com.apple.LaunchServices.error"));
  }
  (void)dir;
  return failures;
}

static int pad_tests() {
  // Every real iPad width, each with its own real height, at the iPad's own 2x scale.
  for (int points : kPadPoints) {
    expect(pad_display(points), true, identity::configure_pad_display);
    if (identity::configure_pad_display(pad_display(points).c_str())) {
      unsigned want_ppi = (326u * static_cast<unsigned>(points) * 2 + 744u) / 1488u;
      if (identity::display_scale() != 2 ||
          identity::get().panel_width != static_cast<uint32_t>(points * 2) ||
          identity::get().panel_ppi != want_ppi) {
        fprintf(stderr, "FAIL %s does not set the panel, PPI and scale\n",
                pad_display(points).c_str());
        ++failures;
      } else {
        printf("ok %s sets the panel, PPI and scale\n", pad_display(points).c_str());
      }
    }
  }

  // 744 pt at 2x is the iPad mini's own pixels and PPI.
  if (!identity::configure_pad_display("1488x2266@2") || identity::display_scale() != 2 ||
      identity::get().panel_width != 1488 || identity::get().panel_height != 2266 ||
      identity::get().panel_ppi != 326) {
    fprintf(stderr, "FAIL 1488x2266@2 is not the iPad mini's own screen\n");
    ++failures;
  }

  // What PadDisplay never makes. iPadOS has no 1x backing scale: it ignores display-scale 1
  // and lays out for half the points, so the interface comes out doubled and SpringBoard's
  // home screen overlaps. Every iPad is a 2x screen, so 2x is the only scale ikernel takes.
  expect("1488x2266@3", false, identity::configure_pad_display);   // no 3x iPad
  expect("744x1133@1", false, identity::configure_pad_display);   // iPadOS has no 1x scale
  expect("1024x1366@1", false, identity::configure_pad_display);  // not even a real iPad's points
  expect("1488x2266@0.75", false, identity::configure_pad_display);  // nor any fractional one
  expect("1488x2266", false, identity::configure_pad_display);     // no scale
  expect("1488x2268@2", false, identity::configure_pad_display);   // past the iPad mini's height
  expect("1488x2262@2", false, identity::configure_pad_display);   // short of it
  expect("1500x2282@2", false, identity::configure_pad_display);   // not a width it offers
  expect("1620x2468@2", false, identity::configure_pad_display);   // 810 pt is 810x1080, not mini shape
  expect("1620x2160@2", true, identity::configure_pad_display);    // the real iPad 9 geometry
  expect("2048x3118@2", false, identity::configure_pad_display);   // 1024 pt is 1024x1366
  expect("2048x2732@2", true, identity::configure_pad_display);    // the real 12.9" iPad Pro geometry
  expect("0x0@2", false, identity::configure_pad_display);         // nothing
  expect("1488x02266@2", false, identity::configure_pad_display);  // not written as PadDisplay writes it
  return failures;
}

int main(int argc, char** argv) {
  if (argc > 1 && !strcmp(argv[1], "pad")) {
    std::string base = make_root("iPad14,1");
    const std::string dir = base + "/root";
    std::filesystem::create_directory(dir);
    std::filesystem::rename(base + "/System", dir + "/System");
    path::set_root(dir.c_str());
    const std::string mgdir = dir + "/private/var/containers/Shared/SystemGroup/"
        "systemgroup.com.apple.mobilegestaltcache/Library/Caches";
    std::filesystem::create_directories(mgdir);
    const std::string cache = mgdir + "/com.apple.MobileGestalt.plist";
    auto write_cache = [&] { if (FILE* f = fopen(cache.c_str(), "w")) fclose(f); };
    write_cache();
    if (!identity::configure_pad_display("1620x2160@2") ||
        !identity::sync_mobilegestalt_mode(dir.c_str(), 1620, 2160, false) ||
        std::filesystem::exists(cache)) {
      fprintf(stderr, "FAIL changed iPad geometry invalidates MobileGestalt cache\n");
      ++failures;
    }
    write_cache();
    if (identity::sync_mobilegestalt_mode(dir.c_str(), 1620, 2160, false) ||
        !std::filesystem::exists(cache)) {
      fprintf(stderr, "FAIL repeated iPad geometry preserves MobileGestalt cache\n");
      ++failures;
    }
    pad_tests();
    std::error_code error;
    std::filesystem::remove_all(base, error);
    return failures ? 1 : 0;
  }
  const char* tmp = getenv("TMPDIR");
  if (!tmp || !*tmp) tmp = access("/data/local/tmp", W_OK) == 0 ? "/data/local/tmp" : "/tmp";
  // Verify iPad MobileGestalt cache handling in an isolated child process before loading the phone root.
  {
    pid_t ipad_child = fork();
    if (ipad_child == 0) {
      int cfails = 0;
      char pbuf[256];
      snprintf(pbuf, sizeof pbuf, "%s/ipadtest.XXXXXX", tmp);
      char* pbase = mkdtemp(pbuf);
      if (!pbase) _exit(2);
      const std::string proot = std::string(pbase) + "/root";
      const std::string pcaches = proot + "/System/Library/Caches/idroid";
      const std::string mgdir =
          proot + "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches";
      const std::string mgcache = mgdir + "/com.apple.MobileGestalt.plist";
      const std::string marker = std::string(pbase) + "/display-mode";
      std::error_code ec;
      std::filesystem::create_directories(pcaches, ec);
      std::filesystem::create_directories(mgdir, ec);
      if (FILE* f = fopen((pcaches + "/identity").c_str(), "w")) {
        fputs("machine=iPad14,1\nboard=J310AP\ntarget_type=J310\n", f);
        fclose(f);
      }
      auto write_cache = [&] {
        if (FILE* f = fopen(mgcache.c_str(), "w")) {
          fputs("cache", f);
          fclose(f);
        }
      };
      auto exists = [](const std::string& p) { return access(p.c_str(), F_OK) == 0; };
      path::set_root(proot.c_str());

      // 1. Initial unmodified iPad boot leaves cache and display_scale() untouched and writes no marker.
      write_cache();
      if (identity::sync_mobilegestalt_mode(proot.c_str(), 1488, 2266, false) ||
          identity::display_scale() != 2 || !exists(mgcache) || exists(marker)) {
        fprintf(stderr, "FAIL initial unmodified iPad boot\n");
        ++cfails;
      }

      // 2 & 3. Overridden iPad boot clears cache and writes marker; repeat boot keeps cache.
      pid_t ov_child = fork();
      if (ov_child == 0) {
        int ofails = 0;
        if (!identity::configure_device_model("iPad17,3")) ++ofails;
        if (!identity::sync_mobilegestalt_mode(proot.c_str(), 1488, 2266, false) ||
            exists(mgcache) || !exists(marker)) {
          fprintf(stderr, "FAIL overridden iPad boot cache invalidation\n");
          ++ofails;
        }
        char buf[96] = {};
        if (FILE* f = fopen(marker.c_str(), "r")) {
          if (!fgets(buf, sizeof buf, f)) buf[0] = 0;
          fclose(f);
        }
        if (!strstr(buf, "|iPad17,3|v2\n")) {
          fprintf(stderr, "FAIL overridden iPad marker: %s\n", buf);
          ++ofails;
        }
        write_cache();
        if (identity::sync_mobilegestalt_mode(proot.c_str(), 1488, 2266, false) ||
            !exists(mgcache)) {
          fprintf(stderr, "FAIL repeated overridden iPad boot cleared cache\n");
          ++ofails;
        }
        _exit(ofails ? 1 : 0);
      }
      int ov_status = -1;
      if (ov_child <= 0 || waitpid(ov_child, &ov_status, 0) != ov_child ||
          !WIFEXITED(ov_status) || WEXITSTATUS(ov_status) != 0) {
        ++cfails;
      }

      // 4. Reverting to unmodified iPad boot clears cache and removes marker.
      write_cache();
      if (!identity::sync_mobilegestalt_mode(proot.c_str(), 1488, 2266, false) ||
          exists(mgcache) || exists(marker)) {
        fprintf(stderr, "FAIL revert unmodified iPad boot\n");
        ++cfails;
      }

      // 5. Subsequent unmodified iPad boot keeps cache and writes no marker.
      write_cache();
      if (identity::sync_mobilegestalt_mode(proot.c_str(), 1488, 2266, false) ||
          !exists(mgcache) || exists(marker)) {
        fprintf(stderr, "FAIL subsequent unmodified iPad boot\n");
        ++cfails;
      }

      std::filesystem::remove_all(pbase, ec);
      _exit(cfails ? 1 : 0);
    }
    int ipad_status = -1;
    if (ipad_child <= 0 || waitpid(ipad_child, &ipad_status, 0) != ipad_child ||
        !WIFEXITED(ipad_status) || WEXITSTATUS(ipad_status) != 0) {
      fprintf(stderr, "FAIL iPad MobileGestalt cache lifecycle test\n");
      ++failures;
    } else {
      printf("ok iPad MobileGestalt cache lifecycle\n");
    }
  }

  std::string dir = make_root("iPhone15,2");
  phone_tests(dir);

  // The identity caches its machine once a process has read it (identity.cpp), so the
  // iPad's own expectations run in a fresh image of this test.
  pid_t pid = fork();
  if (pid == 0) {
    execl("/proc/self/exe", "identitytest", "pad", static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  waitpid(pid, &status, 0);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "FAIL identitytest pad");
    ++failures;
  }

  std::error_code error;
  std::filesystem::remove_all(dir, error);
  if (failures) {
    fprintf(stderr, "identitytest: %d failures\n", failures);
    return 1;
  }
  printf("identitytest: done\n");
  return 0;
}
