"""Check the packaged update against the board trust anchor and the built application."""
import hashlib
from pathlib import Path
import struct
import sys
from zipfile import ZipFile

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec, utils

root = Path(__file__).resolve().parents[1]
header = (root / 'src/OtaPublicKey.h').read_text().split('{')[1].split('}')[0]
key = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), bytes(map(int, header.split(','))))
app = root.parent / 'battmon_app'
data = (app / 'android/app/src/main/assets/feather.bmu').read_bytes()
if '--apk' in sys.argv:
    with ZipFile(app / 'build/app/outputs/flutter-apk/app-debug.apk') as apk:
        assert apk.read('assets/feather.bmu') == data
image = (root / '.pio/build/adafruit_feather_esp32s3_reversetft/firmware.bin').read_bytes()
assert image == data[108:] and image[0] == 0xe9 and image[12:14] == bytes([9, 0])

def verify(blob):
    if len(blob) < 109:
        return False
    board, version, size, digest = struct.unpack('<4sII32s', blob[:44])
    signature = utils.encode_dss_signature(int.from_bytes(blob[44:76], 'big'), int.from_bytes(blob[76:108], 'big'))
    try:
        key.verify(signature, blob[:44], ec.ECDSA(hashes.SHA256()))
    except InvalidSignature:
        return False
    return (board == b'BMS3' and 0 < size <= 1441792 and size == len(blob)-108
            and hashlib.sha256(blob[108:]).digest() == digest
            and f'BattMon-RevTFT-S3-v{version}!'.encode() in blob[108:])

assert verify(data)
assert not verify(image)
assert not verify(data[:-1])
for index in (0, 4, 8, 12, 44, 76, 108, len(data)-1):
    broken = bytearray(data)
    broken[index] ^= 1
    assert not verify(bytes(broken))
print('Signed firmware verified. Rejected unsigned, truncated and eight modified samples.')
