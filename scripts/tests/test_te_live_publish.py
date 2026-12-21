# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 OKTET Labs Ltd. All rights reserved.
"""Tests for scripts/te_live_publish.

The script talks to a small HTTP server that answers as Bublik and S3 do.
Needs only python3 and what the script itself needs. Run from the TE source
tree:
    python3 -m unittest scripts/tests/test_te_live_publish.py -v
"""

import contextlib
import gzip
import http.server
import json
import os
import shutil
import subprocess
import tempfile
import threading
import time
import unittest
from urllib.parse import parse_qs, urlsplit

SCRIPT = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "te_live_publish",
)
API = "/api/v2/importruns/live/"
TOKEN = "secret-token"
META = {"version": 1, "metas": [{"name": "CFG", "value": "cfg"}]}
LOG = b"".join(b"record %04d\n" % i for i in range(200))
WAIT = 30


class Bublik(http.server.ThreadingHTTPServer):
    """Bublik with one live run, and an S3 storage, on one port."""

    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server_address[1]}"
        self.lock = threading.Lock()
        self.enabled = True
        self.uploads = ["bublik"]
        self.chunk_max = 1 << 20
        # No answer at all, as when Bublik is down
        self.away = False
        # (status, how many times) answered to the next uploads
        self.refuse = None
        self.s3_status = 200
        # The run takes its log only through Bublik
        self.no_s3_for_run = False
        self.meta = None
        self.project = None
        self.log = b""
        self.aborted = False
        self.s3_objects = {}
        # How many chunks came each way
        self.through_bublik = 0
        self.through_s3 = 0
        self.s3_tokens = []
        threading.Thread(target=self.serve_forever, daemon=True).start()

    def handle_error(self, request, client_address):
        """Connections closed on purpose are not worth a report."""


class Handler(http.server.BaseHTTPRequestHandler):
    """The part of Bublik's live upload API the script uses."""

    def log_message(self, *args):
        pass

    def answer(self, status, **body):
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def handle_request(self):
        bublik = self.server
        data = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        if bublik.away:
            self.close_connection = True
            return
        url = urlsplit(self.path)
        args = {k: v[0] for k, v in parse_qs(url.query).items()}
        with bublik.lock:
            if url.path.startswith("/s3/"):
                self.s3(url.path, data)
            elif self.headers.get("Authorization") != f"Bearer {TOKEN}":
                self.answer(401, message="Not Authenticated")
            else:
                self.api(url.path[len(API):], args, data)

    do_GET = do_POST = do_PUT = handle_request

    def s3(self, path, data):
        bublik = self.server
        bublik.s3_tokens.append(self.headers.get("Authorization"))
        if bublik.s3_status == 200:
            bublik.s3_objects[path] = data
        self.answer(bublik.s3_status)

    def api(self, call, args, data):
        bublik = self.server
        offset = int(args.get("offset", 0))
        if call == "" and self.command == "GET":
            self.answer(200, enabled=bublik.enabled, interval=1,
                        chunk_max=bublik.chunk_max, uploads=bublik.uploads)
        elif call == "":
            try:
                body = json.loads(data)
            except ValueError:
                self.answer(400, message="not JSON")
                return
            bublik.meta = body["meta_data"]
            bublik.project = body.get("project")
            self.answer(200, key="key-1", offset=len(bublik.log),
                        run_path="ts/cfg")
        elif call == "key-1/abort/":
            bublik.aborted = True
            self.answer(200)
        elif bublik.refuse:
            status, times = bublik.refuse
            bublik.refuse = (status, times - 1) if times > 1 else None
            self.answer(status, message="refused")
        elif offset != len(bublik.log):
            self.answer(409, offset=len(bublik.log))
        elif call == "key-1/upload-url/":
            if bublik.no_s3_for_run:
                self.answer(422, message="kept locally")
            else:
                self.answer(
                    200, url=f"{bublik.url}/s3/{offset}?sign=a%2Fb&x=1")
        elif call == "key-1/commit/":
            data = bublik.s3_objects[f"/s3/{offset}"]
            assert len(data) == int(args["stored"])
            bublik.through_s3 += 1
            self.take(gzip.decompress(data))
        else:
            assert len(data) <= bublik.chunk_max
            bublik.through_bublik += 1
            self.take(gzip.decompress(data))

    def take(self, data):
        self.server.log += data
        self.answer(200, offset=len(self.server.log))


