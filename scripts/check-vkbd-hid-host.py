#!/usr/bin/env python3
"""Exercise ShengVkbdDevice.cpp inject protocol, descriptor, 6KRO reports and watchdog on the host."""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'vkbd-host'
    sanitize = ['-g', '-O1', '-fsanitize=address,undefined']
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', *sanitize,
                    '-I', str(PACKAGE / 'tests/vkbd-hid'),
                    '-I', str(PACKAGE / 'tests/keyboard-hid'),
                    str(PACKAGE / 'tests/vkbd_host.cpp'), '-o', str(exe)],
                   check=True)
    subprocess.run([str(exe)], check=True)
