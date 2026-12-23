import { readFileSync } from 'node:fs';
import { describe, expect, it } from 'vitest';
import { Intrinsics, QuickJS } from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

const extensions = ['crypto', 'encoding', 'headers', 'structured-clone', 'url'].map((name) => ({
  name, wasm: readFileSync(new URL(`../extensions/${name}/${name}.so`, import.meta.url)),
}));

// Replace every built-in the extensions rely on, recording any that still run.
const sabotage = `
  globalThis.calls = [];
  const poison = (target, key) => Object.defineProperty(target, key, {
    configurable: true, writable: true,
    value: function () { calls[calls.length] = String(key); throw new original.Error('guest'); },
  });
  const poisonGetter = (target, key) => Object.defineProperty(target, key, {
    configurable: true, get() { calls[calls.length] = String(key); throw new original.Error('guest'); },
  });
  const original = { Object, Map, Set, RegExp, DataView, Uint8Array, Promise, Error, Date, Symbol };
  const TypedArray = Object.getPrototypeOf(Uint8Array);
  const prototypes = [
    [Map, ['set', 'entries']], [Set, ['add', 'values']], [Date, ['getTime']],
  ];
  for (const [ctor, keys] of prototypes) for (const key of keys) poison(ctor.prototype, key);
  for (const iterable of [new Map().keys(), new Set().keys()]) {
    poison(Object.getPrototypeOf(iterable), 'next');
  }
  for (const key of ['source', 'flags', 'global', 'ignoreCase', 'sticky']) poisonGetter(RegExp.prototype, key);
  for (const ctor of [DataView, TypedArray]) {
    for (const key of ['buffer', 'byteOffset', 'byteLength', 'constructor']) poisonGetter(ctor.prototype, key);
  }
  poison(Object, 'freeze');
  poison(Promise, 'resolve');
  poison(Promise, 'reject');
  const globals = ['Map', 'Set', 'RegExp', 'DataView', 'Uint8Array', 'Promise', 'Date',
    'Error', 'TypeError', 'DOMException'];
  for (const name of globals) poison(globalThis, name);
  // Last, because the loops above iterate arrays.
  poison(Array.prototype, 'values');
  poison(Array.prototype, Symbol.iterator);
  poison(globalThis, 'Symbol');
`;

async function createSabotagedVM(setup = ''): Promise<QuickJS> {
  const vm = await QuickJS.create({ wasm: wasmBytes, extensions });
  vm.evalCode(`${setup};${sabotage}`).dispose();
  return vm;
}

function evaluate(vm: QuickJS, code: string): unknown {
  return vm.evalCode(code).consume((h) => vm.dump(h));
}

