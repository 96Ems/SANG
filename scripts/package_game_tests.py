#!/usr/bin/env python3
"""Unit tests for scripts/package-game (fast: no Blood build, no network).

Run: python3 scripts/package_game_tests.py
Every control of the packager has a test that makes it fail: local paths in
files and binaries, manifest tampering (modified, added, removed file),
unsafe archives (absolute path, parent segment, link), missing licenses,
non-whitelisted native libraries, non-reproducible builds, and the smoke
protocols driven by fixture programs.
"""

import importlib.machinery
import importlib.util
import json
import os
import re
import shutil
import stat
import sys
import tarfile
import tempfile
import unittest
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
LOADER = importlib.machinery.SourceFileLoader(
    "package_game", os.path.join(HERE, "package-game"))
SPEC = importlib.util.spec_from_loader("package_game", LOADER)
pg = importlib.util.module_from_spec(SPEC)
LOADER.exec_module(pg)

NL = chr(10)


def tmpdir(test):
    d = tempfile.mkdtemp(prefix="pkg-test-", dir=os.environ.get("TMPDIR") or None)
    test.addCleanup(shutil.rmtree, d, True)
    return d


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    mode = "wb" if isinstance(data, bytes) else "w"
    with open(path, mode) as f:
        f.write(data)
    return path


def make_repo(root):
    """A minimal fake repository tree with the files staging requires."""
    write(os.path.join(root, "LICENSE"), "MIT License fake repo" + NL)
    write(os.path.join(root, "vendor", "LICENSE"), "MIT License fake vendor" + NL)
    write(os.path.join(root, "vendor", "NOTICE.md"), "# fake notice" + NL)
    write(os.path.join(root, "workspace.blood"), 'toolchain: "0.0.30"' + NL)


def make_sdk(root):
    write(os.path.join(root, "LICENSE"), "fake blood license" + NL)
    write(os.path.join(root, "THIRD-PARTY-NOTICES.md"), "fake notices" + NL)
    write(os.path.join(root, "UNICODE-LICENSE.txt"), "fake unicode" + NL)


def make_ctx(root, sdk, work, commit="a" * 40):
    return {
        "repo_root": root,
        "sdk_dir": sdk,
        "blood_version": "0.0.30",
        "commit": commit,
        "engine_version": "sang@" + commit[:12],
        "arch": "x86_64",
        "work_dir": work,
    }


def fixture_stage(test, root_name="game", binary=None):
    """A staged game directory with a program, a stamp and a license."""
    if binary is None:
        binary = bytes([0x7f]) + b"ELFfake-binary-bytes"
    base = tmpdir(test)
    game_dir = os.path.join(base, root_name)
    write(os.path.join(game_dir, "program"), binary)
    os.chmod(os.path.join(game_dir, "program"), 0o755)
    write(os.path.join(game_dir, "engine-version.txt"),
          "sang@" + "a" * 12 + NL)
    write(os.path.join(game_dir, "LICENSE"), "MIT" + NL)
    return base, game_dir


def stage_with_manifest(test, platform="linux", root_name="game", extra=None):
    base, game_dir = fixture_stage(test, root_name)
    if extra:
        for rel, data in extra.items():
            write(os.path.join(game_dir, *rel.split("/")), data)
    desc = {"name": root_name, "version": "1.0.0"}
    ctx = make_ctx(base, base, base)
    files = []
    for dp, dns, fns in os.walk(game_dir):
        for fn in fns:
            full = os.path.join(dp, fn)
            rel = os.path.relpath(full, game_dir).replace(os.sep, "/")
            files.append((full, rel, 0o755 if fn == "program" else 0o644))
    pg.build_manifest(desc, ctx, game_dir, platform, files)
    modes = {rel: mode for _, rel, mode in files}
    modes["manifest.json"] = 0o644
    archive = os.path.join(base, "out." + ("zip" if platform == "windows" else "tar.gz"))
    pg.write_archive(game_dir, root_name, archive, platform, modes)
    return base, game_dir, archive


class TestDescription(unittest.TestCase):
    def test_list_games(self):
        self.assertEqual(pg.list_games(HERE), ["courier", "viewer", "waves_cli"])

    def test_unknown_game(self):
        with self.assertRaises(pg.PackageError):
            pg.load_description("nope", HERE)

    def test_bad_protocol(self):
        d = tmpdir(self)
        os.makedirs(os.path.join(d, "games"))
        write(os.path.join(d, "games", "x.json"),
              json.dumps({"name": "x", "entry": "e", "binary": "b",
                          "root": "r", "protocol": "bogus"}))
        with self.assertRaises(pg.PackageError):
            pg.load_description("x", d)

    def test_real_descriptions_load(self):
        repo_root = os.path.dirname(HERE)
        for name in pg.list_games(HERE):
            desc = pg.load_description(name, HERE)
            self.assertEqual(desc["name"], name)
            self.assertIn(desc["protocol"], pg.PROTOCOLS)
            for platform in ("linux", "windows"):
                pg.control_asset_registry(desc, repo_root, platform)


