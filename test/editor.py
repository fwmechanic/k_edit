"""Exercise editor macros in an isolated terminal and home directory on Linux."""

import os
from pathlib import Path
import pty
import resource
import select
import subprocess
import tempfile
import time
import unittest

EDITOR = Path("editor_unittest").resolve()


class EditorTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.doc = self.root / "doc.txt"
        self.doc.write_bytes(b"original\n")

    def edit(self, macro, fault="", target="doc.txt", wait_for=None, respond=None,
             normal_startup=False):
        # Replacement history and cursor positions persist across invocations.
        home = tempfile.mkdtemp(dir=self.root)
        env = dict(HOME=home, XDG_CACHE_HOME=home,
                   TERM="xterm-256color", PATH="/usr/bin:/bin", K_TEST_FAIL=fault)
        master, slave = pty.openpty()
        try:
            # The startup Lua filename follows the executable name (k.luaedit).
            args = [Path("k").resolve()] if normal_startup else [EDITOR, "-d"]
            args.extend(["-I", "ncurses", "-x", "begfile begline " + macro, target])
            if wait_for:
                # Wait for a specific prompt or job result before sending keys.
                with subprocess.Popen(args, cwd=self.root, env=env, stdin=slave, stdout=slave,
                                      stderr=slave, start_new_session=True) as proc:
                    try:
                        output = bytearray()
                        deadline = time.monotonic() + 8
                        while wait_for not in output:
                            remaining = deadline - time.monotonic()
                            if remaining <= 0 or not select.select([master], [], [], remaining)[0]:
                                break
                            chunk = os.read(master, 8192)
                            if not chunk:
                                break
                            output.extend(chunk)
                        self.assertIn(wait_for, output)
                        os.write(master, respond())
                        self.assertEqual(proc.wait(timeout=8), 0)
                    finally:
                        if proc.poll() is None:
                            proc.kill()
            else:
                subprocess.run(args, cwd=self.root, env=env, stdin=slave, stdout=subprocess.DEVNULL,
                               start_new_session=True, stderr=subprocess.PIPE, timeout=8, check=True)
        except subprocess.CalledProcessError as exc:
            self.fail(f"Editor exited with {exc.returncode}: {exc.stderr!r}")
        finally:
            os.close(slave)
            os.close(master)
        self.assertEqual(list(self.root.rglob("k-*.tmp")), [])

    def test_linux_command_help(self):
        self.edit('arg "<CMD-SWI-Keys>" setfile meta arg arg "help.txt" setfile exit',
                  normal_startup=True)
        text = (self.root / "help.txt").read_text(encoding="latin1")
        # Host names and paths in the header and current-file macros can contain "Windows".
        entries = "\n".join(line for line in text.partition(" Switches\n")[2].splitlines()
                            if not line.startswith("curfile"))
        self.assertRegex(entries, r"(?m)^cliptext +: .*system clipboard")
        self.assertRegex(entries, r"(?m)^shex +: .*xdg-open")
        # Include commands from Lua and the bundled .krsrc in this check.
        for name in ("fromxclip", "toxclip", "ff", "newhelp"):
            self.assertRegex(entries, rf"(?m)^{name} +:")
        self.assertNotRegex(entries, r"(?i)\b(?:windows|win32|shellexecute)\b|ctrl\+break|\.exe\b")
        self.assertNotRegex(entries, r"(?m)^(?:fromwinclip|towinclip|dv|gv|infloop|rare) +:")

    def test_undo_across_equal_size_and_timestamp_saves(self):
        self.doc.write_bytes(b"foo\n")
        mtime = self.doc.stat().st_mtime_ns
        self.edit('replace "foo" newline "abc" newline arg arg setfile '
                  'undo dirty -> redo dirty +> undo arg arg setfile exit', "same-mtime")
        self.assertEqual(self.doc.read_bytes(), b"foo\n")
        self.assertEqual(self.doc.stat().st_mtime_ns, mtime)
        self.assertEqual(sorted(f.read_bytes() for f in (self.root / ".kbackup").iterdir()),
                         [b"abc\n", b"foo\n"])

    def test_setfile_result(self):
        self.edit('"X" arg arg setfile -> exit')
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.edit('"Y" arg arg setfile +> dirty -> exit <n <n', "rename")
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")

    def test_single_wildcard_match(self):
        prefix = self.root / "a"
        prefix.write_bytes(b"other\n")
        for name in ("a b.txt", 'a "b".txt', "a\tb.txt"):
            with self.subTest(name=name):
                match = self.root / name
                match.write_bytes(b"match\n")
                self.edit('arg "a*.txt" setfile "X" saveall exit')
                self.assertEqual(match.read_bytes(), b"Xmatch\n")
                self.assertEqual(prefix.read_bytes(), b"other\n")
                match.unlink()

    def test_fifo_without_writer(self):
        os.mkfifo(self.root / "pipe")
        self.edit('arg "pipe" setfile +> "X" saveall exit')
        self.edit('arg "backup:none" assign meta arg arg "pipe" setfile +> exit')
        self.assertTrue((self.root / "pipe").is_fifo())
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")

    def test_shell_job_failure(self):
        marker = self.root / "after-failure"
        for prefix, result in ((b"", b"process FAILED, last exit code=0x7, 1 job unstarted"),
                               (b"-", b"processing successful, 1 job-failure ignored")):
            with self.subTest(prefix=prefix):
                self.doc.write_bytes(prefix + b"exit 7\nprintf ran > after-failure\n")
                self.edit('arg "exit:f9" assign arg arg down execute', wait_for=result,
                          respond=lambda: b"\x1b[20~")  # F9
                self.assertEqual(marker.exists(), bool(prefix))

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

    def test_replace_case(self):
        for command, expected in (
            ("arg arg replace", b"FOO X\n"),
            ("meta arg arg replace", b"X X\n"),
            ('arg "wordsearch:yes" assign replace', b"FOO X\n"),
            ('arg "pcrealways:yes" assign replace', b"FOO X\n"),
            ('arg "case:yes" assign arg "replacecase:no" assign arg arg replace', b"X X\n"),
        ):
            with self.subTest(command=command):
                self.doc.write_bytes(b"FOO foo\n")
                self.edit('arg "case:no" assign arg "replacecase:yes" assign '
                          f'{command} "foo" newline "X" newline saveall exit')
                self.assertEqual(self.doc.read_bytes(), expected)

    def test_multifile_replace_case(self):
        other = self.root / "other.txt"
        for command, expected in (("arg arg mfreplace", b"FOO X Xd\n"),
                                  ("mfrplcword", b"FOO X food\n")):
            with self.subTest(command=command):
                other.write_bytes(b"FOO foo food\n")
                self.edit('arg "case:no" assign arg "replacecase:yes" assign '
                          f'arg "mfspec:=other.txt" assign {command} "foo" newline "X" newline <a saveall exit')
                self.assertEqual(other.read_bytes(), expected)

    def test_stream_replace(self):
        for movement, expected in (
            ("arg right", b"Xa\naa\n"),
            ("right arg left", b"Xa\naa\n"),
            ("arg down", b"XX\naa\n"),
            ("right arg down", b"aX\nXa\n"),
        ):
            with self.subTest(movement=movement):
                self.doc.write_bytes(b"aa\naa\n")
                self.edit(f'arg "boxmode:no" assign {movement} replace "a" newline "X" newline saveall exit')
                self.assertEqual(self.doc.read_bytes(), expected)

    def test_replace_after_focus_changes_tab_width(self):
        other = self.root / "other.txt"
        for reply, expected in (("<a", b"\tXbXb\n"), ("<s <y", b"\tbXb\n")):
            with self.subTest(reply=reply):
                other.write_bytes(b"\tbb\n")
                self.edit('arg "mfspec:=other.txt" assign arg arg mfreplace "(?=b)" '
                          f'newline "X" newline {reply} saveall exit')
                self.assertEqual(other.read_bytes(), expected)

    def test_reload_during_replace_prompt(self):
        changed = b"external edit of a different length\n"

        def rewrite_then_accept():
            self.doc.write_bytes(changed)
            return b"y"

        self.doc.write_bytes(b"foo=bar foo=bar\n")
        self.edit(r'arg arg qreplace "foo=(bar)" newline "\1" newline < saveall exit',
                  wait_for=b"Substitute bar", respond=rewrite_then_accept)
        self.assertEqual(self.doc.read_bytes(), changed)

    def test_replace(self):
        for command, before, after in (
            (r'replace "foo=(bar)" newline "\1" newline', b"foo=bar foo=bar\n", b"bar bar\n"),
            (r'replace "(a)?(b)" newline "\2" newline', b"ab\n", b"b\n"),
            (r'replace "(a)?(b)" newline "\1" newline', b"bbX\n", b"X\n"),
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
