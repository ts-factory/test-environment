# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 Konstantin Ushakov
"""Tests for scripts/te_live_publish.

The unit tests need only python3. The cycle tests run the real rgt tools
and are skipped unless TE_LIVE_TEST_BIN (bin directory of a built TE) and
TE_LIVE_TEST_RAW (a complete raw log) are set.

Run from the TE source tree:
    python3 -m unittest scripts/tests/test_te_live_publish.py -v
"""

import contextlib
import hashlib
import importlib.machinery
import importlib.util
import io
import json
import os
import re
import shutil
import signal
import stat
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest

SCRIPTS_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(SCRIPTS_DIR, "te_live_publish")
TE_SRC = os.path.dirname(SCRIPTS_DIR)
BIN = os.environ.get("TE_LIVE_TEST_BIN")
RAW = os.environ.get("TE_LIVE_TEST_RAW")


def load_watcher():
    """Load the extensionless watcher script as a module, without
    leaving a byte code cache next to it."""
    loader = importlib.machinery.SourceFileLoader("te_live_publish", SCRIPT)
    spec = importlib.util.spec_from_loader(loader.name, loader)
    module = importlib.util.module_from_spec(spec)
    dont_write = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = dont_write
    return module


tlp = load_watcher()


def write(path, data):
    """Write bytes or text to a file, creating its directory."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    mode = "wb" if isinstance(data, bytes) else "w"
    with open(path, mode) as f:
        f.write(data)


def entry(data):
    """Manifest entry of a file with the given content."""
    return {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def make_script(path, body):
    """Create an executable shell script."""
    write(path, "#!/bin/sh\n" + body)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR)


def pid_gone(pid, timeout=5.0):
    """Wait until a process is gone (or a zombie), return whether it is."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with open(f"/proc/{pid}/stat") as f:
                if f.read().split(")")[-1].split()[0] == "Z":
                    return True
        except FileNotFoundError:
            return True
        time.sleep(0.1)
    return False


class ManifestTest(unittest.TestCase):
    """build_manifest()"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.frags = os.path.join(self.tmp.name, "frags")
        self.att = os.path.join(self.tmp.name, "attachments")
        write(os.path.join(self.frags, "1_frag_start"), b"start")
        write(os.path.join(self.frags, "log_gist.raw"), b"gist data")
        write(os.path.join(self.att, "node_id1", "out.txt"), b"one")
        write(os.path.join(self.att, "node_id1", "trex:console"), b"tc")
        write(os.path.join(self.att, "node_id2", "out.txt"), b"two")
        write(os.path.join(self.att, "node_id3", "out.txt"), b"three")

    def tearDown(self):
        self.tmp.cleanup()

    def test_fragments(self):
        m = tlp.build_manifest(self.frags, None, set(), 7)
        self.assertEqual(m["version"], 1)
        self.assertEqual(m["seq"], 7)
        self.assertEqual(m["files"], {
            "1_frag_start": entry(b"start"),
            "log_gist.raw": entry(b"gist data"),
        })
        self.assertEqual(m["attachments"], {})

    def test_attachments_only_of_done_nodes(self):
        m = tlp.build_manifest(self.frags, self.att, {1, 3}, 1)
        self.assertEqual(m["attachments"], {
            "node_id1/out.txt": entry(b"one"),
            "node_id1/trex:console": entry(b"tc"),
            "node_id3/out.txt": entry(b"three"),
        })

    def test_missing_attachments_dir(self):
        m = tlp.build_manifest(self.frags, self.att + ".none", {1}, 1)
        self.assertEqual(m["attachments"], {})

    def test_bad_attachments_skipped_with_warning(self):
        write(os.path.join(self.att, "junk"), b"x")
        write(os.path.join(self.att, "node_idx", "out.txt"), b"x")
        write(os.path.join(self.att, "node_id1", "bad name"), b"x")
        os.makedirs(os.path.join(self.att, "node_id1", "subdir"))
        # 129 characters, too long for the log server
        long_node = "node_id" + "0" * 121 + "1"
        write(os.path.join(self.att, long_node, "out.txt"), b"x")
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            m = tlp.build_manifest(self.frags, self.att, {1}, 1)
        self.assertEqual(sorted(m["attachments"]),
                         ["node_id1/out.txt", "node_id1/trex:console"])
        for name in ("junk", "node_idx", "bad name", "subdir", long_node):
            self.assertIn(name, err.getvalue())
        for line in err.getvalue().splitlines():
            self.assertTrue(line.startswith("te_live_publish: "), line)


class DeltaTest(unittest.TestCase):
    """delta_names()"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.frags = os.path.join(self.tmp.name, "frags")
        self.att = os.path.join(self.tmp.name, "attachments")
        for name in ("a", "b", "c"):
            write(os.path.join(self.frags, name), name.encode() * 4)
        write(os.path.join(self.att, "node_id1", "x"), b"xx")
        write(os.path.join(self.att, "node_id1", "y"), b"yy")
        self.acked = tlp.build_manifest(self.frags, self.att, {1}, 1)

    def tearDown(self):
        self.tmp.cleanup()

    def manifest(self):
        return tlp.build_manifest(self.frags, self.att, {1}, 2)

    def test_everything_without_acked(self):
        self.assertEqual(tlp.delta_names(self.manifest(), None),
                         (["a", "b", "c"], ["node_id1/x", "node_id1/y"]))

    def test_unchanged_is_not_in_delta(self):
        self.assertEqual(tlp.delta_names(self.manifest(), self.acked),
                         ([], []))

    def test_changed_size(self):
        write(os.path.join(self.frags, "b"), b"bbbbb")
        write(os.path.join(self.att, "node_id1", "y"), b"yyy")
        self.assertEqual(tlp.delta_names(self.manifest(), self.acked),
                         (["b"], ["node_id1/y"]))

    def test_changed_content_same_size(self):
        write(os.path.join(self.frags, "c"), b"CCCC")
        write(os.path.join(self.att, "node_id1", "x"), b"XX")
        self.assertEqual(tlp.delta_names(self.manifest(), self.acked),
                         (["c"], ["node_id1/x"]))

    def test_missing_from_acked(self):
        write(os.path.join(self.frags, "d"), b"d")
        write(os.path.join(self.att, "node_id2", "z"), b"z")
        m = tlp.build_manifest(self.frags, self.att, {1, 2}, 2)
        self.assertEqual(tlp.delta_names(m, self.acked),
                         (["d"], ["node_id2/z"]))

    def test_removed_file_is_not_in_delta(self):
        os.unlink(os.path.join(self.frags, "a"))
        self.assertEqual(tlp.delta_names(self.manifest(), self.acked),
                         ([], []))


