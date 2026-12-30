---
title: Compact checkpoints
description: Save suspended guest code against a shared baseline and resume it in another process.
---

**Experimental.** Use `vm.experimental_prepareCheckpoint()` when many runs share a script. A [full snapshot](/snapshots/) copies linear memory. A compact checkpoint stores the state reachable from a guest value, global bindings, changes to built-ins and supported pending jobs. This includes suspended `async` functions, generators and captured variables. The checkpoint refers to the prepared script by position instead of copying it for each run.

This example pauses at `await` in one VM and resolves the promise in a different VM:

```typescript
import { QuickJS } from 'quickjs-wasi';

const options = {
  filename: 'example.js',
  code: `
    const gate = Promise.withResolvers();
    const state = { resume: gate.resolve };
    (async () => {
      const x = 40;
      state.answer = x + await gate.promise;
    })();
    state
  `,
};

let bytes: Uint8Array;
{
  using vm = await QuickJS.create(wasmBytes);
  using checkpoint = vm.experimental_prepareCheckpoint(options);
  using state = checkpoint.run();
  vm.executePendingJobs();
  bytes = checkpoint.capture(state);
}

{
  using vm = await QuickJS.create(wasmBytes);
  using checkpoint = vm.experimental_prepareCheckpoint(options);
  using state = checkpoint.restore(bytes); // Do not run the script again.
  using resume = state.getProp('resume');
  using arg = vm.newNumber(2);
  vm.callFunction(resume, vm.undefined, arg).dispose();
  vm.executePendingJobs();
  using answer = state.getProp('answer');
  console.log(answer.toNumber()); // 42
}
```

### Restoring a continuation from a build-time heap snapshot

For a workflow runner, store two artifacts with different lifetimes:

| Artifact | Written | Read |
|---|---|---|
| `baseline.bin` (full heap) | Once per build, after compilation and before execution | By every invocation using that build |
| `run-123.bin` (compact continuation) | When run 123 suspends | When run 123 resumes |

