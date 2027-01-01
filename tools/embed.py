"""Embed the built UI and curated catalogue; no filesystem web root on PS5."""
import ctypes, gzip, hashlib, json, mimetypes, platform, re
from pathlib import Path
from catalog_crypto import FEED, OVERHEAD, seal, unseal
root = Path(__file__).resolve().parent.parent
out = root / 'build/generated'
out.mkdir(parents=True, exist_ok=True)


def _windows_bcrypt_seal(data: bytes, purpose: int, nonce: bytes) -> bytes:
    """AES-256-GCM seal matching backend/catalog_crypto.c using Windows CNG."""
    if len(nonce) != 12:
        raise ValueError('GCM nonce must be 12 bytes')
    key_src = (root / 'backend/catalog_key.h').read_text(encoding='utf-8')
    key = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', key_src))
    if len(key) != 32:
        raise ValueError('Expected 32-byte catalogue key')
    aad = b'ORBITENC\x01\x01' + bytes([purpose, 0]) + nonce
    bcrypt = ctypes.windll.bcrypt
    hAlg = ctypes.c_void_p()
    if bcrypt.BCryptOpenAlgorithmProvider(ctypes.byref(hAlg), 'AES', None, 0) != 0:
        raise ValueError('BCryptOpenAlgorithmProvider failed')
    try:
        mode = ctypes.create_unicode_buffer('ChainingModeGCM')
        if bcrypt.BCryptSetProperty(hAlg, 'ChainingMode', mode, ctypes.sizeof(mode), 0) != 0:
            raise ValueError('BCryptSetProperty failed')
        hKey = ctypes.c_void_p()
        if bcrypt.BCryptGenerateSymmetricKey(hAlg, ctypes.byref(hKey), None, 0, key, len(key), 0) != 0:
            raise ValueError('BCryptGenerateSymmetricKey failed')
        try:
            class INFO(ctypes.Structure):
                _fields_ = [('cbSize', ctypes.c_ulong), ('dwInfoVersion', ctypes.c_ulong),
                            ('pbNonce', ctypes.c_void_p), ('cbNonce', ctypes.c_ulong),
                            ('pbAuthData', ctypes.c_void_p), ('cbAuthData', ctypes.c_ulong),
                            ('pbTag', ctypes.c_void_p), ('cbTag', ctypes.c_ulong),
                            ('pbMacContext', ctypes.c_void_p), ('cbMacContext', ctypes.c_ulong),
                            ('cbAAD', ctypes.c_ulong), ('cbData', ctypes.c_ulonglong), ('dwFlags', ctypes.c_ulong)]
            info = INFO()
            info.cbSize = ctypes.sizeof(info)
            info.dwInfoVersion = 1
            bn = ctypes.create_string_buffer(nonce, len(nonce))
            ba = ctypes.create_string_buffer(aad, len(aad))
            bt = ctypes.create_string_buffer(16)
            info.pbNonce, info.cbNonce = ctypes.addressof(bn), len(nonce)
            info.pbAuthData, info.cbAuthData = ctypes.addressof(ba), len(aad)
            info.pbTag, info.cbTag = ctypes.addressof(bt), 16
            ct = ctypes.create_string_buffer(len(data))
            out_len = ctypes.c_ulong(0)
            if bcrypt.BCryptEncrypt(hKey, data, len(data), ctypes.byref(info), None, 0, ct, len(data), ctypes.byref(out_len), 0) != 0:
                raise ValueError('BCryptEncrypt failed')
            result = aad + ct.raw[:out_len.value] + bt.raw[:16]
            if len(result) != len(data) + OVERHEAD:
                raise ValueError('Unexpected sealed envelope length')
            return result
        finally:
            bcrypt.BCryptDestroyKey(hKey)
    finally:
        bcrypt.BCryptCloseAlgorithmProvider(hAlg, 0)