class DoneNodesTest(unittest.TestCase):
    """done_node_ids()"""

    def test_nested(self):
        def node(test_id, status, iters=()):
            n = {"test_id": test_id, "iters": list(iters)}
            if status is not None:
                n["obtained"] = {"result": {"status": status}}
            return n

        bublik = {"iters": [node(0, "INCOMPLETE", [
            node(1, None),
            node(2, "PASSED", [node(3, "FAILED")]),
            node(4, "INCOMPLETE", [node(5, "SKIPPED"),
                                   node(6, "INCOMPLETE")]),
        ])]}
        self.assertEqual(tlp.done_node_ids(bublik), {1, 2, 3, 5})

    def test_empty(self):
        self.assertEqual(tlp.done_node_ids({"iters": []}), set())
        self.assertEqual(tlp.done_node_ids({}), set())


class IntervalTest(unittest.TestCase):
    """next_interval()"""

    def test_values(self):
        self.assertEqual(tlp.next_interval(30, 2), 30)
        self.assertEqual(tlp.next_interval(30, 10), 50)
        self.assertEqual(tlp.next_interval(30, 6), 30)

    def test_backoff(self):
        # Doubled after each cycle in error, up to 10 minutes
        self.assertEqual([tlp.next_interval(30, 2, n) for n in range(7)],
                         [30, 60, 120, 240, 480, 600, 600])
        self.assertEqual(tlp.next_interval(5, 0.1, 3), 40)
        self.assertEqual(tlp.next_interval(30, 10, 1), 100)
        self.assertEqual(tlp.next_interval(5, 0.1, 10 ** 6), 600)
        # A pause longer than the cap already is not cut
        self.assertEqual(tlp.next_interval(30, 200, 1), 1000)
        self.assertEqual(tlp.next_interval(900, 1, 2), 900)


class ReplyTest(unittest.TestCase):
    """parse_reply()"""

    def test_values(self):
        self.assertEqual(tlp.parse_reply('x\n{"status": "resend"}\n'),
                         "resend")
        self.assertEqual(tlp.parse_reply('garbage'), "error")
        self.assertEqual(
            tlp.parse_reply('{"status": "ok", "path": "a/b"}\n\n  \n'), "ok")
        self.assertEqual(tlp.parse_reply('{"status": "ok"}\nnot json\n'),
                         "error")
        self.assertEqual(tlp.parse_reply(''), "error")
        self.assertEqual(tlp.parse_reply('[1, 2]'), "error")
        self.assertEqual(tlp.parse_reply('{"message": "x"}'), "error")
        self.assertEqual(tlp.parse_reply('{"status": 1}'), "error")


class CompletePrefixTest(unittest.TestCase):
    """complete_prefix(): the published prefix ends at a whole message"""

    FIRST = "0.0 0 0 0 FIRST 4294967295 ROOT 1"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.index = os.path.join(self.tmp.name, "index")

    def tearDown(self):
        self.tmp.cleanup()

    def prefix(self, lines):
        """Run complete_prefix() on an index as rgt-conv writes it (no
        newline after the last line), return its result and the index
        file afterwards."""
        write(self.index, "\n".join(lines))
        end = tlp.complete_prefix(self.index)
        with open(self.index) as f:
            return end, f.read()

    def test_last_message_is_dropped(self):
        lines = [self.FIRST,
                 "1796332798.259690 1 0 -1 REGULAR 0 UNDEF 218",
                 "1796332798.264821 219 0 -1 REGULAR 0 UNDEF 275",
                 "1796332798.264900 494 0 1 START 1 SESSION"]
        self.assertEqual(self.prefix(lines),
                         (494, "\n".join(lines[:3]) + "\n"))

    def test_long_lines(self):
        # Lines longer than the first tail read
        lines = [self.FIRST] + [
            f"1796332798.{i:06} {i * 5000 + 1} 0 -1 REGULAR 0 UNDEF 5000"
            + " " * 5000 for i in range(4)]
        lines.append("1796332799.000000 20001 0 -1 REGULAR 0 UNDEF")
        self.assertEqual(self.prefix(lines),
                         (20001, "\n".join(lines[:-1]) + "\n"))

    def test_no_complete_message(self):
        self.assertEqual(self.prefix([]), (None, ""))
        lines = [self.FIRST, "1796332798.259690 1 0 -1 REGULAR 0 UNDEF"]
        self.assertEqual(self.prefix(lines), (None, "\n".join(lines)))


