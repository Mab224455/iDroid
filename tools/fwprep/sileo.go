// SPDX-License-Identifier: GPL-3.0-or-later

package main

// The rootless bootstrap of the opt-in package setting. iDroid carries neither Procursus's
// bootstrap nor the package managers: the app downloads them from their projects when the
// user turns the setting on, and this file says which files those are (sileoInputs: where
// each comes from, its size and its SHA-256) and makes of them one tar archive of what goes
// under /private/var/jb, which the app unpacks (SileoBootstrap.java).
//
// The archive is the bootstrap's var/jb, then each package's var/jb over it, with every
// package entered in dpkg's status database and its file list, as dpkg would have left
// them, and commands for restarting SpringBoard that work in iDroid for a root without
// idroid-pkgclient (the app replaces them with it when it is there).
//
// Two package managers are delivered this way: Sileo, which the setting was named for, and
// Zebra, which answers to the same repositories and does not replace it. Each package also
// carries, under Library/idroid/managed/, the list of files it owns and its control stanza,
// so that the app can install one package alone into a root that already exists
// (SileoBootstrap.installManaged) without replaying the whole archive over the user's
// changes.

import (
	"archive/tar"
	"bufio"
	"bytes"
	"compress/gzip"
	"crypto/md5"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"

	"github.com/klauspost/compress/zstd"
	"github.com/ulikunitz/xz"
	"github.com/ulikunitz/xz/lzma"
)

type sileoInput struct {
	name   string // the file's name in the directory of downloads
	size   int64
	sha256 string
	url    string
	pkg    string // the package's own name, "" for the bootstrap
}

// A new version of any of them is a new URL with its size and checksum, together. The first
// is the bootstrap, the rest are packages laid over its var/jb.
var sileoInputs = []sileoInput{
	{
		name:   "bootstrap-iphoneos-arm64.tar.zst",
		size:   20772810,
		sha256: "8354c3aa1ecdad8ebc47d9a76dfca6f830a2b757278068bd33b98bf1d638a9cb",
		url:    "https://apt.procurs.us/bootstraps/1900/bootstrap-iphoneos-arm64.tar.zst",
	},
	{
		name:   "org.coolstar.sileo_2.5.1_iphoneos-arm64.deb",
		size:   2909972,
		sha256: "8e3c90e5a7d32f4ca207a0ac30d3cfa8a13dca86a2b4e11cb3f9e5c68d7bc97a",
		url:    "https://github.com/Sileo/Sileo/releases/download/2.5.1/org.coolstar.sileo_2.5.1_iphoneos-arm64.deb",
		pkg:    "org.coolstar.sileo",
	},
	{
		name:   "xyz.willy.zebra_1.1.36_iphoneos-arm64.deb",
		size:   3616770,
		sha256: "91900ce44684a2b163b0f887609fff95e3296f58d35b82a83ebb351d46b01052",
		url:    "https://apt.procurs.us/pool/main/iphoneos-arm64-rootless/1900/zebra/xyz.willy.zebra_1.1.36_iphoneos-arm64.deb",
		pkg:    "xyz.willy.zebra",
	},
}

func sileoCmd(args []string) error {
	switch {
	case len(args) == 1 && args[0] == "list":
		// One line a file: its name, size, SHA-256, URL and, for a package, the name the
		// package gives itself in its control file ("-" for the bootstrap, which is no package).
		for _, in := range sileoInputs {
			pkg := in.pkg
			if pkg == "" {
				pkg = "-"
			}
			fmt.Printf("%s\t%d\t%s\t%s\t%s\n", in.name, in.size, in.sha256, in.url, pkg)
		}
		return nil
	case len(args) == 2 && args[0] == "tar":
		// Standard output is the archive: an error is not to be written into it (main does).
		out := bufio.NewWriterSize(os.Stdout, 1<<20)
		err := sileoTar(args[1], sileoInputs, out)
		if err == nil {
			err = out.Flush()
		}
		if err != nil {
			fmt.Fprintln(os.Stderr, "fwprep:", err)
			os.Exit(1)
		}
		return nil
	case len(args) == 3 && args[0] == "pkg":
		// One package of the archive, to install into a root that already exists: its files
		// under var/jb, its dpkg file list and stanza, and what the app reads to record it.
		out := bufio.NewWriterSize(os.Stdout, 1<<20)
		err := sileoPackageTar(args[1], args[2], sileoInputs, out)
		if err == nil {
			err = out.Flush()
		}
		if err != nil {
			fmt.Fprintln(os.Stderr, "fwprep:", err)
			os.Exit(1)
		}
		return nil
	case len(args) == 1 && args[0] == "managed":
		for _, in := range sileoInputs {
			if in.pkg != "" {
				fmt.Println(in.pkg)
			}
		}
		return nil
	}
	usage()
	return nil
}

