import unittest

from scripts.analyze_heap import analyze


MEM = '[mem] free=20000 largest=7000 min=100 mqtt=1'
START = '[capture] START seconds=180 warmup=2 pid=1'
END = '[capture] END reason=complete samples=3 gaps=0 rc=0'


def row(second, event):
    return f'2026-12-23T00:{second // 60:02d}:{second % 60:02d}+00:00 {event}\n'


class HeapAnalysisTest(unittest.TestCase):
    def setUp(self):
        self.lines = [row(0, START), row(3, MEM), row(63, MEM), row(123, MEM), row(182, END)]

    def test_coverage_is_not_availability(self):
        self.lines[2] = row(63, MEM.replace('mqtt=1', 'mqtt=0'))
        self.lines.insert(2, row(4, '[mqtt] DISCONNECTED'))
        self.lines.insert(3, row(20, '[mqtt] command subscription timeout'))
        result = analyze(self.lines, 180)
        self.assertTrue(result['complete'])
        self.assertEqual(result['offline'], 1)
        self.assertEqual(result['disconnects'], 1)
        self.assertEqual(result['subscription_timeouts'], 1)
        self.assertFalse(analyze(self.lines, 28800)['complete'])

    def test_incomplete_and_misleading_records(self):
        lines = self.lines
        for log in [lines[:-1], lines[1:], lines * 2, lines + [row(190, MEM)],
                    lines[:-1] + [row(182, END.replace('samples=3', 'samples=2'))],
                    lines[:-1] + [row(153, END)],
                    lines[:2] + [row(95, MEM)] + lines[3:],
                    lines[:3] + [row(80, MEM)] + lines[4:],
                    lines[:2] + [row(64, '[capture] GAP silence_s=91')] + lines[2:]]:
            self.assertFalse(analyze(log)['complete'])

    def test_eight_hours_simulated_and_missing_minute(self):
        def at(second, text):
            hour, within = divmod(second, 3600)
            return row(within, text).replace('T00:', f'T{hour:02d}:')

        log = [at(0, START.replace('seconds=180', 'seconds=28800'))]
        log.extend(at(3 + n * 60, MEM) for n in range(480))
        log.append(at(28802, END.replace('samples=3', 'samples=480')))
        result = analyze(log, 28800)
        self.assertTrue(result['complete'])
        self.assertEqual(result['samples'], 480)
        del log[240]
        log[-1] = log[-1].replace('480', '479')
        result = analyze(log, 28800)
        self.assertFalse(result['complete'])
        self.assertEqual(result['max_gap_s'], 120)

    def test_phase_filter_and_redaction(self):
        phase = '[mqtt-phase] start utc=1797984005 up_ms=5000 free=21000 largest=8100'
        self.lines.insert(2, row(5, phase))
        result = analyze(self.lines)
        self.assertTrue(result['complete'])
        self.assertEqual(result['phases']['start'], (21000, 8100))
        self.assertEqual(result['max_utc_delta_s'], 0)
        self.lines.insert(3, row(6, phase + ' private'))
        result = analyze(self.lines)
        self.assertFalse(result['complete'])
        self.assertNotIn('private', str(result))
