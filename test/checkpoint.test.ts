import { readFileSync } from 'node:fs';
import { describe, expect, it } from 'vitest';
import {
  Intrinsics,
  QuickJS,
  type JSValueHandle,
  type Snapshot,
} from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

const wasm = new WebAssembly.Module(wasmBytes);
const extensions = ['url', 'headers', 'encoding'].map(name => ({
  name,
  wasm: new WebAssembly.Module(readFileSync(new URL(`../extensions/${name}/${name}.so`, import.meta.url))),
}));

// Only the original VM executes the application script. A fresh VM receives
// the same input through the same guest function after either kind of restore.
async function exercise(mode: 'uninterrupted' | 'snapshot' | 'checkpoint' | 'clone', script: string) {
  const filename = 'example.js';
  const code = `
    const gate = Promise.withResolvers();
    const state = { resume: gate.resolve };
    ${script}
    state
  `;
  let clock = 1_000_000;
  let monotonicEpoch = 0;
  const options = {
    wasm, extensions,
    wasi: (memory: WebAssembly.Memory) => ({
      random_get(ptr: number, len: number) {
        new Uint8Array(memory.buffer, ptr, len).fill(0x42);
        return 0;
      },
      clock_time_get(id: number, _precision: bigint, ptr: number) {
        const time = id === 1 ? clock - monotonicEpoch : clock;
        new DataView(memory.buffer).setBigUint64(ptr, BigInt(time) * 1_000_000n, true);
        return 0;
      },
    }),
  };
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
  let baseline: Snapshot | undefined;
  {
    using vm = await QuickJS.create(options);
    using checkpoint = mode === 'checkpoint' || mode === 'clone'
      ? vm.experimental_prepareCheckpoint({ code, filename })
      : undefined;
    if (mode === 'clone') baseline = vm.snapshot();
    clock += 2_000;
    using callback = vm.newFunction('record', record);
    vm.global.setProp('record', callback);
    using root = checkpoint ? checkpoint.run() : vm.evalCode(code, filename);
    vm.executePendingJobs();
    clock += 7_000;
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
  // A checkpoint can move to a host with a different monotonic clock epoch.
  monotonicEpoch = clock;
  using vm = baseline ? await QuickJS.restore(baseline, options) : await QuickJS.create(options);
  vm.registerHostCallback('record', record);
  using checkpoint = vm.experimental_prepareCheckpoint(baseline ? undefined : { code, filename });
  using root = checkpoint.restore(bytes);
  return finish(vm, root);
}

describe('checkpoint parity with uninterrupted execution and full snapshots', () => {
  it.each([
    {
      name: 'SharedArrayBuffer keeps its brand and overlapping views across an await',
      script: `
        (async () => {
          const buffer = new SharedArrayBuffer(16);
          const bytes = new Uint8Array(buffer, 2, 8);
          const view = new DataView(buffer, 4, 4);
          bytes[2] = 40;
          const n = await gate.promise;
          view.setUint8(0, view.getUint8(0) + n);
          state.result = [buffer instanceof SharedArrayBuffer, buffer === bytes.buffer,
            buffer === view.buffer, bytes.byteOffset, view.byteOffset, bytes[2]];
        })();
      `,
      expected: { calls: [], result: [true, true, true, 2, 4, 42] },
    },
    {
      name: 'error settings, closure identity and private fields on shared objects',
      script: `
        const value = 'x'.repeat(97);
        class Marker extends class { constructor(obj) { return obj; } } {
          #value = value;
          static read(obj) { return obj.#value; }
        }
        new Marker(globalThis);
        new Marker(Math);
        Error.stackTraceLimit = 1;
        const format = () => 'formatted';
        Error.prepareStackTrace = format;
        gate.promise.then(() => {
          state.result = [Error.stackTraceLimit, Error.prepareStackTrace === format,
            new Error('x').stack, Marker.read(globalThis) === value, Marker.read(Math) === value];
        });
      `,
      expected: { calls: [], result: [1, true, 'formatted', true, true] },
    },
    {
      name: 'time origin and elapsed time after moving to another VM',
      script: `
        const start = performance.now();
        const perf = performance;
        gate.promise.then(() => {
          state.result = [perf === performance, performance.timeOrigin, perf.now() - start];
        });
      `,
      expected: { calls: [], result: [true, 1_000_000, 7_000] },
    },
    {
      name: 'a concat iterator closed by abrupt completion with inputs remaining',
      script: `
        let calls = 0;
        const iterator = Iterator.concat({
          [Symbol.iterator]() {
            if (!calls++) throw new Error('first');
            return [42].values();
          }
        });
        try { iterator.next(); } catch (err) { record(err.message); }
        gate.promise.then(() => { state.result = [iterator.next().done, calls]; });
      `,
      expected: { calls: ['first'], result: [true, 1] },
    },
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
      name: 'a URL linked to its search params, and live iterators',
      script: `
        (async () => {
          const url = new URL('https://example.org/?page=1&sort=up');
          const { searchParams } = url;
          const params = searchParams.entries();
          const headers = new Headers({ a: '1', c: '3' });
          const names = headers.keys();
          record([params.next().value, names.next().value]);
          searchParams.set('page', String(await gate.promise));
          searchParams.append('new', 'yes');
          headers.append('b', '2');
          record([url.searchParams === searchParams, url.search]);
          url.search = '?replaced=1&also=2';
          state.result = [[...params], [...names], String(searchParams),
            String(params), Object.getPrototypeOf(params) === Object.getPrototypeOf(searchParams.keys())];
        })();
      `,
      expected: {
        calls: [[['page', '1'], 'a'], [true, '?page=2&sort=up&new=yes']],
        result: [[['also', '2']], ['b', 'c'], 'replaced=1&also=2', '[object URLSearchParams Iterator]', true],
      },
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
    expect(await exercise('clone', script)).toEqual(original);
  });
});

it('continues the same random stream across both compact restore paths', async () => {
  const code = `
    record(Math.random());
    gate.promise.then(() => { state.result = [Math.random(), Math.random()]; });
  `;
  const live = await exercise('uninterrupted', code);
  expect(live.result).toEqual([expect.any(Number), expect.any(Number)]);
  expect(live.result).not.toContain(live.calls[0]);
  for (const mode of ['snapshot', 'checkpoint', 'clone'] as const) {
    expect(await exercise(mode, code)).toEqual(live);
  }
});

it('shares a prepared image across independent runs and multiple checkpoints', async () => {
  using initial = await QuickJS.create(wasm);
  using prepared = initial.experimental_prepareCheckpoint({
    code: `
      let count = 0;
      globalThis.started = (globalThis.started || 0) + 1;
      ({ next: () => [++count, started] })
    `,
  });
  const image = QuickJS.deserializeSnapshot(initial.snapshotBytes());
  async function next(bytes?: Uint8Array) {
    using vm = await QuickJS.restore(image, wasm);
    using checkpoint = vm.experimental_prepareCheckpoint();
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
    using checkpoint = vm.experimental_prepareCheckpoint();
    using root = vm.evalCode(`
      const state = { n: 0 };
      Promise.resolve().then(() => ++state.n);
      state
    `);
    bytes = checkpoint.capture(root);
  }
  using vm = await QuickJS.create(wasm);
  using checkpoint = vm.experimental_prepareCheckpoint();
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
    using references = vm.hostToHandle([{ marker: 1 }]);
    using context = vm.experimental_prepareCheckpoint({ references });
    using original = references.getProp('0');
    bytes = context.capture(original);
  }
  using vm = await QuickJS.create(options);
  using references = vm.hostToHandle([{ marker: 1 }]);
  using context = vm.experimental_prepareCheckpoint({ references });
  using expected = references.getProp('0');
  using restored = context.restore(bytes);
  expect(restored.identity).toBe(expected.identity);
});

