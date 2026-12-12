"""The streaming packer the wall uses for website updates (shared/owner_pack.c)
must give exactly what tools/package_owned.py pack() gives.

    py runtime/firmware/tests/test_pack.py [image]

Default image: build-keep/freebirdwall.bin (the release build). Skips when it
is missing. Needs a desktop gcc.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIRMWARE = HERE.parent
SHARED = FIRMWARE.parent.parent / 'shared'
sys.path.insert(0, str(FIRMWARE / 'tools'))
import package_owned  # noqa: E402

fails = 0
checks = 0


def check(cond, what):
    global fails, checks
    checks += 1
    if not cond:
        fails += 1
        print('FAIL:', what)


def main():
    image_path = Path(sys.argv[1]) if len(sys.argv) > 1 else FIRMWARE / 'build-keep' / 'freebirdwall.bin'
    if not image_path.exists():
        print('SKIP: no image at %s' % image_path)
        return 0
    gcc = shutil.which('gcc')
    if not gcc:
        sys.exit('a desktop gcc is required')
    image = image_path.read_bytes()
    segments, _ = package_owned.verify_integrity(image)
    desc_at = package_owned.find_placeholder(image, segments)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        exe = tmp / ('pack_check' + ('.exe' if os.name == 'nt' else ''))
        subprocess.run([gcc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wconversion', '-Wno-sign-conversion',
                        '-I', str(SHARED), str(HERE / 'pack_check.c'), str(SHARED / 'owner_pack.c'),
                        str(SHARED / 'owner_sha256.c'), '-o', str(exe)], check=True)

        def run(img, key, at, chunk):
            src, out = tmp / 'in.bin', tmp / 'out.bin'
            src.write_bytes(img)
            r = subprocess.run([str(exe), str(src), key.hex(), str(at), str(chunk), str(out)],
                               capture_output=True, text=True, check=True)
            return json.loads(r.stdout), out.read_bytes()

        for key in (bytes(range(1, 33)), hashlib.sha256(b'another wall').digest(), b'\xff' * 32):
            want, _ = package_owned.pack(image, key)
            for chunk in (1, 7, 128, 1000, 4096, len(image)):
                if chunk == 1 and key != bytes(range(1, 33)):
                    continue   # slow; one key is enough
                res, got = run(image, key, desc_at, chunk)
                check(res['rc'] == 0, 'chunk %d: packs' % chunk)
                check(got == want, 'chunk %d: same bytes as package_owned.pack' % chunk)
                check(res['raw'] == hashlib.sha256(image).hexdigest(), 'chunk %d: SHA-256 as received' % chunk)
                check(res['packed'] == hashlib.sha256(want).hexdigest(), 'chunk %d: SHA-256 of the packed file' % chunk)
            package_owned.verify_integrity(want)

        key = bytes(range(1, 33))
        res, _ = run(image, key, desc_at + 1, 4096)
        check(res['rc'] == -2, 'refuses a descriptor offset that is off by one')
        packed, _ = package_owned.pack(image, key)
        res, _ = run(packed, key, desc_at, 4096)
        check(res['rc'] == -2, 'refuses an image that is already packaged')
        res, _ = run(image, b'\0' * 32, desc_at, 4096)
        check(res['rc'] == -1, 'refuses an all-zero key')
        res, _ = run(image, key, len(image) - 40, 4096)
        check(res['rc'] == -1, 'refuses a descriptor inside the checksum and hash')
    print('%s: %d pack checks, %d failed' % ('PASS' if not fails else 'FAIL', checks, fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