class TestDeterminism(unittest.TestCase):
    def test_tar_gz_reproducible_across_directories(self):
        a1, _, arch1 = stage_with_manifest(self, "linux")
        a2, _, arch2 = stage_with_manifest(self, "linux")
        self.assertNotEqual(os.path.realpath(a1), os.path.realpath(a2))
        self.assertEqual(pg.sha256_file(arch1), pg.sha256_file(arch2))
        self.assertEqual(pg.read_bytes(arch1), pg.read_bytes(arch2))

    def test_zip_reproducible_across_directories(self):
        _, _, arch1 = stage_with_manifest(self, "windows")
        _, _, arch2 = stage_with_manifest(self, "windows")
        self.assertEqual(pg.sha256_file(arch1), pg.sha256_file(arch2))
        self.assertEqual(pg.read_bytes(arch1), pg.read_bytes(arch2))

    def test_non_reproducible_build_is_detected(self):
        # A "binary" that embeds its build directory: two builds from two
        # directories must NOT give the same archive, and the local-path
        # control must flag the embedded path.
        digests = []
        for _ in range(2):
            base = tmpdir(self)
            game_dir = os.path.join(base, "game")
            write(os.path.join(game_dir, "program"),
                  bytes([0x7f]) + b"ELF" + base.encode() + bytes([10]))
            write(os.path.join(game_dir, "engine-version.txt"),
                  "sang@" + "a" * 12 + NL)
            desc = {"name": "game", "version": "1.0.0"}
            ctx = make_ctx(base, base, base)
            files = [(os.path.join(game_dir, "program"), "program", 0o755),
                     (os.path.join(game_dir, "engine-version.txt"),
                      "engine-version.txt", 0o644)]
            pg.build_manifest(desc, ctx, game_dir, "linux", files)
            modes = {"program": 0o755, "engine-version.txt": 0o644,
                     "manifest.json": 0o644}
            archive = os.path.join(base, "out.tar.gz")
            pg.write_archive(game_dir, "game", archive, "linux", modes)
            digests.append(pg.sha256_file(archive))
            with self.assertRaises(pg.PackageError):
                pg.control_local_paths(game_dir, "linux", [base])
        self.assertNotEqual(digests[0], digests[1])

    def test_manifest_line_endings_follow_platform(self):
        for platform, needle in (("linux", bytes([10])),
                                 ("windows", bytes([13, 10]))):
            base, game_dir = fixture_stage(self)
            desc = {"name": "game", "version": "1.0.0"}
            ctx = make_ctx(base, base, base)
            files = [(os.path.join(game_dir, "program"), "program", 0o755)]
            mpath, manifest = pg.build_manifest(desc, ctx, game_dir, platform, files)
            data = pg.read_bytes(mpath)
            self.assertTrue(data.endswith(needle))
            if platform == "windows":
                self.assertIn(bytes([13, 10]), data)
            self.assertEqual(manifest["game"], "game")
            self.assertEqual(manifest["blood_version"], "0.0.30")
            self.assertEqual(manifest["engine_version"], "sang@" + "a" * 12)
            self.assertEqual(manifest["platform"], platform)
            paths = [e["path"] for e in manifest["files"]]
            self.assertIn("program", paths)
            self.assertNotIn("manifest.json", paths)
            for e in manifest["files"]:
                full = os.path.join(game_dir, *e["path"].split("/"))
                self.assertEqual(e["size"], os.path.getsize(full))
                self.assertEqual(e["sha256"], pg.sha256_file(full))


class TestLocalPathControl(unittest.TestCase):
    def test_flags_text_file(self):
        base, game_dir = fixture_stage(self)
        write(os.path.join(game_dir, "note.txt"), "see /home/someone/x" + NL)
        with self.assertRaises(pg.PackageError):
            pg.control_local_paths(game_dir, "linux", [])

    def test_flags_binary(self):
        base, game_dir = fixture_stage(self)
        with open(os.path.join(game_dir, "program"), "ab") as f:
            f.write(bytes([0, 1]) + b"/home/build/dir" + bytes([0]))
        with self.assertRaises(pg.PackageError):
            pg.control_local_paths(game_dir, "linux", [])

    def test_flags_build_dir_pattern(self):
        base, game_dir = fixture_stage(self)
        write(os.path.join(game_dir, "note.txt"), "built in " + base + NL)
        with self.assertRaises(pg.PackageError):
            pg.control_local_paths(game_dir, "linux", [base])

    def test_clean_stage_passes(self):
        base, game_dir = fixture_stage(self)
        pg.control_local_paths(game_dir, "linux", ["/nonexistent-xyz"])

    def test_staging_prefix_pattern_does_not_false_positive(self):
        # The waves binary contains the literal ".blood-tmp-" (staging file
        # prefix); the control pattern is "blood-tmp/" and must not match it.
        base, game_dir = fixture_stage(self)
        with open(os.path.join(game_dir, "program"), "ab") as f:
            f.write(b".blood-tmp-1234-abc")
        pg.control_local_paths(game_dir, "linux", [])
        write(os.path.join(game_dir, "note.txt"), "x blood-tmp/y" + NL)
        with self.assertRaises(pg.PackageError):
            pg.control_local_paths(game_dir, "linux", [])


