import { readFileSync } from 'node:fs';
import { describe, expect, it } from 'vitest';
import { Intrinsics, QuickJS, type JSValueHandle } from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

const wasm = new WebAssembly.Module(wasmBytes);
const extensions = ['url', 'headers', 'encoding'].map(name => ({
  name,
  wasm: new WebAssembly.Module(readFileSync(new URL(`../extensions/${name}/${name}.so`, import.meta.url))),
}));

// Only the original VM executes the application script. A fresh VM receives
// the same input through the same guest function after either kind of restore.
async function exercise(mode: 'uninterrupted' | 'snapshot' | 'checkpoint', script: string) {
  const filename = 'example.js';
  const code = `
    const gate = Promise.withResolvers();
    const state = { resume: gate.resolve };
    ${script}
    state
  `;
  const options = { wasm, extensions };
  const calls: unknown[] = [];
  function record(this: JSValueHandle, value: JSValueHandle) {
    calls.push(value.vm.dump(value));
    return value.vm.undefined;
  }
  function finish(vm: QuickJS, root: JSValueHandle) {
    using resume = root.getProp('resume');
    using arg = vm.newNumber(2);
    vm.callFunction(resume, vm.undefined, arg).dispose();
    vm.executePendingJobs();
    using result = root.getProp('result');
    return { calls, result: vm.dump(result) };
  }

  let bytes: Uint8Array;
  let token: number;
  {
    using vm = await QuickJS.create(options);
    using checkpoint = mode === 'checkpoint' ? vm.prepareCheckpoint({ code, filename }) : undefined;
    using callback = vm.newFunction('record', record);
    vm.global.setProp('record', callback);
    using root = checkpoint ? checkpoint.run() : vm.evalCode(code, filename);
    vm.executePendingJobs();
    if (mode === 'uninterrupted') return finish(vm, root);
    if (checkpoint) {
      bytes = checkpoint.capture(root);
    } else {
      token = vm.exportHandle(root);
      bytes = vm.snapshotBytes();
    }
  }
  if (mode === 'snapshot') {
    using vm = await QuickJS.restore(QuickJS.deserializeSnapshot(bytes), options);
    vm.registerHostCallback('record', record);
    using root = vm.importHandle(token!);
    return finish(vm, root);
  }
  using vm = await QuickJS.create(options);
  vm.registerHostCallback('record', record);
  using checkpoint = vm.prepareCheckpoint({ code, filename });
  using root = checkpoint.restore(bytes);
  return finish(vm, root);
}

describe('checkpoint parity with uninterrupted execution and full snapshots', () => {
  it.each([
    {
      name: 'private fields, shared mutable captures and global identity',
      script: `
        class Counter { #n = 40; add(n) { return this.#n += n; } }
        const counter = new Counter();
        let calls = 0;
        globalThis.alias = counter;
        (async () => {
          const local = counter;
          const add = n => { calls++; return local.add(n); };
          record(add(1));
          const n = await gate.promise;
          record([local === counter, local === globalThis.alias, add(n)]);
          state.result = calls;
        })();
      `,
      expected: { calls: [41, [true, true, 43]], result: 2 },
    },
    {
      name: 'rejection, finally and the order of promise reactions',
      script: `
        gate.promise.then(n => { record(n); throw new Error('failed'); })
          .catch(error => record(error.message))
          .finally(() => { record('finally'); state.result = 'done'; });
        gate.promise.then(() => record('second'));
      `,
      expected: { calls: [2, 'second', 'failed', 'finally'], result: 'done' },
    },
    {
      name: 'live iterators, a frozen regexp, a WeakMap and resizable views',
      script: `
        (async () => {
          const key = {};
          const map = new WeakMap([[key, 'hit']]);
          const gen = (function* () { yield 1; yield 2; })();
          const matches = 'A1B2'.matchAll(/[0-9]/g);
          const re = Object.freeze(/x/g);
          const buf = new ArrayBuffer(4, { maxByteLength: 16 });
          const view = new Uint8Array(buf);
          record([gen.next().value, matches.next().value[0]]);
          await gate.promise;
          buf.resize(8);
          state.result = [map.get(key), gen.next().value, matches.next().value[0],
            Object.isFrozen(re), view.buffer === buf, view.length, buf.maxByteLength];
        })();
      `,
      expected: { calls: [[1, '1']], result: ['hit', 2, '2', true, true, 8, 16] },
    },
    {
      name: 'native objects including a partially consumed UTF-8 sequence',
      script: `
        (async () => {
          const url = new URL('https://example.org/?page=1');
          const params = new URLSearchParams(url.search);
          const headers = new Headers({ 'X-Page': 'old' });
          const encoder = new TextEncoder();
          const decoder = new TextDecoder();
          decoder.decode(new Uint8Array([0xe2]), { stream: true });
          params.set('page', String(await gate.promise));
          url.search = params.toString();
          headers.set('X-Page', url.search);
          record(headers.get('x-page'));
          state.result = [decoder.decode(new Uint8Array([0x82, 0xac])), encoder.encode('€').length];
        })();
      `,
      expected: { calls: ['?page=2'], result: ['€', 3] },
    },
    {
      name: 'UTF-8 decoders after a truncated sequence is flushed',
      script: `
        (async () => {
          const decoder = new TextDecoder();
          const fatal = new TextDecoder('utf-8', { fatal: true });
          const truncated = new Uint8Array([0xe2, 0x82]);
          record(decoder.decode(truncated));
          fatal.decode(truncated, { stream: true });
          try { fatal.decode(); } catch (error) { record(error.name); }
          await gate.promise;
          const complete = new Uint8Array([0xe2, 0x82, 0xac]);
          state.result = [decoder.decode(complete), fatal.decode(complete)];
        })();
      `,
      expected: { calls: ['\uFFFD', 'TypeError'], result: ['€', '€'] },
    },
    {
      name: 'property order, getters, symbols and changes to hidden prototypes',
      script: `
        let reads = 0;
        const tag = Symbol('tag');
        const abs = Math.abs;
        delete Math.abs;
        Object.defineProperty(Math, 'abs', { value: abs });
        Object.defineProperty(globalThis, 'value', { get() { return ++reads; } });
        Object.getPrototypeOf([].values())[tag] = state;
        Object.preventExtensions(Math);
        Object.getOwnPropertyDescriptor = undefined;
        gate.promise.then(() => {
          state.result = [value, [].values()[tag] === state, Object.isExtensible(Math),
            Object.getOwnPropertyNames(Math).at(-1), typeof Object.getOwnPropertyDescriptor];
        });
      `,
      expected: { calls: [], result: [1, true, false, 'abs', 'undefined'] },
    },
  ])('$name', async ({ script, expected }) => {
    const original = await exercise('uninterrupted', script);
    expect(original).toEqual(expected);
    expect(await exercise('snapshot', script)).toEqual(original);
    expect(await exercise('checkpoint', script)).toEqual(original);
  });
});

