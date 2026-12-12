"""Website updates: what installer/tools/release_update.py publishes is what
the wall accepts (runtime/firmware/main/web_update.cpp).

    py runtime/firmware/tests/test_release.py [image]

Signs a manifest for the release build with a throwaway key, then checks it
with the wall's own code compiled for the desktop: the signed text
(shared/owner_release.c) and the source-built TLS library's ECDSA P-256
verifier (runtime/net, built with CMake into runtime/build/net-host). Also
checks that a changed field or another key fails, and that main/update_key.h
is the public half of the real signing key when that key is on this computer.
Skips without the release image; needs gcc, g++, CMake and Ninja.
"""
import base64
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIRMWARE = HERE.parent
RUNTIME = FIRMWARE.parent
REPO = RUNTIME.parent
sys.path.insert(0, str(REPO / 'installer' / 'tools'))
import release_update  # noqa: E402
from cryptography.hazmat.primitives.asymmetric import ec  # noqa: E402

fails = checks = 0


def check(cond, what):
    global fails, checks
    checks += 1
    if not cond:
        fails += 1
        print('FAIL:', what)


def build_checker(tmp: Path) -> Path:
    net = RUNTIME / 'build' / 'net-host'
    subprocess.run(['cmake', '-S', str(RUNTIME / 'net'), '-B', str(net), '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release'],
                   check=True, capture_output=True)
    subprocess.run(['cmake', '--build', str(net), '--target', 'fw_source_tls', 'fw_mbedtls'], check=True,
                   capture_output=True)
    exe = tmp / ('release_check' + ('.exe' if os.name == 'nt' else ''))
    shared = REPO / 'shared'
    subprocess.run(['g++', '-O1', '-x', 'c', str(HERE / 'release_check.c'), '-x', 'c', str(shared / 'owner_release.c'),
                    '-x', 'c', str(shared / 'owner_sha256.c'), '-x', 'none', '-I', str(shared), '-I', str(RUNTIME / 'net'),
                    str(net / 'libfw_source_tls.a'), str(net / 'libfw_mbedtls.a'), '-o', str(exe)]
                   + (['-lws2_32', '-lbcrypt'] if os.name == 'nt' else []), check=True)
    return exe


def main():
    image_path = Path(sys.argv[1]) if len(sys.argv) > 1 else FIRMWARE / 'build-keep' / 'freebirdwall.bin'
    if not image_path.exists():
        print('SKIP: no image at %s' % image_path)
        return 0
    image = image_path.read_bytes()
    key = ec.generate_private_key(ec.SECP256R1())
    other = ec.generate_private_key(ec.SECP256R1())
    m = release_update.manifest_for(image, key)
    check(m['built'] == release_update.built_stamp(release_update.package_owned.app_description(image)),
          'built stamp from the image')
    check(len(m['built']) == 19 and m['built'][4] == '-' and m['built'][10] == 'T', 'built stamp shape %r' % m['built'])
    check(m['path'].startswith('/freebirdwall/firmware/') and ' ' not in m['path'], 'image path on the site')
    with tempfile.TemporaryDirectory() as tmp:
        exe = build_checker(Path(tmp))

        def verify(man, pub):
            sig = base64.b64decode(man['sig']).hex()
            r = subprocess.run([str(exe), release_update.public_point(pub).hex(), sig, man['version'], man['built'],
                                str(man['size']), man['sha256'], str(man['desc_at']), man['path']],
                               capture_output=True, text=True, check=True)
            return json.loads(r.stdout)

        res = verify(m, key)
        check(res['verified'], 'the wall verifies what release_update.py signs')
        check(res['text_bytes'] == len(release_update.signed_text(m)), 'same signed text length')
        check(not verify(m, other)['verified'], 'another key fails')
        for field, value in (('version', m['version'] + 'x'), ('built', '2099-01-01T00:00:00'), ('size', m['size'] + 1),
                             ('sha256', '0' * 64), ('desc_at', m['desc_at'] + 4), ('path', m['path'] + 'x')):
            check(not verify(dict(m, **{field: value}), key)['verified'], 'a changed %s fails' % field)
    real = release_update.default_key()
    if real.exists():
        private = release_update.load_private(real)
        check(release_update.PUBLIC_HEADER.read_text(encoding='utf-8') ==
              release_update.public_header(release_update.public_point(private)),
              'update_key.h is the public half of %s' % real)
    else:
        print('note: no signing key on this computer; update_key.h not compared')
    print('%s: %d release checks, %d failed' % ('PASS' if not fails else 'FAIL', checks, fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
