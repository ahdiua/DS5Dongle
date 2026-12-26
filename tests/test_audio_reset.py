"""Check the controller mic across USB sessions with the real elastic buffer."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

TEST = r'''
#include <array>
#include <cassert>
#include "elastic.h"

// 50 ms start threshold, 1 ms USB slices at 48 kHz.
static auto capture() {
    std::array<int16_t, 2400> input{};
    for (int i = 0; i < 2400; ++i) input[i] = 8 * i + 1;
    std::array<int16_t, 48 * 48> pcm{};
    mic_elastic_write(input.data(), 2399);
    assert(!mic_elastic_read(pcm.data(), 48));
    mic_elastic_write(input.data() + 2399, 1);
    for (int i = 0; i < 48; ++i) assert(mic_elastic_read(pcm.data() + i * 48, 48));
    assert(pcm.front() == input.front());
    return pcm;
}

int main() {
    const auto cold = capture();
    // Wrap the ring, run the clock correction and leave old audio queued.
    std::array<int16_t, 4800> old;
    old.fill(-12345);
    mic_elastic_write(old.data(), 4800);
    int16_t slice[48];
    for (int i = 0; i < 15; ++i) assert(mic_elastic_read(slice, 48));
    assert(slice[0] == -12345);
    mic_elastic_reset();
    assert(capture() == cold);
    mic_elastic_reset();
    assert(!mic_elastic_read(slice, 48));
}
'''


class AudioResetTests(unittest.TestCase):
    def test_mic_restarts_like_cold_boot(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            (tmp / 'pico.h').write_text('#define __not_in_flash_func(name) name\n')
            (tmp / 'test.cpp').write_text(TEST)
            exe = tmp / 'test.exe'
            subprocess.run(['g++', '-std=c++20', '-Wall', '-I', str(tmp), '-I', str(ROOT / 'src'),
                            str(ROOT / 'src/elastic.cpp'), str(tmp / 'test.cpp'), '-o', str(exe)],
                           check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    unittest.main()