class LivePublishTest(unittest.TestCase):
    def setUp(self):
        self.bublik = Bublik()
        self.addCleanup(self.bublik.server_close)
        self.addCleanup(self.bublik.shutdown)
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.raw = os.path.join(self.dir, "tmp_raw_log")
        self.token = self.write("token", TOKEN + "\n")
        self.meta = self.write("meta_data.json", json.dumps(META))

    def write(self, name, data):
        path = os.path.join(self.dir, name)
        with open(path, "wb" if isinstance(data, bytes) else "w") as file:
            file.write(data)
        return path

    def run_script(self, *options):
        process = subprocess.Popen(
            [SCRIPT, f"--url={self.bublik.url}", f"--token-file={self.token}",
             f"--log={self.raw}", f"--meta={self.meta}", *options],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            env={**os.environ, "TMPDIR": self.dir, "no_proxy": "*"},
        )
        self.addCleanup(self.kill, process)
        return process

    @staticmethod
    def kill(process):
        with contextlib.suppress(OSError):
            process.kill()
        process.communicate()

    def finish(self, process, status=0):
        """Wait for the script to end; return what it said."""
        _out, err = process.communicate(timeout=WAIT)
        self.assertEqual(process.returncode, status, err)
        return err

    def stop(self, process):
        process.terminate()
        return self.finish(process)

    def start_run(self):
        """Start a process that stands for the test run."""
        process = subprocess.Popen(["sleep", str(WAIT)])
        self.addCleanup(process.wait)
        self.addCleanup(process.kill)
        return process

    def wait_for(self, condition):
        deadline = time.monotonic() + WAIT
        while not condition():
            if time.monotonic() > deadline:
                self.fail("timed out")
            time.sleep(0.05)

    def wait_for_log(self, log=LOG):
        self.wait_for(lambda: len(self.bublik.log) >= len(log))
        self.assertEqual(self.bublik.log, log)

    def leftovers(self):
        return [n for n in os.listdir(self.dir) if n.startswith("te_live")]

    def test_publishes_the_log_as_it_grows(self):
        self.write("tmp_raw_log", LOG[:500])
        run = self.start_run()
        script = self.run_script(f"--pid={run.pid}", "--project=my \"ts\"")
        self.wait_for_log(LOG[:500])
        self.write("tmp_raw_log", LOG)
        run.kill()
        run.wait()
        err = self.finish(script)
        self.assertEqual(self.bublik.log, LOG)
        self.assertEqual(self.bublik.meta, META)
        self.assertEqual(self.bublik.project, "my \"ts\"")
        self.assertIn(f"published {len(LOG)} bytes", err)
        self.assertEqual(self.leftovers(), [])

    def test_sends_what_is_left_when_stopped(self):
        self.write("tmp_raw_log", LOG[:500])
        script = self.run_script("--interval=20")
        self.wait_for_log(LOG[:500])
        self.write("tmp_raw_log", LOG)
        self.stop(script)
        self.assertEqual(self.bublik.log, LOG)

    def test_goes_on_from_where_bublik_is(self):
        self.bublik.log = LOG[:300]
        self.write("tmp_raw_log", LOG[:500])
        script = self.run_script()
        self.wait_for_log(LOG[:500])
        # Another publisher of the same run got further
        self.bublik.log = LOG[:900]
        self.write("tmp_raw_log", LOG)
        self.wait_for_log()
        self.assertIn("resuming from byte 900", self.stop(script))

    def test_sends_a_long_log_in_chunks(self):
        self.bublik.chunk_max = 512
        self.write("tmp_raw_log", LOG)
        script = self.run_script()
        self.wait_for_log()
        self.stop(script)
        self.assertGreater(self.bublik.through_bublik, 3)

    def test_waits_for_whole_metadata(self):
        self.write("meta_data.json", "{\"version\": 1, ")
        self.write("tmp_raw_log", LOG)
        script = self.run_script()
        time.sleep(1.5)
        self.write("meta_data.json", json.dumps(META))
        self.wait_for_log()
        self.assertIn("does not take the run (400)", self.stop(script))

    def test_gives_up_quietly_at_the_size_limit(self):
        self.bublik.refuse = (413, 1)
        self.write("tmp_raw_log", LOG)
        err = self.finish(self.run_script())
        self.assertIn("takes no more of this run (413): refused", err)

    def test_tries_again_when_bublik_is_busy_or_full(self):
        for status, message in (
            (429, "upload failed (429)"),
            (503, "upload failed (503)"),
            (507, "no room for the upload (507)"),
        ):
            with self.subTest(status=status):
                self.bublik.log = b""
                self.bublik.refuse = (status, 1)
                self.write("tmp_raw_log", LOG)
                script = self.run_script()
                self.wait_for_log()
                self.assertIn(message, self.stop(script))

    def test_waits_for_bublik_when_the_run_starts(self):
        self.bublik.away = True
        self.write("tmp_raw_log", LOG)
        script = self.run_script("--interval=1")
        time.sleep(2.5)
        self.assertIsNone(script.poll())
        self.bublik.away = False
        self.wait_for_log()
        err = self.stop(script)
        self.assertEqual(err.count("until Bublik answers"), 1, err)
        self.assertEqual(err.count("Bublik answers again"), 1, err)

    def lose_bublik_at_the_end(self, *options):
        self.write("tmp_raw_log", LOG[:500])
        script = self.run_script("--interval=1", "--stop-grace=1", *options)
        self.wait_for_log(LOG[:500])
        self.bublik.away = True
        self.write("tmp_raw_log", LOG)
        script.terminate()
        # Whoever stops the script does not wait for Bublik
        script.wait(timeout=WAIT)
        self.assertEqual(script.returncode, 0)
        os.remove(self.raw)
        return script

    def test_sends_the_rest_in_the_background(self):
        script = self.lose_bublik_at_the_end()
        self.bublik.away = False
        self.wait_for_log()
        err = self.finish(script)
        self.assertIn(f"ended with {len(LOG) - 500} bytes unsent", err)
        self.assertIn(f"published {len(LOG)} bytes, after the run", err)
        self.assertEqual(self.leftovers(), [])

    def test_gives_up_on_the_rest_after_a_while(self):
        err = self.finish(self.lose_bublik_at_the_end("--end-wait=2"))
        self.assertIn(f"giving up with {len(LOG) - 500} bytes unsent", err)
        self.assertEqual(self.bublik.log, LOG[:500])
        self.assertEqual(self.leftovers(), [])

    def test_abort(self):
        self.finish(self.run_script("--abort"))
        self.assertTrue(self.bublik.aborted)

    def test_check(self):
        err = self.finish(self.run_script("--check"))
        self.assertIn("chunks would go through Bublik", err)

    def test_never_fails_but_for_the_check(self):
        bad_token = f"--token-file={self.write('bad', 'other')}"
        self.write("tmp_raw_log", LOG)
        for options, enabled, message in (
            ([], False, "live logs are off"),
            ([bad_token], True, "refuses this token"),
            (["--upload=ftp"], True, "--upload takes auto, bublik or s3"),
            (["--upload=s3"], True, "takes no uploads straight to S3"),
            (["--s3-min=1M"], True, "--s3-min takes a number of bytes"),
        ):
            with self.subTest(options=options, enabled=enabled):
                self.bublik.enabled = enabled
                err = self.finish(self.run_script(*options))
                self.assertIn(message, err)
                err = self.finish(self.run_script("--check", *options), 1)
                self.assertIn(message, err)
        self.assertEqual(self.bublik.log, b"")

    def publish_with_s3(self, *options):
        self.bublik.uploads = ["bublik", "s3"]
        self.write("tmp_raw_log", LOG)
        script = self.run_script(*options)
        self.wait_for_log()
        return self.stop(script)

    def test_straight_to_s3(self):
        self.publish_with_s3("--s3-min=0")
        self.assertEqual(self.bublik.through_bublik, 0)
        self.assertGreater(self.bublik.through_s3, 0)
        # The token is for Bublik only
        self.assertEqual(set(self.bublik.s3_tokens), {None})

    def test_small_chunks_go_through_bublik(self):
        self.publish_with_s3()
        self.assertEqual(self.bublik.through_s3, 0)

    def test_turns_to_bublik_when_s3_refuses(self):
        self.bublik.s3_status = 403
        err = self.publish_with_s3("--s3-min=0")
        self.assertIn("S3 refuses the chunk (403)", err)
        self.assertIn("sending through Bublik from now on", err)
        self.assertEqual(self.bublik.through_s3, 0)

    def test_turns_to_bublik_for_a_run_kept_on_its_disk(self):
        self.bublik.no_s3_for_run = True
        err = self.publish_with_s3("--s3-min=0")
        self.assertIn("takes this run's log only through itself", err)

    def test_gives_up_when_told_to_use_s3_and_s3_refuses(self):
        self.bublik.uploads = ["bublik", "s3"]
        self.bublik.s3_status = 403
        self.write("tmp_raw_log", LOG)
        err = self.finish(self.run_script("--upload=s3"))
        self.assertIn("S3 refuses the chunk (403)", err)
        self.assertEqual(self.bublik.log, b"")


if __name__ == "__main__":
    unittest.main()