class RawCopyTest(unittest.TestCase):
    """Watcher.sync_raw_copy(): the copy follows the raw log"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.raw = os.path.join(self.tmp.name, "raw")
        self.watcher = tlp.Watcher(self.raw, None, None, None,
                                   os.path.join(self.tmp.name, "work"))
        self.copy = self.watcher.path(tlp.RAW_COPY_NAME)

    def tearDown(self):
        self.tmp.cleanup()

    def sync(self, data):
        write(self.raw, data)
        self.watcher.sync_raw_copy(len(data))
        with open(self.copy, "rb") as f:
            self.assertEqual(f.read(), data)

    def test_follows_raw_log(self):
        log = bytes(range(256)) * 40
        self.sync(log[:5000])
        self.sync(log)
        # Cut back to a message boundary by a cycle
        os.truncate(self.copy, 3000)
        self.sync(log + b"more")

    def test_other_raw_log(self):
        self.sync(b"a" * 5000)
        self.sync(b"b" * 9000)
        self.sync(b"c" * 100)


class RunScriptTest(unittest.TestCase):
    """run_script(): the publish script contract"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.script = os.path.join(self.tmp.name, "publish")
        self.tar = os.path.join(self.tmp.name, "x.tar")
        write(self.tar, b"tar")

    def tearDown(self):
        self.tmp.cleanup()

    def run_script(self, body, timeout=10):
        make_script(self.script, body)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            result = tlp.run_script(self.script, self.tar, timeout)
        # The caller reports, run_script() prints nothing
        self.assertEqual(err.getvalue(), "")
        return result

    def test_ok(self):
        status, reply, messages = self.run_script(
            'test -f "$1" || exit 3\n'
            'echo progress\necho \'{"status": "ok", "path": "p/q"}\'\n')
        self.assertEqual(status, "ok")
        self.assertEqual(reply["path"], "p/q")
        self.assertEqual(messages, [])

    def test_stderr_relayed(self):
        status, _, messages = self.run_script(
            'echo "first line" >&2\necho >&2\necho "second line" >&2\n'
            'echo \'{"status": "ok", "path": "p"}\'\n')
        self.assertEqual(status, "ok")
        self.assertEqual(messages, ["first line", "second line"])

    def test_resend(self):
        status, reply, _ = self.run_script(
            'echo \'{"status": "resend"}\'\nexit 0\n')
        self.assertEqual(status, "resend")
        self.assertEqual(reply, {"status": "resend"})

    def test_failing(self):
        status, reply, messages = self.run_script(
            'echo "curl: (7) refused" >&2\n'
            'echo \'{"status": "ok", "path": "x"}\'\nexit 1\n')
        self.assertEqual(status, "error")
        self.assertIsNone(reply)
        self.assertEqual(messages, [
            "curl: (7) refused",
            "Publish script failed with exit status 1"])

    def test_no_reply(self):
        status, reply, messages = self.run_script('echo garbage\n')
        self.assertEqual((status, reply), ("error", None))
        self.assertEqual(messages, ["Publish script printed no server reply"])

    def test_hanging(self):
        pidfile = os.path.join(self.tmp.name, "pid")
        start = time.monotonic()
        status, _, messages = self.run_script(
            f'echo uploading >&2\nsleep 60 &\necho $! >{pidfile}\nwait\n',
            timeout=1)
        self.assertLess(time.monotonic() - start, 10)
        self.assertEqual(status, "error")
        self.assertEqual(messages, ["uploading",
                                    "Publish script timed out after 1 s"])
        with open(pidfile) as f:
            self.assertTrue(pid_gone(int(f.read())),
                            "child of the publish script survived")


class ReportTest(unittest.TestCase):
    """Watcher.report(): failures in a row are not reported every cycle"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.watcher = tlp.Watcher("raw", None, None, None,
                                   os.path.join(self.tmp.name, "work"))

    def tearDown(self):
        self.tmp.cleanup()

    def report(self, status, messages):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.watcher.report(status, messages)
        return err.getvalue().splitlines()

    def test_failures(self):
        self.assertEqual(self.report("ok", ["Published"]),
                         ["te_live_publish: Published"])
        self.assertEqual(self.report("error", ["stderr", "failed"]),
                         ["te_live_publish: stderr",
                          "te_live_publish: failed"])
        for _ in range(8):
            self.assertEqual(self.report("error", ["stderr", "failed"]), [])
        self.assertEqual(self.report("skipped", []), [])
        self.assertEqual(
            self.report("resend", ["Server asked for a full upload"]),
            ["te_live_publish: Live publishing still fails, 10 cycles in a "
             "row: Server asked for a full upload"])
        for _ in range(9):
            self.assertEqual(self.report("error", ["failed"]), [])
        self.assertEqual(len(self.report("error", ["failed"])), 1)
        self.assertEqual(self.report("ok", []), [
            "te_live_publish: Live publishing works again after 20 failed "
            "cycles"])
        self.assertEqual(self.report("ok", []), [])
        self.assertEqual(self.report("error", ["failed"]),
                         ["te_live_publish: failed"])
        self.assertEqual(self.report("ok", []), [
            "te_live_publish: Live publishing works again after 1 failed "
            "cycle"])


STUB = """\
d='{dir}'
n=$(ls "$d/tars" | wc -l)
cp "$1" "$d/tars/$(printf %03d $((n + 1))).tar"
if [ -f "$d/hang" ]; then
    echo $$ >"$d/pid.tmp" && mv "$d/pid.tmp" "$d/pid"
    exec sleep 60
