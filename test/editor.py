"""Exercise editor macros in an isolated terminal and home directory on Linux."""

import os
from pathlib import Path
import pty
import resource
import subprocess
import tempfile
import unittest

EDITOR = Path("editor_unittest").resolve()


class EditorTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.doc = self.root / "doc.txt"
        self.doc.write_bytes(b"original\n")

    def edit(self, macro, fault="", target="doc.txt"):
        # Replacement history and cursor positions persist across invocations.
        home = tempfile.mkdtemp(dir=self.root)
        env = dict(HOME=home, XDG_CACHE_HOME=home,
                   TERM="xterm-256color", PATH="/usr/bin:/bin", K_TEST_FAIL=fault)
        master, slave = pty.openpty()
        try:
            subprocess.run([EDITOR, "-d", "-I", "ncurses", "-x", "begfile begline " + macro, target],
                           cwd=self.root, env=env, stdin=slave, stdout=subprocess.DEVNULL,
                           start_new_session=True, stderr=subprocess.PIPE, timeout=8, check=True)
        except subprocess.CalledProcessError as exc:
            self.fail(f"Editor exited with {exc.returncode}: {exc.stderr!r}")
        finally:
            os.close(slave)
            os.close(master)
        self.assertEqual(list(self.root.rglob("k-*.tmp")), [])

    def test_save_failure(self):
        for fault in ("write", "fsync", "close", "rename"):
            with self.subTest(fault=fault):
                # Only reach exit when saveall failed and the buffer is still dirty.
                self.edit('"X" saveall +> dirty -> exit <n <n', fault)
                self.assertEqual(self.doc.read_bytes(), b"original\n")
                backups = list(self.root.glob(".kbackup/doc.txt.*"))
                self.assertEqual(len(backups), int(fault == "rename"))
                for backup in backups:
                    self.assertEqual(backup.read_bytes(), b"original\n")

    def test_exit_retries_after_failed_backup(self):
        (self.root / ".kbackup").write_bytes(b"block directory creation")
        for reply in ("<y", "<n <y", "<n <a"):
            with self.subTest(reply=reply):
                self.doc.write_bytes(b"original\n")
                self.edit(f'"X" exit {reply} arg "backup:none" assign saveall exit')
                self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")

    def test_temp_name_collision(self):
        other = self.root / ".__k.txt"
        other.write_bytes(b"other\n")
        self.edit('"X" saveall exit')
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertEqual(other.read_bytes(), b"other\n")
        self.edit('"Y" saveall exit', target=other.name)
        self.assertEqual(other.read_bytes(), b"Yother\n")
        self.assertEqual(sorted(f.read_bytes() for f in (self.root / ".kbackup").iterdir()),
                         [b"original\n", b"other\n"])

    def test_bak(self):
        self.edit('arg "backup:bak" assign "X" saveall exit')
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertEqual(self.doc.with_suffix(".bak").read_bytes(), b"original\n")

    def test_save_as_preserves_source(self):
        source = self.root / "doc.bak"
        source.write_bytes(b"source\n")
        self.edit('arg "backup:bak" assign meta arg arg "doc.txt" setfile exit', target=source.name)
        self.assertEqual(source.read_bytes(), b"source\n")
        self.assertEqual(self.doc.read_bytes(), b"original\n")

    def test_save_as_new_file(self):
        self.edit('meta arg arg "new.txt" setfile exit')
        self.assertEqual((self.root / "new.txt").read_bytes(), b"original\n")
        self.assertEqual(self.doc.read_bytes(), b"original\n")

    def test_stream_copy_newline(self):
        for first, movement in ((b"", ""), (b"abc", "endline")):
            with self.subTest(first=first):
                data = first + b"\ndef\n"
                self.doc.write_bytes(data)
                self.edit(f'arg "boxmode:no" assign {movement} arg down begline copy '
                          'begfile begline paste saveall exit')
                self.assertEqual(self.doc.read_bytes(), b"\n" + data)

    def test_replace_with_entab(self):
        self.doc.write_bytes(b"pre\n        abc\n")
        self.edit('arg "entab:all" assign arg arg replace "(?=.)" newline "X" newline saveall exit')
        self.assertEqual(self.doc.read_bytes(), b"XpXrXe\n" + b"X " * 8 + b"XaXbXc\n")

    def test_replace_after_focus_changes_tab_width(self):
        other = self.root / "other.txt"
        for reply, expected in (("<a", b"\tXbXb\n"), ("<s <y", b"\tbXb\n")):
            with self.subTest(reply=reply):
                other.write_bytes(b"\tbb\n")
                self.edit('arg "mfspec:=other.txt" assign arg arg mfreplace "(?=b)" '
                          f'newline "X" newline {reply} saveall exit')
                self.assertEqual(other.read_bytes(), expected)

    def test_replace(self):
        for command, before, after in (
            ('replace "(?=b)" newline "X" newline', b"abb\n\nbb\n", b"aXbXb\n\nXbXb\n"),
            ('replace "(?=b)" newline newline', b"abb\n", b"abb\n"),
            ('replace "^|$" newline "X" newline', b"ab\n\ncd\n", b"XabX\nX\nXcdX\n"),
            ('qreplace "(?=b)" newline "X" newline <s <y', b"abb\n", b"abXb\n"),
            ('replace "a" newline newline', b"aaaZ\n", b"Z\n"),
            ('replace "b" newline "bb" newline', b"abb\n", b"abbbb\n"),
        ):
            with self.subTest(command=command):
                self.doc.write_bytes(before)
                self.edit(f"arg arg {command} saveall exit")
                self.assertEqual(self.doc.read_bytes(), after)


if __name__ == "__main__":
    # Bound log growth even if a replacement stops advancing.
    resource.setrlimit(resource.RLIMIT_FSIZE, (4 << 20, 4 << 20))
    unittest.main()