it('rejects late preparation and preserves mutable globals created after preparation', async () => {
  const setup = `
    globalThis.cache = new Map();
    globalThis.inc = (() => { let count = 0; return () => ++count; })();
  `;
  using late = await QuickJS.create(wasm);
  late.evalCode(setup).dispose();
  expect(() => late.experimental_prepareCheckpoint()).toThrow('before running guest code');
  using copy = await QuickJS.restore(late.snapshot(), wasm);
  expect(() => copy.experimental_prepareCheckpoint()).toThrow('before running guest code');

  const script = `${setup}
    cache.set('key', 42);
    record(inc());
    gate.promise.then(() => { state.result = [inc(), cache.get('key')]; });
  `;
  for (const mode of ['uninterrupted', 'snapshot', 'checkpoint', 'clone'] as const) {
    expect(await exercise(mode, script)).toEqual({ calls: [1], result: [2, 42] });
  }
});

it('copies a shared backing store once per VM, including when only a view is reachable', async () => {
  using source = await QuickJS.create(wasm);
  using checkpoint = source.experimental_prepareCheckpoint();
  using root = source.evalCode('new Uint8Array(new SharedArrayBuffer(8)).fill(41)');
  const bytes = checkpoint.capture(root);
  for (let i = 0; i < 2; i++) {
    using vm = await QuickJS.create(wasm);
    using reader = vm.experimental_prepareCheckpoint();
    using view = reader.restore(bytes);
    vm.global.setProp('view', view);
    using result = vm.evalCode('view.buffer instanceof SharedArrayBuffer && ++view[0]');
    expect(result.toNumber()).toBe(42);
  }
  expect(root.toUint8Array()[0]).toBe(41);
});