class TestNativeLibControl(unittest.TestCase):
    def test_parse_objdump_needed(self):
        text = ("  NEEDED               libc.so.6" + NL
                + "  NEEDED               libm.so.6" + NL
                + "  0x0000000000000001 (NEEDED)  Shared library: [libz.so.1]" + NL)
        self.assertEqual(pg.parse_objdump_needed(text),
                         ["libc.so.6", "libm.so.6", "libz.so.1"])

    def test_parse_ldd(self):
        text = ("" + NL.join([
            "\tlinux-vdso.so.1 (0x00007fff00000000)",
            "\tlibc.so.6 => /usr/lib/libc.so.6 (0x00007fff00001000)",
            "\tlibfoo.so.1 => not found",
            "\t/lib64/ld-linux-x86-64.so.2 (0x00007fff00002000)",
            ""]))
        resolved = pg.parse_ldd(text)
        self.assertEqual(resolved["libc.so.6"], "/usr/lib/libc.so.6")
        self.assertIsNone(resolved["libfoo.so.1"])
        self.assertEqual(resolved["linux-vdso.so.1"], "vdso")

    def test_windows_dll_whitelist(self):
        self.assertTrue(pg.windows_dll_whitelisted("KERNEL32.dll"))
        self.assertTrue(pg.windows_dll_whitelisted("api-ms-win-core-x.html"))
        self.assertFalse(pg.windows_dll_whitelisted("wgpu_native.dll"))

    def _patched(self, objdump_text, ldd_text):
        def fake_run(cmd, cwd=None, env=None, timeout=600):
            if cmd[0] == "objdump":
                return 0, objdump_text, ""
            return 0, ldd_text, ""
        return fake_run

    def test_whitelisted_system_lib_passes(self):
        fake = self._patched(
            "  NEEDED               libc.so.6" + NL,
            "\tlibc.so.6 => /usr/lib/libc.so.6 (0x00007f)" + NL)
        original = pg.run_capture
        pg.run_capture = fake
        try:
            needed = pg.control_native_libs("/fake/bin", "/fake/game", "linux", [])
        finally:
            pg.run_capture = original
        self.assertEqual(needed, ["libc.so.6"])

    def test_unknown_lib_fails(self):
        fake = self._patched(
            "  NEEDED               libfoo.so.1" + NL,
            "\tlibfoo.so.1 => /usr/lib/libfoo.so.1 (0x00007f)" + NL)
        original = pg.run_capture
        pg.run_capture = fake
        try:
            with self.assertRaises(pg.PackageError):
                pg.control_native_libs("/fake/bin", "/fake/game", "linux", [])
        finally:
            pg.run_capture = original

    def test_not_found_lib_fails(self):
        fake = self._patched(
            "  NEEDED               libfoo.so.1" + NL,
            "\tlibfoo.so.1 => not found" + NL)
        original = pg.run_capture
        pg.run_capture = fake
        try:
            with self.assertRaises(pg.PackageError):
                pg.control_native_libs("/fake/bin", "/fake/game", "linux", [])
        finally:
            pg.run_capture = original

    def test_bundled_declared_lib_passes(self):
        base = tmpdir(self)
        game_dir = os.path.join(base, "game")
        os.makedirs(os.path.join(game_dir, "lib"))
        write(os.path.join(game_dir, "lib", "libfoo.so.1"), b"fake")
        fake = self._patched(
            "  NEEDED               libfoo.so.1" + NL,
            "\tlibfoo.so.1 => " + os.path.join(game_dir, "lib", "libfoo.so.1")
            + " (0x00007f)" + NL)
        original = pg.run_capture
        pg.run_capture = fake
        try:
            pg.control_native_libs(os.path.join(game_dir, "program"), game_dir,
                                   "linux", [{"dest": "lib/libfoo.so.1"}])
            with self.assertRaises(pg.PackageError):
                pg.control_native_libs(os.path.join(game_dir, "program"), game_dir,
                                       "linux", [])
        finally:
            pg.run_capture = original


class TestArchiveSafety(unittest.TestCase):
    def _tar(self, path, entries):
        import io as _io
        buf = _io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w:gz") as tar:
            for name, kind, target in entries:
                ti = tarfile.TarInfo(name)
                if kind == "file":
                    data = b"x"
                    ti.size = len(data)
                    tar.addfile(ti, _io.BytesIO(data))
                elif kind == "dir":
                    ti.type = tarfile.DIRTYPE
                    tar.addfile(ti)
                elif kind == "sym":
                    ti.type = tarfile.SYMTYPE
                    ti.linkname = target
                    tar.addfile(ti)
        with open(path, "wb") as f:
            f.write(buf.getvalue())

    def test_absolute_path_rejected(self):
        d = tmpdir(self)
        arch = os.path.join(d, "evil.tar.gz")
        self._tar(arch, [("/abs/path", "file", None)])
        self.assertTrue(pg.archive_safety(arch))
        with self.assertRaises(pg.PackageError):
            pg.extract_archive(arch, os.path.join(d, "x"))

    def test_parent_segment_rejected(self):
        d = tmpdir(self)
        arch = os.path.join(d, "evil.tar.gz")
        self._tar(arch, [("game/../../evil", "file", None)])
        self.assertTrue(pg.archive_safety(arch))

    def test_symlink_rejected(self):
        d = tmpdir(self)
        arch = os.path.join(d, "evil.tar.gz")
        self._tar(arch, [("game/link", "sym", "/etc/passwd")])
        problems = pg.archive_safety(arch)
        self.assertTrue(any("non-regular" in p for p in problems))

    def test_zip_parent_and_backslash_rejected(self):
        d = tmpdir(self)
        arch = os.path.join(d, "evil.zip")
        with zipfile.ZipFile(arch, "w") as zf:
            zf.writestr("../evil.txt", "x")
            zf.writestr("game" + chr(92) + "win.txt", "x")
        problems = pg.archive_safety(arch)
        self.assertTrue(any("parent" in p for p in problems))
        self.assertTrue(any("backslash" in p for p in problems))

    def test_zip_symlink_rejected(self):
        d = tmpdir(self)
        arch = os.path.join(d, "evil.zip")
        with zipfile.ZipFile(arch, "w") as zf:
            zi = zipfile.ZipInfo("game/link")
            zi.create_system = 3
            zi.external_attr = 0o120777 << 16
            zf.writestr(zi, "/etc/passwd")
        problems = pg.archive_safety(arch)
        self.assertTrue(any("symlink" in p for p in problems))

    def test_drive_letter_rejected(self):
        d = tmpdir(self)
        arch = os.path.join(d, "evil.zip")
        with zipfile.ZipFile(arch, "w") as zf:
            zf.writestr("C:/evil.txt", "x")
        self.assertTrue(pg.archive_safety(arch))

    def test_clean_archive_passes_and_roundtrip_keeps_modes(self):
        base, game_dir, archive = stage_with_manifest(self, "linux")
        self.assertEqual(pg.archive_safety(archive), [])
        dest = os.path.join(tmpdir(self), "x")
        pg.extract_archive(archive, dest)
        program = os.path.join(dest, "game", "program")
        self.assertTrue(os.path.isfile(program))
        self.assertTrue(os.stat(program).st_mode & stat.S_IXUSR)