// sileoPackagePlan is one package of the archive: the download it comes from, the name its
// control file gives, and that control file's stanza for dpkg's status database.
type sileoPackagePlan struct {
	input  sileoInput
	name   string
	stanza string
}

// sileoPlans reads the control file of each package in inputs (the bootstrap is not one).
func sileoPlans(dir string, inputs []sileoInput) []sileoPackagePlan {
	plans := make([]sileoPackagePlan, 0, len(inputs))
	for _, in := range inputs {
		control, _, err := debMembers(filepath.Join(dir, in.name))
		if err != nil {
			continue
		}
		stanza, err := debControl(control)
		if err != nil {
			continue
		}
		name := stanzaField(stanza, "Package")
		if name == "" {
			continue
		}
		plans = append(plans, sileoPackagePlan{input: in, name: name, stanza: stanza})
	}
	return plans
}

// sileoPackageTar writes the archive of one package alone, for a root that already exists and
// has the bootstrap: the members of its data archive under var/jb, its dpkg file list, and
// the files the app reads to record it (Library/idroid/managed/).
func sileoPackageTar(dir, want string, inputs []sileoInput, w io.Writer) error {
	plans := sileoPlans(dir, inputs[1:])
	var plan *sileoPackagePlan
	for i := range plans {
		if plans[i].name == want {
			plan = &plans[i]
			break
		}
	}
	if plan == nil {
		return fmt.Errorf("no package named %q in the downloads", want)
	}
	if err := sileoVerify(filepath.Join(dir, plan.input.name), plan.input); err != nil {
		return err
	}
	_, data, err := debMembers(filepath.Join(dir, plan.input.name))
	if err != nil {
		return err
	}
	dr, err := decompressed(data.name, data.body)
	if err != nil {
		return err
	}
	defer dr.Close()
	tw := tar.NewWriter(w)
	files, sums, err := copyJBSum(tw, tar.NewReader(dr), nil)
	if err != nil {
		return fmt.Errorf("%s: %w", plan.input.name, err)
	}
	list := "/var\n/var/jb\n"
	for _, f := range files {
		list += "/var/jb/" + f + "\n"
	}
	if err := tarFile(tw, "Library/dpkg/info/"+plan.name+".list", 0644, []byte(list)); err != nil {
		return err
	}
	if err := tarFile(tw, "Library/dpkg/info/"+plan.name+".md5sums", 0644, md5sumsBody(sums)); err != nil {
		return err
	}
	if err := tarFile(tw, "Library/idroid/managed/"+plan.name+".files", 0644,
		[]byte(strings.Join(files, "\n")+"\n")); err != nil {
		return err
	}
	if err := tarFile(tw, "Library/idroid/managed/"+plan.name+".stanza", 0644, []byte(plan.stanza+"\n")); err != nil {
		return err
	}
	return tw.Close()
}

