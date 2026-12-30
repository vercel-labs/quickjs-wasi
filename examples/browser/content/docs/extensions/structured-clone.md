---
title: Structured clone
description: Copy objects, arrays and cyclic data inside QuickJS.
---

Use [`structuredClone()`][Window-structuredClone] to create a deep copy of a value. The [structured clone algorithm](https://developer.mozilla.org/en-US/docs/Web/API/Web_Workers_API/Structured_clone_algorithm) preserves circular and shared references.

Enable **Clone** in the [playground](/) to try the guest code, or load `quickjs-wasi/structured-clone.so` in Node.js:

```typescript
import { QuickJS } from 'quickjs-wasi';
import { readFile } from 'node:fs/promises';

const wasm = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const structuredCloneSo = await readFile(new URL(import.meta.resolve('quickjs-wasi/structured-clone.so')));

using vm = await QuickJS.create({
  wasm,
  extensions: [{ name: 'structured-clone', wasm: structuredCloneSo }],
});

using result = vm.evalCode(`
  const original = { items: [1] };
  const copy = structuredClone(original);
  copy.items !== original.items
`);
console.log(vm.dump(result));
```

## API

### `structuredClone(value, options?)`

The extension can clone these values:

- Primitives: undefined, null, boolean, number, bigint, string
- [`Date`][js-Date], [`RegExp`][js-RegExp], and [`Boolean`][js-Boolean], [`Number`][js-Number], [`String`][js-String] and [`BigInt`][js-BigInt] objects
- [`ArrayBuffer`][js-ArrayBuffer] (including resizable), [`TypedArray`][js-TypedArray] ([`Uint8Array`][js-Uint8Array], [`Int32Array`][js-Int32Array], [`Float64Array`][js-Float64Array], etc.), [`DataView`][js-DataView]
- [`Map`][js-Map], [`Set`][js-Set]
- [`Array`][js-Array] (including sparse arrays)
- [`Error`][js-Error] objects, including [`TypeError`][js-TypeError] and [`RangeError`][js-RangeError], with their `cause`
- [`DOMException`][DOMException]
- [`CryptoKey`][CryptoKey] from the [crypto extension](/extensions/crypto/)
- Plain objects
- Circular references and shared references (preserved in the clone graph)

`structuredClone()` throws a `DataCloneError` DOMException for these values:

- [`Function`][js-Function], [`Symbol`][js-Symbol], [`Proxy`][js-Proxy], [`SharedArrayBuffer`][js-SharedArrayBuffer], and objects with other internal state, such as [`Promise`][js-Promise], [`WeakMap`][js-WeakMap], [`URL`][URL] and [`Headers`][Headers]

`options.transfer` accepts ArrayBuffers, which are detached afterwards. The clone gets a copy of the bytes.

## Build and test

After [setting up the toolchain](/development/), run these commands from the repository root. The test runner downloads the web-platform-tests on first use.

```sh
pnpm build # builds quickjs.wasm and extensions/structured-clone/structured-clone.so
pnpm test:wpt structured-clone
```

[Window-structuredClone]: https://developer.mozilla.org/en-US/docs/Web/API/Window/structuredClone
[CryptoKey]: https://developer.mozilla.org/en-US/docs/Web/API/CryptoKey
[js-Date]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Date
[js-RegExp]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/RegExp
[js-Boolean]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Boolean
[js-Number]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Number
[js-String]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/String
[js-BigInt]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/BigInt
[js-ArrayBuffer]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/ArrayBuffer
[js-TypedArray]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/TypedArray
[js-Uint8Array]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Uint8Array
[js-Int32Array]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Int32Array
[js-Float64Array]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Float64Array
[js-DataView]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/DataView
[js-Map]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Map
[js-Set]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Set
[js-Array]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Array
[js-Error]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Error
[js-TypeError]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/TypeError
[js-RangeError]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/RangeError
[DOMException]: https://developer.mozilla.org/en-US/docs/Web/API/DOMException
[js-Function]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Function
[js-Symbol]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Symbol
[js-Proxy]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Proxy
[js-SharedArrayBuffer]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/SharedArrayBuffer
[js-Promise]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/Promise
[js-WeakMap]: https://developer.mozilla.org/en-US/docs/Web/JavaScript/Reference/Global_Objects/WeakMap
[URL]: https://developer.mozilla.org/en-US/docs/Web/API/URL
[Headers]: https://developer.mozilla.org/en-US/docs/Web/API/Headers
