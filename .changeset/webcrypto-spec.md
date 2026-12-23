---
"quickjs-wasi": minor
---

Rewrite the crypto extension to follow the Web Cryptography specification. Add JWK import and export, AES-KW, RSA-PSS salt lengths, RSA-OAEP labels, AES-GCM tag lengths, AES-CTR counter lengths and `structuredClone()` for `CryptoKey`. Enforce key usages and types, and reject with the errors the specification names.

Some results change:

- `pkcs8` and `spki` now use the standard encodings. Earlier versions exported raw or PKCS#1 bytes under those names, so elliptic curve and RSA keys saved by them need converting.
- `raw` imports of elliptic curve keys are public keys. Earlier versions treated them as private keys.
- Generated HMAC keys default to the block size of the hash, which is 512 bits for SHA-256 instead of 256.
- `CryptoKey.algorithm` and `CryptoKey.usages` are no longer frozen.
- Ed25519, which never worked, rejects with `NotSupportedError`.
