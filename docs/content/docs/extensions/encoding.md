---
title: Encoding
description: Encode strings as UTF-8 and decode UTF-8 or UTF-16 bytes.
---

A WHATWG Encoding Standard compliant implementation of `TextEncoder` and `TextDecoder`. Supports UTF-8 encoding/decoding, and UTF-16LE/UTF-16BE decoding.

Enable **Encoding** in the [playground](/) to try the guest code, or load `quickjs-wasi/encoding.so` in Node.js:

```typescript
import { QuickJS } from 'quickjs-wasi';
import { readFile } from 'node:fs/promises';

const wasm = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const encodingSo = await readFile(new URL(import.meta.resolve('quickjs-wasi/encoding.so')));

using vm = await QuickJS.create({
  wasm,
  extensions: [{ name: 'encoding', wasm: encodingSo }],
});

using result = vm.evalCode(`
  new TextDecoder().decode(new TextEncoder().encode('Hello'))
`);
console.log(vm.dump(result));
```

## API

### `TextEncoder`

- Constructor: `new TextEncoder()`, always UTF-8 (per spec, the encoding argument is ignored)
- Property: `encoding` (always `"utf-8"`)
- Methods: `encode(input)` returns `Uint8Array`, `encodeInto(source, destination)` returns `{ read, written }`
- USVString semantics: lone surrogates are replaced with U+FFFD

### `TextDecoder`

- Constructor: `new TextDecoder(label?, options?)` (supports UTF-8, UTF-16LE, UTF-16BE)
- Options: `{ fatal: boolean, ignoreBOM: boolean }`
- Properties: `encoding`, `fatal`, `ignoreBOM`
- Method: `decode(input?, options?)` (supports streaming via `{ stream: true }`)
- Accepts `ArrayBuffer`, `TypedArray`, and `DataView` as input
- BOM handling: UTF-8 BOM (EF BB BF), UTF-16LE BOM (FF FE), UTF-16BE BOM (FE FF) are stripped by default
- Fatal mode: throws `TypeError` on invalid byte sequences
- Replacement mode (default): invalid sequences produce U+FFFD
- All UTF-8 label aliases: `utf-8`, `utf8`, `unicode-1-1-utf-8`, etc.
- All UTF-16 label aliases: `utf-16le`, `utf-16`, `utf-16be`, `ucs-2`, etc.
- Other labels throw `RangeError`, including the legacy encodings in the standard such as `windows-1252` and `shift_jis`

## Build and test

After [setting up the toolchain](/development/), run these commands from the repository root. The test runner downloads the web-platform-tests on first use.

```sh
pnpm build # builds quickjs.wasm and extensions/encoding/encoding.so
pnpm test:wpt encoding
```
