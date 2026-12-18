"""Exercise editor macros in an isolated terminal and home directory on Linux."""

import os
from pathlib import Path
import pty
import re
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
             normal_startup=False, home=None, editor=EDITOR):
        # Replacement history and cursor positions persist across invocations.
        home = home or tempfile.mkdtemp(dir=self.root)
        env = dict(HOME=home, XDG_CACHE_HOME=home,
                   TERM="xterm-256color", PATH="/usr/bin:/bin", K_TEST_FAIL=fault)
        master, slave = pty.openpty()
        try:
            # The startup Lua filename follows the executable name (k.luaedit).
            args = [Path("k").resolve()] if normal_startup else [editor, "-d"]
            args.extend(["-I", "ncurses", "-x", "begfile begline " + macro])
            if target is not None:
                args.append(target)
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

    def seed_history(self, names, include_doc=True):
        self.edit("exit", home=self.root)
        state = next(self.root.rglob("editor_unittest.tmp"))
        lines = state.read_text().splitlines(keepends=True)
        index = next(i for i, line in enumerate(lines) if line.startswith(f" {self.doc}|"))
        history = []
        for i, name in enumerate(names):
            path = self.root / name
            path.write_bytes(b"example\n" * 120)
            # A premature focus at 80x24 would scroll this saved viewport.
            history.append(f" {path}|{i} 3 4 {70+i} 1234\n")
        lines[index:index + (0 if include_doc else 1)] = history
        state.write_text("".join(lines))
        return state, "".join(history)

    def test_skip_offline_history(self):
        state, saved = self.seed_history(["missing.txt", "down.txt", "interrupted.txt"])
        self.edit('"X" saveall exit', "offline", target=None, home=self.root)
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertTrue(state.read_text().endswith(saved + ".\n"))
        # A subsequent invocation still finds the skipped files in order.
        self.edit('setfile "Y" saveall exit', target=None, home=self.root)
        self.assertEqual((self.root / "missing.txt").read_bytes().splitlines()[70], b"examYple")

    def test_missing_history_outside_tmp(self):
        # Missing /tmp files have a separate no-create policy. A normal
        # saved path must never prompt either, even when its parent exists.
        state, _ = self.seed_history([])
        saved = " /proc/self/cwd/unavailable.txt|0 0 0 0 0\n"
        state.write_text(state.read_text().replace(f" {self.doc}|", saved + f" {self.doc}|"))
        self.edit('"X" saveall exit', target=None, home=self.root)
        self.assertFalse((self.root / "unavailable.txt").exists())
        for log in self.root.rglob("editor_unittest-*.log"):
            self.assertFalse(any("Confirm_:" in line for line in log.read_text().splitlines()))
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertIn(saved, state.read_text())

    def test_only_offline_history(self):
        state, saved = self.seed_history(["down.txt", "missing.txt", "interrupted.txt"], False)
        self.edit('arg curfile message exit', "offline", target=None, home=self.root)
        self.assertTrue(state.read_text().endswith(saved + ".\n"))
        self.assertTrue(any("*** '<!>'" in log.read_text()
                            for log in self.root.rglob("editor_unittest-*.log")))
        self.edit('"Y" saveall exit', target=None, home=self.root)
        self.assertTrue((self.root / "down.txt").read_bytes().startswith(b"Yexample"))

    def test_explicit_history_retry(self):
        for name in ("interrupted.txt", "down.txt", "missing.txt"):
            with self.subTest(name=name):
                self.seed_history([name])
                self.edit('setfile "Z" saveall exit', "offline", target=None, home=self.root)
                self.assertEqual((self.root / name).read_bytes().splitlines()[70], b"examZple")

    def test_preloaded_history_file(self):
        # Startup has read .krsrc, but it still needs full focus setup.
        self.edit("exit", home=self.root, normal_startup=True)
        state = next(self.root.rglob("k.tmp"))
        resource_file = Path(".krsrc").resolve()
        state.write_text(state.read_text().replace(str(self.doc), str(resource_file)))
        self.edit("arg curfile message exit", target=None, home=self.root, normal_startup=True)
        self.assertTrue(any(f"*** '{resource_file}'" in log.read_text()
                            for log in self.root.rglob("k-*.log")))

    def test_history_path_resolution_failure(self):
        # A symlink loop makes canonicalization fail before open(). Use
        # the production editor and its real Lua callbacks for this path.
        self.edit("exit", home=self.root, normal_startup=True)
        state = next(self.root.rglob("k.tmp"))
        loop = self.root / "loop"
        loop.symlink_to(loop)
        saved = f" {loop}|0 0 1 2 1234\n"
        state.write_text(state.read_text().replace(f" {self.doc}|", saved + f" {self.doc}|"))
        self.edit('"X" saveall exit', target=None, home=self.root, normal_startup=True)
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertIn(saved, state.read_text())
        # An explicit request reports the error and keeps the same history.
        self.edit('"Y" saveall exit', target=loop, home=self.root, normal_startup=True,
                  wait_for=b"Press any key", respond=lambda: b" ")
        self.assertEqual(self.doc.read_bytes(), b"YXoriginal\n")
        self.assertIn(saved, state.read_text())

    def test_history_symlink_save(self):
        state, _ = self.seed_history(["link.txt"], False)
        link = self.root / "link.txt"
        link.unlink()
        link.symlink_to(self.doc)
        self.edit('"X" saveall exit', target=None, home=self.root)
        self.assertTrue(link.is_symlink())
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertIn(f" {self.doc}|", state.read_text())

    def test_history_symlink_existing_target(self):
        self.seed_history(["link.txt", "other.txt"])
        link = self.root / "link.txt"
        link.unlink()
        link.symlink_to(self.doc)
        self.edit('"X" saveall exit', target=None, home=self.root)
        self.assertTrue(link.is_symlink())
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")

    def lua_editor(self, script):
        # A private executable lets this test supply its own startup Lua file.
        temp = tempfile.TemporaryDirectory(dir=EDITOR.parent)
        self.addCleanup(temp.cleanup)
        editor = Path(temp.name) / EDITOR.name
        editor.hardlink_to(EDITOR)
        editor.with_suffix(".luaedit").write_text("""
            function RegisterAllLuaEdFxns() end
            function CallEventHandlers() end
            function record_focus()
               local f = assert(io.open("focus.log", "a"))
               f:write(FBUF.new():Name(), "|", View.cur():FName(), "\\n")
               f:close()
            end
        """ + script)
        return editor

    def test_forget_before_pseudofile_read(self):
        editor = self.lua_editor("""
            function StrExpandEnvVars(s) return s end
            function MenuConfirm() return true end
            function ReadPseudoFileOk_FROM_C(fb)
               if fb:Name() == "<files>" then record_focus() end
               return false
            end
        """)
        self.edit('arg "<files>" setfile arg "doc.txt" setfile arg refresh exit',
                  editor=editor)
        self.assertEqual((self.root / "focus.log").read_text().splitlines(),
                         [f"{self.doc}|{self.doc}", "<files>|<files>"])

    def test_lua_error_during_error_reporting(self):
        editor = self.lua_editor("""
            function StrExpandEnvVars(s) error("outer error") end
            filesettings = {ftype_map = {}}
            function filesettings.FnmToFType(name)
               record_focus()
               if name == "<lua>" then error("nested error") end
               return "text"
            end
        """)
        self.edit('"X" saveall exit', editor=editor)
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertEqual((self.root / "focus.log").read_text().splitlines(),
                         ["<lua>|<lua>", f"{self.doc}|{self.doc}"])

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

    def buffer_bytes(self, edits="", listing="files"):
        self.edit(f'arg "showfbufdetails:yes" assign {edits} {listing} '
                  'meta arg arg "info.txt" setfile exit <n <n')
        lines = (self.root / "info.txt").read_text(encoding="latin1").splitlines()
        row = next(line for line in lines if "doc.txt " in line)
        sizes = {key: int(n) for key, n in re.findall(r"(\w+)= *(\d+)", row)}
        self.assertEqual(sizes["image"], self.doc.stat().st_size)
        self.assertEqual(sizes["total"], sum(sizes[k] for k in ("image", "index", "edited", "undo")))
        return sizes

    def test_buffer_bytes(self):
        initial = self.buffer_bytes(listing='arg "<files>" setfile')
        self.assertLessEqual(initial["index"], 128)
        self.assertEqual(initial["edited"], 0)
        edited = self.buffer_bytes('"X"')
        self.assertEqual(edited["edited"], 9)
        self.assertGreater(edited["undo"], initial["undo"])
        undone = self.buffer_bytes('"X" undo')
        self.assertEqual(undone["edited"], 0)
        self.assertEqual(undone["undo"], edited["undo"] + 9)
        deleted = self.buffer_bytes('"X" ldelete')
        restored = self.buffer_bytes('"X" ldelete undo')
        self.assertEqual(deleted["edited"], 0)
        self.assertEqual(restored["edited"], 9)
        self.assertEqual(deleted["undo"], restored["undo"] + 9)
        self.assertEqual(deleted, self.buffer_bytes('"X" ldelete undo redo'))

    def test_index_growth_and_shrink(self):
        self.doc.write_bytes(b"")
        self.assertGreater(self.buffer_bytes()["index"], 0)
        # Short initial sample followed by much longer lines overestimates capacity.
        data = b"\n" * 509 + (b"x" * 200 + b"\n") * 120
        self.doc.write_bytes(data)
        self.assertLessEqual(self.buffer_bytes()["index"], 680 * 16)
        self.edit('endfile up begline "Y" arg arg setfile exit')
        self.assertEqual(self.doc.read_bytes(), data[:-201] + b"Y" + data[-201:])

    def save_after_external_change(self, command, change, edits='"X"', fault=""):
        def change_then_save():
            change()
            return b"\x1b[20~"  # F9

        home = Path(tempfile.mkdtemp(dir=self.root))
        self.edit(f'arg "attempt:={command}" assign arg "attempt:f9" assign '
                  f'{edits} arg "ready to save" message', fault, home=home,
                  wait_for=b"ready to save", respond=change_then_save)
        return next(home.rglob("editor_unittest-*.log")).read_bytes()

    def replace_with_copy(self):
        copy = self.root / "copy"
        copy.write_bytes(self.doc.read_bytes())
        copy.replace(self.doc)

    def test_remount_after_save(self):
        # Cross the write buffer and verification block boundaries. The first
        # save also adds a missing final newline to the disk representation.
        data = b"line\r\n" * 24000 + b"last"
        self.doc.write_bytes(data)

        def remount():
            self.assertEqual(self.doc.read_bytes(), b"X" + data + b"\r\n")
            (self.root / "remounted").touch()

        log = self.save_after_external_change("saveall exit", remount,
                                              '"X" saveall begfile begline "Y"', "remount")
        self.assertEqual(self.doc.read_bytes(), b"YX" + data + b"\r\n")
        self.assertIn(b"doc.txt: device\n", log)
        self.assertIn(b"doc.txt: match", log)

    def test_identical_replacement_on_save(self):
        # Include bytes which the editor strips or normalizes on load.
        for original in (b"", b"\xef\xbb\xbforiginal  \r\n", b"original"):
            with self.subTest(original=original):
                self.doc.write_bytes(original)
                log = self.save_after_external_change("arg arg setfile exit", self.replace_with_copy)
                self.assertIn(b"doc.txt: match", log)
                self.assertTrue(self.doc.read_bytes().startswith(b"X"))

    def test_identical_replacement_on_sync(self):
        log = self.save_after_external_change(
            "sync sync undo dirty +> redo dirty -> saveall exit", self.replace_with_copy)
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertEqual(log.count(b"Disk CRC64"), 1)
        self.assertEqual(log.count(b"sync: 0 files refreshed"), 2)
        self.assertNotIn(b"changed on disk", log)

    def test_failed_save_keeps_last_disk_digest(self):
        # The staged output differs, but a failed rename never published it.
        log = self.save_after_external_change("sync exit <n <n", self.replace_with_copy,
                                              '"X" saveall', "rename")
        self.assertIn(b"Cannot replace", log)
        self.assertIn(b"doc.txt: match", log)
        self.assertEqual(self.doc.read_bytes(), b"original\n")

    def test_change_after_matching_digest(self):
        # A matching replacement still needs the pre-publication checks.
        log = self.save_after_external_change("saveall +> dirty -> exit <n <n",
                                              self.replace_with_copy, fault="concurrent-write")
        self.assertIn(b"doc.txt: match", log)
        self.assertIn(b"File changed while saving", log)
        self.assertEqual(self.doc.read_bytes(), b"external edit\n")
        self.assertFalse((self.root / ".kbackup").exists())

    def test_identical_symlink_target_still_conflicts(self):
        other = self.root / "other"

        def replace_with_link():
            other.write_bytes(self.doc.read_bytes())
            self.doc.unlink()
            self.doc.symlink_to(other)

        self.save_after_external_change("saveall <n dirty -> exit <n <n", replace_with_link)
        self.assertTrue(self.doc.is_symlink())
        self.assertEqual(other.read_bytes(), b"original\n")
        self.assertFalse((self.root / ".kbackup").exists())

    def test_timestamp_only_change(self):
        second = 1700000000 * 10**9
        for command, delta in (("saveall exit", 10**9), ("sync sync saveall exit", 500000000)):
            with self.subTest(command=command):
                self.doc.write_bytes(b"original\n")
                os.utime(self.doc, ns=(second, second))

                def touch():
                    os.utime(self.doc, ns=(second, second + delta))

                log = self.save_after_external_change(command, touch)
                self.assertEqual(log.count(b"Disk CRC64"), 1)
                self.assertIn(b"doc.txt: match", log)
                self.assertNotIn(b"changed on disk", log)
                self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")

    def test_unverified_replacement(self):
        def change():
            self.replace_with_copy()
            (self.root / "remounted").touch()

        for fault, expected in (("verify-error", b"original\n"), ("verify-rename", b"external\n")):
            with self.subTest(fault=fault):
                (self.root / "remounted").unlink(missing_ok=True)
                (self.root / "replacement").write_bytes(b"external\n")
                log = self.save_after_external_change("saveall <n dirty -> exit <n <n", change, fault=fault)
                self.assertIn(b"doc.txt: unverified", log)
                self.assertEqual(self.doc.read_bytes(), expected)
                self.assertFalse((self.root / ".kbackup").exists())

    def test_decline_external_change(self):
        # Same size, same whole second, different fraction of a second.
        second = 1700000000 * 10**9

        def change():
            self.doc.write_bytes(b"external\n")
            os.utime(self.doc, ns=(second, second + 500000000))

        for save in ("arg arg setfile", "saveall", "exit <n <y", "exit <y"):
            with self.subTest(save=save):
                self.doc.write_bytes(b"original\n")
                os.utime(self.doc, ns=(second, second))
                log = self.save_after_external_change(f"{save} <n dirty -> exit <n <n", change)
                self.assertIn(b"doc.txt: different", log)
                self.assertEqual(self.doc.read_bytes(), b"external\n")
                self.assertFalse((self.root / ".kbackup").exists())

    def test_replaced_file_and_retry(self):
        def replace():
            other = self.root / "other"
            other.write_bytes(b"external\n")
            stamp = self.doc.stat().st_mtime_ns
            os.utime(other, ns=(stamp, stamp))
            other.replace(self.doc)

        # With no Lua menu the refresh is declined. Saving still needs consent.
        log = self.save_after_external_change("sync arg arg setfile <n +> dirty -> "
                                              "arg arg setfile <y -> exit", replace)
        self.assertIn(b"doc.txt: different", log)
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")
        self.assertEqual([p.read_bytes() for p in (self.root / ".kbackup").iterdir()], [b"external\n"])

    def test_deleted_file_and_retry(self):
        self.save_after_external_change("saveall <n +> dirty -> saveall <y -> exit", self.doc.unlink)
        self.assertEqual(self.doc.read_bytes(), b"Xoriginal\n")

    def test_exit_with_concurrently_updated_search_history(self):
        home = Path(tempfile.mkdtemp(dir=self.root))
        self.edit("exit", normal_startup=True, home=home)
        state = next(home.rglob("k.tmp")).with_suffix(".lua")
        newer = b"<search-keys> 1\nanother session\n"

        def update_then_exit():
            state.write_bytes(newer)
            return b"\x1b[20~"

        for existing in (False, True):
            with self.subTest(existing=existing):
                if existing:
                    state.write_bytes(b"<search-keys> 0\n")
                else:
                    state.unlink(missing_ok=True)
                self.edit('arg "exit:f9" assign arg "ready to exit" message',
                          normal_startup=True, home=home, wait_for=b"ready to exit",
                          respond=update_then_exit)
                self.assertEqual(state.read_bytes(), newer)
        # An ordinary exit must still persist this session's changes.
        self.edit('arg "orig" psearch exit', normal_startup=True, home=home)
        self.assertIn(b"\norig\n", state.read_bytes())

    def test_change_while_saving(self):
        backup = self.doc.with_suffix(".bak")
        backup.write_bytes(b"previous backup\n")
        self.edit('arg "backup:bak" assign "X" arg arg setfile +> dirty -> exit <n <n',
                  "concurrent-write")
        self.assertEqual(self.doc.read_bytes(), b"external edit\n")
        self.assertEqual(backup.read_bytes(), b"previous backup\n")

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
