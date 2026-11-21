"""Small assert-based self-check for the newc writer."""
import importlib.util
import stat
from pathlib import Path

spec = importlib.util.spec_from_file_location("mkinitrd", Path(__file__).with_name("mkinitrd.py"))
mkinitrd = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mkinitrd)
archive = mkinitrd.newc_entry("init.elf", b"\x7fELF" + b"x" * 60, 1, stat.S_IFREG | 0o755)
header = archive[:110]
assert header[:6] == b"070701"
assert int(header[54:62], 16) == 64
assert int(header[94:102], 16) == len(b"init.elf\0")
assert archive[110:119] == b"init.elf\0"
payload = (110 + len(b"init.elf\0") + 3) & ~3
assert archive[payload:payload + 4] == b"\x7fELF"
