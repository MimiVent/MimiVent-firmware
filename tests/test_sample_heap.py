import contextlib
import io
import tempfile
import unittest

from scripts.sample_heap import sample


class HeapSampleTest(unittest.TestCase):
    def test_only_complete_memory_lines(self):
        with tempfile.NamedTemporaryFile() as source:
            line = b'[mem] free=16824 largest=7668 min=40 mqtt=1'
            source.write(b'private\n' + line + b' private\n' + line + b'\r\n' + line)
            source.flush()
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(sample(source.name, 1), 1)
            self.assertNotIn('private', output.getvalue())
            self.assertTrue(output.getvalue().endswith(line.decode() + '\n'))

    def test_events_are_opt_in_and_never_include_addresses(self):
        with tempfile.NamedTemporaryFile() as source:
            source.write(b'[mqtt] DISCONNECTED\n[mqtt] start attempt -> 1 (private:8883)\n'
                         b'[mqtt-tls] esp=0x8006 stack=0 verify=0x0 free=39592 largest=8692\n'
                         b'[mqtt] CONNECTED private\n[mqtt] reconnect backoff=2000 ms\n')
            source.flush()
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(sample(source.name, 1), 0)
                self.assertEqual(sample(source.name, 1, events=True), 3)
            self.assertNotIn('private', output.getvalue())

    def test_warmup_excludes_backlog_and_split_lines(self):
        from unittest.mock import patch
        event = b'[mqtt-tls] waiting for network time before verified TLS\n'
        chunks = [b'[mqtt] CONNECTED\npartial', b'[mqtt] CONNECTED\n' + event, b'']
        with tempfile.NamedTemporaryFile() as source, \
                patch('scripts.sample_heap.time.monotonic', side_effect=[0, 0, 1, 2, 3, 3]), \
                patch('scripts.sample_heap.os.read', side_effect=chunks), \
                contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(sample(source.name, 2, events=True, warmup=2), 1)
            self.assertTrue(output.getvalue().endswith(event.decode()))

    def test_transient_nonblocking_read(self):
        from unittest.mock import patch
        chunks = [BlockingIOError(), b'[mqtt] CONNECTED\n', b'']
        with tempfile.NamedTemporaryFile() as source, \
                patch('scripts.sample_heap.os.read', side_effect=chunks), \
                contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(sample(source.name, 1, events=True), 1)


class StrictRecordTest(unittest.TestCase):
    mem = b'[mem] free=21076 largest=7668 min=100 mqtt=1\n'

    def simulate(self, chunks, times):
        from types import SimpleNamespace
        from unittest.mock import patch
        from scripts.sample_heap import capture

        output = io.StringIO()
        args = SimpleNamespace(port="fake", seconds=180, events=True, warmup=0)
        clock = [0]
        def read(fd, size):
            clock[0] = next(times)
            chunk = next(chunks)
            if isinstance(chunk, Exception):
                raise chunk
            return chunk

        with patch('scripts.sample_heap.os.open', return_value=90), \
                patch('scripts.sample_heap.os.close'), \
                patch('scripts.sample_heap.os.read', side_effect=read), \
                patch('scripts.sample_heap.select.select', return_value=([90], [], [])), \
                patch('scripts.sample_heap.time.time', side_effect=lambda: clock[0]), \
                patch('scripts.sample_heap.time.monotonic', side_effect=lambda: clock[0]):
            rc = capture(args, output)
        return rc, output.getvalue()

    def test_complete_and_reject_private_lines(self):
        first = (b'ESP-ROM:esp32c3-private\n[mqtt] state fingerprint failed private\n'
                 b'[mqtt-time] synchronized source=nas accuracy=0ms rtt=43 ms\n' + self.mem)
        rc, log = self.simulate(iter([first, self.mem, self.mem, b'x']), iter([1, 61, 121, 180]))
        self.assertEqual(rc, 0)
        self.assertIn('reason=complete samples=3 gaps=0 rc=0', log)
        self.assertIn('ROM marker', log)
        self.assertIn('rtt=43 ms', log)
        self.assertNotIn('private', log)

    def test_command_timeout_is_exact_and_sanitized(self):
        event = b'[mqtt] command subscription timeout'
        chunks = [event + b' private\n' + event + b'\n' + self.mem, self.mem, self.mem, b'x']
        rc, log = self.simulate(iter(chunks), iter([1, 61, 121, 180]))
        self.assertEqual(rc, 0)
        self.assertEqual(log.count(event.decode()), 1)
        self.assertNotIn('private', log)

    def test_early_eof_is_not_success(self):
        rc, log = self.simulate(iter([self.mem, b'']), iter([1, 2]))
        self.assertNotEqual(rc, 0)
        self.assertIn('reason=eof samples=1', log)

    def test_events_do_not_mask_missing_samples(self):
        chunks = [self.mem, b'[mqtt] CONNECTED\n', self.mem, b'x']
        rc, log = self.simulate(iter(chunks), iter([2, 96, 125, 180]))
        self.assertNotEqual(rc, 0)
        self.assertEqual(log.count('GAP silence_s='), 1)
        self.assertIn('reason=gaps samples=2', log)

    def test_event_only_and_trailing_silence(self):
        for line, reason in [(b'[mqtt] CONNECTED\n', 'no_memory'), (self.mem, 'gaps')]:
            rc, log = self.simulate(iter([line, b'x']), iter([1, 180]))
            self.assertNotEqual(rc, 0)
            self.assertIn('reason=' + reason, log)

    def test_interrupted_and_io_error_are_sanitized(self):
        from scripts.sample_heap import CaptureInterrupted
        for error, reason in [(OSError(5, 'private'), 'io_5'),
                              (CaptureInterrupted('signal_15'), 'signal_15')]:
            rc, log = self.simulate(iter([self.mem, error]), iter([1, 4]))
            self.assertNotEqual(rc, 0)
            self.assertIn('END reason=' + reason, log)
            self.assertNotIn('private', log)

    def test_cli_exit_codes_and_no_overwrite(self):
        from pathlib import Path
        import subprocess
        import sys
        from scripts import sample_heap

        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'input'
            output = Path(directory) / 'log'
            source.write_bytes(self.mem)
            cmd = [sys.executable, '-B', sample_heap.__file__, '--port', str(source),
                   '--record', str(output), '--seconds', '5']
            first = subprocess.run(cmd, capture_output=True, timeout=10)
            self.assertEqual(first.returncode, 1)
            original = output.read_bytes()
            self.assertIn(b'END reason=eof samples=1', original)
            second = subprocess.run(cmd, capture_output=True, timeout=10)
            self.assertEqual(second.returncode, 2)
            self.assertEqual(output.read_bytes(), original)
