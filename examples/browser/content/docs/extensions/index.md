---
title: Load native extensions
description: Load Web APIs into the VM with the bundled WebAssembly extensions.
---

Load C-based extensions compiled as WASM shared libraries. Extensions link directly against the QuickJS C API with zero marshaling overhead: they share the same linear memory and can register custom classes, prototypes, and globals.

The package ships five pre-built extensions, each available as a subpath export. As with the main `quickjs.wasm` binary, the caller is responsible for loading the bytes:

| Extension | Subpath | Adds |
|-----------|---------|------|
| [Crypto](/extensions/crypto/) | `quickjs-wasi/crypto.so` | [`crypto`][Crypto], [`SubtleCrypto`][SubtleCrypto], [`CryptoKey`][CryptoKey] |
| [Encoding](/extensions/encoding/) | `quickjs-wasi/encoding.so` | [`TextEncoder`][TextEncoder], [`TextDecoder`][TextDecoder] |
| [Headers](/extensions/headers/) | `quickjs-wasi/headers.so` | [`Headers`][Headers] |
| [Structured clone](/extensions/structured-clone/) | `quickjs-wasi/structured-clone.so` | [`structuredClone`][Window-structuredClone] |
| [URL](/extensions/url/) | `quickjs-wasi/url.so` | [`URL`][URL], [`URLSearchParams`][URLSearchParams] |

Try any of these extensions in the [playground](/), or [build your own extension in C](/extensions/building/).

QuickJS-NG includes [`atob()`][Window-atob], [`btoa()`][Window-btoa] and the [`Uint8Array`][js-Uint8Array] base64 and hex methods as of v0.15.0. The `Intrinsics.ATOB_BTOA` and `Intrinsics.TYPED_ARRAYS` flags enable them by default.

## Load an extension in Node.js

In Node.js, load the extension alongside [the runtime binary](/getting-started/):

```typescript
import { readFile } from 'node:fs/promises';
import { QuickJS } from 'quickjs-wasi';

const wasmBytes = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const urlExtBytes = await readFile(
  new URL(import.meta.resolve('quickjs-wasi/url.so')),
);

using vm = await QuickJS.create({
  wasm: wasmBytes,
  extensions: [{ name: 'url', wasm: urlExtBytes }],
});

using result = vm.evalCode(`
  const url = new URL('https://example.com:8080/api?key=value#section');
  url.hostname // 'example.com'
`);
console.log(result.toString()); // example.com
```

## Load an extension with Vite

Import both binaries as URLs and pass the resulting module and extension bytes to `QuickJS.create()` as above.

```typescript
import wasmUrl from 'quickjs-wasi/quickjs.wasm?url';
import urlSoUrl from 'quickjs-wasi/url.so?url';

const wasmBytes = await WebAssembly.compileStreaming(fetch(wasmUrl));
const urlExtBytes = await fetch(urlSoUrl).then((r) => r.arrayBuffer());
```

## Restore a VM with extensions

Pass the same binaries in the same order when you [restore the VM](/snapshots/). The snapshot stores extension state and metadata, so you can keep using existing objects:

```typescript
const snapshot = vm.snapshot();

using vm2 = await QuickJS.restore(snapshot, {
  wasm: wasmBytes,
  extensions: [{ name: 'url', wasm: urlExtBytes }],
});
using hostname = vm2.evalCode('url.hostname');
console.log(hostname.toString()); // example.com
```

See [Dynamic linking](/extensions/linking/) for the snapshot format and loader limitations.

## `ExtensionDescriptor`

| Property | Description |
|----------|-------------|
| `name` | Identifier string (used in snapshot metadata) |
| `wasm` | WASM bytes (`BufferSource`) or pre-compiled [`WebAssembly.Module`][WebAssembly.Module] |
| `initFn?` | Init function name (default: `qjs_ext_${name}_init`, with hyphens replaced by underscores) |
| `wasi?` | Extension-provided WASI overrides: `(memory) => ({...})`. Layered between built-in defaults and user overrides |

[Crypto]: https://developer.mozilla.org/en-US/docs/Web/API/Crypto
[SubtleCrypto]: https://developer.mozilla.org/en-US/docs/Web/API/SubtleCrypto
[CryptoKey]: https://developer.mozilla.org/en-US/docs/Web/API/CryptoKey
[TextEncoder]: https://developer.mozilla.org/en-US/docs/Web/API/TextEncoder
[TextDecoder]: https://developer.mozilla.org/en-US/docs/Web/API/TextDecoder
[Headers]: https://developer.mozilla.org/en-US/docs/Web/API/Headers
[Window-structuredClone]: https://developer.mozilla.org/en-US/docs/Web/API/Window/structuredClone
[URL]: https://developer.mozilla.org/en-US/docs/Web/API/URL
[URLSearchParams]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams
[Window-atob]: https://developer.mozilla.org/en-US/docs/Web/API/Window/atob
[Window-btoa]: https://developer.mozilla.org/en-US/docs/Web/API/Window/btoa
[js-Uint8Array]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Uint8Array
[WebAssembly.Module]: https://developer.mozilla.org/en-US/docs/WebAssembly/Reference/JavaScript_interface/Module