class TestVerifyDetectsTampering(unittest.TestCase):
    def test_clean_archive_verifies(self):
        base, game_dir, archive = stage_with_manifest(self, "linux")
        manifest, errors = pg.verify_archive(archive, tmpdir(self), "linux")
        self.assertEqual(errors, [])
        self.assertEqual(manifest["game"], "game")

    def _repack(self, test, game_dir, archive, root_name="game"):
        modes = {}
        for dp, dns, fns in os.walk(game_dir):
            for fn in fns:
                full = os.path.join(dp, fn)
                rel = os.path.relpath(full, game_dir).replace(os.sep, "/")
                modes[rel] = 0o755 if fn == "program" else 0o644
        pg.write_archive(game_dir, root_name, archive, "linux", modes)

    def test_modified_file_detected(self):
        base, game_dir, archive = stage_with_manifest(self, "linux")
        write(os.path.join(game_dir, "LICENSE"), "TAMPERED" + NL)
        self._repack(self, game_dir, archive)
        _, errors = pg.verify_archive(archive, tmpdir(self), "linux")
        self.assertTrue(any("sha256 mismatch" in e or "size mismatch" in e
                            for e in errors), errors)

    def test_added_file_detected(self):
        base, game_dir, archive = stage_with_manifest(self, "linux")
        write(os.path.join(game_dir, "extra.txt"), "new" + NL)
        self._repack(self, game_dir, archive)
        _, errors = pg.verify_archive(archive, tmpdir(self), "linux")
        self.assertTrue(any("added" in e for e in errors), errors)

    def test_removed_file_detected(self):
        base, game_dir, archive = stage_with_manifest(self, "linux")
        os.remove(os.path.join(game_dir, "LICENSE"))
        self._repack(self, game_dir, archive)
        _, errors = pg.verify_archive(archive, tmpdir(self), "linux")
        self.assertTrue(any("missing" in e or "removed" in e for e in errors), errors)

    def test_corrupted_manifest_detected(self):
        base, game_dir, archive = stage_with_manifest(self, "linux")
        mpath = os.path.join(game_dir, "manifest.json")
        with open(mpath) as f:
            manifest = json.load(f)
        manifest["files"][0]["sha256"] = "0" * 64
        write(mpath, json.dumps(manifest))
        self._repack(self, game_dir, archive)
        _, errors = pg.verify_archive(archive, tmpdir(self), "linux")
        self.assertTrue(any("sha256 mismatch" in e for e in errors), errors)

    def test_local_path_in_extracted_file_detected(self):
        base, game_dir, archive = stage_with_manifest(self, "linux")
        write(os.path.join(game_dir, "note.txt"), "/home/x" + NL)
        desc = {"name": "game", "version": "1.0.0"}
        ctx = make_ctx(base, base, base)
        files = []
        for dp, dns, fns in os.walk(game_dir):
            for fn in fns:
                if fn == "manifest.json":
                    continue
                full = os.path.join(dp, fn)
                rel = os.path.relpath(full, game_dir).replace(os.sep, "/")
                files.append((full, rel, 0o644))
        pg.build_manifest(desc, ctx, game_dir, "linux", files)
        self._repack(self, game_dir, archive)
        _, errors = pg.verify_archive(archive, tmpdir(self), "linux")
        self.assertTrue(any("local path" in e for e in errors), errors)


