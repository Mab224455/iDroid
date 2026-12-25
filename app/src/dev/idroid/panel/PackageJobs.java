// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.content.Context;
import android.os.FileObserver;
import android.util.Log;

import java.io.File;

/**
 * Watches the guest's dpkg database for a package installed while iOS runs, so that the
 * package's launch daemon is in launchd's cache for the next boot.
 *
 * A package of the rootless bootstrap puts its job in /var/jb/Library/LaunchDaemons, as on a
 * jailbroken device, where a jailbreak's launchctl loads it. This firmware's launchd is the
 * unpatched one: it reads its jobs from /System/Library/xpc/launchd.plist only, and there is
 * no launchctl that can add one to a running system. `fwprep job -packages` puts them in that
 * cache, and the boot path runs it (GuestFiles.install); a package installed after that boot
 * was prepared would otherwise wait for whatever boot came next to be noticed.
 *
 * The database is the trigger because every install writes it, whichever did it: Sileo
 * through dpkg, or the IPA installer for a package that carries one. The cache is written
 * only, which launchd reads at boot: the running system is left alone.
 */
final class PackageJobs {
    private static final String TAG = "iDroid";
    /** dpkg's database, under the guest root: one file every install rewrites. */
    private static final String STATUS = "private/var/jb/Library/dpkg/status";

    private final Context app;
    private FileObserver observer;

    PackageJobs(Context context) {
        app = context.getApplicationContext();
    }

    /** The file whose changes mean a package may have been installed. */
    private File status() {
        return new File(Kernel.home(app), "root/" + STATUS);
    }

    @SuppressWarnings("deprecation")  // FileObserver(String, int) is Android 10's
    synchronized void start() {
        if (observer != null) return;
        File status = status();
        File dir = status.getParentFile();
        if (dir == null || !dir.isDirectory()) return;  // no bootstrap: nothing to watch
        // dpkg writes the database in place (a file that is rewritten) and some tools put a
        // new one in its place (a rename): both are a package installed or removed.
        observer = new FileObserver(dir.getPath(),
                FileObserver.CLOSE_WRITE | FileObserver.MOVED_TO) {
            @Override
            public void onEvent(int event, String path) {
                if (status.getName().equals(path)) changed();
            }
        };
        observer.startWatching();
    }

    synchronized void stop() {
        if (observer != null) observer.stopWatching();
        observer = null;
    }

    /**
     * The database changed: put the jobs of the packages now installed into launchd's cache.
     * Runs off the main thread, which an install's own thread should not wait on.
     */
    private synchronized void changed() {
        if (observer == null) return;
        // The cache is written for the next boot and fwprep changes nothing where it is
        // current, so a second event for one install costs a process and writes no file.
        new Thread(() -> {
            // The write may still be finishing in the guest: the cache is written for the
            // next boot, so a moment's delay costs nothing and the database is then whole.
            android.os.SystemClock.sleep(1000);
            if (!GuestFiles.registerPackageJobs(app))
                Log.w(TAG, "package daemons not registered for the next boot");
        }, "package jobs").start();
    }
}