Run [the complete example](https://github.com/vercel-labs/quickjs-wasi/blob/main/examples/checkpoint.mjs) from the repository root after `pnpm build` with Node.js 24 or later. Each command starts a new process:

```sh
node examples/checkpoint.mjs build   # Compile the order function into build/baseline.bin
node examples/checkpoint.mjs start   # Supply a subtotal of 40 and save build/run-123.bin
node examples/checkpoint.mjs resume  # Supply a shipping cost of 2 and print 42
```

**1. Build.** The script evaluates to a function that takes the subtotal and waits for a shipping quote. Snapshot the prepared VM before calling `run()`. Only the build needs the script source.

```typescript
import { readFile, writeFile } from 'node:fs/promises';
import { QuickJS } from 'quickjs-wasi';

const wasmBytes = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const baselinePath = 'build/baseline.bin';
const runPath = 'build/run-123.bin';

{
  using vm = await QuickJS.create(wasmBytes);
  using prepared = vm.experimental_prepareCheckpoint({
    filename: 'order.js',
    code: `
      (subtotal => {
        const gate = Promise.withResolvers();
        const state = { resume: gate.resolve };
        (async () => {
          const shipping = await gate.promise;
          state.total = subtotal + shipping;
        })();
        return state;
      })
    `,
  });
  await writeFile(baselinePath, vm.snapshotBytes());
}
```

**2. Start a run.** Restore a private copy of the build's heap. Calling `experimental_prepareCheckpoint()` **without arguments** reopens its compiled script and reference table. `run()` evaluates the script for this new run. Save only the continuation when the guest is waiting.

```typescript
async function openVM() {
  const baseline = QuickJS.deserializeSnapshot(await readFile(baselinePath));
  return QuickJS.restore(baseline, wasmBytes);
}

{
  using vm = await openVM();
  using checkpoint = vm.experimental_prepareCheckpoint();
  using order = checkpoint.run();
  using subtotal = vm.newNumber(40);
  using state = vm.callFunction(order, vm.undefined, subtotal);
  vm.executePendingJobs();
  await writeFile(runPath, checkpoint.capture(state));
}
```

**3. Resume in another process.** `QuickJS.restore()` recreates the VM from the original build artifact. `checkpoint.restore()` then recovers the suspended run inside that VM. Skip `run()` on this path. Delivering the result and draining jobs lets the suspended function finish with its original subtotal.

```typescript
{
  using vm = await openVM();
  using checkpoint = vm.experimental_prepareCheckpoint();
  using state = checkpoint.restore(await readFile(runPath));
  using resolve = state.getProp('resume');
  using shipping = vm.newNumber(2);
  vm.callFunction(resolve, vm.undefined, shipping).dispose();
  vm.executePendingJobs();
  using total = state.getProp('total');
  console.log(total.toNumber()); // 42
}
```

Keep each run paired with its original build. A warm process can cache the deserialized baseline and compiled WASM module, then call `QuickJS.restore()` for each invocation. Re-register any [host callbacks](/snapshots/#host-callbacks-after-restore) on each restored VM before starting or resuming the run.

### What belongs in the baseline?

Prepare the VM **before** evaluating JavaScript or calling guest functions or constructors. The first `experimental_prepareCheckpoint()` rejects a VM that already ran guest code. Start with `run()` or `restore(bytes)` once per VM. Without `code`, use `vm.evalCode()` after preparation; functions outside the prepared script may include their bytecode in the checkpoint. Preparation requires the `EVAL` intrinsic.

The baseline is for built-ins and stable host references. Create mutable application state **after** preparation. For example, put `globalThis.cache = new Map()` and closures over mutable counters inside `code`. Otherwise their internal state could be confused with an object that already exists in every reader. You can capture repeatedly after resuming.

Every clone starts with the build VM's random state and performance time origin. If runs need distinct random streams or per-run clocks, install host bindings for those before execution and restore their run-specific state on each wake.

Checkpoint bytes can contain executable code. Only restore trusted, authenticated bytes with the same engine build, extensions, intrinsics, source and filename. The compatibility check is not authentication. The experimental format can change between builds. Version 3 rejects earlier checkpoints. Use a fresh VM after a failed restore.

The checkpoint preserves the guest's `Math.random()` position, `performance.timeOrigin`, `Error.stackTraceLimit` and `Error.prepareStackTrace`. Use compatible WASI clocks on both sides: the origin is saved, but the current time still comes from the host. Restoring the same checkpoint twice also repeats the same random sequence.

### What capture preserves

`capture(root)` returns compact bytes for `restore(bytes)`. Each VM owns its memory. A guest `SharedArrayBuffer` and all of its views share one backing store in the restored VM, independent of the original and other restores. For buffers installed by the host before preparation, supply the same bindings in the reader. Restore updates their bytes in place, preserving existing handles.

Capture between guest calls. The job queue belongs to the VM, so a checkpoint can include work outside the supplied root. ES module bindings and unregistered native state can prevent capture. All five built-in extensions (`url`, `encoding`, `headers`, `structured-clone`, and `crypto`) can be loaded in a checkpointed VM; stateless Web Crypto operations (`getRandomValues`, `randomUUID`, `subtle.digest`, etc.) work across checkpoints, while live `CryptoKey` instances are not serializable and cannot cross a checkpoint boundary. If the codec cannot represent the state, `capture()` throws.

Host I/O and host closures live outside the VM. Re-register [host callbacks](/snapshots/#host-callbacks-after-restore) by name. The high-level API refuses capture during a guest call or while `newPromise()`, a bridged host promise or a host observer is pending. Settle each `newPromise()` with `resolve()` or `reject()` before calling `capture()`, even if you disposed its handle. For a portable wait, keep a guest-created resolver on the root as in the example above.

## `CheckpointOptions` and `CheckpointContext`

`code` and `filename` (default `'<checkpoint>'`) identify a shared classic script. `references` optionally supplies a guest array of additional stable objects to recognize by identity. Create it with host APIs such as `vm.hostToHandle([{ marker: 1 }])`. Supply equivalent objects in the same order in each fresh VM. Keep mutable application state out of the baseline.

| Method | Returns | Purpose |
|--------|---------|---------|
| `checkpoint.run()` | `JSValueHandle` | Execute the prepared script and get its completion value |
| `checkpoint.capture(root)` | `Uint8Array` | Save the guest root and execution state |
| `checkpoint.restore(bytes)` | `JSValueHandle` | Recover the root in an identically prepared VM |
| `checkpoint.dispose()` | `void` | Release this context handle; also supports `using` |

For embedders that manage their own globals, the following experimental low-level methods are an alternative to `experimental_prepareCheckpoint()`. Set up the same ordered, stable references before writing or reading. The low-level graph codec does not check the high-level preparation boundary or host promises, or apply changes to public global properties or built-ins. The embedder owns these responsibilities.

| Method | Purpose |
|--------|---------|
| `vm.experimental_setContinuationRealmReferences(values)` | Initialize the baseline with a guest array of distinct shared objects |
| `vm.experimental_getChangedContinuationRealmReferences()` | Get a guest array of indices to check for changed property descriptors, prototype or extensibility |
| `vm.experimental_loadContinuationCode(code, filename)` | Compile a shared script without running it |
| `vm.experimental_runContinuationCode()` | Evaluate the loaded script and return its result handle |
| `vm.experimental_getGlobalLexicalObject()` | Get the bindings for global `let`, `const` and `class` declarations |
| `vm.experimental_restoreGlobalLexicalObject(value)` | Install the restored lexical bindings |
| `vm.experimental_writeContinuation(root)` | Encode the graph and pending jobs to bytes |
| `vm.experimental_readContinuation(bytes)` | Decode trusted bytes and return the root handle |
