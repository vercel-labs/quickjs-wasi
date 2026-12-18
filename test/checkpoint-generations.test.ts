import fc from 'fast-check';
import { expect, it } from 'vitest';
import { QuickJS, type JSValueHandle, type Snapshot } from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

const wasm = new WebAssembly.Module(wasmBytes);
const operations = fc.array(fc.tuple(
  fc.constantFrom('insert', 'delete', 'next', 'write', 'resize', 'define', 'remove', 'race', 'throw'),
  fc.integer({ min: 0, max: 7 }),
), { minLength: 2, maxLength: 6 });

// Each command wakes the same async frame. Mix operations across boundaries:
// an iterator can outlive a deletion; a getter can close over a mutated cell;
// two aliases of a resizable buffer can observe writes from different VMs.
const code = `
  const state = {};
  (async () => {
    class Counter { #n = 0; add(n) { this.#n += n; } get value() { return this.#n; } }
    const counter = new Counter();
    const key = Symbol('count');
    const map = new Map([[0, counter]]);
    const proxy = new Proxy(map, { get(target, prop) { return target[prop]; } });
    const cursor = map.keys();
    const bytes = new Uint8Array(new ArrayBuffer(8, { maxByteLength: 16 }));
    const alias = new DataView(bytes.buffer);
    async function* read() { while (true) yield cursor.next(); }
    const stream = read();
    for (;;) {
      const command = await new Promise(resolve => { state.resume = resolve; });
      if (!command) return counter.value;
      const [op, n] = command;
      let observed = null;
      try {
        switch (op) {
          case 'insert': map.set(n, counter); break;
          case 'delete': map.delete(n); break;
          case 'next': observed = (await stream.next()).value; break;
          case 'write': bytes[n] = counter.value; break;
          case 'resize': bytes.buffer.resize(n + 1); break;
          case 'define':
            Object.defineProperty(Math, key, { get: () => n + counter.value, configurable: true });
            break;
          case 'remove': delete Math[key]; break;
          case 'race': observed = await Promise.race([Promise.resolve(n), Promise.resolve(-1)]); break;
          case 'throw': throw new Error('step ' + n);
        }
      } catch (err) {
        if (op !== 'throw') throw err;
        observed = err.message;
      } finally {
        counter.add(n);
      }
      state.trace = JSON.stringify([observed, counter.value, [...map.keys()], proxy.size,
        [...map.values()].every(v => v === counter), Math[key], alias.byteLength, [...bytes]]);
    }
  })().then(value => state.trace = 'done:' + value, error => state.trace = 'failed:' + error);
  state
`;

function advance(vm: QuickJS, root: JSValueHandle, command: unknown): string {
  using resume = root.getProp('resume');
  using arg = vm.hostToHandle(command);
  vm.callFunction(resume, vm.undefined, arg).dispose();
  vm.executePendingJobs();
  using trace = root.getProp('trace');
  return trace.toString();
}

it('preserves observable results through generated sequences of cold resumes', async () => {
  using base = await QuickJS.create(wasm);
  using prepared = base.experimental_prepareCheckpoint({ code });
  const image = base.snapshot();

  await fc.assert(fc.asyncProperty(operations, async commands => {
    using live = await QuickJS.create(wasm);
    using original = live.evalCode(code);
    let heap: Snapshot;
    let token: number;
    let bytes: Uint8Array;
    {
      using vm = await QuickJS.restore(image, wasm);
      using checkpoint = vm.experimental_prepareCheckpoint();
      using root = checkpoint.run();
      token = vm.exportHandle(root);
      heap = vm.snapshot();
      bytes = checkpoint.capture(root);
    }
    for (const [index, command] of [...commands, null].entries()) {
      const expected = advance(live, original, command);
      expect(expected).toMatch(command ? /^\[/ : /^done:/);

      using full = await QuickJS.restore(heap, wasm);
      using fullRoot = full.importHandle(token);
      expect(advance(full, fullRoot, command)).toBe(expected);

      // Alternate a freshly compiled reader and a clone of the original image.
      using compact = index % 2 ? await QuickJS.create(wasm) : await QuickJS.restore(image, wasm);
      using checkpoint = compact.experimental_prepareCheckpoint(index % 2 ? { code } : undefined);
      using root = checkpoint.restore(bytes);
      expect(advance(compact, root, command)).toBe(expected);
      if (command) {
        heap = full.snapshot();
        bytes = checkpoint.capture(root);
      }
    }
  }), {
    seed: Number(process.env.CHECKPOINT_SEED ?? 6177),
    numRuns: Number(process.env.CHECKPOINT_RUNS ?? 64),
  });
}, 60_000);