class TestLicenses(unittest.TestCase):
    def _stage(self, test, desc_extra=None, with_sdk=True):
        root = tmpdir(test)
        make_repo(root)
        sdk = os.path.join(root, "sdk")
        if with_sdk:
            make_sdk(sdk)
        work = tmpdir(test)
        binary = write(os.path.join(work, "program"), bytes([0x7f]) + b"ELFfake")
        desc = {"name": "g", "entry": "e", "binary": "program", "root": "g",
                "protocol": "courier", "version": "1.0.0", "help_args": None,
                "args": {}, "expect": {}, "assets": [], "native_libs": [],
                "licenses": []}
        if desc_extra:
            desc.update(desc_extra)
        ctx = make_ctx(root, sdk, work)
        stage_parent = tmpdir(test)
        return desc, ctx, stage_parent, binary

    def test_stage_copies_required_licenses_and_stamp(self):
        desc, ctx, stage_parent, binary = self._stage(self)
        game_dir, files, bin_rel = pg.stage_game(desc, ctx, stage_parent,
                                                 binary, "linux")
        rels = sorted(rel for _, rel, _ in files)
        self.assertIn("LICENSE", rels)
        self.assertIn("licenses/vendor/LICENSE", rels)
        self.assertIn("licenses/vendor/NOTICE.md", rels)
        self.assertIn("licenses/blood/LICENSE", rels)
        self.assertIn("licenses/blood/THIRD-PARTY-NOTICES.md", rels)
        self.assertIn("licenses/blood/UNICODE-LICENSE.txt", rels)
        self.assertIn("engine-version.txt", rels)
        with open(os.path.join(game_dir, "engine-version.txt")) as f:
            self.assertEqual(f.read().strip(), "sang@" + "a" * 12)
        self.assertTrue(os.stat(os.path.join(game_dir, bin_rel)).st_mode
                        & stat.S_IXUSR)

    def test_missing_sdk_license_is_an_error(self):
        desc, ctx, stage_parent, binary = self._stage(self, with_sdk=False)
        with self.assertRaises(pg.PackageError):
            pg.stage_game(desc, ctx, stage_parent, binary, "linux")

    def test_declared_license_missing_is_an_error(self):
        desc, ctx, stage_parent, binary = self._stage(
            self, {"licenses": [{"source": "LICENSE", "dest": "licenses/extra.txt"}]})
        os.remove(os.path.join(ctx["repo_root"], "LICENSE"))
        with self.assertRaises(pg.PackageError):
            pg.stage_game(desc, ctx, stage_parent, binary, "linux")

    def test_asset_without_license_is_an_error(self):
        desc, ctx, stage_parent, binary = self._stage(
            self, {"assets": [{"source": "LICENSE", "dest": "assets/a.txt",
                               "license": None}]})
        with self.assertRaises(pg.PackageError):
            pg.stage_game(desc, ctx, stage_parent, binary, "linux")

    def test_asset_with_license_passes(self):
        desc, ctx, stage_parent, binary = self._stage(
            self, {"assets": [{"source": "vendor/NOTICE.md",
                               "dest": "assets/a.txt",
                               "license": "licenses/vendor/NOTICE.md"}]})
        game_dir, files, _ = pg.stage_game(desc, ctx, stage_parent, binary, "linux")
        self.assertTrue(os.path.isfile(os.path.join(game_dir, "assets", "a.txt")))

    def test_native_lib_without_license_is_an_error(self):
        desc, ctx, stage_parent, binary = self._stage(
            self, {"native_libs": [{"source": "LICENSE", "dest": "lib/x.so",
                                    "license": "licenses/nope.txt"}]})
        with self.assertRaises(pg.PackageError):
            pg.stage_game(desc, ctx, stage_parent, binary, "linux")


WAVES_FIXTURE = """#!/bin/sh
# Fixture emulating the waves_cli machine-line protocol for the smoke tests.
home="$HOME"
dir="$home/.local/share/waves"
sav="$dir/run.sav"
mkdir -p "$dir/crash"
case "$*" in
  "F F W S")
    echo "status=playing tick=3 wave=1 base_health=3 enemies=0 fingerprint=111"
    printf 'SAVE' > "$sav"
    exit 0;;
  "L W")
    echo "load=tagged"
    echo "status=playing tick=4 wave=1 base_health=3 enemies=0 fingerprint=222"
    exit 0;;
  "W")
    if grep -q running "$dir/crash/marker" 2>/dev/null; then
      mkdir -p "$dir/crash/report-0"
      ev=$(cat engine-version.txt)
      @REPORT@
      echo "crash_report=brutal_end"
    fi
    echo "status=playing tick=5 wave=1 base_health=3 enemies=2 fingerprint=333"
    exit 0;;
  "C")
    echo "status=crash_same step=1 fingerprint=333"
    exit 0;;
esac
exit 2
"""

COURIER_FIXTURE = """#!/bin/sh
case "$*" in
  "--courier E E E N S E E E E E E")
    echo '@JSON@'
    exit 0;;
esac
exit 2
"""

Q = chr(34)
BS = chr(92)


def report_line(value_expr):
    # Shell line writing the crash report; built from char codes so this
    # test file needs no escaped quotes or backslashes.
    return ("printf 'engine_version=%s" + BS + "n' " + Q + value_expr + Q
            + " > " + Q + "$dir/crash/report-0/report.txt" + Q)


def make_fixture_game(test, script, binary_name, stamp="sang@" + "b" * 12):
    root = tmpdir(test)
    game_dir = os.path.join(root, "game")
    write(os.path.join(game_dir, binary_name), script)
    os.chmod(os.path.join(game_dir, binary_name), 0o755)
    write(os.path.join(game_dir, "engine-version.txt"), stamp + NL)
    return root, game_dir


def waves_desc():
    return {"name": "waves_cli", "binary": "waves_cli", "root": "game",
            "protocol": "waves", "save_app": "waves", "version": "1.0.0",
            "args": {"play": ["F", "F", "W", "S"], "resume": ["L", "W"],
                     "crash": ["W"], "replay": ["C"]},
            "expect": {"play": "status=playing", "resume": "load=tagged",
                       "crash": "crash_report=brutal_end", "replay": "status=crash_same"}}


