---
title: Headers
description: Read and update HTTP headers using case-insensitive names.
---

Use [`Headers`][Headers] to read and update HTTP headers. The extension matches names case-insensitively, normalizes values, and iterates over headers in sorted order.

Enable **Headers** in the [playground](/) to try the guest code, or load `quickjs-wasi/headers.so` in Node.js:

```typescript
import { QuickJS } from 'quickjs-wasi';
import { readFile } from 'node:fs/promises';

const wasm = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const headersSo = await readFile(new URL(import.meta.resolve('quickjs-wasi/headers.so')));

using vm = await QuickJS.create({
  wasm,
  extensions: [{ name: 'headers', wasm: headersSo }],
});

using result = vm.evalCode(`
  new Headers({ 'Content-Type': 'application/json' }).get('content-type')
`);
console.log(vm.dump(result));
```

## API

### `Headers`

- Constructor: [`new Headers()`][Headers-Headers], `new Headers(init)`
  - `init` can be a `Headers` instance, an object of key/value pairs, or an iterable of `[name, value]` pairs
- Methods:
  - [`append(name, value)`][Headers-append]: append a header value (does not replace existing values)
  - [`delete(name)`][Headers-delete]: remove all values for a header name
  - [`get(name)`][Headers-get]: get the combined value for a header name, or `null`
  - [`getSetCookie()`][Headers-getSetCookie]: returns an array of `Set-Cookie` header values (per spec, these are not combined)
  - [`has(name)`][Headers-has]: check if a header exists
  - [`set(name, value)`][Headers-set]: set a header, replacing any existing values
  - [`entries()`][Headers-entries]: returns an iterator of `[name, value]` pairs (sorted by name)
  - [`keys()`][Headers-keys]: returns an iterator of header names (sorted)
  - [`values()`][Headers-values]: returns an iterator of header values (sorted by name)
  - [`forEach(callback [, thisArg])`][Headers-forEach]: call a function for each header
- `[Symbol.iterator]`: aliased to `entries()`, enabling `for...of` iteration. Iterators are live
- Header names are case-insensitive and normalized to lowercase
- Header values are trimmed of leading/trailing whitespace, and cannot contain characters above U+00FF

## Build and test

After [setting up the toolchain](/development/), run these commands from the repository root. The test runner downloads the web-platform-tests on first use.

```sh
pnpm build # builds quickjs.wasm and extensions/headers/headers.so
pnpm test:wpt headers
```

[Headers]: https://developer.mozilla.org/en-US/docs/Web/API/Headers
[Headers-Headers]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/Headers
[Headers-append]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/append
[Headers-delete]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/delete
[Headers-get]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/get
[Headers-getSetCookie]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/getSetCookie
[Headers-has]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/has
[Headers-set]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/set
[Headers-entries]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/entries
[Headers-keys]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/keys
[Headers-values]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/values
[Headers-forEach]: https://developer.mozilla.org/en-US/docs/Web/API/Headers/forEach
