# TLS by platform

Wolfram does not implement TLS. It uses whatever the platform provides, so what
it can negotiate differs between builds. This page covers protocol versions, the
key and signature types in a server's certificate chain, and key exchange,
including the post-quantum hybrid X25519MLKEM768.

## Hosted builds (Linux, macOS, Raspberry Pi)

Everything depends on the TLS library behind the libcurl you link. Wolfram sets
a minimum of TLS 1.2 and leaves the rest to that library.

These were measured on macOS against a local OpenSSL 4.1.1 test server:

| libcurl | P-256, P-384, RSA-3072 and RSA-4096 chains | A server offering only X25519MLKEM768 |
|---|---|---|
| 8.24.0 with OpenSSL 4.1.1 (Homebrew) | connects | connects |
| 8.14.1 with LibreSSL 3.3.6 (the macOS system one) | connects | fails |

OpenSSL added X25519MLKEM768 in 3.5 and offers it by default from there. A
distribution on OpenSSL 3.0 does not have it.

## Consoles

| | Wii | Wii U and 3DS |
|---|---|---|
| Library | mbedTLS 2.28, built with `tools/wii_mbedtls_config.h` | devkitPro's mbedTLS 2.28.8, under libcurl |
| Protocol | TLS 1.2 only | TLS 1.2 only |
| Elliptic curves | P-256, P-384, P-521, secp256k1 | P-256, P-384, P-521, Curve25519 among others |
| RSA signatures | PKCS#1 v1.5 only, not RSA-PSS | PKCS#1 v1.5 and RSA-PSS |
| Certificate signature hashes | SHA-256, SHA-384, SHA-512 | SHA-256, SHA-384, SHA-512 |
| X25519MLKEM768 | no | no |

No console build can do the hybrid key exchange: mbedTLS 2.28 does not have it.
A server that requires it cannot be reached from a console.

On the Wii, P-256, P-384, RSA-3072 and RSA-4096 test chains verified on a macOS
build using the Wii's config. SHA-384 needs a release after v0.60.0 and a
rebuilt library (`tools/build_wii_mbedtls.sh`); before that, chains signed with
it fail. The Wii U and 3DS column was read from the library's configuration and
has not been tested with a chain. Nothing here has been run on a console.

## Classic Mac OS 9

TLS belongs to the external
[macTLS](https://github.com/mplsllc/macTLS). Its key and signature support has
not been audited here.

## Windows

The Windows build has no network transport, so there is nothing to negotiate
until a consumer supplies one. See [windows.md](windows.md).