// sileoTar writes the archive of /private/var/jb made of the downloads in dir. Nothing is
// written before every file is known to be the one sileoInputs names.
func sileoTar(dir string, inputs []sileoInput, w io.Writer) error {
	// The bootstrap and at least one package over it (Sileo, and Zebra beside it).
	if len(inputs) < 2 {
		return fmt.Errorf("expected the bootstrap and a package, got %d inputs", len(inputs))
	}
	for _, in := range inputs {
		if err := sileoVerify(filepath.Join(dir, in.name), in); err != nil {
			return err
		}
	}
	// Each package's control file and file list, read before anything is written.
	plans := sileoPlans(dir, inputs[1:])
	if len(plans) != len(inputs)-1 {
		return fmt.Errorf("a package has no Package in its control file")
	}

	tw := tar.NewWriter(w)
	bootstrap, err := os.Open(filepath.Join(dir, inputs[0].name))
	if err != nil {
		return err
	}
	defer bootstrap.Close()
	zr, err := zstd.NewReader(bufio.NewReaderSize(bootstrap, 1<<20))
	if err != nil {
		return err
	}
	defer zr.Close()
	// Every package's stanza goes into the bootstrap's status database where the archive has it.
	if _, err := copyJB(tw, tar.NewReader(zr), func(name string, body []byte) []byte {
		if name != "Library/dpkg/status" {
			return nil
		}
		body = holdLaunchctl(body)
		for _, p := range plans {
			if bytes.Contains(body, []byte("Package: "+p.name+"\n")) {
				continue
			}
			body = appendStanza(body, p.stanza)
		}
		return body
	}); err != nil {
		return fmt.Errorf("%s: %w", inputs[0].name, err)
	}

	for _, p := range plans {
		_, data, err := debMembers(filepath.Join(dir, p.input.name))
		if err != nil {
			return err
		}
		dr, err := decompressed(data.name, data.body)
		if err != nil {
			return err
		}
		defer dr.Close()
		files, sums, err := copyJBSum(tw, tar.NewReader(dr), nil)
		if err != nil {
			return fmt.Errorf("%s: %w", p.input.name, err)
		}
		// dpkg's list of the package's files: paths in the guest, the directories above them too.
		list := "/var\n/var/jb\n"
		for _, f := range files {
			list += "/var/jb/" + f + "\n"
		}
		if err := tarFile(tw, "Library/dpkg/info/"+p.name+".list", 0644, []byte(list)); err != nil {
			return err
		}
		// Its md5sums, as dpkg writes them when it unpacks: the digest of each file it
		// wrote, so that `dpkg --audit` does not list the package as needing a reinstall.
		if err := tarFile(tw, "Library/dpkg/info/"+p.name+".md5sums", 0644, md5sumsBody(sums)); err != nil {
			return err
		}
		// What the app needs to install this one package alone into an existing root: the
		// paths it owns, and its control stanza for a status database that lacks it.
		if err := tarFile(tw, "Library/idroid/managed/"+p.name+".files", 0644,
			[]byte(strings.Join(files, "\n")+"\n")); err != nil {
			return err
		}
		if err := tarFile(tw, "Library/idroid/managed/"+p.name+".stanza", 0644, []byte(p.stanza+"\n")); err != nil {
			return err
		}
	}
	for _, s := range sileoShims {
		if err := tarFile(tw, s.name, 0755, []byte(s.body)); err != nil {
			return err
		}
	}
	return tw.Close()
}

// stanzaField is one field of a Debian control stanza, "" when it is not there.
func stanzaField(stanza, key string) string {
	prefix := key + ": "
	for _, line := range strings.Split(stanza, "\n") {
		if strings.HasPrefix(line, prefix) {
			return strings.TrimSpace(line[len(prefix):])
		}
	}
	return ""
}

func sileoVerify(path string, in sileoInput) error {
	f, err := os.Open(path)
	if err != nil {
		return err
	}
	defer f.Close()
	h := sha256.New()
	n, err := io.Copy(h, f)
	if err != nil {
		return err
	}
	if n != in.size || hex.EncodeToString(h.Sum(nil)) != in.sha256 {
		return fmt.Errorf("%s is not the file from %s (size or SHA-256 differs)", in.name, in.url)
	}
	return nil
}

// jbName is an archive member's path under var/jb, or "" for one that is not under it.
func jbName(name string) string {
	name = strings.TrimSuffix(filepath.ToSlash(filepath.Clean("/"+name)), "/")
	for _, prefix := range []string{"/private/var/jb/", "/var/jb/"} {
		if rest, ok := strings.CutPrefix(name, prefix); ok {
			return rest
		}
	}
	return ""
}

// copyJB copies the members under var/jb of one archive to another, named from var/jb.
// rewrite, if any, may give other contents for a regular file (nil leaves it as it is).
// It returns the names it wrote.
func copyJB(tw *tar.Writer, tr *tar.Reader, rewrite func(name string, body []byte) []byte) ([]string, error) {
	names, _, err := copyJBSum(tw, tr, rewrite)
	return names, err
}