fi
cat "$d/err" >&2
cat "$d/reply"
exit $(cat "$d/rc")
"""

OK_REPLY = '{"status": "ok", "path": "x"}'

CYCLE_RE = re.compile(
    r"te_live_publish: cycle seq=(?P<seq>\d+) raw=(?P<raw>\d+) "
    r"rebuild=(?P<rebuild>\d+\.\d\d) tar=(?P<tar>\d+) "
    r"files=(?P<files>\d+) upload=(?P<upload>\d+\.\d\d) "
    r"status=(?P<status>\w+)")


def cycle_lines(stderr):
    """Return the parsed cycle lines of the watcher stderr."""
    return [m.groupdict() for m in map(CYCLE_RE.fullmatch,
                                       stderr.splitlines()) if m]


def run_watcher(cmd, env=None):
    """Run the watcher, it must exit with 0 and print no traceback."""
    res = subprocess.run(cmd, env=env, capture_output=True, text=True,
                         timeout=120)
    assert res.returncode == 0, res
    assert "Traceback" not in res.stderr, res.stderr
    return res


class Rig:
    """A raw log growing next to an attachments directory, a metas
    file, a stub publish script keeping every tar it gets, and the
    watcher run on all of that."""

    def __init__(self, root, raw_data=b"", env=None):
        self.raw_data = raw_data
        self.env = env
        self.raw = os.path.join(root, "run", "tmp_raw_log")
        self.attachments = os.path.join(root, "run", "attachments")
        self.meta = os.path.join(root, "meta.json")
        self.work = os.path.join(root, "work")
        self.stub_dir = os.path.join(root, "stub")
        self.stub = os.path.join(self.stub_dir, "publish")
        os.makedirs(os.path.join(self.stub_dir, "tars"))
        os.makedirs(os.path.dirname(self.raw))
        make_script(self.stub, STUB.format(dir=self.stub_dir))
        write(self.meta, json.dumps(
            {"version": 2, "metas": {"RUN_STATUS": {"value": "RUNNING"}}}))
        self.reply(OK_REPLY)

    def reply(self, text, rc=0, err=""):
        """Set what the stub prints on stdout and stderr and its exit
        status."""
        write(os.path.join(self.stub_dir, "reply"), text + "\n")
        write(os.path.join(self.stub_dir, "rc"), f"{rc}\n")
        write(os.path.join(self.stub_dir, "err"), err)

    def grow(self, size):
        """Append to the raw log up to size bytes of the full log."""
        mode = "ab" if os.path.exists(self.raw) else "wb"
        with open(self.raw, mode) as f:
            f.write(self.raw_data[f.tell():size])

    def args(self, *extra):
        """Return the watcher command line."""
        return [sys.executable, SCRIPT, f"--raw-log={self.raw}",
                f"--meta={self.meta}", f"--script={self.stub}",
                f"--work-dir={self.work}", *extra]

    def once(self):
        """Run the watcher for one cycle."""
        return subprocess.run(self.args("--once"), env=self.env,
                              capture_output=True, text=True, timeout=300)

    def start(self, *extra):
        """Start the watcher loop."""
        return subprocess.Popen(self.args("--interval=1", *extra),
                                env=self.env, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, text=True)

    def tars(self):
        d = os.path.join(self.stub_dir, "tars")
        return [os.path.join(d, n) for n in sorted(os.listdir(d))]


def wait_for(cond, timeout=60.0):
    """Wait until cond() is true."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if cond():
            return True
        time.sleep(0.1)
    return False


def read_tar(path):
    """Return (entry names, {file name: data}) of a tar, check that it
    is a GNU tar."""
    with open(path, "rb") as f:
        assert f.read(512)[257:265] == b"ustar  \0", "not a GNU tar"
    with tarfile.open(path) as tar:
        names = []
        data = {}
        for m in tar.getmembers():
            if m.isdir():
                names.append(m.name + "/")
            else:
                assert m.isfile(), f"{m.name} is not a regular file"
                names.append(m.name)
                data[m.name] = tar.extractfile(m).read()
    return names, data


class FakeToolsWatcher(tlp.Watcher):
    """A watcher with the rgt tools replaced: every byte of the raw log
    is a complete message, the fragments are its 100-byte pieces and
    bublik.json has no nodes."""

    def index(self):
        return os.path.getsize(self.path(tlp.RAW_COPY_NAME))

    def split(self):
        frag_dir = self.path(tlp.FRAG_DIR_NAME)
        shutil.rmtree(frag_dir, ignore_errors=True)
        os.mkdir(frag_dir)
        with open(self.path(tlp.RAW_COPY_NAME), "rb") as f:
            data = f.read()
        for i in range(0, len(data), 100):
            write(os.path.join(frag_dir, f"frag{i // 100}"),
                  data[i:i + 100])

    def make_bublik_json(self):
        bublik = {"iters": []}
        write(self.path(tlp.BUBLIK_NAME), json.dumps(bublik))
        return bublik