it('restores a preinstalled buffer in place and reconnects guest views', async () => {
  using vm = await QuickJS.create(wasm);
  using buffer = vm.newArrayBuffer(new Uint8Array([0, 0]));
  vm.global.setProp('input', buffer);
  const code = `const view = new Uint8Array(input); view[1] = 42; ({ view, input })`;
  using checkpoint = vm.experimental_prepareCheckpoint({ code });
  using root = checkpoint.run();
  const bytes = checkpoint.capture(root);
  using reader = await QuickJS.create(wasm);
  using original = reader.newArrayBuffer(new Uint8Array([0, 0]));
  reader.global.setProp('input', original);
  using dest = reader.experimental_prepareCheckpoint({ code });
  using restored = dest.restore(bytes);
  using input = restored.getProp('input');
  using view = restored.getProp('view');
  expect(input.identity).toBe(original.identity);
  expect(view.toUint8Array()).toEqual(new Uint8Array([0, 42]));
  using value = reader.newNumber(99);
  view.setProp('1', value);
  expect(original.toUint8Array()).toEqual(new Uint8Array([0, 99]));
});

it('tracks the backing buffer of a preinstalled view across multiple restores', async () => {
  using vm = await QuickJS.create(wasm);
  using input = vm.newUint8Array(new Uint8Array([1, 2, 3]));
  vm.global.setProp('input', input);
  using checkpoint = vm.experimental_prepareCheckpoint({
    code: `input[1] = 42; input.buffer.owner = input; new DataView(input.buffer, 1)`,
  });
  const image = vm.snapshot();
  using root = checkpoint.run();
  let bytes = checkpoint.capture(root);
  for (let n = 42; n <= 43; n++) {
    using clone = await QuickJS.restore(image, wasm);
    using reader = clone.experimental_prepareCheckpoint();
    using view = reader.restore(bytes);
    using buffer = view.getProp('buffer');
    using owner = buffer.getProp('owner');
    using installed = clone.global.getProp('input');
    expect(owner.identity).toBe(installed.identity);
    expect(view.toUint8Array()[0]).toBe(n);
    clone.evalCode('input[1]++').dispose();
    bytes = reader.capture(view);
  }
});

it('refuses to snapshot host-owned promise bridges until they settle', async () => {
  using vm = await QuickJS.create(wasm);
  using checkpoint = vm.experimental_prepareCheckpoint();
  const deferred = vm.newPromise();
  using root = deferred.handle;
  expect(() => checkpoint.capture(root)).toThrow('host promise');
  const observer = vm.resolvePromise(root);
  deferred.resolve(vm.true);
  expect(() => checkpoint.capture(root)).toThrow('host promise');
  vm.executePendingJobs();
  const result = await observer;
  if ('error' in result) throw result.error;
  result.value.dispose();
  expect(checkpoint.capture(root)).toBeInstanceOf(Uint8Array);
});

it('keeps refusing capture when a newPromise() handle is disposed without settling', async () => {
  using vm = await QuickJS.create(wasm);
  using checkpoint = vm.experimental_prepareCheckpoint({ code: '42' });
  const deferred = vm.newPromise();
  deferred.handle.dispose();
  vm.runGC();
  using root = checkpoint.run();
  expect(() => checkpoint.capture(root)).toThrow('host promise');
  deferred.reject(vm.undefined);
  expect(checkpoint.capture(root)).toBeInstanceOf(Uint8Array);
});