// copyJBSum is copyJB and, for every regular file it writes, the MD5 of the bytes it wrote,
// keyed by the name dpkg's md5sums lists it under (the guest path without its leading slash).
// A package's md5sums control file is what `dpkg --audit` reads, and dpkg writes it from the
// files it unpacks: this is the same digest of the same bytes the archive carries.
func copyJBSum(tw *tar.Writer, tr *tar.Reader,
	rewrite func(name string, body []byte) []byte) ([]string, map[string]string, error) {
	var names []string
	sums := make(map[string]string)
	for {
		h, err := tr.Next()
		if err == io.EOF {
			return names, sums, nil
		}
		if err != nil {
			return nil, nil, err
		}
		if strings.IndexByte(h.Name, 0) >= 0 || strings.IndexByte(h.Linkname, 0) >= 0 || h.Size < 0 {
			return nil, nil, fmt.Errorf("invalid tar entry %q", h.Name)
		}
		name := jbName(h.Name)
		if name == "" {
			continue
		}
		out := &tar.Header{
			Typeflag: h.Typeflag,
			Name:     name,
			Linkname: h.Linkname,
			Mode:     h.Mode & 07777,
			ModTime:  h.ModTime,
			Format:   tar.FormatPAX,
		}
		var body io.Reader
		switch h.Typeflag {
		case tar.TypeDir:
			out.Name += "/"
		case tar.TypeSymlink:
			if out.Linkname == "" {
				return nil, nil, fmt.Errorf("empty symlink target for %q", h.Name)
			}
		case tar.TypeLink:
			if out.Linkname = jbName(h.Linkname); out.Linkname == "" {
				continue
			}
		case tar.TypeReg:
			out.Size = h.Size
			body = tr
			if rewrite != nil && h.Size < 16<<20 {
				b, err := io.ReadAll(tr)
				if err != nil {
					return nil, nil, err
				}
				if changed := rewrite(name, b); changed != nil {
					b = changed
				}
				out.Size = int64(len(b))
				body = bytes.NewReader(b)
			}
		default:
			continue
		}
		if err := tw.WriteHeader(out); err != nil {
			return nil, nil, err
		}
		if body != nil {
			digest := md5.New()
			if _, err := io.Copy(io.MultiWriter(tw, digest), body); err != nil {
				return nil, nil, err
			}
			if h.Typeflag == tar.TypeReg {
				sums[name] = hex.EncodeToString(digest.Sum(nil))
			}
		}
		names = append(names, name)
	}
}

// md5sumsBody is a package's md5sums control file: one line a regular file, "<md5>  <path>"
// with the path as dpkg writes it (the guest path, no leading slash), sorted by path.
func md5sumsBody(sums map[string]string) []byte {
	paths := make([]string, 0, len(sums))
	for p := range sums {
		paths = append(paths, p)
	}
	sort.Strings(paths)
	var b bytes.Buffer
	for _, p := range paths {
		fmt.Fprintf(&b, "%s  %s\n", sums[p], p)
	}
	return b.Bytes()
}

func tarFile(tw *tar.Writer, name string, mode int64, body []byte) error {
	if err := tw.WriteHeader(&tar.Header{
		Typeflag: tar.TypeReg, Name: name, Mode: mode, Size: int64(len(body)), Format: tar.FormatPAX,
	}); err != nil {
		return err
	}
	_, err := tw.Write(body)
	return err
}

// holdLaunchctl keeps apt from putting the bootstrap's launchctl back over the command that
// works here: the package is held, at a version no repository has.
func holdLaunchctl(status []byte) []byte {
	lines := strings.Split(string(status), "\n")
	in := false
	for i, line := range lines {
		switch {
		case strings.HasPrefix(line, "Package: "):
			in = line == "Package: launchctl"
		case in && line == "Status: install ok installed":
			lines[i] = "Status: hold ok installed"
		case in && strings.HasPrefix(line, "Version: "):
			lines[i] = "Version: 99:1.2.0-idroid"
		}
	}
	return []byte(strings.Join(lines, "\n"))
}

// appendStanza adds a package's stanza to a status database, a blank line between stanzas.
func appendStanza(status []byte, stanza string) []byte {
	s := strings.TrimRight(string(status), "\n")
	if s != "" {
		s += "\n\n"
	}
	return []byte(s + stanza + "\n")
}

type debMember struct {
	name string
	body []byte
}

// debMembers reads a Debian package (an ar archive) for its control and data archives.
func debMembers(path string) (control, data debMember, err error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return control, data, err
	}
	const magic = "!<arch>\n"
	if !bytes.HasPrefix(raw, []byte(magic)) {
		return control, data, fmt.Errorf("%s: not a Debian package", filepath.Base(path))
	}
	for off := len(magic); off+60 <= len(raw); {
		hdr := raw[off : off+60]
		name := strings.TrimSuffix(strings.TrimRight(string(hdr[:16]), " "), "/")
		size, perr := strconv.Atoi(strings.TrimRight(string(hdr[48:58]), " "))
		trailer := string(hdr[58:60])
		off += 60
		if perr != nil || trailer != "`\n" || size < 0 || size > len(raw)-off {
			return control, data, fmt.Errorf("%s: damaged Debian package", filepath.Base(path))
		}
		m := debMember{name, raw[off : off+size]}
		switch {
		case strings.HasPrefix(name, "control.tar"):
			control = m
		case strings.HasPrefix(name, "data.tar"):
			data = m
		}
		off += size + size&1
	}
	if control.body == nil || data.body == nil {
		return control, data, fmt.Errorf("%s: no control or data archive", filepath.Base(path))
	}
	return control, data, nil
}

