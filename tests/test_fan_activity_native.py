import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class FanActivityTest(unittest.TestCase):
    def test_confirmation_and_exhaust(self):
        compiler = shutil.which('clang++') or shutil.which('g++')
        if not compiler:
            self.skipTest('需要 C++ 编译器')
        with tempfile.TemporaryDirectory() as folder:
            executable = Path(folder) / 'fan'
            subprocess.run([compiler, '-std=c++17', '-I',
                            str(ROOT / 'tests/native_support'),
                            str(ROOT / 'tests/native_support/fan_activity_harness.cpp'),
                            '-o', str(executable)], check=True)
            subprocess.run([str(executable)], check=True)