it('captures and restores with all built-in extensions including crypto and structured-clone', async () => {
  const allExtensions = ['url', 'headers', 'encoding', 'structured-clone', 'crypto'].map(name => ({
    name,
    wasm: new WebAssembly.Module(readFileSync(new URL(`../extensions/${name}/${name}.so`, import.meta.url))),
  }));
  const code = `
    const gate = Promise.withResolvers();
    const state = {
      resume: gate.resolve,
      cryptoRef: crypto,
      subtleRef: crypto.subtle,
      cloned: structuredClone({ items: [1, 2], nested: { ok: true } }),
    };
    crypto.marker = 'before';
    (async () => {
      const prefix = await gate.promise;
      const bytes = new TextEncoder().encode(prefix + ':' + state.cloned.items.join(','));
      const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
      state.uuid = crypto.randomUUID();
      state.digestLen = digest.length;
      state.marker = crypto.marker;
      state.sameCrypto = state.cryptoRef === crypto && state.subtleRef === crypto.subtle;
    })();
    state
  `;

  let bytes: Uint8Array;
  let baseline: Snapshot;
  {
    using vm = await QuickJS.create({ wasm, extensions: allExtensions });
    using checkpoint = vm.experimental_prepareCheckpoint({ code, filename: 'all-ext.js' });
    baseline = vm.snapshot();
    using root = checkpoint.run();
    vm.executePendingJobs();
    bytes = checkpoint.capture(root);
  }

  for (const mode of ['fresh', 'clone'] as const) {
    using vm = mode === 'fresh'
      ? await QuickJS.create({ wasm, extensions: allExtensions })
      : await QuickJS.restore(baseline, { wasm, extensions: allExtensions });
    using checkpoint = mode === 'fresh'
      ? vm.experimental_prepareCheckpoint({ code, filename: 'all-ext.js' })
      : vm.experimental_prepareCheckpoint();
    using root = checkpoint.restore(bytes);
    using resume = root.getProp('resume');
    using arg = vm.newString('ok');
    vm.callFunction(resume, vm.undefined, arg).dispose();
    vm.executePendingJobs();
    using sameCrypto = root.getProp('sameCrypto');
    using marker = root.getProp('marker');
    using digestLen = root.getProp('digestLen');
    using uuid = root.getProp('uuid');
    using cloned = root.getProp('cloned');
    expect(vm.dump(sameCrypto)).toBe(true);
    expect(vm.dump(marker)).toBe('before');
    expect(vm.dump(digestLen)).toBe(32);
    expect(String(vm.dump(uuid))).toMatch(/^[0-9a-f-]{36}$/);
    expect(vm.dump(cloned)).toEqual({ items: [1, 2], nested: { ok: true } });
  }

  // Live CryptoKey objects hold native key data and must still be rejected cleanly.
  {
    using vm = await QuickJS.create({ wasm, extensions: allExtensions });
    using checkpoint = vm.experimental_prepareCheckpoint();
    using promise = vm.evalCode(
      `crypto.subtle.generateKey({ name: 'AES-GCM', length: 128 }, false, ['encrypt'])`,
    );
    const settled = vm.resolvePromise(promise);
    vm.executePendingJobs();
    const res = await settled;
    if ('error' in res) throw res.error;
    using key = res.value;
    expect(() => checkpoint.capture(key)).toThrow('CryptoKey');
  }
});

it('requires the running host callback to return before capturing', async () => {
  using vm = await QuickJS.create(wasm);
  using checkpoint = vm.experimental_prepareCheckpoint();
  using callback = vm.newFunction('capture', () => {
    checkpoint.capture(vm.global);
    return vm.undefined;
  });
  vm.global.setProp('capture', callback);
  expect(() => vm.evalCode('capture()')).toThrow('between guest calls');
});

it('rejects previous checkpoint formats instead of silently losing context state', async () => {
  using writer = await QuickJS.create(wasm);
  using source = writer.experimental_prepareCheckpoint();
  const bytes = source.capture(writer.global);
  using reader = await QuickJS.create(wasm);
  using destination = reader.experimental_prepareCheckpoint();
  bytes[1] = 2;
  expect(() => destination.restore(bytes)).toThrow('invalid continuation');
});

it('rejects incompatible code, foreign and disposed handles, and stale contexts', async () => {
  using vm = await QuickJS.create(wasm);
  using other = await QuickJS.create(wasm);
  const checkpoint = vm.withScope(() => vm.experimental_prepareCheckpoint({ code: '({ n: 1 })' }));
  using root = checkpoint.run();
  const bytes = checkpoint.capture(root);
  expect(() => checkpoint.capture(other.global)).toThrow('root handle');
  root.dispose();
  expect(() => checkpoint.capture(root)).toThrow('root handle');
  expect(() => vm.experimental_prepareCheckpoint({ code: '2' })).toThrow('already prepared');
  expect(() => vm.experimental_setContinuationRealmReferences(vm.global)).toThrow('already prepared');
  checkpoint.dispose();
  expect(() => checkpoint.run()).toThrow('disposed');
  using reader = other.experimental_prepareCheckpoint({ code: '({ n: 2 })' });
  expect(() => reader.restore(bytes)).toThrow('do not match');
});