class TestSmokeProtocols(unittest.TestCase):
    def _ctx(self, root):
        return {"repo_root": root, "sdk_dir": root, "commit": "b" * 40,
                "engine_version": "", "arch": "x86_64", "work_dir": root}

    def test_waves_protocol_passes(self):
        script = WAVES_FIXTURE.replace("@REPORT@", report_line("$ev"))
        root, game_dir = make_fixture_game(self, script, "waves_cli")
        work = tmpdir(self)
        steps = pg.smoke(waves_desc(), self._ctx(root), game_dir, work,
                         "linux", mask=False)
        names = [s["step"] for s in steps]
        self.assertEqual(names, ["play+save", "resume", "crash-report",
                                 "crash-replay"])
        self.assertEqual(steps[2]["engine_version"], "sang@" + "b" * 12)

    def test_waves_protocol_fails_without_engine_version(self):
        script = WAVES_FIXTURE.replace(
            "@REPORT@", report_line("sang@wrong"))
        root, game_dir = make_fixture_game(self, script, "waves_cli")
        with self.assertRaises(pg.PackageError):
            pg.smoke(waves_desc(), self._ctx(root), game_dir, tmpdir(self),
                     "linux", mask=False)

    def test_waves_protocol_fails_when_save_missing(self):
        script = WAVES_FIXTURE.replace(
            "printf 'SAVE' > " + Q + "$sav" + Q, ":")
        root, game_dir = make_fixture_game(self, script, "waves_cli")
        with self.assertRaises(pg.PackageError):
            pg.smoke(waves_desc(), self._ctx(root), game_dir, tmpdir(self),
                     "linux", mask=False)

    def test_courier_protocol_passes_and_relaunch_is_identical(self):
        script = COURIER_FIXTURE.replace(
            "@JSON@", '{"status":"delivered","turn":11}')
        root, game_dir = make_fixture_game(self, script, "proofs")
        desc = {"name": "courier", "binary": "proofs", "root": "game",
                "protocol": "courier", "version": "1.0.0",
                "args": {"play": ["--courier", "E", "E", "E", "N", "S",
                                  "E", "E", "E", "E", "E", "E"]},
                "expect": {"status": "delivered", "turn": 11}}
        steps = pg.smoke(desc, self._ctx(root), game_dir, tmpdir(self),
                         "linux", mask=False)
        self.assertEqual([s["step"] for s in steps], ["play", "relaunch"])

    def test_courier_protocol_fails_on_wrong_expectation(self):
        script = COURIER_FIXTURE.replace(
            "@JSON@", '{"status":"delivered","turn":10}')
        root, game_dir = make_fixture_game(self, script, "proofs")
        desc = {"name": "courier", "binary": "proofs", "root": "game",
                "protocol": "courier", "version": "1.0.0",
                "args": {"play": ["--courier", "E"]},
                "expect": {"status": "delivered", "turn": 11}}
        with self.assertRaises(pg.PackageError):
            pg.smoke(desc, self._ctx(root), game_dir, tmpdir(self),
                     "linux", mask=False)

    def test_smoke_requires_engine_version_file(self):
        script = COURIER_FIXTURE.replace(
            "@JSON@", '{"status":"delivered","turn":11}')
        root, game_dir = make_fixture_game(self, script, "proofs")
        os.remove(os.path.join(game_dir, "engine-version.txt"))
        desc = {"name": "courier", "binary": "proofs", "root": "game",
                "protocol": "courier", "version": "1.0.0",
                "args": {"play": ["--courier", "E"]}, "expect": {}}
        with self.assertRaises(pg.PackageError):
            pg.smoke(desc, self._ctx(root), game_dir, tmpdir(self),
                     "linux", mask=False)


class TestToolchainParsers(unittest.TestCase):
    def test_blood_version_parse(self):
        original = pg.run_capture
        pg.run_capture = lambda cmd, cwd=None, env=None, timeout=600: (
            0, "blood 0.0.30 (#b47e811c, store vintage #0a10e4f8)" + NL, "")
        try:
            self.assertEqual(pg.blood_version("/fake/blood"), "0.0.30")
        finally:
            pg.run_capture = original

    def test_blood_version_parse_failure(self):
        original = pg.run_capture
        pg.run_capture = lambda cmd, cwd=None, env=None, timeout=600: (
            1, "garbage", "boom")
        try:
            with self.assertRaises(pg.PackageError):
                pg.blood_version("/fake/blood")
        finally:
            pg.run_capture = original

    def test_workspace_toolchain(self):
        d = tmpdir(self)
        make_repo(d)
        self.assertEqual(pg.workspace_toolchain(d), "0.0.30")

    def test_engine_version_format(self):
        commit = "0123456789abcdef" * 2 + "01234567"
        ctx = make_ctx(tmpdir(self), tmpdir(self), tmpdir(self), commit=commit)
        self.assertEqual(ctx["engine_version"], "sang@0123456789ab")
        self.assertTrue(re.fullmatch(r"sang@[0-9a-f]{12}", ctx["engine_version"]))



