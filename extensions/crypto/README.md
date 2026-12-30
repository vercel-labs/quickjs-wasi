# Crypto extension

A W3C Web Cryptography API implementation backed by [Mbed TLS 4.3](https://github.com/Mbed-TLS/mbedtls) (TF-PSA-Crypto 1.3). Provides the `crypto` global with `SubtleCrypto` for cryptographic operations.

```typescript
import { readFile } from 'node:fs/promises';

const wasm = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const cryptoSo = await readFile(new URL(import.meta.resolve('quickjs-wasi/crypto.so')));

const vm = await QuickJS.create({
  wasm,
  extensions: [{ name: 'crypto', wasm: cryptoSo }],
});
```

## API

### `crypto` global

- `crypto.getRandomValues(typedArray)`: fill with cryptographically strong random values (max 65,536 bytes)
- `crypto.randomUUID()`: generate a v4 UUID string
- `crypto.subtle`: `SubtleCrypto` instance

### `crypto.subtle` (SubtleCrypto)

All methods follow the [Web Cryptography API](https://w3c.github.io/webcrypto/) and return promises. Errors reject with the `DOMException` or `TypeError` that the specification names.

| Algorithm | Operations | Key formats |
| --- | --- | --- |
| SHA-1, SHA-256, SHA-384, SHA-512 | `digest` | |
| HMAC | `sign`, `verify` | raw, jwk |
| AES-CBC, AES-CTR, AES-GCM | `encrypt`, `decrypt`, `wrapKey`, `unwrapKey` | raw, jwk |
| AES-KW | `wrapKey`, `unwrapKey` | raw, jwk |
| RSASSA-PKCS1-v1_5, RSA-PSS | `sign`, `verify` | pkcs8, spki, jwk |
| RSA-OAEP | `encrypt`, `decrypt`, `wrapKey`, `unwrapKey` | pkcs8, spki, jwk |
| ECDSA (P-256, P-384, P-521) | `sign`, `verify` | pkcs8, spki, jwk, raw |
| ECDH (P-256, P-384, P-521), X25519 | `deriveBits`, `deriveKey` | pkcs8, spki, jwk, raw |
| HKDF, PBKDF2 | `deriveBits`, `deriveKey` | raw (import only) |

Every algorithm except the hashes, HKDF and PBKDF2 also supports `generateKey`.

Limits:

- Ed25519 is not available, because the bundled mbedTLS does not provide it. Using it rejects with `NotSupportedError`.
- `generateKey` for RSA needs an even modulus length of at least 1024 bits and a public exponent below 2^31.
- RSA keys with more than two primes are not supported.

### `CryptoKey`

- Properties: `type` (`"secret"`, `"public"`, `"private"`), `extractable`, `algorithm`, `usages`
- `algorithm` and `usages` return the same object each time. Changing that object does not change the key.
- With the structured-clone extension loaded, `structuredClone()` copies `CryptoKey` objects.

### Global constructors

`Crypto`, `SubtleCrypto`, and `CryptoKey` are exposed as global constructors per the Web Crypto spec. Calling them with `new` throws `TypeError("Illegal constructor")`; instances are only created internally by the crypto API.

### Deterministic RNG

The extension uses WASI `random_get` as its entropy source, which means user-provided `wasi` overrides of `random_get` flow through to all crypto operations. This enables deterministic crypto output for testing:

```typescript
const vm = await QuickJS.create({
  wasm: wasmBytes,
  wasi: (memory) => ({
    random_get(bufPtr: number, bufLen: number) {
      new Uint8Array(memory.buffer, bufPtr, bufLen).fill(0x42);
      return 0;
    },
  }),
  extensions: [cryptoExtension],
});
```

## Building

```bash
make  # builds quickjs.wasm and extensions/crypto/crypto.so
```

## Testing

```bash
pnpm run build
pnpm test:wpt crypto  # official web-platform-tests, fetched on first use
```
