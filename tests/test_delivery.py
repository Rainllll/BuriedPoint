"""Exercise an SDK shared library against SQLite and a loopback HTTP server."""

import ctypes as c
import json
import pathlib
import queue
import sqlite3
import sys
import tempfile
import threading
import time
import unittest
from contextlib import closing
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class Config(c.Structure):
    _fields_ = [(key, c.c_char_p) for key in
                "host port topic user_id app_version app_name custom_data".split()]
    _fields_ += [("upload_batch_size", c.c_uint32), ("upload_interval_ms", c.c_uint32)]


class Library:
    def __init__(self, path):
        dll = c.CDLL(str(pathlib.Path(path).resolve()))
        handle, text, number = c.c_void_p, c.c_char_p, c.c_uint32

        def bind(name, result, *args):
            fn = getattr(dll, "Buried_" + name)
            fn.restype, fn.argtypes = result, args
            return fn

        self.create = bind("Create", handle, text)
        self.start = bind("Start", c.c_int32, handle, c.POINTER(Config))
        self.report = bind("Report", c.c_int32, handle, text, text, number)
        self.configure = bind("SetUploadConfig", c.c_int32, handle, number, number)
        self.flush = bind("Flush", c.c_int32, handle)
        self.destroy = bind("Destroy", None, handle)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def handle(self):
        try:
            super().handle()
        except ConnectionError:
            # A client can cancel while this keep-alive connection is idle.
            self.close_connection = True

    def log_message(self, *args):
        pass

    def do_POST(self):
        raw = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.posts.put((self.path, self.headers["Content-Type"], raw, time.monotonic()))
        try:
            status, body = self.server.answers.get_nowait()
        except queue.Empty:
            status, body = 200, b'{"code":0}'
        try:
            if status is None:
                self.server.release.wait(15)
                self.close_connection = True
                return
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except ConnectionError:
            self.close_connection = True