VIEWER_FIXTURE = """#!/bin/sh
# Fixture emulating the viewer CLI for the smoke protocol tests.
self_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ ! -f "$self_dir/lib/libwgpu_native.so" ]; then
  echo "$0: error while loading shared libraries: libwgpu_native.so: cannot open shared object file: No such file or directory" >&2
  exit 127
fi
model=""
png=""
while [ $# -gt 0 ]; do
  case "$1" in
    --model) model="$2"; shift 2;;
    --headless-render) png="$2"; shift 2;;
    --frames) shift 2;;
    *) shift;;
  esac
done
if [ ! -f "$model" ]; then
  echo "viewer: read error: cannot open $model" >&2
  exit 1
fi
cat "$model" > /dev/null
{ printf 'PNG'; cat "$model"; } > "$png"
echo "viewer: headless PNG written - $png (2290 triangles, 640x480)"
exit 0
"""


def viewer_desc():
    return {"name": "viewer", "binary": "sang-viewer", "root": "game",
            "protocol": "viewer", "version": "1.0.0",
            "args": {"model": "assets/models/CesiumMan.glb", "frames": "2"},
            "expect": {"render_line": "headless PNG written",
                       "triangles": 2290, "min_png_bytes": 10},
            "assets": [{"source": "assets/models/CesiumMan.glb",
                        "dest": "assets/models/CesiumMan.glb",
                        "license": "licenses/assets/CC-BY-4.0.txt"}],
            "native_libs": [{"source": "$WGPU_NATIVE_ROOT/lib/libwgpu_native.so",
                             "dest": "lib/libwgpu_native.so",
                             "license": "licenses/wgpu/LICENSE-MIT"}]}


def make_viewer_game(test, model_bytes=b"GLB fake model bytes"):
    repo = tmpdir(test)
    write(os.path.join(repo, "assets", "models", "CesiumMan.glb"), model_bytes)
    root = tmpdir(test)
    game_dir = os.path.join(root, "game")
    write(os.path.join(game_dir, "sang-viewer"), VIEWER_FIXTURE)
    os.chmod(os.path.join(game_dir, "sang-viewer"), 0o755)
    write(os.path.join(game_dir, "engine-version.txt"), "sang@" + "c" * 12 + NL)
    write(os.path.join(game_dir, "lib", "libwgpu_native.so"), b"fake lib")
    write(os.path.join(game_dir, "assets", "models", "CesiumMan.glb"), model_bytes)
    return repo, root, game_dir


class TestViewerProtocol(unittest.TestCase):
    def _ctx(self, repo, work, reference=None):
        ctx = {"repo_root": repo, "sdk_dir": repo, "commit": "c" * 40,
               "engine_version": "", "arch": "x86_64", "work_dir": work}
        if reference:
            ctx["reference_png"] = reference
        return ctx

    def test_viewer_protocol_passes(self):
        repo, root, game_dir = make_viewer_game(self)
        work = tmpdir(self)
        ref = write(os.path.join(work, "repo-reference.png"),
                    b"PNG" + b"GLB fake model bytes")
        steps = pg.smoke(viewer_desc(), self._ctx(repo, work, ref), game_dir,
                         work, "linux", mask=False)
        names = [s["step"] for s in steps]
        self.assertEqual(names[0], "mask")
        for want in ("render", "runtime-libs", "relocated", "reference-compare"):
            self.assertIn(want, names)
        if pg.find_c_compiler():
            self.assertIn("open-journal", names)
        proofs = [s["proof"] for s in steps if "proof" in s]
        self.assertEqual(proofs, ["nolib", "noasset"])
        relocated = [s for s in steps if s["step"] == "relocated"][0]
        self.assertTrue(relocated["identical"])
        self.assertIn(" ", relocated["path"])

    def test_render_argv_order(self):
        desc = viewer_desc()
        desc["args"]["render_args"] = ["--gpu-3d"]
        self.assertEqual(pg.viewer_render_argv(desc, "/m.glb", "/out.png"),
                         ["--model", "/m.glb", "--gpu-3d", "--headless-render",
                          "/out.png", "--frames", "2"])

    def test_viewer_protocol_fails_on_wrong_triangles(self):
        repo, root, game_dir = make_viewer_game(self)
        work = tmpdir(self)
        desc = viewer_desc()
        desc["expect"]["triangles"] = 9999
        with self.assertRaises(pg.PackageError):
            pg.smoke(desc, self._ctx(repo, work), game_dir, work, "linux",
                     mask=False)

    def test_viewer_protocol_fails_when_reference_differs(self):
        repo, root, game_dir = make_viewer_game(self)
        work = tmpdir(self)
        ref = write(os.path.join(work, "repo-reference.png"), b"PNGother bytes")
        with self.assertRaises(pg.PackageError):
            pg.smoke(viewer_desc(), self._ctx(repo, work, ref), game_dir,
                     work, "linux", mask=False)

    def test_viewer_protocol_fails_when_model_missing(self):
        repo, root, game_dir = make_viewer_game(self)
        os.remove(os.path.join(game_dir, "assets", "models", "CesiumMan.glb"))
        work = tmpdir(self)
        with self.assertRaises(pg.PackageError):
            pg.smoke(viewer_desc(), self._ctx(repo, work), game_dir, work,
                     "linux", mask=False)

    def test_red_proof_fails_when_game_runs_without_lib(self):
        repo, root, game_dir = make_viewer_game(self)
        script = VIEWER_FIXTURE.replace(
            'if [ ! -f "$self_dir/lib/libwgpu_native.so" ]; then', "if false; then")
        write(os.path.join(game_dir, "sang-viewer"), script)
        os.chmod(os.path.join(game_dir, "sang-viewer"), 0o755)
        work = tmpdir(self)
        with self.assertRaises(pg.PackageError):
            pg.smoke(viewer_desc(), self._ctx(repo, work), game_dir, work,
                     "linux", mask=False)


