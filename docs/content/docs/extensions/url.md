---
title: URL
description: Parse URLs and edit query strings with URL and URLSearchParams.
---

Parse URLs with [`URL`][URL] and edit query strings with [`URLSearchParams`][URLSearchParams]. The extension uses [ada-url](https://github.com/ada-url/ada), the same URL parser as Node.js.

Enable **URL** in the [playground](/) to try the guest code, or load `quickjs-wasi/url.so` in Node.js:

```typescript
import { QuickJS } from 'quickjs-wasi';
import { readFile } from 'node:fs/promises';

const wasm = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const urlSo = await readFile(new URL(import.meta.resolve('quickjs-wasi/url.so')));

using vm = await QuickJS.create({
  wasm,
  extensions: [{ name: 'url', wasm: urlSo }],
});

using result = vm.evalCode(`
  new URL('https://example.com/api?key=value').searchParams.get('key')
`);
console.log(vm.dump(result));
```

## API

### `URL`

- Constructor: [`new URL(url)`][URL-URL], `new URL(url, base)` (full base URL resolution support)
- Getters/Setters: `href`, `protocol`, `username`, `password`, `host`, `hostname`, `port`, `pathname`, `search`, `hash`
- Read-only: `origin`, `searchParams` (linked: changing either one updates the other)
- Methods: [`toString()`][URL-toString], [`toJSON()`][URL-toJSON]
- Static: [`URL.canParse(url [, base])`][URL-canParse_static], [`URL.parse(url [, base])`][URL-parse_static] (returns `null` instead of throwing)
- Full WHATWG compliance: percent-encoding, IDNA hostname normalization, default port stripping, path normalization

### `URLSearchParams`

- Constructor: [`new URLSearchParams(init)`][URLSearchParams-URLSearchParams] with a query string, an object, or an iterable of `[name, value]` pairs
- Methods: [`get()`][URLSearchParams-get], [`getAll()`][URLSearchParams-getAll], [`set()`][URLSearchParams-set], [`has(key [, value])`][URLSearchParams-has], [`delete(key [, value])`][URLSearchParams-delete], [`append()`][URLSearchParams-append], [`sort()`][URLSearchParams-sort], [`toString()`][URLSearchParams-toString], [`forEach()`][URLSearchParams-forEach], [`entries()`][URLSearchParams-entries], [`keys()`][URLSearchParams-keys], [`values()`][URLSearchParams-values]
- Property: `size`
- `[Symbol.iterator]`: aliased to `entries()`, enabling `for...of` iteration. Iterators are live
- Full WHATWG compliance: proper percent-encoding (spaces as `+`), key sorting

## Build and test

After [setting up the toolchain](/development/), run these commands from the repository root. The test runner downloads the web-platform-tests on first use.

```sh
pnpm build # builds quickjs.wasm and extensions/url/url.so
pnpm test:wpt url
```

[URL]: https://developer.mozilla.org/en-US/docs/Web/API/URL
[URLSearchParams]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams
[URL-URL]: https://developer.mozilla.org/en-US/docs/Web/API/URL/URL
[URL-toString]: https://developer.mozilla.org/en-US/docs/Web/API/URL/toString
[URL-toJSON]: https://developer.mozilla.org/en-US/docs/Web/API/URL/toJSON
[URL-canParse_static]: https://developer.mozilla.org/en-US/docs/Web/API/URL/canParse_static
[URL-parse_static]: https://developer.mozilla.org/en-US/docs/Web/API/URL/parse_static
[URLSearchParams-URLSearchParams]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/URLSearchParams
[URLSearchParams-get]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/get
[URLSearchParams-getAll]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/getAll
[URLSearchParams-set]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/set
[URLSearchParams-has]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/has
[URLSearchParams-delete]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/delete
[URLSearchParams-append]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/append
[URLSearchParams-sort]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/sort
[URLSearchParams-toString]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/toString
[URLSearchParams-forEach]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/forEach
[URLSearchParams-entries]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/entries
[URLSearchParams-keys]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/keys
[URLSearchParams-values]: https://developer.mozilla.org/en-US/docs/Web/API/URLSearchParams/values
