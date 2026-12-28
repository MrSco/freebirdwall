"""The live screens on a simulated panel: is each flight's logo there with its card?

    py runtime/firmware/tests/test_logo_ahead.py

Builds main/display.cpp and main/feed.c for the desktop (tests/display_stubs
stands in for the SDK and the panel library) with made-up logos. Needs a
desktop gcc and g++, ESP-IDF's cJSON, and ucontext (Linux).
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
FW = HERE.parent
DEPS = FW.parent / 'build' / 'deps'
PNGDEC = DEPS / 'pngdec' / 'src'
C = FW / 'components'
CJSON = Path(os.environ.get('IDF_PATH') or Path.home() / 'esp' / 'esp-idf-v4.4.7') / 'components' / 'json' / 'cJSON'
UINT = ['-Duint=unsigned'] if os.name == 'nt' else []   # PNGdec uses uint: glibc declares it, MinGW does not


def png(rgb, side):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))
    rows = (b'\0' + bytes(rgb) * side) * side
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', side, side, 8, 2, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b''))


def main():
    gcc, gxx = shutil.which('gcc'), shutil.which('g++')
    if not gcc or not gxx:
        sys.exit('a desktop gcc and g++ are required')
    includes = ['-I%s' % p for p in [HERE / 'display_stubs', FW / 'main', *sorted(C.glob('*/include')), PNGDEC, DEPS / 'qrcode' / 'src', CJSON,
                                     FW.parent / 'net', FW.parent / 'esp32']]
    defines = ['-D__LINUX__=1', *UINT, '-DPNG_MAX_BUFFERED_PIXELS=((128*4+1)*2)', '-DFW_LOGO_MAX_SIDE=32']
    sources = [*C.glob('fw_flight/*.c'), *C.glob('fw_screens/*.c'), *C.glob('fw_logo/*.c'), *C.glob('fw_text/*.c'),
               *C.glob('fw_clock/*.c'), *C.glob('fw_weather/*.c'), *C.glob('fw_feed/*.c'), *C.glob('fw_airports/*.c'),
               FW / 'main' / 'feed.c', CJSON / 'cJSON.c', C / 'fw_sync' / 'fw_sync.c', C / 'qrcode' / 'fw_qr.c',
               C / 'pngdec' / 'pngdec_unit.c', DEPS / 'qrcode' / 'src' / 'qrcode.c'] + [
               PNGDEC / n for n in ('adler32.c', 'crc32.c', 'infback.c', 'inffast.c', 'inflate.c', 'inftrees.c', 'zutil.c')]
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)

        def build(src):
            obj = tmp / (src.stem + '.o')
            cxx = src.suffix == '.cpp'
            r = subprocess.run([gxx if cxx else gcc, '-std=gnu++17' if cxx else '-std=gnu11', '-O1', '-w', '-c',
                                *defines, *includes, str(src), '-o', str(obj)], capture_output=True, text=True)
            if r.returncode:
                sys.exit('build failed: %s\n%s' % (src.name, r.stderr[-4000:]))
            return str(obj)
        with ThreadPoolExecutor(os.cpu_count() or 2) as pool:
            objs = list(pool.map(build, [HERE / 'test_logo_ahead.cpp', *sources]))
        exe = tmp / 'test_logo_ahead.exe'
        r = subprocess.run([gxx, *objs, '-o', str(exe), '-lm'], capture_output=True, text=True)
        if r.returncode:
            sys.exit('link failed:\n' + r.stderr[-4000:])
        logos = tmp / 'logos'
        logos.mkdir()
        for i in range(8):
            (logos / ('%c%c%c.png' % ((65 + i,) * 3))).write_bytes(png((40 + 25 * i, 255 - 30 * i, 128 * (i % 2)), 64))
        (logos / 'default.png').write_bytes(png((9, 9, 9), 64))
        sys.exit(subprocess.run([str(exe), str(logos)]).returncode)


if __name__ == '__main__':
    main()
