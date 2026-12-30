---
title: Encoding
description: Encode strings as UTF-8 and decode UTF-8 or UTF-16 bytes.
---

Use [`TextEncoder`][TextEncoder] to encode strings as UTF-8 and [`TextDecoder`][TextDecoder] to decode UTF-8, UTF-16LE, or UTF-16BE bytes.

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

- Constructor: [`new TextEncoder()`][TextEncoder-TextEncoder], always UTF-8 (per spec, the encoding argument is ignored)
- Property: `encoding` (always `"utf-8"`)
- Methods: [`encode(input)`][TextEncoder-encode] returns [`Uint8Array`][js-Uint8Array], [`encodeInto(source, destination)`][TextEncoder-encodeInto] returns `{ read, written }`
- USVString semantics: lone surrogates are replaced with U+FFFD

### `TextDecoder`

- Constructor: [`new TextDecoder(label?, options?)`][TextDecoder-TextDecoder] (supports UTF-8, UTF-16LE, UTF-16BE)
- Options: `{ fatal: boolean, ignoreBOM: boolean }`
- Properties: `encoding`, `fatal`, `ignoreBOM`
- Method: [`decode(input?, options?)`][TextDecoder-decode] (supports streaming via `{ stream: true }`)
- Accepts [`ArrayBuffer`][js-ArrayBuffer], [`TypedArray`][js-TypedArray], and [`DataView`][js-DataView] as input
- BOM handling: UTF-8 BOM (EF BB BF), UTF-16LE BOM (FF FE), UTF-16BE BOM (FE FF) are stripped by default
- Fatal mode: throws [`TypeError`][js-TypeError] on invalid byte sequences
- Replacement mode (default): invalid sequences produce U+FFFD
- All UTF-8 label aliases: `utf-8`, `utf8`, `unicode-1-1-utf-8`, etc.
- All UTF-16 label aliases: `utf-16le`, `utf-16`, `utf-16be`, `ucs-2`, etc.
- Other labels throw [`RangeError`][js-RangeError], including the legacy encodings in the standard such as `windows-1252` and `shift_jis`

## Build and test

After [setting up the toolchain](/development/), run these commands from the repository root. The test runner downloads the web-platform-tests on first use.

```sh
pnpm build # builds quickjs.wasm and extensions/encoding/encoding.so
pnpm test:wpt encoding
```

[TextEncoder]: https://developer.mozilla.org/en-US/docs/Web/API/TextEncoder
[TextDecoder]: https://developer.mozilla.org/en-US/docs/Web/API/TextDecoder
[TextEncoder-TextEncoder]: https://developer.mozilla.org/en-US/docs/Web/API/TextEncoder/TextEncoder
[TextEncoder-encode]: https://developer.mozilla.org/en-US/docs/Web/API/TextEncoder/encode
[TextEncoder-encodeInto]: https://developer.mozilla.org/en-US/docs/Web/API/TextEncoder/encodeInto
[TextDecoder-TextDecoder]: https://developer.mozilla.org/en-US/docs/Web/API/TextDecoder/TextDecoder
[TextDecoder-decode]: https://developer.mozilla.org/en-US/docs/Web/API/TextDecoder/decode
[js-Uint8Array]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Uint8Array
[js-ArrayBuffer]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/ArrayBuffer
[js-TypedArray]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/TypedArray
[js-DataView]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/DataView
[js-TypeError]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/TypeError
[js-RangeError]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/RangeError