BUSY_REPLY = ('{"status": "error", "message": "x.tar: run directory is '
              'busy", "retry": true}')


class ErrorReplyTest(unittest.TestCase):
    """Watcher.run_cycle(): what error replies do to the next tar and to
    the pause after the cycle."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.rig = Rig(self.tmp.name, bytes(range(256)) * 4)
        self.watcher = FakeToolsWatcher(self.rig.raw, self.rig.meta,
                                        self.rig.stub, self.rig.attachments,
                                        self.rig.work)

    def tearDown(self):
        self.tmp.cleanup()

    def cycle(self, size, reply):
        """Grow the raw log, run a cycle with the given server reply,
        return the fragments in the tar, its seq and the stderr lines."""
        self.rig.grow(size)
        self.rig.reply(reply)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.watcher.run_cycle()
        names, data = read_tar(self.rig.tars()[-1])
        manifest = json.loads(data["live_manifest.json"])
        frags = sorted(n[len("live/"):] for n in names
                       if n.startswith("live/") and n != "live/")
        return frags, manifest["seq"], err.getvalue().splitlines()

    def pause(self):
        """Pause after the last cycle with a 5 s interval."""
        return tlp.next_interval(5, 0, self.watcher.errors)

    def test_busy_keeps_acked_manifest(self):
        frags, _, _ = self.cycle(300, OK_REPLY)
        self.assertEqual(frags, ["frag0", "frag1", "frag2"])
        self.assertEqual(self.pause(), 5)

        frags, seq, err = self.cycle(500, BUSY_REPLY)
        self.assertEqual(frags, ["frag3", "frag4"])
        self.assertIn("te_live_publish: Server is busy: x.tar: run "
                      "directory is busy", err)
        self.assertIsNotNone(self.watcher.acked)
        self.assertEqual(self.pause(), 10)

        # Still a delta against the manifest of the first tar
        frags, seq2, _ = self.cycle(600, BUSY_REPLY)
        self.assertEqual(frags, ["frag3", "frag4", "frag5"])
        self.assertGreater(seq2, seq)
        self.assertEqual(self.pause(), 20)

        frags, _, err = self.cycle(700, OK_REPLY)
        self.assertEqual(frags, ["frag3", "frag4", "frag5", "frag6"])
        self.assertIn("te_live_publish: Live publishing works again after "
                      "2 failed cycles", err)
        self.assertEqual(self.pause(), 5)

    def test_error_gives_full_upload_and_backoff(self):
        self.cycle(300, OK_REPLY)
        pauses = []
        for size in (400, 500, 600):
            frags, _, _ = self.cycle(
                size, '{"status": "error", "message": "bad tar"}')
            pauses.append(self.pause())
        self.assertEqual(pauses, [10, 20, 40])
        self.assertIsNone(self.watcher.acked)
        # The error state is kept for the next --once run
        self.assertEqual(tlp.Watcher(self.rig.raw, None, None, None,
                                     self.rig.work).errors, 3)

        frags, _, _ = self.cycle(700, OK_REPLY)
        self.assertEqual(frags, [f"frag{i}" for i in range(7)])
        self.assertEqual(self.pause(), 5)

    def test_failed_script_backs_off(self):
        self.cycle(300, OK_REPLY)
        self.rig.grow(400)
        self.rig.reply("", rc=7, err="curl: (7) refused\n")
        with contextlib.redirect_stderr(io.StringIO()):
            self.watcher.run_cycle()
        self.assertEqual(self.pause(), 10)
        self.assertIsNone(self.watcher.acked)

    def test_resend_ends_backoff(self):
        self.cycle(300, OK_REPLY)
        self.cycle(400, '{"status": "error", "message": "x"}')
        self.assertEqual(self.pause(), 10)
        self.cycle(500, '{"status": "resend"}')
        self.assertEqual(self.pause(), 5)
        frags, _, _ = self.cycle(600, OK_REPLY)
        self.assertEqual(frags, [f"frag{i}" for i in range(6)])

    def test_busy_without_retry_true_is_an_error(self):
        self.cycle(300, OK_REPLY)
        self.cycle(400, '{"status": "error", "message": "x", '
                        '"retry": "yes"}')
        self.assertIsNone(self.watcher.acked)


@unittest.skipUnless(BIN and RAW, "TE_LIVE_TEST_BIN and TE_LIVE_TEST_RAW "
                     "are not set")
class CycleTest(unittest.TestCase):
    """Watcher cycles with the real rgt tools on a growing raw log."""

    @classmethod
    def setUpClass(cls):
        cls.tmp_class = tempfile.TemporaryDirectory()
        tools = os.path.join(cls.tmp_class.name, "tools")
        os.makedirs(tools)
        # rgt-bublik-json of the source tree, the installed one may be
        # older; all other tools from the built TE.
        os.symlink(os.path.join(TE_SRC, "tools", "rgt", "rgt-bublik-json"),
                   os.path.join(tools, "rgt-bublik-json"))
        lib = os.path.join(os.path.dirname(os.path.abspath(BIN)), "lib")
        cls.env = dict(os.environ)
        cls.env["PATH"] = os.pathsep.join([tools, BIN, os.environ["PATH"]])
        cls.env["LD_LIBRARY_PATH"] = os.pathsep.join(
            p for p in (lib, os.environ.get("LD_LIBRARY_PATH")) if p)

        with open(RAW, "rb") as f:
            cls.raw_data = f.read()
        index = os.path.join(cls.tmp_class.name, "index")
        subprocess.run([os.path.join(BIN, "rgt-conv"), "--mode=index", RAW,
                        index], env=cls.env, check=True)
        with open(index) as f:
            cls.offsets = sorted(int(line.split()[1]) for line in f)

    @classmethod
    def tearDownClass(cls):
        cls.tmp_class.cleanup()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.rig = Rig(self.tmp.name, self.raw_data, self.env)
        # Attachments for every node of a small run, the watcher must
        # publish those of finished nodes only.
        self.attached = set(range(100))
        for n in self.attached:
            write(os.path.join(self.rig.attachments, f"node_id{n}",
                               "out.txt"), f"node {n}\n")

    def tearDown(self):
        self.tmp.cleanup()

    def cut(self, percent):
        """Size of a raw log part that ends in the middle of a message."""
        size = len(self.raw_data) * percent // 100
        while size in self.offsets:
            size += 1
        return size

    def once_ok(self, status="ok"):
        """Run one cycle, check that every stderr line is prefixed and
        that it ends with one cycle line with the given status. Return
        the stderr and the parsed cycle line."""
        res = self.rig.once()
        self.assertEqual(res.returncode, 0, res.stderr)
        for line in res.stderr.splitlines():
            self.assertTrue(line.startswith("te_live_publish: "), line)
        cycles = cycle_lines(res.stderr)
        self.assertEqual(len(cycles), 1, res.stderr)
        self.assertTrue(CYCLE_RE.fullmatch(res.stderr.splitlines()[-1]))
        self.assertEqual(cycles[0]["status"], status, res.stderr)
        return res.stderr, cycles[0]

    def check_tar(self, path, prev_manifest):
        """Check a live tar against the previous manifest (None if the
        tar must be a full one), return its manifest and file contents."""
        names, data = read_tar(path)
        for name in ("meta_data.json", "bublik.json", "live_manifest.json"):
            self.assertIn(name, data)
        with open(self.rig.meta, "rb") as f:
            self.assertEqual(data["meta_data.json"], f.read())
        manifest = json.loads(data["live_manifest.json"])
        bublik = json.loads(data["bublik.json"])
        self.assertEqual(manifest["version"], 1)

        live = {n[len("live/"):] for n in data if n.startswith("live/")}
        att = {n[len("attachments/"):] for n in data
               if n.startswith("attachments/")}
        # Nothing else, and a directory entry for each directory used
        dirs = {"live/"} if live else set()
        if att:
            dirs.add("attachments/")
            dirs.update(f"attachments/{n.split('/')[0]}/" for n in att)
        self.assertEqual(
            sorted(names),
            sorted(["meta_data.json", "bublik.json", "live_manifest.json"]
                   + ["live/" + n for n in live]
                   + ["attachments/" + n for n in att] + list(dirs)))

        def changed(section):
            old = {} if prev_manifest is None else prev_manifest[section]
            return {n for n, e in manifest[section].items()
                    if old.get(n) != e}

        self.assertEqual(live, changed("files"))
        self.assertEqual(att, changed("attachments"))
        for n in live:
            self.assertEqual(entry(data["live/" + n]), manifest["files"][n])
        for n in att:
            self.assertEqual(entry(data["attachments/" + n]),
                             manifest["attachments"][n])

        done = tlp.done_node_ids(bublik)
        self.assertEqual(set(manifest["attachments"]),
                         {f"node_id{n}/out.txt" for n in done & self.attached})
        return manifest, data

    def unpack(self, dest, data, manifest):
        """Unpack a live tar over the earlier ones, nothing removed, and
        check that the result is exactly what the manifest describes."""
        for name, content in data.items():
            if name.startswith("live/") or name.startswith("attachments/"):
                write(os.path.join(dest, name), content)
        for section, sub in (("files", "live"),
                             ("attachments", "attachments")):
            top = os.path.join(dest, sub)
            have = {}
            for d, _, files in os.walk(top):
                for f in files:
                    path = os.path.join(d, f)
                    with open(path, "rb") as fp:
                        have[os.path.relpath(path, top)] = entry(fp.read())
            self.assertEqual(have, manifest[section])

    def check_prefix(self, live_dir, raw_size, bublik_data):
        """The fragments must give back the raw log up to a message
        boundary, never the part of a message being written, and
        bublik.json must come from the same part."""
        rec = os.path.join(self.tmp.name, "recovered")
        subprocess.run([os.path.join(BIN, "rgt-log-recover"),
                        f"--split-log={live_dir}", f"--output={rec}"],
                       env=self.env, check=True)
        with open(rec, "rb") as f:
            recovered = f.read()
        self.assertGreater(len(recovered), 1)
        self.assertLessEqual(len(recovered), raw_size)
        self.assertIn(len(recovered), self.offsets)
        self.assertEqual(recovered, self.raw_data[:len(recovered)])

        mi_log = os.path.join(self.tmp.name, "mi")
        bublik = os.path.join(self.tmp.name, "bublik.json")
        subprocess.run(["rgt-proc-raw-log", "--no-sniff-log", "--mi-ts",
                        f"--raw-log={rec}", f"--mi={mi_log}"],
                       env=self.env, check=True, capture_output=True)
        subprocess.run(["rgt-bublik-json", "-m", mi_log, "-o", bublik],
                       env=self.env, check=True)
        with open(bublik, "rb") as f:
            self.assertEqual(json.loads(bublik_data), json.load(f))

    def test_growing_log(self):
        rig = self.rig
        dest = os.path.join(self.tmp.name, "server")
        sizes = [self.cut(35), self.cut(70), len(self.raw_data)]
        self.assertNotIn(sizes[0], self.offsets)

        prev = None
        seqs = []
        for i, size in enumerate(sizes):
            rig.grow(size)
            _, cycle = self.once_ok()
            tars = rig.tars()
            self.assertEqual(len(tars), i + 1)
            manifest, data = self.check_tar(tars[-1], prev)
            seqs.append(manifest["seq"])
            self.assertEqual(int(cycle["seq"]), manifest["seq"])
            self.assertEqual(int(cycle["raw"]), size)
            self.assertEqual(int(cycle["tar"]), os.path.getsize(tars[-1]))
            self.assertEqual(int(cycle["files"]),
                             sum(1 for n in data if n.startswith("live/")
                                 or n.startswith("attachments/")))
            self.unpack(dest, data, manifest)
            self.check_prefix(os.path.join(dest, "live"), size,
                              data["bublik.json"])
            prev = manifest
        self.assertEqual(seqs, sorted(set(seqs)))
        self.assertTrue(prev["attachments"])

        # The raw log stops growing: one more tar, nothing changed in it
        # (the server may have skipped the import of the last one)...
        _, cycle = self.once_ok()
        self.assertEqual(len(rig.tars()), 4)
        manifest, data = self.check_tar(rig.tars()[-1], prev)
        self.assertEqual((manifest["files"], manifest["attachments"]),
                         (prev["files"], prev["attachments"]))
        self.assertEqual(int(cycle["files"]), 0)
        self.unpack(dest, data, manifest)
        # ... then nothing until it grows
        for _ in range(2):
            _, cycle = self.once_ok("skipped")
            self.assertEqual(cycle["tar"], "0")
        self.assertEqual(len(rig.tars()), 4)

    def test_resend_gives_full_upload(self):
        rig = self.rig
        rig.grow(self.cut(35))
        self.once_ok()
        first, _ = self.check_tar(rig.tars()[-1], None)
        rig.grow(self.cut(70))
        rig.reply('{"status": "resend"}')
        err, _ = self.once_ok("resend")
        self.assertIn("full upload", err)
        resent, _ = self.check_tar(rig.tars()[-1], first)
        rig.grow(len(self.raw_data))
        rig.reply(OK_REPLY)
        self.once_ok()
        manifest, _ = self.check_tar(rig.tars()[-1], None)
        self.assertGreater(manifest["seq"], resent["seq"])
        self.assertEqual(len(rig.tars()), 3)

    def test_failed_script_gives_full_upload(self):
        rig = self.rig
        rig.grow(self.cut(35))
        self.once_ok()
        self.check_tar(rig.tars()[-1], None)
        rig.grow(self.cut(70))
        rig.reply("", rc=1, err="curl: (7) refused\n")
        err, _ = self.once_ok("error")
        self.assertIn("te_live_publish: curl: (7) refused\n"
                      "te_live_publish: Publish script failed", err)
        rig.reply(OK_REPLY)
        rig.grow(len(self.raw_data))
        err, _ = self.once_ok()
        self.assertIn("te_live_publish: Live publishing works again", err)
        self.assertEqual(len(rig.tars()), 3)
        self.check_tar(rig.tars()[-1], None)

    def test_no_complete_message(self):
        rig = self.rig
        # Version byte only, a half-written first message, the first
        # message complete and the second one half-written
        for size in (1, 100, self.offsets[2] + 11):
            rig.grow(size)
            self.once_ok("skipped")
            self.assertEqual(rig.tars(), [])
        rig.grow(self.offsets[3] + 1)
        self.once_ok()
        self.assertEqual(len(rig.tars()), 1)

    def test_restart_gives_full_upload(self):
        rig = self.rig
        rig.grow(self.cut(70))
        self.once_ok()
        rig.grow(len(self.raw_data))
        proc = rig.start()
        try:
            self.assertTrue(wait_for(lambda: len(rig.tars()) == 2))
        finally:
            proc.send_signal(signal.SIGTERM)
            _, err = proc.communicate(timeout=60)
        self.assertEqual(proc.returncode, 0, err)
        self.assertFalse(os.path.exists(rig.work))
        self.check_tar(rig.tars()[1], None)

    def test_sigterm_while_publishing(self):
        rig = self.rig
        rig.grow(self.cut(35))
        write(os.path.join(rig.stub_dir, "hang"), "")
        proc = rig.start()
        pidfile = os.path.join(rig.stub_dir, "pid")
        try:
            self.assertTrue(wait_for(lambda: os.path.exists(pidfile)))
        finally:
            start = time.monotonic()
            proc.send_signal(signal.SIGTERM)
            _, err = proc.communicate(timeout=60)
        self.assertLess(time.monotonic() - start, 10)
        self.assertEqual(proc.returncode, 0, err)
        self.assertFalse(os.path.exists(rig.work))
        with open(pidfile) as f:
            self.assertTrue(pid_gone(int(f.read())),
                            "publish script survived")


class NoRawLogTest(unittest.TestCase):
    """Nothing to publish: the watcher is quiet and calls no script."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.rig = Rig(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_missing(self):
        res = run_watcher(self.rig.args("--once"))
        self.assertIn("te_live_publish: Raw log", res.stderr)
        self.assertIn("not found", res.stderr)
        self.assertEqual(cycle_lines(res.stderr)[0]["status"], "skipped")
        self.assertEqual(self.rig.tars(), [])

    def test_empty(self):
        self.rig.grow(0)
        res = run_watcher(self.rig.args("--once"))
        self.assertEqual(res.stderr,
                         "te_live_publish: cycle seq=0 raw=0 rebuild=0.00 "
                         "tar=0 files=0 upload=0.00 status=skipped\n")
        self.assertEqual(self.rig.tars(), [])

    def test_default_work_dir_removed(self):
        env = dict(os.environ, TE_TMP=os.path.join(self.tmp.name, "tmp"))
        os.makedirs(env["TE_TMP"])
        run_watcher([sys.executable, SCRIPT, f"--raw-log={self.rig.raw}",
                     f"--meta={self.rig.meta}", f"--script={self.rig.stub}",
                     "--once"], env=env)
        self.assertEqual(os.listdir(env["TE_TMP"]), [])

    def start(self, *wrap):
        """Start the loop, wait until it has run its first cycle."""
        proc = subprocess.Popen([*wrap, *self.rig.args("--interval=1")],
                                stderr=subprocess.PIPE, text=True)
        self.assertIn("not found", proc.stderr.readline())
        return proc

    def stop(self, proc, sig=signal.SIGTERM):
        """Stop the loop with a signal, check that it exits well."""
        proc.send_signal(sig)
        _, err = proc.communicate(timeout=20)
        self.assertEqual(proc.returncode, 0, err)
        self.assertNotIn("Traceback", err)
        self.assertFalse(os.path.exists(self.rig.work))

    def test_sigint(self):
        self.stop(self.start(), signal.SIGINT)

    def test_ignored_sigint(self):
        proc = self.start("sh", "-c", 'trap "" INT; exec "$@"', "sh")
        proc.send_signal(signal.SIGINT)
        time.sleep(1.5)
        self.assertIsNone(proc.poll(), "the watcher ended on SIGINT")
        self.stop(proc)

    def test_parent_killed(self):
        # The parent starts the watcher, prints its pid and waits for it
        parent = subprocess.Popen(
            [sys.executable, "-c",
             "import subprocess, sys\n"
             "proc = subprocess.Popen(sys.argv[1:])\n"
             "print(proc.pid, flush=True)\n"
             "proc.wait()\n",
             *self.rig.args("--interval=60")],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        pid = None
        try:
            pid = int(parent.stdout.readline())
            # After the first cycle the loop pauses for a minute
            self.assertIn("not found", parent.stderr.readline())
            self.assertFalse(pid_gone(pid, 1.5),
                             "the watcher ended while its parent runs")
            parent.kill()
            parent.wait()
            self.assertTrue(pid_gone(pid, 15),
                            "the watcher outlived its parent")
            # The watcher has ended: its stderr is closed
            err = parent.stderr.read()
        finally:
            if parent.poll() is None:
                parent.kill()
                parent.wait()
            # Do not leave a watcher behind when the test fails
            if pid is not None and not pid_gone(pid, 0.2):
                with contextlib.suppress(ProcessLookupError):
                    os.kill(pid, signal.SIGKILL)
            parent.stdout.close()
            parent.stderr.close()
        self.assertIn("te_live_publish: The process that started live "
                      "publishing has ended", err)
        self.assertNotIn("Traceback", err)
        self.assertFalse(os.path.exists(self.rig.work))


class ExitStatusTest(unittest.TestCase):
    """Every way out is exit status 0 with a prefixed message."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.rig = Rig(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def run_args(self, *args):
        return run_watcher([sys.executable, SCRIPT,
                            f"--raw-log={self.rig.raw}",
                            f"--meta={self.rig.meta}",
                            f"--script={self.rig.stub}", *args]).stderr

    def test_work_dir_cannot_be_created(self):
        err = self.run_args(f"--work-dir={self.rig.meta}/work", "--once")
        self.assertTrue(err.startswith(
            "te_live_publish: Cannot create work directory"), err)

    @unittest.skipIf(os.geteuid() == 0, "root can write anywhere")
    def test_work_dir_not_writable(self):
        for i, mode in enumerate(("--once", "--interval=1")):
            work = os.path.join(self.tmp.name, f"ro{i}")
            os.makedirs(work, mode=0o500)
            err = self.run_args(f"--work-dir={work}", mode)
            self.assertTrue(err.startswith(
                "te_live_publish: Cannot use work directory"), err)

    def test_usage_errors(self):
        self.assertIn("te_live_publish: error:",
                      self.run_args("--interval=0"))
        self.assertIn("te_live_publish: error:",
                      run_watcher([sys.executable, SCRIPT, "--once"]).stderr)


if __name__ == "__main__":
    unittest.main()
