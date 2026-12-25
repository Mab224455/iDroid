// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import java.io.File;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Procursus's rootless bootstrap and Sileo, from their projects' servers. iDroid does not
 * carry them: the user who turns the Sileo setting on downloads them, to
 * {@code HOME/sileo-download}, and the next boot installs them (SileoBootstrap) and removes
 * the downloads. Which files they are, with their sizes and SHA-256, is fwprep's to say
 * ({@code fwprep sileo list}, tools/fwprep/sileo.go); a file that is not the one named is
 * not kept, and fwprep checks both again before it unpacks them.
 */
final class SileoDownload {
    static final class Item {
        final String name, sha256, url;
        /** The package's own name from its control file, "" for the bootstrap. */
        final String pkg;
        final long size;

        Item(String name, long size, String sha256, String url) {
            this(name, size, sha256, url, "");
        }

        Item(String name, long size, String sha256, String url, String pkg) {
            this.name = name;
            this.size = size;
            this.sha256 = sha256;
            this.url = url;
            this.pkg = pkg;
        }
    }

    interface Progress {
        void at(long done, long total);
    }

    interface Fetcher {
        /** The body of the file at an https URL. */
        InputStream open(String url) throws IOException;
    }

    private SileoDownload() { }

    static File dir(File home) {
        return new File(home, "sileo-download");
    }

    /** Are both files there, whole and checked? */
    static boolean ready(File dir) {
        return new File(dir, "ready").isFile();
    }

    /**
     * The downloads were not what fwprep installs (a file changed on the storage, or this
     * build names other files than the one that fetched them): no longer ready, so that the
     * setting is off and turning it on fetches what is wrong again. The files stay; the ones
     * that are still right are not fetched twice.
     */
    static void reject(File dir) {
        new File(dir, "ready").delete();
    }

    static void clear(File dir) {
        File[] files = dir.listFiles();
        if (files != null) for (File f : files) f.delete();
        dir.delete();
    }

    /**
     * What fwprep names: lines of name, size, SHA-256, URL and the package's own name (a fifth
     * column, "-" for the bootstrap), tabs between.
     */
    static List<Item> parse(String listing) throws IOException {
        List<Item> items = new ArrayList<>();
        Set<String> seen = new HashSet<>();
        for (String line : listing.split("\n")) {
            if (line.isEmpty()) continue;
            String[] f = line.split("\t");
            try {
                if ((f.length != 4 && f.length != 5) || f[0].isEmpty() || f[0].contains("/") || f[0].contains("\\")
                        || f[0].startsWith(".") || f[0].indexOf('\0') >= 0 || f[0].indexOf('\r') >= 0
                        || !seen.add(f[0])
                        || !f[2].matches("[0-9a-fA-F]{64}")
                        || !f[3].startsWith("https://")) {
                    throw new IOException("unexpected line from fwprep: " + line);
                }
                long size = Long.parseLong(f[1]);
                if (size < 0) throw new IOException("unexpected line from fwprep: " + line);
                String pkg = f.length == 5 && !f[4].equals("-") ? f[4] : "";
                items.add(new Item(f[0], size, f[2].toLowerCase(Locale.ROOT), f[3], pkg));
            } catch (NumberFormatException e) {
                throw new IOException("unexpected line from fwprep: " + line);
            }
        }
        if (items.isEmpty()) throw new IOException("fwprep names no files");
        return items;
    }

    static List<Item> items(File fwprep) throws IOException {
        Process p = new ProcessBuilder(Pin.wrap(fwprep.getPath(), "sileo", "list")).start();
        try (InputStream in = p.getInputStream()) {
            java.io.ByteArrayOutputStream all = new java.io.ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            for (int n; (n = in.read(buf)) > 0; ) all.write(buf, 0, n);
            int status;
            try {
                status = p.waitFor();
            } catch (InterruptedException e) {
                p.destroyForcibly();
                Thread.currentThread().interrupt();
                throw new InterruptedIOException("interrupted waiting for fwprep sileo list");
            }
            if (status != 0) throw new IOException("fwprep sileo list failed (exit " + status + ")");
            return parse(new String(all.toByteArray(), StandardCharsets.UTF_8));
        } finally {
            p.destroy();
        }
    }