class Delivery(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = pathlib.Path(self.tmp.name) / "本地队列"
        self.db = self.root / "buried" / "buried.db"
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.server.posts = queue.Queue()
        self.server.answers = queue.Queue()
        self.server.release = threading.Event()
        threading.Thread(target=self.server.serve_forever, args=(0.02,), daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.addCleanup(self.server.release.set)
        self.cfg = Config(b"http://127.0.0.1", str(self.server.server_port).encode(), b"events",
                          b"tester", b"1", b"test", b'{"source":"test"}', 10, 60000)
        self.client = None
        self.addCleanup(self.close)
        self.open(library)

    def open(self, sdk):
        self.sdk = sdk
        self.client = sdk.create(str(self.root).encode())
        self.assertTrue(self.client)
        self.assertEqual(sdk.start(self.client, c.byref(self.cfg)), 0)

    def close(self):
        if self.client:
            self.sdk.destroy(self.client)
            self.client = None

    def report(self, title, priority=1):
        self.assertEqual(self.sdk.report(self.client, title.encode(), b'{"value":1}', priority), 0)

    def upload(self, limit=10):
        self.assertEqual(self.sdk.flush(self.client), 0)
        self.assertEqual(self.sdk.configure(self.client, limit, 100), 0)

    def post(self, expected):
        path, content_type, raw, timestamp = self.server.posts.get(timeout=5)
        self.assertEqual(path, "/events")
        self.assertEqual(content_type, "application/json")
        events = [json.loads(text) for text in json.loads(raw)]
        self.assertEqual([event["title"] for event in events], expected)
        for event in events:
            self.assertEqual(event["data"], '{"value":1}')
            self.assertEqual(event["custom_data"], {"source": "test"})
            self.assertEqual(len(event["report_id"]), 32)
        return events, timestamp

    def query(self, sql):
        with closing(sqlite3.connect(self.db)) as db:
            return db.execute(sql).fetchall()

    def rows(self, expected):
        until = time.monotonic() + 3
        while True:
            count = self.query("SELECT count(*) FROM buried_data")[0][0]
            if count == expected or time.monotonic() >= until:
                self.assertEqual(count, expected)
                return
            time.sleep(0.01)

    def test_destroy_drains_without_flush_and_restart_preserves_order(self):
        self.report("low")
        self.report("一", 0xFFFFFFFF)
        self.report("二", 0xFFFFFFFF)
        self.close()
        self.rows(3)
        self.open(library)
        self.upload()
        events, _ = self.post(["一", "二", "low"])
        self.assertEqual(events[0]["priority"], 0xFFFFFFFF)
        self.rows(0)

    def test_retry_requeries_priority_and_waits_for_business_ack(self):
        self.server.answers.put((200, b'{"code":42}'))
        self.server.answers.put((503, b'{"code":0}'))
        self.report("first")
        self.upload(1)
        original, first = self.post(["first"])
        self.report("urgent", 20)
        self.assertEqual(self.sdk.flush(self.client), 0)
        self.rows(2)
        urgent, second = self.post(["urgent"])
        self.assertGreaterEqual(second - first, 0.85)
        self.rows(2)
        retry, third = self.post(["urgent"])
        self.assertGreaterEqual(third - second, 1.8)
        self.assertEqual(urgent, retry)
        repeated, _ = self.post(["first"])
        self.assertEqual(original, repeated)
        self.rows(0)

    def test_split_and_isolate_rejected_or_corrupt_rows(self):
        self.server.answers.put((413, b""))
        self.server.answers.put((422, b""))
        self.report("oversized", 10)
        self.report("valid")
        self.assertEqual(self.sdk.flush(self.client), 0)
        with closing(sqlite3.connect(self.db)) as db:
            db.execute("INSERT INTO buried_data(priority,timestamp,content) VALUES (99,0,x'00')")
            db.commit()
        self.upload()
        self.post(["oversized", "valid"])
        self.post(["oversized"])
        self.post(["valid"])
        self.rows(2)
        self.assertEqual(self.query("SELECT reason FROM buried_rejected ORDER BY event_id"),
                         [("HTTP 422",), ("invalid cache record",)])
        self.close()
        self.open(library)
        self.report("after restart")
        self.upload()
        self.post(["after restart"])
        self.rows(2)

    def test_slow_response_does_not_block_commit_or_close(self):
        self.server.answers.put((None, b""))
        self.report("pending")
        self.upload()
        self.post(["pending"])
        before = time.monotonic()
        self.report("later")
        self.assertEqual(self.sdk.flush(self.client), 0)
        self.rows(2)
        self.close()
        self.assertLess(time.monotonic() - before, 2)
        self.open(library)
        self.upload()
        self.post(["pending", "later"])
        self.rows(0)

    def test_malformed_or_oversized_response_cannot_ack(self):
        self.server.answers.put((200, b"not JSON"))
        self.server.answers.put((200, b'{"code":0}' + b" " * 65536))
        self.report("retry")
        self.upload()
        for _ in range(3):
            self.post(["retry"])
        self.rows(0)

    def test_bounded_writes_recover_after_backpressure(self):
        with closing(sqlite3.connect(self.db)) as db:
            db.execute("BEGIN IMMEDIATE")
            for count in range(4300):
                rc = self.sdk.report(self.client, b"burst", b"{}", 1)
                if rc:
                    break
            db.rollback()
        self.assertEqual(rc, 2)
        self.assertGreaterEqual(count, 4096)
        self.assertEqual(self.sdk.flush(self.client), 0)
        self.rows(count)
        self.report("accepted again")
        self.close()
        self.rows(count + 1)

    def test_commit_failure_reaches_flush_and_recovery(self):
        self.report("committed")
        self.assertEqual(self.sdk.flush(self.client), 0)
        with closing(sqlite3.connect(self.db)) as db:
            db.execute("CREATE TRIGGER fail_insert BEFORE INSERT ON buried_data "
                       "BEGIN SELECT RAISE(ABORT,'simulated write failure'); END")
            db.commit()
        self.report("cannot commit")
        self.assertEqual(self.sdk.flush(self.client), 2)
        self.close()
        self.rows(1)
        with closing(sqlite3.connect(self.db)) as db:
            db.execute("DROP TRIGGER fail_insert")
            db.commit()
        self.open(library)
        self.upload()
        self.post(["committed"])
        self.rows(0)

    def test_exclusive_queue_and_interoperability(self):
        other = alternate or library
        duplicate = other.create(str(self.root).encode())
        self.assertTrue(duplicate)
        try:
            self.assertEqual(other.start(duplicate, c.byref(self.cfg)), 2)
        finally:
            other.destroy(duplicate)
        self.report("previous")
        self.close()
        self.open(other)
        self.report("current")
        self.upload()
        events, _ = self.post(["previous", "current"])
        self.assertEqual(events[0]["device_id"], events[1]["device_id"])
        self.rows(0)


if __name__ == "__main__":
    library = Library(sys.argv.pop(1))
    alternate = Library(sys.argv.pop(1)) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else None
    unittest.main(verbosity=2)
