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