describe('extensions with replaced built-ins', () => {
  it.each([
    ['Map', 'new Map([["k", { n: 1 }]])', 'original.Map.prototype.get.call(clone, "k").n', 1],
    ['Set', 'new Set([7])', 'original.Set.prototype.has.call(clone, 7)', true],
    ['Date', 'new Date(5)', 'clone.valueOf()', 5],
    ['RegExp', '/a+/gi', 'exec.call(clone, "xAAx")[0]', 'AA'],
    ['Uint8Array', 'new Uint8Array([1, 2, 3]).subarray(1)', 'clone[0] + ":" + clone.length', '2:2'],
    ['DataView', 'new DataView(new Uint8Array([1, 2, 3]).buffer, 1)', 'clone.getUint8(0)', 2],
    ['TypeError', 'new TypeError("x")', 'clone.message', 'x'],
  ])('structuredClone(%s)', async (_kind, input, check, expected) => {
    using vm = await createSabotagedVM(`
      const input = ${input};
      const exec = RegExp.prototype.exec;
    `);
    vm.evalCode('const clone = structuredClone(input)').dispose();
    expect(evaluate(vm, check)).toEqual(expected);
    expect(evaluate(vm, 'calls')).toEqual([]);
  });

  it('structuredClone() still throws a native DataCloneError', async () => {
    using vm = await createSabotagedVM('const NativeDOMException = DOMException');
    expect(evaluate(vm, `
      try { structuredClone(() => {}) } catch (e) { [e instanceof NativeDOMException, e.name, calls.length] }
    `)).toEqual([true, 'DataCloneError', 0]);
  });

  it.each([
    ['Headers', 'new Headers({ a: "b" })'],
    ['URLSearchParams', 'new URLSearchParams("a=b")'],
  ])('%s iterators', async (_name, input) => {
    using vm = await createSabotagedVM(`const input = ${input}`);
    expect(evaluate(vm, `({
      entry: input.entries().next().value, key: input.keys().next().value,
      value: input.values().next().value, calls,
    })`)).toEqual({ entry: ['a', 'b'], key: 'a', value: 'b', calls: [] });
  });

  it('crypto returns native promises and properties', async () => {
    using vm = await createSabotagedVM(`
      const data = new Uint8Array(1), NativePromise = Promise;
      // Web IDL requires iterating a sequence argument, so avoid the poisoned array iterator.
      const usages = { [Symbol.iterator]: () => {
        let done = false;
        return { next: () => done ? { done } : (done = true, { value: 'sign', done: false }) };
      } };
    `);
    vm.evalCode(`
      const out = {};
      const pending = crypto.subtle.generateKey({ name: 'HMAC', hash: 'SHA-256' }, true, usages);
      out.promise = pending instanceof NativePromise;
      pending.then(key => { out.key = [key.usages, key.algorithm.name]; });
      crypto.subtle.digest('SHA-256', data).then(hash => { out.digest = true; });
      crypto.subtle.digest('nope', data).then(() => {}, () => { out.rejected = true; });
    `).dispose();
    vm.executePendingJobs();
    expect(evaluate(vm, '({ ...out, calls })')).toEqual({
      promise: true, key: [['sign'], 'HMAC'], digest: true, rejected: true, calls: [],
    });
  });

  it('keeps the captured built-ins across a snapshot', async () => {
    let snapshot;
    {
      using vm = await createSabotagedVM('const input = new Map([["k", 1]])');
      snapshot = vm.snapshot();
    }
    using vm = await QuickJS.restore(snapshot, { wasm: wasmBytes, extensions });
    expect(evaluate(vm, 'original.Map.prototype.get.call(structuredClone(input), "k")')).toBe(1);
  });

  it('loads when the captured built-ins are disabled', async () => {
    using vm = await QuickJS.create({
      wasm: wasmBytes, extensions,
      intrinsics: Intrinsics.ALL & ~Intrinsics.MAP_SET & ~Intrinsics.REGEXP &
        ~Intrinsics.DOM_EXCEPTION & ~Intrinsics.ATOB_BTOA,
    });
    expect(evaluate(vm, 'structuredClone({ a: [1] })')).toEqual({ a: [1] });
    expect(evaluate(vm, 'try { structuredClone(() => {}) } catch (e) { e.name }')).toBe('TypeError');
  });
});

describe('extension buffer bounds', () => {
  const forged = `
    const view = new DataView(new ArrayBuffer(8));
    Object.defineProperty(view, 'byteLength', { value: 100000 });
    Object.defineProperty(view, 'byteOffset', { value: 4096 });
  `;

  it('TextDecoder ignores forged DataView properties', async () => {
    using vm = await QuickJS.create({ wasm: wasmBytes, extensions });
    expect(evaluate(vm, `${forged} new TextDecoder().decode(view).length`)).toBe(8);
  });

  it('crypto ignores forged DataView properties and rejects lookalikes', async () => {
    using vm = await QuickJS.create({ wasm: wasmBytes, extensions });
    vm.evalCode(`${forged}
      globalThis.out = {};
      const load = (data, name) => crypto.subtle
        .importKey('raw', data, { name: 'HMAC', hash: 'SHA-256' }, true, ['sign'])
        .then(key => crypto.subtle.exportKey('raw', key))
        .then(raw => { out[name] = raw.byteLength; }, () => { out[name] = 'rejected'; });
      load(view, 'view');
      load({ buffer: new ArrayBuffer(8), byteOffset: 0, byteLength: 1024 }, 'lookalike');
    `).dispose();
    vm.executePendingJobs();
    expect(evaluate(vm, 'out')).toEqual({ view: 8, lookalike: 'rejected' });
  });

  it('getRandomValues() stays inside a shrunken buffer', async () => {
    const lengths: number[] = [];
    using vm = await QuickJS.create({
      wasm: wasmBytes, extensions,
      wasi: () => ({ random_get(_ptr: number, length: number) { lengths.push(length); return 0; } }),
    });
    lengths.length = 0;
    vm.evalCode(`
      const buffer = new ArrayBuffer(4096, { maxByteLength: 4096 });
      const tracking = new Uint8Array(buffer);
      buffer.resize(16);
      crypto.getRandomValues(tracking);
    `).dispose();
    expect(lengths).toEqual([16]);
  });
});
