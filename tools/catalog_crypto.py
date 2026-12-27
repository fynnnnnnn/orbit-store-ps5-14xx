"""Versioned AES-256-GCM envelopes via Orbit's shared OpenSSL implementation.

No Python crypto implementation or extra Python package is needed. The build
machine needs a C compiler and OpenSSL development files (brew install openssl@3
on macOS). The distributed key intentionally provides scraping resistance only.
"""
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
FEED, GAMES, RELEASES, ADDONS = range(1, 5)
# Compatibility generation, independent of the envelope encoding and revision.
FEED_VERSION = 8
# Feeds stay within what released consoles read; the repository's own source
# envelopes (games, releases, add-ons) are read only by these tools.
LIMIT, SOURCE_LIMIT, OVERHEAD = 32 * 1024 * 1024, 64 * 1024 * 1024, 40


def helper():
    inputs = [ROOT / name for name in ('backend/catalog_crypto.c', 'backend/catalog_crypto.h',
                                      'backend/catalog_key.h', 'tools/catalog_crypto_cli.c',
                                      'tools/catalog_crypto.py')]
    target = ROOT / 'build/tools' / f'catalog-crypto-{platform.system()}-{platform.machine()}'
    if target.exists() and target.stat().st_mtime_ns >= max(p.stat().st_mtime_ns for p in inputs):
        return target
    target.parent.mkdir(parents=True, exist_ok=True)
    try:
        flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', '--libs', 'openssl'],
                                                    text=True, stderr=subprocess.DEVNULL))
    except (FileNotFoundError, subprocess.CalledProcessError):
        flags = ['-lcrypto']
        if platform.system() == 'Darwin':
            for prefix in ('/opt/homebrew/opt/openssl@3', '/usr/local/opt/openssl@3'):
                if (Path(prefix) / 'include/openssl/evp.h').exists():
                    flags = [f'-I{prefix}/include', f'-L{prefix}/lib', '-lcrypto']
                    break
    fd, temporary = tempfile.mkstemp(prefix=target.name, dir=target.parent)
    os.close(fd)
    try:
        compiler = os.environ.get('CC') or next((name for name in
                    ('cc', 'clang', 'clang-19', 'clang-18', 'gcc') if shutil.which(name)), None)
        if not compiler:
            raise RuntimeError('Catalogue tools require a host C compiler and OpenSSL development files')
        subprocess.run([*shlex.split(compiler), '-std=c11', '-O2',
                        '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'backend'),
                        str(inputs[0]), str(inputs[3]), '-o', temporary, *flags], check=True)
        os.replace(temporary, target)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
    return target


def _windows_bcrypt_open(data, purpose):
    import ctypes, re
    if len(data) <= OVERHEAD or data[:10] != b'ORBITENC\x01\x01' or data[10] != purpose or data[11] != 0:
        raise ValueError('Invalid catalogue envelope header')
    key_src = (ROOT / 'backend/catalog_key.h').read_text(encoding='utf-8')
    key = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', key_src))
    aad, nonce, ct, tag = data[:24], data[12:24], data[24:-16], data[-16:]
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
            info.cbSize = ctypes.sizeof(info); info.dwInfoVersion = 1
            bn, ba, bt = ctypes.create_string_buffer(nonce, len(nonce)), ctypes.create_string_buffer(aad, len(aad)), ctypes.create_string_buffer(tag, len(tag))
            info.pbNonce, info.cbNonce = ctypes.addressof(bn), len(nonce)
            info.pbAuthData, info.cbAuthData = ctypes.addressof(ba), len(aad)
            info.pbTag, info.cbTag = ctypes.addressof(bt), len(tag)
            plain = ctypes.create_string_buffer(len(ct))
            out_len = ctypes.c_ulong(0)
            if bcrypt.BCryptDecrypt(hKey, ct, len(ct), ctypes.byref(info), None, 0, plain, len(ct), ctypes.byref(out_len), 0) != 0:
                raise ValueError('Invalid catalogue envelope or decryption failure')
            return plain.raw[:out_len.value]
        finally:
            bcrypt.BCryptDestroyKey(hKey)
    finally:
        bcrypt.BCryptCloseAlgorithmProvider(hAlg, 0)


def transform(operation, data, purpose):
    if not isinstance(data, bytes) or not data or len(data) > (LIMIT if purpose == FEED else SOURCE_LIMIT) + OVERHEAD:
        raise ValueError('Invalid catalogue envelope size')
    if platform.system() == 'Windows' and operation == 'open':
        return _windows_bcrypt_open(data, purpose)
    result = subprocess.run([str(helper()), operation, str(purpose)], input=data,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode:
        raise ValueError('Invalid catalogue envelope or encryption failure')
    return result.stdout


def seal(data, purpose=FEED):
    return transform('seal', data, purpose)


def unseal(data, purpose=FEED):
    return transform('open', data, purpose)


def encode(value):
    return (json.dumps(value, ensure_ascii=False, separators=(',', ':')) + '\n').encode()


def sealed_bytes(value, purpose, existing=None):
    """Reuse authenticated unchanged bytes, avoiding nonce churn on rebuilds."""
    plain = encode(value)
    if existing is not None and existing.exists():
        current = existing.read_bytes()
        if unseal(current, purpose) == plain:
            return current
    return seal(plain, purpose)


def source_envelopes(directory, games, releases, rows, revision, addons=None, addon_rows=None):
    values = [('games.enc', games, GAMES), ('releases.enc', releases, RELEASES),
              ('addons.enc', addons or [], ADDONS),
              ('catalog.enc', {'schemaVersion': 1, 'feedVersion': FEED_VERSION, 'revision': revision,
                               'releases': rows, 'addons': addon_rows or []}, FEED)]
    return [(directory / name, sealed_bytes(value, purpose, directory / name))
            for name, value, purpose in values]
