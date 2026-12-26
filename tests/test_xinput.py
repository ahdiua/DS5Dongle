"""Host regressions. Use --benchmark for the optional XInput latency simulation."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def build_and_run(test_source):
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        sources = ['xinput.cpp', 'xinput_descriptors.cpp', 'usb_in_pacer.cpp']
        for source in sources:
            shutil.copyfile(ROOT / 'src' / source, tmp / source)
        for header in ('tusb.h', 'device/usbd_pvt.h', 'pico/time.h',
                       'utils.h', 'config.h'):
            path = tmp / header
            path.parent.mkdir(exist_ok=True)
            path.write_text('#include "xinput_platform.h"\n', encoding='utf-8')
        include = [tmp, ROOT / 'tests', ROOT / 'src']
        sources.append(str(ROOT / 'tests' / test_source))
        exe = tmp / 'xinput_test.exe'
        compiler = shutil.which('g++') or shutil.which('clang++')
        if compiler:
            cmd = [compiler, '-std=c++20', '-Wall', '-Wextra', '-O2',
                   *[f'-I{path}' for path in include], *sources, '-o', str(exe)]
        elif shutil.which('cl'):
            cmd = ['cl', '/nologo', '/std:c++20', '/utf-8', '/W3', '/EHsc', '/O2',
                   *[f'/I{path}' for path in include], *sources, f'/Fe{exe}']
        else:
            raise unittest.SkipTest('no C++ compiler on PATH')
        subprocess.run(cmd, cwd=tmp, check=True)
        subprocess.run([str(exe)], cwd=tmp, check=True)


class XInputTests(unittest.TestCase):
    def test_driver(self):
        build_and_run('xinput_test.cpp')


if __name__ == '__main__':
    if sys.argv[1:] == ['--benchmark']:
        try:
            build_and_run('xinput_latency.cpp')
        except unittest.SkipTest as error:
            raise SystemExit(str(error)) from error
    else:
        unittest.main()