class TestOpenJournal(unittest.TestCase):
    def test_parse_entries(self):
        entries = pg.parse_open_journal("-100:/a/b.glb" + NL + "/c/d.txt" + NL)
        self.assertEqual(entries, [(-100, "/a/b.glb"), (None, "/c/d.txt")])

    def test_paths_under_root(self):
        root = tmpdir(self)
        inside = os.path.join(root, "assets", "m.glb")
        entries = [(-100, inside), (None, "/usr/lib/libc.so.6"),
                   (None, "rel.glb")]
        found = pg.journal_paths_under_root(entries, root, root)
        self.assertEqual(found, {"assets/m.glb", "rel.glb"})

    def test_compare_both_directions(self):
        problems = pg.compare_journal_to_declared(
            {"assets/m.glb", "assets/extra.glb"}, ["assets/m.glb"], ["lib/x.so"])
        self.assertEqual(len(problems), 1)
        self.assertIn("extra.glb", problems[0])
        problems = pg.compare_journal_to_declared(set(), ["assets/m.glb"], [])
        self.assertEqual(len(problems), 1)
        self.assertIn("never opened", problems[0])
        self.assertEqual(pg.compare_journal_to_declared(
            {"assets/m.glb", "lib/x.so"}, ["assets/m.glb"], ["lib/x.so"]), [])


class TestLdDebugCheck(unittest.TestCase):
    def test_parse_inits(self):
        text = ("  123:\tcalling init: /usr/lib/libc.so.6" + NL
                + "  123:\tcalling init: /opt/pkg/lib/libfoo.so  " + NL)
        self.assertEqual(pg.parse_ld_debug_inits(text),
                         ["/usr/lib/libc.so.6", "/opt/pkg/lib/libfoo.so"])

    def test_check_paths(self):
        root = tmpdir(self)
        ok = ["/usr/lib/libc.so.6", os.path.join(root, "lib", "libfoo.so"),
              "linux-vdso.so.1"]
        self.assertEqual(pg.check_init_paths(ok, root), [])
        bad = pg.check_init_paths(["/home/runner/work/leak.so"], root)
        self.assertEqual(len(bad), 1)
        self.assertIn("leak.so", bad[0])

    def test_extra_ok_file(self):
        root = tmpdir(self)
        logger = os.path.join(tmpdir(self), "logger.so")
        write(logger, b"x")
        self.assertEqual(pg.check_init_paths([logger], root, [logger]), [])


class TestAssetRegistry(unittest.TestCase):
    def _repo(self, test, rows):
        repo = tmpdir(test)
        write(os.path.join(repo, "assets", "models", "sources.tsv"), rows)
        write(os.path.join(repo, "assets", "models", "m.glb"), b"glb")
        return repo

    def test_known_license_passes(self):
        repo = self._repo(self, "m.glb\tsrc\tCC-BY-4.0" + NL)
        desc = {"name": "g", "assets": [{"source": "assets/models/m.glb",
                                         "dest": "assets/m.glb",
                                         "license": "licenses/x"}]}
        pg.control_asset_registry(desc, repo, "linux")

    def test_unknown_license_fails(self):
        repo = self._repo(self, "other.glb\tsrc\tMIT" + NL)
        desc = {"name": "g", "assets": [{"source": "assets/models/m.glb",
                                         "dest": "assets/m.glb",
                                         "license": "licenses/x"}]}
        with self.assertRaises(pg.PackageError):
            pg.control_asset_registry(desc, repo, "linux")

    def test_asset_outside_registry_tree_skipped(self):
        repo = tmpdir(self)
        write(os.path.join(repo, "assets", "ogg", "s.ogg"), b"ogg")
        desc = {"name": "g", "assets": [{"source": "assets/ogg/s.ogg",
                                         "dest": "assets/s.ogg",
                                         "license": "licenses/x"}]}
        pg.control_asset_registry(desc, repo, "linux")


class TestDeclaredLibLinked(unittest.TestCase):
    def _patched(self, objdump_text, ldd_text):
        def fake_run(cmd, cwd=None, env=None, timeout=600):
            if cmd[0] == "objdump":
                return 0, objdump_text, ""
            return 0, ldd_text, ""
        return fake_run

    def test_declared_but_not_linked_fails(self):
        fake = self._patched(
            "  NEEDED               libc.so.6" + NL,
            "\tlibc.so.6 => /usr/lib/libc.so.6 (0x00007f)" + NL)
        original = pg.run_capture
        pg.run_capture = fake
        try:
            with self.assertRaises(pg.PackageError):
                pg.control_native_libs("/fake/bin", "/fake/game", "linux",
                                       [{"dest": "lib/libfoo.so.1"}])
        finally:
            pg.run_capture = original

    def test_dlopen_declared_lib_passes(self):
        fake = self._patched(
            "  NEEDED               libc.so.6" + NL,
            "\tlibc.so.6 => /usr/lib/libc.so.6 (0x00007f)" + NL)
        original = pg.run_capture
        pg.run_capture = fake
        try:
            pg.control_native_libs("/fake/bin", "/fake/game", "linux",
                                   [{"dest": "lib/libfoo.so.1", "dlopen": True}])
        finally:
            pg.run_capture = original


if __name__ == "__main__":
    unittest.main(verbosity=2)

