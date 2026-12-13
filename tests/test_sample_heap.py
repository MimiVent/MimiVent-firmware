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
