"""Signed firmware updates the walls fetch from the website by themselves.

    py installer/tools/release_update.py newkey     # once: the signing key, and the wall's copy of its public half
    py installer/tools/release_update.py publish    # after build_installer.py: docs/firmware/ for the walls
    py installer/tools/release_update.py header     # rewrite main/update_key.h from the key

The walls check https://mrsco.github.io/freebirdwall/firmware/latest.json
(runtime/firmware/UPDATES.md "Updates from the website"). It names one image,
its size, SHA-256, where its key goes, and when it was built, signed with
ECDSA P-256 / SHA-256. A wall installs it only when the signature checks out
against the public key built into it (runtime/firmware/main/update_key.h) and
the image is newer than its own.

The private key is keys/update-signing.pem in the repository checkout
(git-ignored; --key or FBW_UPDATE_KEY point elsewhere). Back it up: without
it no wall takes a dashboard update again (USB still works). Never commit or
share it: whoever has it can put firmware on every wall that checks.
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
DEFAULT_IMAGE = REPO / 'runtime' / 'firmware' / 'build-keep' / 'freebirdwall.bin'
PUBLIC_HEADER = REPO / 'runtime' / 'firmware' / 'main' / 'update_key.h'
DOCS = REPO / 'docs' / 'firmware'
SITE_PREFIX = '/freebirdwall/firmware/'

sys.path.insert(0, str(REPO / 'runtime' / 'firmware' / 'tools'))
import package_owned  # noqa: E402  the packager's own image rules

MONTHS = {m: i for i, m in enumerate(('Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct',
                                      'Nov', 'Dec'), 1)}


def default_key() -> Path:
    if os.environ.get('FBW_UPDATE_KEY'):
        return Path(os.environ['FBW_UPDATE_KEY'])
    try:   # the main checkout, also from a git worktree
        common = subprocess.run(['git', 'rev-parse', '--path-format=absolute', '--git-common-dir'], cwd=REPO,
                                capture_output=True, text=True, check=True).stdout.strip()
        return Path(common).parent / 'keys' / 'update-signing.pem'
    except (OSError, subprocess.CalledProcessError):
        return REPO / 'keys' / 'update-signing.pem'


def built_stamp(desc: dict) -> str:
    """'Dec 12 2026' + '12:12:53' -> '2026-12-12T12:12:53' (the wall compares the same text)."""
    mon, day, year = desc['compile_date'].split()
    return '%04d-%02d-%02dT%s' % (int(year), MONTHS[mon], int(day), desc['compile_time'])


def signed_text(m: dict) -> bytes:
    """Exactly what the signature covers; the wall builds the same text (web_update.cpp)."""
    return ('freebirdwall-update-1\nversion=%s\nbuilt=%s\nsize=%d\nsha256=%s\ndesc_at=%d\npath=%s\n' % (
        m['version'], m['built'], m['size'], m['sha256'], m['desc_at'], m['path'])).encode('ascii')


def public_point(private) -> bytes:
    """04 || X || Y, the form the wall's verifier takes (fw_tls_ecdsa_p256_verify)."""
    return private.public_key().public_bytes(serialization.Encoding.X962,
                                             serialization.PublicFormat.UncompressedPoint)


def public_header(point: bytes) -> str:
    rows = '\n'.join('    ' + ', '.join('0x%02x' % b for b in point[i:i + 16]) + ','
                     for i in range(1, len(point), 16))
    return ('#ifndef FLIGHTWALL_UPDATE_KEY_H\n#define FLIGHTWALL_UPDATE_KEY_H\n'
            '/* The public half of the website update signing key (ECDSA P-256), made by\n'
            ' * installer/tools/release_update.py newkey; uncompressed: 04 || X || Y. A\n'
            ' * wall installs a website update only when latest.json is signed by its\n'
            ' * private half (UPDATES.md "Updates from the website"). Public: safe to\n'
            ' * publish. */\n#include <stdint.h>\n'
            'static const uint8_t fw_update_public_key[65] = {\n    0x04,\n%s\n};\n#endif\n' % rows)


def newkey(a) -> int:
    if a.key.exists():
        sys.exit('%s already exists; not replacing it (walls trust only its public half)' % a.key)
    a.key.parent.mkdir(parents=True, exist_ok=True)
    private = ec.generate_private_key(ec.SECP256R1())
    a.key.write_bytes(private.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                            serialization.NoEncryption()))
    PUBLIC_HEADER.write_text(public_header(public_point(private)), encoding='utf-8', newline='\n')
    print('private key: %s (back it up; never commit it)' % a.key)
    print('public key:  %s (commit it; walls built with it trust this key)' % PUBLIC_HEADER)
    return 0


def load_private(path: Path):
    try:
        return serialization.load_pem_private_key(path.read_bytes(), password=None)
    except FileNotFoundError:
        sys.exit('no signing key at %s (py installer/tools/release_update.py newkey, or --key)' % path)


def check_public(private) -> None:
    """The wall's built-in public key must be this key's, or no wall would take the update."""
    if PUBLIC_HEADER.read_text(encoding='utf-8') != public_header(public_point(private)):
        sys.exit('%s is not the public half of this signing key (py %s header writes it)' % (
            PUBLIC_HEADER, Path(__file__).name))


def header(a) -> int:
    PUBLIC_HEADER.write_text(public_header(public_point(load_private(a.key))), encoding='utf-8', newline='\n')
    print('wrote %s' % PUBLIC_HEADER)
    return 0


def manifest_for(image: bytes, private) -> dict:
    segments, _ = package_owned.verify_integrity(image)
    desc_at = package_owned.find_placeholder(image, segments)
    desc = package_owned.app_description(image)
    if desc['project_name'] != 'freebirdwall':
        sys.exit('image is %r, not freebirdwall' % desc['project_name'])
    sha = hashlib.sha256(image).hexdigest()
    m = {'v': 1, 'project': 'freebirdwall', 'version': desc['version'], 'built': built_stamp(desc),
         'size': len(image), 'sha256': sha, 'desc_at': desc_at, 'path': '%sfreebirdwall-%s.bin' % (SITE_PREFIX, sha[:12])}
    sig = private.sign(signed_text(m), ec.ECDSA(hashes.SHA256()))
    m['sig'] = base64.b64encode(sig).decode('ascii')
    private.public_key().verify(sig, signed_text(m), ec.ECDSA(hashes.SHA256()))
    return m


def publish(a) -> int:
    private = load_private(a.key)
    check_public(private)
    image = a.image.read_bytes()
    m = manifest_for(image, private)
    DOCS.mkdir(parents=True, exist_ok=True)
    name = m['path'][len(SITE_PREFIX):]
    for old in DOCS.glob('freebirdwall-*.bin'):   # one image: walls only ever fetch the latest
        if old.name != name:
            old.unlink()
    (DOCS / name).write_bytes(image)
    (DOCS / 'latest.json').write_text(json.dumps(m, indent=1) + '\n', encoding='utf-8', newline='\n')
    print('docs/firmware/latest.json: %s built %s, %d bytes, sha256 %s, signed' % (
        m['version'], m['built'], m['size'], m['sha256'][:12]))
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('command', choices=('newkey', 'publish', 'header'))
    ap.add_argument('--key', type=Path, default=None)
    ap.add_argument('--image', type=Path, default=DEFAULT_IMAGE)
    a = ap.parse_args(argv)
    a.key = a.key or default_key()
    return {'newkey': newkey, 'publish': publish, 'header': header}[a.command](a)


if __name__ == '__main__':
    sys.exit(main())
