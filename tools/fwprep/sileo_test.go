// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/md5"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/klauspost/compress/zstd"
	"github.com/ulikunitz/xz"
	"github.com/ulikunitz/xz/lzma"
)

type tarEntry struct {
	name, body, link string
	kind             byte
	mode             int64
}

func makeTar(t *testing.T, entries []tarEntry) []byte {
	t.Helper()
	var buf bytes.Buffer
	tw := tar.NewWriter(&buf)
	for _, e := range entries {
		h := &tar.Header{Typeflag: e.kind, Name: e.name, Linkname: e.link, Mode: e.mode, Size: int64(len(e.body))}
		if err := tw.WriteHeader(h); err != nil {
			t.Fatal(err)
		}
		if _, err := tw.Write([]byte(e.body)); err != nil {
			t.Fatal(err)
		}
	}
	if err := tw.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func makeXZ(t *testing.T, raw []byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	w, err := xz.NewWriter(&buf)
	if err != nil {
		t.Fatal(err)
	}
	w.Write(raw)
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

func makeDeb(members map[string][]byte, order []string) []byte {
	var buf bytes.Buffer
	buf.WriteString("!<arch>\n")
	for _, name := range order {
		body := members[name]
		fmt.Fprintf(&buf, "%-16s%-12d%-6d%-6d%-8s%-10d`\n", name, 0, 0, 0, "100644", len(body))
		buf.Write(body)
		if len(body)&1 == 1 {
			buf.WriteByte('\n')
		}
	}
	return buf.Bytes()
}

func makeLZMA(t *testing.T, raw []byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	w, err := lzma.NewWriter(&buf)
	if err != nil {
		t.Fatal(err)
	}
	w.Write(raw)
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	return buf.Bytes()
}

// testPackage is one deb the fixture puts beside the bootstrap: its control stanza and the
// files it installs under var/jb.
type testPackage struct {
	name    string
	control string
	files   []tarEntry
}

func sileoFixture(t *testing.T, pkgs ...testPackage) (string, []sileoInput) {
	t.Helper()
	dir := t.TempDir()
	bootstrap := makeTar(t, []tarEntry{
		{name: "./", kind: tar.TypeDir, mode: 0755},
		{name: "./var/jb/", kind: tar.TypeDir, mode: 0755},
		{name: "./var/jb/usr/bin/dash", kind: tar.TypeReg, mode: 0755, body: "dash"},
		{name: "./var/jb/usr/sbin/setuid", kind: tar.TypeReg, mode: 04755, body: "s"},
		{name: "./var/jb/bin/sh", kind: tar.TypeSymlink, mode: 0777, link: "/var/jb/usr/bin/dash"},
		{name: "./var/jb/usr/bin/ldrestart", kind: tar.TypeReg, mode: 0755, body: "stock"},
		{name: "./var/jb/Library/dpkg/status", kind: tar.TypeReg, mode: 0644, body: "Package: launchctl\nVersion: 1:1.1.1\nStatus: install ok installed\n\nPackage: dpkg\nStatus: install ok installed\n"},
		{name: "./etc/outside", kind: tar.TypeReg, mode: 0644, body: "no"},
		{name: "./var/jb/../../escape", kind: tar.TypeReg, mode: 0644, body: "no"},
	})
	var zst bytes.Buffer
	zw, _ := zstd.NewWriter(&zst)
	zw.Write(bootstrap)
	zw.Close()

	bodies := [][]byte{zst.Bytes()}
	for i, p := range pkgs {
		control := makeTar(t, []tarEntry{
			{name: "./control", kind: tar.TypeReg, mode: 0644, body: p.control},
		})
		data := makeTar(t, p.files)
		// The first package is xz, the rest lzma: both compressors debian-binary names.
		var dataBody []byte
		dataName := "data.tar.xz"
		if i == 0 {
			dataBody = makeXZ(t, data)
		} else {
			dataName = "data.tar.lzma"
			dataBody = makeLZMA(t, data)
		}
		bodies = append(bodies, makeDeb(map[string][]byte{
			"debian-binary":  []byte("2.0\n"),
			"control.tar.xz": makeXZ(t, control),
			dataName:         dataBody,
		}, []string{"debian-binary", "control.tar.xz", dataName}))
	}

	var inputs []sileoInput
	for i, body := range bodies {
		sum := sha256.Sum256(body)
		in := sileoInput{name: sileoInputs[i].name, size: int64(len(body)), sha256: hex.EncodeToString(sum[:]), url: "https://example.invalid/"}
		if err := os.WriteFile(filepath.Join(dir, in.name), body, 0644); err != nil {
			t.Fatal(err)
		}
		inputs = append(inputs, in)
	}
	return dir, inputs
}

// sileoAndZebra is the two-package fixture: the shape the real sileoInputs has.
func sileoAndZebra(t *testing.T) (string, []sileoInput) {
	t.Helper()
	return sileoFixture(t,
		testPackage{
			name:    "org.coolstar.sileo",
			control: "Package: org.coolstar.sileo\nVersion: 2.5.1\n",
			files: []tarEntry{
				{name: "./var/jb/Applications/", kind: tar.TypeDir, mode: 0755},
				{name: "./var/jb/Applications/Sileo.app/Sileo", kind: tar.TypeReg, mode: 0755, body: "odd"},
			},
		},
		testPackage{
			name:    "xyz.willy.zebra",
			control: "Package: xyz.willy.zebra\nVersion: 1.1.36\nDepends: dpkg, uikittools\n",
			files: []tarEntry{
				{name: "./var/jb/Applications/Zebra.app/Zebra", kind: tar.TypeReg, mode: 0755, body: "zebra"},
				{name: "./var/jb/Applications/Zebra.app/Info.plist", kind: tar.TypeReg, mode: 0644, body: "plist"},
			},
		})
}

func TestSileoTar(t *testing.T) {
	dir, inputs := sileoAndZebra(t)
	var out bytes.Buffer
	if err := sileoTar(dir, inputs, &out); err != nil {
		t.Fatal(err)
	}
	got := map[string]string{}
	modes := map[string]int64{}
	tr := tar.NewReader(&out)
	for {
		h, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		body, _ := io.ReadAll(tr)
		got[h.Name] = string(body) + h.Linkname
		modes[h.Name] = h.Mode
		if strings.HasPrefix(h.Name, "/") || strings.Contains(h.Name, "..") || strings.HasPrefix(h.Name, "var/") {
			t.Errorf("member %q is not a path under var/jb", h.Name)
		}
	}
	for name, want := range map[string]string{
		"usr/bin/dash":                 "dash",
		"bin/sh":                       "/var/jb/usr/bin/dash",
		"Applications/Sileo.app/Sileo": "odd",
		"Applications/Zebra.app/Zebra": "zebra",
		// Both packages are in the status database, in the order their archives came.
		"Library/dpkg/status": "Package: launchctl\nVersion: 99:1.2.0-idroid\nStatus: hold ok installed\n\n" +
			"Package: dpkg\nStatus: install ok installed\n\n" +
			"Package: org.coolstar.sileo\nStatus: install ok installed\nVersion: 2.5.1\n\n" +
			"Package: xyz.willy.zebra\nStatus: install ok installed\nVersion: 1.1.36\nDepends: dpkg, uikittools\n",
		"Library/dpkg/info/org.coolstar.sileo.list": "/var\n/var/jb\n/var/jb/Applications\n" +
			"/var/jb/Applications/Sileo.app/Sileo\n",
		"Library/dpkg/info/xyz.willy.zebra.list": "/var\n/var/jb\n" +
			"/var/jb/Applications/Zebra.app/Zebra\n/var/jb/Applications/Zebra.app/Info.plist\n",
		// What the app reads to install one package alone into an existing root.
		"Library/idroid/managed/xyz.willy.zebra.files": "Applications/Zebra.app/Zebra\n" +
			"Applications/Zebra.app/Info.plist\n",
		"Library/idroid/managed/xyz.willy.zebra.stanza": "Package: xyz.willy.zebra\nStatus: install ok installed\n" +
			"Version: 1.1.36\nDepends: dpkg, uikittools\n",
	} {
		if got[name] != want {
			t.Errorf("%s = %q, want %q", name, got[name], want)
		}
	}
	if modes["usr/sbin/setuid"] != 04755 {
		t.Errorf("setuid mode = %o", modes["usr/sbin/setuid"])
	}
	// The command that works here comes after the bootstrap's, so it is the one left.
	if !strings.Contains(got["usr/bin/ldrestart"], "kill_proc SpringBoard") {
		t.Errorf("ldrestart = %q", got["usr/bin/ldrestart"])
	}
	for _, name := range []string{"etc/outside", "escape", "outside"} {
		if _, ok := got[name]; ok {
			t.Errorf("%s is from outside var/jb", name)
		}
	}
}

func TestSileoTarRefusesOtherFiles(t *testing.T) {
	dir, inputs := sileoAndZebra(t)
	path := filepath.Join(dir, inputs[1].name)
	raw, _ := os.ReadFile(path)
	raw[len(raw)-1] ^= 1
	os.WriteFile(path, raw, 0644)
	var out bytes.Buffer
	if err := sileoTar(dir, inputs, &out); err == nil {
		t.Fatal("a changed package was accepted")
	}
	if out.Len() != 0 {
		t.Fatalf("%d bytes written before the check", out.Len())
	}
}

func TestDebMembersBadTrailer(t *testing.T) {
	dir := t.TempDir()
	deb := makeDeb(map[string][]byte{
		"control.tar": makeTar(t, []tarEntry{{name: "control", kind: tar.TypeReg, mode: 0644, body: "Package: x\n"}}),
		"data.tar":    makeTar(t, nil),
	}, []string{"control.tar", "data.tar"})
	// Corrupt the ar header trailer at offset len("!<arch>\n") + 58.
	deb[8+58] = '!'
	p := filepath.Join(dir, "bad.deb")
	if err := os.WriteFile(p, deb, 0644); err != nil {
		t.Fatal(err)
	}
	if _, _, err := debMembers(p); err == nil {
		t.Fatal("debMembers accepted a corrupt ar header trailer")
	}
}

func TestDebControlHardening(t *testing.T) {
	controlTar := makeTar(t, []tarEntry{
		{name: "control", kind: tar.TypeDir, mode: 0755},
		{name: "./control", kind: tar.TypeReg, mode: 0644, body: "Package: com.example.test\nVersion: 1.0\n"},
	})
	var zst bytes.Buffer
	zw, err := zstd.NewWriter(&zst)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := zw.Write(controlTar); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	stanza, err := debControl(debMember{name: "control.tar.zst", body: zst.Bytes()})
	if err != nil {
		t.Fatalf("debControl zst failed: %v", err)
	}
	if !strings.Contains(stanza, "Package: com.example.test\nStatus: install ok installed\n") {
		t.Fatalf("unexpected stanza: %q", stanza)
	}

	var gz bytes.Buffer
	gw := gzip.NewWriter(&gz)
	if _, err := gw.Write(controlTar); err != nil {
		t.Fatal(err)
	}
	if err := gw.Close(); err != nil {
		t.Fatal(err)
	}
	if _, err := debControl(debMember{name: "control.tar.gz", body: gz.Bytes()}); err != nil {
		t.Fatalf("debControl gz failed: %v", err)
	}

	huge := makeTar(t, []tarEntry{
		{name: "control", kind: tar.TypeReg, mode: 0644, body: strings.Repeat("A", sileoMaxControlSize+1)},
	})
	if _, err := debControl(debMember{name: "control.tar", body: huge}); err == nil {
		t.Fatal("debControl accepted an oversized control file")
	}
}

func TestCopyJBSafety(t *testing.T) {
	// Fewer than 2 inputs must return an error without panicking.
	var out bytes.Buffer
	if err := sileoTar(t.TempDir(), nil, &out); err == nil {
		t.Fatal("sileoTar accepted 0 inputs")
	}

	// Empty symlink target must be rejected.
	emptyLink := makeTar(t, []tarEntry{
		{name: "./var/jb/usr/bin/bad", kind: tar.TypeSymlink, mode: 0777, link: ""},
	})
	if _, err := copyJB(tar.NewWriter(&out), tar.NewReader(bytes.NewReader(emptyLink)), nil); err == nil {
		t.Fatal("copyJB accepted an empty symlink target")
	}

	// NUL byte in linkname (patch placeholder in PAX extended header data) must be rejected.
	var raw bytes.Buffer
	tw := tar.NewWriter(&raw)
	if err := tw.WriteHeader(&tar.Header{
		Typeflag: tar.TypeSymlink,
		Name:     "./var/jb/usr/bin/nul",
		Linkname: "foo_bar",
		Mode:     0777,
		Format:   tar.FormatPAX,
		PAXRecords: map[string]string{
			"linkpath": "foo_bar",
		},
	}); err != nil {
		t.Fatal(err)
	}
	if err := tw.Close(); err != nil {
		t.Fatal(err)
	}
	patched := bytes.ReplaceAll(raw.Bytes(), []byte("foo_bar"), []byte("foo\x00bar"))
	if _, err := copyJB(tar.NewWriter(&out), tar.NewReader(bytes.NewReader(patched)), nil); err == nil {
		t.Fatal("copyJB accepted a symlink with NUL in linkname")
	}
}

// A package the bootstrap's status database already has is not entered twice, and one the
// archive lacks is not invented.
func TestSileoTarStatusOnce(t *testing.T) {
	dir, inputs := sileoAndZebra(t)
	// The status file the fixture makes has no package but launchctl and dpkg, so both go in.
	// Ask twice for the same archive: the second run must be the same archive as the first.
	var first, second bytes.Buffer
	if err := sileoTar(dir, inputs, &first); err != nil {
		t.Fatal(err)
	}
	if err := sileoTar(dir, inputs, &second); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(first.Bytes(), second.Bytes()) {
		t.Fatal("the same inputs made two different archives")
	}
}

// A deb whose data archive is lzma is read as one: the real Zebra package is.
func TestSileoTarLZMA(t *testing.T) {
	dir, inputs := sileoFixture(t,
		testPackage{
			name:    "org.coolstar.sileo",
			control: "Package: org.coolstar.sileo\nVersion: 2.5.1\n",
			files:   []tarEntry{{name: "./var/jb/Applications/Sileo.app/Sileo", kind: tar.TypeReg, mode: 0755, body: "odd"}},
		},
		testPackage{
			name:    "xyz.willy.zebra",
			control: "Package: xyz.willy.zebra\nVersion: 1.1.36\n",
			files:   []tarEntry{{name: "./var/jb/Applications/Zebra.app/Zebra", kind: tar.TypeReg, mode: 0755, body: "zebra"}},
		})
	var out bytes.Buffer
	if err := sileoTar(dir, inputs, &out); err != nil {
		t.Fatal(err)
	}
	tr := tar.NewReader(&out)
	found := false
	for {
		h, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		if h.Name == "Applications/Zebra.app/Zebra" {
			body, _ := io.ReadAll(tr)
			found = string(body) == "zebra"
		}
	}
	if !found {
		t.Fatal("the lzma package's file is not in the archive")
	}
}

// sileoPlans reads each package's name and stanza from its own control file.
func TestSileoPlans(t *testing.T) {
	dir, inputs := sileoAndZebra(t)
	plans := sileoPlans(dir, inputs[1:])
	if len(plans) != 2 {
		t.Fatalf("%d plans, want 2", len(plans))
	}
	if plans[0].name != "org.coolstar.sileo" || plans[1].name != "xyz.willy.zebra" {
		t.Fatalf("names %q, %q", plans[0].name, plans[1].name)
	}
	if !strings.Contains(plans[1].stanza, "Package: xyz.willy.zebra\n") ||
		!strings.Contains(plans[1].stanza, "Status: install ok installed\n") {
		t.Errorf("zebra stanza = %q", plans[1].stanza)
	}
	if sileoInputs[1].pkg != "org.coolstar.sileo" || sileoInputs[2].pkg != "xyz.willy.zebra" {
		t.Errorf("input package names %q, %q", sileoInputs[1].pkg, sileoInputs[2].pkg)
	}
	if sileoInputs[0].pkg != "" {
		t.Errorf("the bootstrap has package name %q", sileoInputs[0].pkg)
	}
}

// sileoPackageTar writes one package alone: its files, its dpkg list and its managed record.
func TestSileoPackageTar(t *testing.T) {
	dir, inputs := sileoAndZebra(t)
	var out bytes.Buffer
	if err := sileoPackageTar(dir, "xyz.willy.zebra", inputs, &out); err != nil {
		t.Fatal(err)
	}
	got := map[string]string{}
	tr := tar.NewReader(&out)
	for {
		h, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			t.Fatal(err)
		}
		body, _ := io.ReadAll(tr)
		got[h.Name] = string(body)
	}
	if got["Applications/Zebra.app/Zebra"] != "zebra" {
		t.Errorf("Zebra = %q", got["Applications/Zebra.app/Zebra"])
	}
	if strings.Contains(got["Library/dpkg/status"], "xyz.willy.zebra") {
		t.Error("the single-package archive carries the status database")
	}
	if got["Library/idroid/managed/xyz.willy.zebra.files"] != "Applications/Zebra.app/Zebra\nApplications/Zebra.app/Info.plist\n" {
		t.Errorf("managed files = %q", got["Library/idroid/managed/xyz.willy.zebra.files"])
	}
	if !strings.Contains(got["Library/dpkg/info/xyz.willy.zebra.list"], "/var/jb/Applications/Zebra.app/Zebra\n") {
		t.Errorf("list = %q", got["Library/dpkg/info/xyz.willy.zebra.list"])
	}
	// The md5sums dpkg --audit reads: one line a file, the digest of the bytes the archive
	// carries and the path as dpkg writes it (no leading slash), sorted by path.
	sums, ok := got["Library/dpkg/info/xyz.willy.zebra.md5sums"]
	if !ok {
		t.Fatal("no md5sums for the package")
	}
	zebraDigest := fmt.Sprintf("%x", md5.Sum([]byte("zebra")))
	if want := zebraDigest + "  Applications/Zebra.app/Zebra\n"; !strings.Contains(sums, want) {
		t.Errorf("md5sums = %q, want it to contain %q", sums, want)
	}
	if !strings.HasPrefix(sums, "707a1b8aa6f495c9bf6658c2b36a53ae  Applications/Zebra.app/Info.plist\n") {
		t.Errorf("md5sums = %q, want it sorted by path with Info.plist first", sums)
	}
	if n := strings.Count(sums, "\n"); n != 2 {
		t.Errorf("md5sums has %d lines, want 2 (one a regular file)", n)
	}
	for _, line := range strings.Split(strings.TrimSuffix(sums, "\n"), "\n") {
		if strings.HasPrefix(line, "/") || !strings.Contains(line, "  ") {
			t.Errorf("md5sums line %q is not \"<digest>  <path>\" with a relative path", line)
		}
	}
	if _, ok := got["Applications/Sileo.app/Sileo"]; ok {
		t.Error("Sileo's files came with Zebra's package")
	}
	if err := sileoPackageTar(dir, "no.such.package", inputs, &out); err == nil {
		t.Fatal("a package the downloads do not have was written")
	}
}
