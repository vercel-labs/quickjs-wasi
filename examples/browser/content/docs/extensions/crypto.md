---
title: Crypto
description: Use the Web Crypto API inside a QuickJS VM.
---

The [Web Crypto API][Web_Crypto_API] exposes the [`crypto`][Crypto] global and its [`SubtleCrypto`][SubtleCrypto] interface. This extension uses [Mbed TLS 4.3](https://github.com/Mbed-TLS/mbedtls) (TF-PSA-Crypto 1.3) and represents keys as [`CryptoKey`][CryptoKey] objects.

Enable **Crypto** in the [playground](/) to try the guest code, or load `quickjs-wasi/crypto.so` in Node.js:

```typescript
import { QuickJS } from 'quickjs-wasi';
import { readFile } from 'node:fs/promises';

const wasm = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const cryptoSo = await readFile(new URL(import.meta.resolve('quickjs-wasi/crypto.so')));

using vm = await QuickJS.create({
  wasm,
  extensions: [{ name: 'crypto', wasm: cryptoSo }],
});

using result = vm.evalCode(`
  crypto.randomUUID()
`);
console.log(vm.dump(result));
```

## API

### `crypto` global

- [`crypto.getRandomValues(typedArray)`][Crypto-getRandomValues]: fill with cryptographically strong random values (max 65,536 bytes)
- [`crypto.randomUUID()`][Crypto-randomUUID]: generate a v4 UUID string
- [`crypto.subtle`][Crypto-subtle]: `SubtleCrypto` instance

### `crypto.subtle` (SubtleCrypto)

All methods follow the [Web Cryptography API](https://w3c.github.io/webcrypto/) and return promises. Errors reject with the [`DOMException`][DOMException] or [`TypeError`][js-TypeError] that the specification names.

| Algorithm | Operations | Key formats |
| --- | --- | --- |
| SHA-1, SHA-256, SHA-384, SHA-512 | [`digest`][SubtleCrypto-digest] | |
| HMAC | [`sign`][SubtleCrypto-sign], [`verify`][SubtleCrypto-verify] | raw, jwk |
| AES-CBC, AES-CTR, AES-GCM | [`encrypt`][SubtleCrypto-encrypt], [`decrypt`][SubtleCrypto-decrypt], [`wrapKey`][SubtleCrypto-wrapKey], [`unwrapKey`][SubtleCrypto-unwrapKey] | raw, jwk |
| AES-KW | `wrapKey`, `unwrapKey` | raw, jwk |
| RSASSA-PKCS1-v1_5, RSA-PSS | `sign`, `verify` | pkcs8, spki, jwk |
| RSA-OAEP | `encrypt`, `decrypt`, `wrapKey`, `unwrapKey` | pkcs8, spki, jwk |
| ECDSA (P-256, P-384, P-521) | `sign`, `verify` | pkcs8, spki, jwk, raw |
| ECDH (P-256, P-384, P-521), X25519 | [`deriveBits`][SubtleCrypto-deriveBits], [`deriveKey`][SubtleCrypto-deriveKey] | pkcs8, spki, jwk, raw |
| HKDF, PBKDF2 | `deriveBits`, `deriveKey` | raw (import only) |

Every algorithm except the hashes, HKDF and PBKDF2 also supports [`generateKey`][SubtleCrypto-generateKey].

Limits:

- Ed25519 is not available, because the bundled mbedTLS does not provide it. Using it rejects with `NotSupportedError`.
- `generateKey` for RSA needs an even modulus length of at least 1024 bits and a public exponent below 2^31.
- RSA keys with more than two primes are not supported.

### `CryptoKey`

- Properties: `type` (`"secret"`, `"public"`, `"private"`), `extractable`, `algorithm`, `usages`
- `algorithm` and `usages` return the same object each time. Changing that object does not change the key.
- With the structured-clone extension loaded, [`structuredClone()`][Window-structuredClone] copies `CryptoKey` objects.

### Global constructors

[`Crypto`][Crypto], `SubtleCrypto`, and `CryptoKey` are exposed as global constructors per the Web Crypto spec. Calling them with `new` throws `TypeError("Illegal constructor")`; instances are only created internally by the crypto API.

### Deterministic RNG

The extension uses WASI `random_get` as its entropy source, which means user-provided `wasi` overrides of `random_get` flow through to all crypto operations. This enables deterministic crypto output for testing:

```typescript
using testVM = await QuickJS.create({
  wasm,
  wasi: (memory) => ({
    random_get(bufPtr: number, bufLen: number) {
      new Uint8Array(memory.buffer, bufPtr, bufLen).fill(0x42);
      return 0;
    },
  }),
  extensions: [{ name: 'crypto', wasm: cryptoSo }],
});
```

## Build and test

After [setting up the toolchain](/development/), run these commands from the repository root. The test runner downloads the web-platform-tests on first use.

```sh
pnpm build # builds quickjs.wasm and extensions/crypto/crypto.so
pnpm test:wpt crypto
```

[Web_Crypto_API]: https://developer.mozilla.org/en-US/docs/Web/API/Web_Crypto_API
[Crypto]: https://developer.mozilla.org/en-US/docs/Web/API/Crypto
[SubtleCrypto]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto
[CryptoKey]: https://developer.mozilla.org/en-US/docs/Web/API/CryptoKey
[Crypto-getRandomValues]: https://developer.mozilla.org/en-US/docs/Web/API/Crypto/getRandomValues
[Crypto-randomUUID]: https://developer.mozilla.org/en-US/docs/Web/API/Crypto/randomUUID
[Crypto-subtle]: https://developer.mozilla.org/en-US/docs/Web/API/Crypto/subtle
[SubtleCrypto-digest]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/digest
[SubtleCrypto-sign]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/sign
[SubtleCrypto-verify]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/verify
[SubtleCrypto-encrypt]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/encrypt
[SubtleCrypto-decrypt]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/decrypt
[SubtleCrypto-wrapKey]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/wrapKey
[SubtleCrypto-unwrapKey]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/unwrapKey
[SubtleCrypto-deriveBits]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/deriveBits
[SubtleCrypto-deriveKey]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/deriveKey
[SubtleCrypto-generateKey]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto/generateKey
[js-TypeError]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/TypeError
[DOMException]: https://developer.mozilla.org/en-US/docs/Web/API/DOMException
[Window-structuredClone]: https://developer.mozilla.org/en-US/docs/Web/API/Window/structuredClone
