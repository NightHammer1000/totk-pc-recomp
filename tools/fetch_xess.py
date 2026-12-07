"""Fetch Intel's pinned XeSS SDK into ignored toolchain/xess (headers and redistributable DLLs)."""
import hashlib
from pathlib import Path
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
VERSION = '3.0.2'
SHA256 = '88b8a373f30e33f3558a77a93e634f11b8132fc3047ea1a8edeead32b8471990'
URL = f'https://github.com/intel/xess/releases/download/v{VERSION}/XeSS_SDK_{VERSION}.zip'


def ensure():
    dest = ROOT / 'toolchain/xess'
    archive = ROOT / f'build/downloads/XeSS_SDK_{VERSION}.zip'
    if (dest / '.version').is_file() and (dest / '.version').read_text().strip() == VERSION:
        return dest
    archive.parent.mkdir(parents=True, exist_ok=True)
    if not archive.is_file():
        urllib.request.urlretrieve(URL, archive)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA256:
        raise RuntimeError(f'XeSS SDK checksum mismatch: {archive}')
    dest.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive) as source:
        for item in source.infolist():
            target = (dest / item.filename).resolve()
            if not target.is_relative_to(dest.resolve()):
                raise RuntimeError('Unsafe XeSS archive path')
        source.extractall(dest)
    (dest / '.version').write_text(VERSION + '\n')
    return dest


if __name__ == '__main__':
    print(ensure())