parts = ['#ifndef ORBIT_ASSETS_H\n#define ORBIT_ASSETS_H\n#include <stddef.h>\n']
rows = []
# Text files are stored gzipped only (issue 185): the main script goes from about
# 570 KB to 170 KB over a phone's Wi-Fi, and keeping one copy holds the payload under
# the 64 MiB that Orbit's updater accepts. api.c unpacks them for the rare client
# that doesn't take gzip.
COMPRESSIBLE = {'.js', '.mjs', '.css', '.html', '.svg', '.json', '.txt'}
# Vite names files under assets/ by their content hash, e.g. index-ihbe_Mwr.js
# or React.lazy() split chunks (8-16 base64url chars).
HASHED = re.compile(r'^assets/[^/]+-[A-Za-z0-9_-]{8,16}\.[A-Za-z0-9]+$')
for i, p in enumerate(sorted((root / 'dist').rglob('*'))):
    if not p.is_file(): continue
    data = p.read_bytes()
    mime = mimetypes.guess_type(p.name)[0] or 'application/octet-stream'
    relative = p.relative_to(root/'dist').as_posix()
    packed = gzip.compress(data, compresslevel=9, mtime=0) if p.suffix in COMPRESSIBLE else None
    if packed and len(packed) < len(data) * 0.9:
        parts.append(f'static const unsigned char asset_{i}_gzip[] = {{{",".join(str(b) for b in packed)}}};\n')
        stored = f'NULL,{len(data)},asset_{i}_gzip,sizeof(asset_{i}_gzip)'
    else:
        parts.append(f'static const unsigned char asset_{i}[] = {{{",".join(str(b) for b in data)}}};\n')
        stored = f'asset_{i},sizeof(asset_{i}),NULL,0'
    immutable = 1 if HASHED.match(relative) else 0
    rows.append('{'+json.dumps('/'+relative)+','+json.dumps(mime)+f',{stored},{immutable}'+'}')
parts.append('/* Each file is stored once: plain (gzip NULL), or gzipped only (data NULL, size its\n'
             ' * unpacked length). Immutable files are named by their content hash. */\n')
parts.append('struct orbit_asset { const char *path, *mime; const unsigned char *data; size_t size; const unsigned char *gzip; size_t gzip_size; int immutable; };\n')
parts.append('static const struct orbit_asset assets[] = {'+','.join(rows)+'};\n#endif\n')
(out/'assets.h').write_text(''.join(parts))

catalog = (root/'catalog/catalog.enc').read_bytes()
revision = json.loads((root/'catalog/revision.json').read_text())['revision']
plain = unseal(catalog, FEED)
raw_json = gzip.decompress(plain) if plain[:2] == b'\x1f\x8b' else plain
if json.loads(raw_json)['revision'] != revision:
    raise ValueError('Encrypted catalogue revision is stale; run catalog:build')
# Gzip the embedded bundled catalogue before sealing (~12.5 MB -> ~2.0 MB, saving
# ~21 MB in orbit_store.elf due to 2x runtime embedding). backend/catalog.c detects
# the 0x1f 0x8b magic after catalog_open() and inflates via zlib while remaining
# 100% compatible with raw uncompressed remote catalogue-v8.enc feeds.
packed_catalog = gzip.compress(raw_json, compresslevel=9, mtime=0)
if platform.system() == 'Windows':
    nonce = hashlib.sha256(b'orbit-embed-gz-v1:' + packed_catalog).digest()[:12]
    embedded_catalog = _windows_bcrypt_seal(packed_catalog, FEED, nonce)
else:
    embedded_catalog = seal(packed_catalog, FEED)
if gzip.decompress(unseal(embedded_catalog, FEED)) != raw_json:
    raise ValueError('Embedded gzip-sealed catalogue failed round-trip verification')
(out/'catalog.h').write_text(f'static const unsigned catalog_revision = {revision};\n' +
    'static const unsigned char catalog_data[] = {' + ','.join(str(b) for b in embedded_catalog) + '};\n')
ca = root/'.deps/cacert.pem'
if ca.exists():
    (out/'ca.h').write_text('static const char orbit_ca[] = '+json.dumps(ca.read_text())+';\n')
print(f'Embedded {len(rows)} UI assets and catalogue ({len(embedded_catalog):,} B gzip-sealed from {len(raw_json):,} B)')
