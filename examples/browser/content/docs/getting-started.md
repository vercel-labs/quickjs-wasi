---
title: Getting started
description: Install quickjs-wasi, load the WebAssembly binary and evaluate JavaScript in Node.js or a browser.
---

Run JavaScript inside a QuickJS virtual machine (VM) from a host application. To try guest code without installing anything, open the [browser playground](/). The examples below run in the **host**, which creates and controls the VM.

## Install

```sh
npm install quickjs-wasi
```

The package includes `quickjs.wasm`. Your application loads it from disk or the network, then passes the bytes or a compiled `WebAssembly.Module` to `QuickJS.create()`.

## Run code in Node.js

Save this example as `example.mjs` and run `node example.mjs` with Node.js 24 or later.

```js
import { readFile } from 'node:fs/promises';
import { QuickJS } from 'quickjs-wasi';

const wasmBytes = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
using vm = await QuickJS.create(wasmBytes);
using result = vm.evalCode('6 * 7');
console.log(result.toNumber()); // 42
```

`evalCode()` returns a handle to a value inside the VM. `using` releases the handle and then the VM when the scope ends. In environments without `using`, call `dispose()` in a `finally` block.

The guides use `QuickJS` and `wasmBytes` from this example. If you create several VMs, compile the bytes once with `WebAssembly.compile(wasmBytes)` and pass the resulting module to each VM.

## Run code in a browser

With Vite, import the binary as a URL. For other setups, serve `quickjs.wasm` with the `application/wasm` content type and replace `wasmUrl` with its URL.

```js
import { QuickJS } from 'quickjs-wasi';
import wasmUrl from 'quickjs-wasi/quickjs.wasm?url';

const wasm = await WebAssembly.compileStreaming(fetch(wasmUrl));
const vm = await QuickJS.create({ wasm });
try {
  const answer = vm.evalCode('6 * 7').consume(value => value.toNumber());
  console.log(answer); // 42
} finally {
  vm.dispose();
}
```

Guest code runs in its own global scope. Use [host functions](/host-functions/) to expose application behavior or [native extensions](/extensions/) to add APIs such as `URL`.

## Save and restore a VM

Replace the last three lines of the Node.js example with this code. The second VM picks up the counter where the first VM left it.

```js
let bytes;
{
  using vm = await QuickJS.create(wasmBytes);
  using initial = vm.evalCode('globalThis.count = 41');
  bytes = vm.snapshotBytes();
}

const snapshot = QuickJS.deserializeSnapshot(bytes);
using restored = await QuickJS.restore(snapshot, wasmBytes);
using result = restored.evalCode('++count');
console.log(result.toNumber()); // 42
```

See [Snapshot and restore](/snapshots/) to resume pending promises and reconnect host callbacks.
