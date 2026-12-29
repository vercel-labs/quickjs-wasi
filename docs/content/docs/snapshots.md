---
title: Snapshot and restore
description: Save a running VM and restore it in another WebAssembly instance.
---

Save the VM's memory, including pending promises, and restore it in a fresh WebAssembly instance. Start with `QuickJS` and `wasmBytes` from [Getting started](/getting-started/).

Use `vm.snapshotBytes()` for storage. It produces the same bytes as `QuickJS.serializeSnapshot(vm.snapshot())` without an intermediate heap copy. `vm.getLinearMemorySize()` gives a lower bound on the serialized size without capturing the heap.

```typescript
import { readFile, writeFile } from 'node:fs/promises';
import { QuickJS } from 'quickjs-wasi';

const wasmBytes = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
let bytes: Uint8Array;

{
  using vm = await QuickJS.create(wasmBytes);

  // Build up some state, including a pending promise
  vm.evalCode(`
    globalThis.counter = 0;

    let __resolve;
    globalThis.pendingWork = new Promise(r => { __resolve = r; });
    globalThis.__resolve = __resolve;

    globalThis.pendingWork.then(value => {
      globalThis.counter = value;
    });
  `).dispose();
  vm.executePendingJobs();

  bytes = vm.snapshotBytes();
}

await writeFile('run-123.snapshot', bytes);

// ... time passes, maybe a different process entirely ...

// Deserialize and restore
const loaded = await readFile('run-123.snapshot');
const restored = QuickJS.deserializeSnapshot(loaded);

{
  using vm = await QuickJS.restore(restored, wasmBytes);

  // The pending promise still exists; resolve it
  using resolve = vm.global.getProp('__resolve');
  using arg = vm.newNumber(42);
  vm.callFunction(resolve, vm.undefined, arg).dispose();
  vm.executePendingJobs();

  // The .then handler ran in the restored VM
  using counter = vm.global.getProp('counter');
  console.log(counter.toNumber()); // 42
}
```

If the VM uses [native extensions](/extensions/#restore-a-vm-with-extensions), supply the original extension binaries in the same order when restoring.

## Host callbacks after restore

Host functions registered with `newFunction()` are keyed by their name, which gets baked into the snapshot. After restoring, re-register the callbacks by name:

```typescript
let snapshot: Snapshot;

{
  using vm = await QuickJS.create(wasmBytes);
  using fn = vm.newFunction('hostAdd', (...args) => {
    return vm.newNumber(args[0].toNumber() + args[1].toNumber());
  });
  vm.setProp(vm.global, 'hostAdd', fn);
  snapshot = vm.snapshot();
}

{
  // After restore, re-register by name
  using vm = await QuickJS.restore(snapshot, wasmBytes);
  vm.registerHostCallback('hostAdd', (...args) => {
    return vm.newNumber(args[0].toNumber() + args[1].toNumber());
  });

  // hostAdd() works again
  using result = vm.evalCode('hostAdd(100, 200)');
  console.log(result.toNumber()); // 300
}
```

Note: each call to `newFunction()` must use a unique name. Attempting to register two host functions with the same name will throw an error.

For many runs of the same script, see [Compact checkpoints](/checkpoints/).