    static Fetcher https(String userAgent) {
        return url -> {
            HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
            boolean handedOff = false;
            try {
                c.setConnectTimeout(20000);
                c.setReadTimeout(30000);
                c.setRequestProperty("User-Agent", userAgent);
                int code = c.getResponseCode();
                // A redirect to http is not followed, so what answers is an https server.
                if (code != 200) {
                    throw new IOException(new URL(url).getHost() + " answered " + code);
                }
                InputStream stream = new FilterInputStream(c.getInputStream()) {
                    @Override public void close() throws IOException {
                        try {
                            super.close();
                        } finally {
                            c.disconnect();
                        }
                    }
                };
                handedOff = true;
                return stream;
            } finally {
                if (!handedOff) c.disconnect();
            }
        };
    }

    /**
     * Downloads what is not yet in {@code dir}. A file is kept under its name only once its
     * size and SHA-256 are the ones fwprep names; {@code ready} says all of them are.
     */
    static void fetch(List<Item> items, File dir, Fetcher fetcher, Progress progress, AtomicBoolean cancelled)
            throws IOException {
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        File ready = new File(dir, "ready");
        Files.deleteIfExists(ready.toPath());
        long total = 0, done = 0;
        for (Item item : items) {
            try {
                total = Math.addExact(total, item.size);
            } catch (ArithmeticException e) {
                throw new IOException("download size overflow", e);
            }
        }
        byte[] buf = new byte[65536];
        for (Item item : items) {
            File file = new File(dir, item.name);
            if (Files.isRegularFile(file.toPath(), LinkOption.NOFOLLOW_LINKS) && file.length() == item.size) {
                try (InputStream in = Files.newInputStream(file.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                    if (item.sha256.equals(sha256(in, null, item.size, buf, cancelled, null, 0, 0))) {
                        done += item.size;
                        progress.at(done, total);
                        continue;
                    }
                }
            }
            File part = new File(dir, item.name + ".part");
            Files.deleteIfExists(part.toPath());
            try (InputStream in = fetcher.open(item.url);
                 OutputStream out = Files.newOutputStream(part.toPath(),
                         StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                String got = sha256(in, out, item.size, buf, cancelled, progress, done, total);
                if (!item.sha256.equals(got)) {
                    throw new IOException(item.name + " is not the expected file (SHA-256 differs)");
                }
            } catch (IOException | RuntimeException e) {
                Files.deleteIfExists(part.toPath());
                throw e;
            }
            Files.move(part.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING);
            done += item.size;
        }
        if (!ready.createNewFile()) throw new IOException("cannot create " + ready);
    }

    /** Reads exactly {@code size} bytes to the end of the stream, for their SHA-256 in hex. */
    private static String sha256(InputStream in, OutputStream out, long size, byte[] buf,
            AtomicBoolean cancelled, Progress progress, long before, long total) throws IOException {
        MessageDigest digest;
        try {
            digest = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
        long got = 0;
        for (int n; (n = in.read(buf)) != -1; ) {
            if (cancelled.get()) throw new InterruptedIOException("cancelled");
            got += n;
            if (got > size) throw new IOException("more data than expected");
            digest.update(buf, 0, n);
            if (out != null) out.write(buf, 0, n);
            if (progress != null) progress.at(before + got, total);
        }
        if (got != size) throw new IOException("less data than expected");
        StringBuilder hex = new StringBuilder(64);
        for (byte b : digest.digest()) hex.append(String.format(java.util.Locale.ROOT, "%02x", b & 0xff));
        return hex.toString();
    }

    /** The archive fwprep makes of the downloads, or null when they are not there. */
    static SileoBootstrap.Archive archive(File fwprep, File dir) {
        if (!ready(dir)) return null;
        return () -> {
            Process p = new ProcessBuilder(Pin.wrap(fwprep.getPath(), "sileo", "tar", dir.getPath()))
                    .redirectError(new File(dir, "fwprep.log")).start();
            return new FilterInputStream(p.getInputStream()) {
                @Override public void close() throws IOException {
                    IOException closeErr = null;
                    try {
                        super.close();
                    } catch (IOException e) {
                        closeErr = e;
                        p.destroyForcibly();
                    } finally {
                        try {
                            int status = p.waitFor();
                            if (closeErr == null && status != 0) {
                                closeErr = new IOException("fwprep sileo tar failed (" + dir + "/fwprep.log)");
                            }
                        } catch (InterruptedException e) {
                            p.destroyForcibly();
                            Thread.currentThread().interrupt();
                            if (closeErr == null) closeErr = new InterruptedIOException();
                        }
                    }
                    if (closeErr != null) throw closeErr;
                }
            };
        };
    }

    /**
     * The archive of one package of the downloads, to install into a root that already exists
     * ({@code fwprep sileo pkg}). Unlike {@link #archive}, the download need not be marked ready:
     * a package fetched on its own into a root the user already has never made the whole
     * bootstrap ready. Its {@code close} fails for a package fwprep cannot write.
     */
    static SileoBootstrap.Archive packageArchive(File fwprep, File dir, String pkg) {
        File log = new File(dir, "fwprep-pkg.log");
        return () -> {
            Process p = new ProcessBuilder(fwprep.getPath(), "sileo", "pkg", dir.getPath(), pkg)
                    .redirectError(log).start();
            return new FilterInputStream(p.getInputStream()) {
                @Override public void close() throws IOException {
                    super.close();
                    try {
                        if (p.waitFor() != 0) throw new IOException("fwprep sileo pkg failed (" + log + ")");
                    } catch (InterruptedException e) {
                        p.destroyForcibly();
                        Thread.currentThread().interrupt();
                        throw new InterruptedIOException();
                    }
                }
            };
        };
    }

    /**
     * The packages fwprep's listing names (the items with a package name of their own), and the
     * items of a single package. The bootstrap is the item that has no package name.
     */
    static List<Item> packageItems(List<Item> items, String pkg) {
        List<Item> out = new ArrayList<>();
        for (Item it : items) if (pkg.equals(it.pkg)) out.add(it);
        return out;
    }

    /** Every package the listing names, in order. */
    static List<String> packageNames(List<Item> items) {
        List<String> out = new ArrayList<>();
        for (Item it : items) {
            if (!it.pkg.isEmpty() && !out.contains(it.pkg)) out.add(it.pkg);
        }
        return out;
    }

    /**
     * Whether every file of a package is in {@code dir} whole, by the listing's size and SHA-256.
     * No network: what the boot path asks before installing a package it has.
     */
    static boolean packageReady(File dir, List<Item> items, String pkg) {
        List<Item> one = packageItems(items, pkg);
        if (one.isEmpty()) return false;
        for (Item it : one) {
            File f = new File(dir, it.name);
            if (!f.isFile() || f.length() != it.size) return false;
            try (InputStream in = Files.newInputStream(f.toPath())) {
                byte[] buf = new byte[65536];
                if (!it.sha256.equals(sha256(in, null, it.size, buf, new AtomicBoolean(), null, 0, 0))) {
                    return false;
                }
            } catch (IOException e) {
                return false;
            }
        }
        return true;
    }

    /**
     * Fetches one package's file into {@code dir} if it is not already there whole, without
     * requiring the whole bootstrap: the files are checked against the listing's size and
     * SHA-256, the same way {@link #fetch} checks them.
     */
    static void fetchPackage(List<Item> items, String pkg, File dir, Fetcher fetcher,
            Progress progress, AtomicBoolean cancelled) throws IOException {
        List<Item> one = packageItems(items, pkg);
        if (one.isEmpty()) throw new IOException("no file for package " + pkg);
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        long total = 0, done = 0;
        for (Item it : one) total += it.size;
        byte[] buf = new byte[65536];
        for (Item it : one) {
            File file = new File(dir, it.name);
            if (file.isFile() && file.length() == it.size) {
                try (InputStream in = Files.newInputStream(file.toPath())) {
                    if (it.sha256.equals(sha256(in, null, it.size, buf, cancelled, null, 0, 0))) {
                        done += it.size;
                        progress.at(done, total);
                        continue;
                    }
                }
            }
            File part = new File(dir, it.name + ".part");
            Files.deleteIfExists(part.toPath());
            try (InputStream in = fetcher.open(it.url);
                 OutputStream out = Files.newOutputStream(part.toPath(),
                         StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                String got = sha256(in, out, it.size, buf, cancelled, progress, done, total);
                if (!it.sha256.equals(got)) {
                    throw new IOException(it.name + " is not the expected file (SHA-256 differs)");
                }
            } catch (IOException | RuntimeException e) {
                Files.deleteIfExists(part.toPath());
                throw e;
            }
            Files.move(part.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING);
            done += it.size;
        }
    }
}