type zstdReadCloser struct {
	*zstd.Decoder
}

func (z zstdReadCloser) Close() error {
	z.Decoder.Close()
	return nil
}

// lzma.Reader reads from the bytes.Reader decompressed() made: there is nothing to close,
// the reader over them is what Close() is for (the signature the callers share).
type lzmaReadCloser struct {
	*lzma.Reader
}

func (lzmaReadCloser) Close() error { return nil }

func decompressed(name string, body []byte) (io.ReadCloser, error) {
	r := bytes.NewReader(body)
	switch filepath.Ext(name) {
	case ".tar":
		return io.NopCloser(r), nil
	case ".xz":
		xr, err := xz.NewReader(r)
		if err != nil {
			return nil, err
		}
		return io.NopCloser(xr), nil
	case ".gz":
		return gzip.NewReader(r)
	case ".zst":
		zr, err := zstd.NewReader(r)
		if err != nil {
			return nil, err
		}
		return zstdReadCloser{zr}, nil
	case ".lzma":
		lr, err := lzma.NewReader(r)
		if err != nil {
			return nil, err
		}
		return lzmaReadCloser{lr}, nil
	}
	return nil, fmt.Errorf("%s: compression not known", name)
}

const sileoMaxControlSize = 1 << 20

// debControl is the package's stanza for dpkg's status database: its control file, as installed.
func debControl(control debMember) (string, error) {
	r, err := decompressed(control.name, control.body)
	if err != nil {
		return "", err
	}
	defer r.Close()
	tr := tar.NewReader(r)
	for {
		h, err := tr.Next()
		if err != nil {
			return "", errors.New("Debian package without a control file")
		}
		if (h.Typeflag != tar.TypeReg && h.Typeflag != tar.TypeRegA) || filepath.Clean(h.Name) != "control" {
			continue
		}
		raw, err := io.ReadAll(io.LimitReader(tr, sileoMaxControlSize+1))
		if err != nil {
			return "", err
		}
		if len(raw) > sileoMaxControlSize {
			return "", errors.New("Debian package control file is too large")
		}
		var b strings.Builder
		for _, line := range strings.Split(strings.TrimRight(string(raw), "\n"), "\n") {
			b.WriteString(line + "\n")
			if strings.HasPrefix(line, "Package:") {
				b.WriteString("Status: install ok installed\n")
			}
		}
		return strings.TrimRight(b.String(), "\n"), nil
	}
}

const sileoKillProc = `#!/var/jb/bin/sh
export PATH="/var/jb/usr/bin:/var/jb/bin:/var/jb/usr/sbin:/var/jb/sbin:$PATH"
kill_proc() {
  name="$1"
  hit=0
  if command -v killall >/dev/null 2>&1; then
    killall -9 "$name" 2>/dev/null && hit=1 || true
  fi
  if [ "$hit" = "0" ] && command -v pkill >/dev/null 2>&1; then
    pkill -9 -x "$name" 2>/dev/null && hit=1 || true
  fi
  if [ "$hit" = "0" ]; then
    for pid in $(ps -ax -o pid=,comm= 2>/dev/null | awk -v n="$name" '$2 == n || $2 ~ ("/" n "$") { print $1 }'); do
      kill -9 "$pid" 2>/dev/null || true
    done
  fi
}
`

const sileoRestartAll = sileoKillProc + "kill_proc Preferences\nkill_proc SpringBoard\nkill_proc Sileo\nexit 0\n"

// The bootstrap's own sbreload, ldrestart, reboot and launchctl ask launchd for what this
// system's launchd does not do. These end the processes instead.
var sileoShims = []struct{ name, body string }{
	{"usr/bin/sbreload", sileoKillProc + "kill_proc SpringBoard\nexit 0\n"},
	{"usr/bin/ldrestart", sileoRestartAll},
	{"sbin/reboot", sileoRestartAll},
	{"usr/bin/launchctl", `#!/var/jb/bin/sh
export PATH="/var/jb/usr/bin:/var/jb/bin:/var/jb/usr/sbin:/var/jb/sbin:$PATH"
case "${1:-}" in
  reboot)
    exec /var/jb/usr/bin/ldrestart
    ;;
  kickstart|stop)
    if printf '%s' "$*" | grep -qi "SpringBoard"; then
      exec /var/jb/usr/bin/sbreload
    fi
    exit 0
    ;;
  *)
    exit 0
    ;;
esac
`},
}
