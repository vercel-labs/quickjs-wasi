---
title: URL
description: Parse URLs and edit query strings with URL and URLSearchParams.
---

A fully WHATWG URL Standard compliant implementation of `URL` and `URLSearchParams`, backed by the [ada-url](https://github.com/ada-url/ada) library (the same URL parser used by Node.js).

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

- Constructor: `new URL(url)`, `new URL(url, base)` (full base URL resolution support)
- Getters/Setters: `href`, `protocol`, `username`, `password`, `host`, `hostname`, `port`, `pathname`, `search`, `hash`
- Read-only: `origin`, `searchParams` (linked: changing either one updates the other)
- Methods: `toString()`, `toJSON()`
- Static: `URL.canParse(url [, base])`, `URL.parse(url [, base])` (returns `null` instead of throwing)
- Full WHATWG compliance: percent-encoding, IDNA hostname normalization, default port stripping, path normalization

### `URLSearchParams`

- Constructor: `new URLSearchParams(init)` with a query string, an object, or an iterable of `[name, value]` pairs
- Methods: `get()`, `getAll()`, `set()`, `has(key [, value])`, `delete(key [, value])`, `append()`, `sort()`, `toString()`, `forEach()`, `entries()`, `keys()`, `values()`
- Property: `size`
- `[Symbol.iterator]`: aliased to `entries()`, enabling `for...of` iteration. Iterators are live
- Full WHATWG compliance: proper percent-encoding (spaces as `+`), key sorting

## Build and test

After [setting up the toolchain](/development/), run these commands from the repository root. The test runner downloads the web-platform-tests on first use.

```sh
pnpm build # builds quickjs.wasm and extensions/url/url.so
pnpm test:wpt url
```
