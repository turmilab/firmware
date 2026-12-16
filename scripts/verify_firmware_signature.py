#!/usr/bin/env python3
"""Verifies a firmware.bin.sig against the public key embedded in the firmware.

Usage:
    python3 scripts/verify_firmware_signature.py <OtaSigningKey.h> <firmware.bin> <firmware.bin.sig>

Exits 0 only when the RSA-2048 RSASSA-PKCS1-v1.5/SHA-256 signature verifies
against the PEM public key found in the header. A signature that does not verify
exits 1 and a usage error exits 2, so the release workflow stops before anything
is published. Mirrors the device
check in OtaImageVerifier::verify() (src/OtaImageVerifier.cpp).
"""
import sys

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding


def main() -> int:
    if len(sys.argv) != 4:
        print(f"usage: {sys.argv[0]} <OtaSigningKey.h> <firmware.bin> <firmware.bin.sig>", file=sys.stderr)
        return 2

    header_path, firmware_path, sig_path = sys.argv[1:4]

    with open(header_path) as f:
        header = f.read()
    pem_start = header.index("-----BEGIN PUBLIC KEY-----")
    pem_end = header.index("-----END PUBLIC KEY-----") + len("-----END PUBLIC KEY-----")
    public_key = serialization.load_pem_public_key(header[pem_start:pem_end].encode())

    with open(firmware_path, "rb") as f:
        firmware = f.read()
    with open(sig_path, "rb") as f:
        signature = f.read()

    try:
        public_key.verify(signature, firmware, padding.PKCS1v15(), hashes.SHA256())
    except InvalidSignature:
        print("FATAL: signature does not verify against the public key in the header", file=sys.stderr)
        return 1
    print(f"Signature verified: {firmware_path} against {header_path}.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
