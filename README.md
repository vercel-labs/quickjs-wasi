# quickjs-wasi

Run JavaScript in an isolated WebAssembly VM. Save the VM, including pending promises, and resume it in another process.

<p>
  <a href="https://vercel.com/labs"><img alt="Vercel Labs" src="https://img.shields.io/badge/Vercel-Labs-0a0a0a.svg?style=for-the-badge&amp;logo=Vercel&amp;labelColor=000000" height="28"></a>
  <a href="https://www.npmjs.com/package/quickjs-wasi"><img alt="npm version" src="https://img.shields.io/npm/v/quickjs-wasi.svg?style=for-the-badge&amp;labelColor=000000" height="28"></a>
  <a href="./LICENSE"><img alt="MIT license" src="https://img.shields.io/github/license/vercel-labs/quickjs-wasi.svg?style=for-the-badge&amp;labelColor=000000" height="28"></a>
</p>

**[Try the browser playground](https://quickjs-wasi.labs.vercel.dev/)** · [Documentation](https://quickjs-wasi.labs.vercel.dev/getting-started/) · [API reference](https://quickjs-wasi.labs.vercel.dev/api/)

## Install

```sh
npm install quickjs-wasi
```

## Quick start

Run this example as an ES module in Node.js 24 or later:

```js
import { readFile } from 'node:fs/promises';
import { QuickJS } from 'quickjs-wasi';

const wasm = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
using vm = await QuickJS.create(wasm);
using result = vm.evalCode('6 * 7');
console.log(result.toNumber()); // 42
```

Each VM runs [QuickJS-NG](https://github.com/quickjs-ng/quickjs) in its own WebAssembly instance. The package includes the WASM binary. You can also [load it in a browser](https://quickjs-wasi.labs.vercel.dev/getting-started/#run-code-in-a-browser).

## Documentation

- [Host functions](https://quickjs-wasi.labs.vercel.dev/host-functions/) and [ES modules](https://quickjs-wasi.labs.vercel.dev/modules/)
- [Snapshot and restore](https://quickjs-wasi.labs.vercel.dev/snapshots/) and [compact checkpoints](https://quickjs-wasi.labs.vercel.dev/checkpoints/)
- [Runtime limits](https://quickjs-wasi.labs.vercel.dev/runtime/) and [native extensions](https://quickjs-wasi.labs.vercel.dev/extensions/)
- [Build from source](https://quickjs-wasi.labs.vercel.dev/development/) and [changelog](./CHANGELOG.md)

## License

[MIT](./LICENSE) © 2026 Vercel, Inc. QuickJS-NG and other third-party components retain their own license notices.