it('shares a prepared image across independent runs and multiple checkpoints', async () => {
  using initial = await QuickJS.create(wasm);
  using prepared = initial.prepareCheckpoint({
    code: `
      let count = 0;
      globalThis.started = (globalThis.started || 0) + 1;
      ({ next: () => [++count, started] })
    `,
  });
  const image = QuickJS.deserializeSnapshot(initial.snapshotBytes());
  async function next(bytes?: Uint8Array) {
    using vm = await QuickJS.restore(image, wasm);
    using checkpoint = vm.prepareCheckpoint();
    using root = bytes ? checkpoint.restore(bytes) : checkpoint.run();
    using fn = root.getProp('next');
    using result = vm.callFunction(fn, root);
    return { result: vm.dump(result), bytes: checkpoint.capture(root) };
  }
  const first = await next();
  expect(first.result).toEqual([1, 1]);
  const second = await next(first.bytes);
  expect(second.result).toEqual([2, 1]);
  expect((await next(second.bytes)).result).toEqual([3, 1]);
  expect((await next(first.bytes)).result).toEqual([2, 1]);
  expect((await next()).result).toEqual([1, 1]);
});

it('preserves queued jobs and aliases even without a preloaded script', async () => {
  let bytes: Uint8Array;
  {
    using vm = await QuickJS.create(wasm);
    using checkpoint = vm.prepareCheckpoint();
    using root = vm.evalCode(`
      const state = { n: 0 };
      Promise.resolve().then(() => ++state.n);
      state
    `);
    bytes = checkpoint.capture(root);
  }
  using vm = await QuickJS.create(wasm);
  using checkpoint = vm.prepareCheckpoint();
  using root = checkpoint.restore(bytes);
  expect(vm.executePendingJobs()).toBe(1);
  expect(vm.dump(root)).toEqual({ n: 1 });
  expect(() => checkpoint.restore(bytes)).toThrow('fresh VM');
});

it('resolves extra references by identity in a VM with optional intrinsics disabled', async () => {
  const options = { wasm, intrinsics: Intrinsics.ALL & ~Intrinsics.MAP_SET & ~Intrinsics.REGEXP };
  let bytes: Uint8Array;
  {
    using vm = await QuickJS.create(options);
    using references = vm.evalCode('[{ marker: 1 }]');
    using context = vm.prepareCheckpoint({ references });
    using original = references.getProp('0');
    bytes = context.capture(original);
  }
  using vm = await QuickJS.create(options);
  using references = vm.evalCode('[{ marker: 1 }]');
  using context = vm.prepareCheckpoint({ references });
  using expected = references.getProp('0');
  using restored = context.restore(bytes);
  expect(restored.identity).toBe(expected.identity);
});

it('rejects incompatible code, foreign and disposed handles, and stale contexts', async () => {
  using vm = await QuickJS.create(wasm);
  using other = await QuickJS.create(wasm);
  const checkpoint = vm.withScope(() => vm.prepareCheckpoint({ code: '({ n: 1 })' }));
  using root = checkpoint.run();
  const bytes = checkpoint.capture(root);
  expect(() => checkpoint.capture(other.global)).toThrow('root handle');
  root.dispose();
  expect(() => checkpoint.capture(root)).toThrow('root handle');
  expect(() => vm.prepareCheckpoint({ code: '2' })).toThrow('already prepared');
  expect(() => vm.setContinuationRealmReferences(vm.global)).toThrow('already prepared');
  checkpoint.dispose();
  expect(() => checkpoint.run()).toThrow('disposed');
  using reader = other.prepareCheckpoint({ code: '({ n: 2 })' });
  expect(() => reader.restore(bytes)).toThrow('do not match');
});
