import { readFileSync } from 'node:fs';
import { describe, expect, it } from 'vitest';
import { QuickJS } from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

describe('own property definition across the host-guest boundary', () => {
  it('enumerates keys without running Array.prototype setters', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using obj = vm.evalCode(`
      globalThis.calls = 0;
      Object.defineProperty(Array.prototype, '0', { set() { calls++; }, configurable: true });
      ({ first: 1, second: 2 })
    `);
    expect(obj.keys()).toEqual(['first', 'second']);
    expect(obj.getOwnPropertyNames()).toEqual(['first', 'second']);
    expect(obj.getOwnPropertyKeys()).toEqual(['first', 'second']);
    expect(vm.dump(obj)).toEqual({ first: 1, second: 2 });
    expect(vm.evalCode('calls').consume(h => h.toNumber())).toBe(0);
  });

  it('enumerates integer keys as strings', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using obj = vm.evalCode('({ b: 1, 7: 2 })');
    expect(obj.keys()).toEqual(['7', 'b']);
    expect(obj.getOwnPropertyNames()).toEqual(['7', 'b']);
    expect(obj.getOwnPropertyKeys()).toEqual(['7', 'b']);
  });

  it('dumps an own "__proto__" key as a data property', async () => {
    using vm = await QuickJS.create(wasmBytes);
    const dumped = vm
      .evalCode(`JSON.parse('{"__proto__":{"isAdmin":true},"role":"guest"}')`)
      .consume(h => vm.dump(h)) as Record<string, unknown>;
    expect(Object.getPrototypeOf(dumped)).toBe(Object.prototype);
    expect(dumped.isAdmin).toBeUndefined();
    expect(Object.getOwnPropertyDescriptor(dumped, '__proto__')).toEqual({
      value: { isAdmin: true }, writable: true, enumerable: true, configurable: true,
    });
    expect(dumped.role).toBe('guest');
  });

  it('converts host objects without running Object.prototype setters', async () => {
    using vm = await QuickJS.create(wasmBytes);
    vm.evalCode(`
      globalThis.stolen = [];
      Object.defineProperty(Object.prototype, 'secret', {
        set(v) { stolen.push(v); }, configurable: true,
      });
    `).dispose();
    using handle = vm.hostToHandle(JSON.parse('{"__proto__":{"isAdmin":true},"secret":"token"}'));
    vm.global.setProp('h', handle);
    expect(vm.evalCode(`({
      stolen: stolen.length,
      plainPrototype: Object.getPrototypeOf(h) === Object.prototype,
      isAdmin: h.isAdmin,
      ownProto: Object.getOwnPropertyDescriptor(h, '__proto__'),
      ownSecret: Object.getOwnPropertyDescriptor(h, 'secret'),
    })`).consume(h => vm.dump(h))).toEqual({
      stolen: 0,
      plainPrototype: true,
      isAdmin: undefined,
      ownProto: { value: { isAdmin: true }, writable: true, enumerable: true, configurable: true },
      ownSecret: { value: 'token', writable: true, enumerable: true, configurable: true },
    });
  });

  it('converts host arrays without running Array.prototype setters', async () => {
    using vm = await QuickJS.create(wasmBytes);
    vm.evalCode(`
      globalThis.calls = 0;
      Object.defineProperty(Array.prototype, '0', {
        set() { calls++; throw new RangeError('array setter failed'); }, configurable: true,
      });
    `).dispose();
    using handle = vm.hostToHandle([42, [43]]);
    expect(vm.dump(handle)).toEqual([42, [43]]);
    using element = handle.getOwnPropertyDescriptor('0')!.value!;
    expect(element.toNumber()).toBe(42);
    expect(vm.evalCode('calls').consume(h => h.toNumber())).toBe(0);
  });

  it('converts host errors without running Error.prototype setters', async () => {
    using vm = await QuickJS.create(wasmBytes);
    vm.evalCode(`
      globalThis.calls = 0;
      for (const key of ['name', 'message', 'stack']) {
        Object.defineProperty(Error.prototype, key, { set() { calls++; }, configurable: true });
      }
    `).dispose();
    const error = new TypeError('host detail');
    using handle = vm.newError(error);
    vm.global.setProp('e', handle);
    expect(vm.evalCode('({ calls, name: e.name, message: e.message, stack: e.stack })')
      .consume(h => vm.dump(h))).toEqual({
      calls: 0, name: 'TypeError', message: 'host detail', stack: error.stack,
    });
  });
});

describe('own property definition in extensions', () => {
  const load = (name: string) => ({
    name, wasm: readFileSync(new URL(`../extensions/${name}/${name}.so`, import.meta.url)),
  });

  // Each expression must produce the same result with setters installed on the
  // built-in prototypes as it does without them, and without running any of them.
  it.each([
    ['structured-clone', 'structuredClone({ secret: 1, list: [2, [3]] })', { secret: 1, list: [2, [3]] }],
    ['structured-clone', 'structuredClone(new Error("x", { cause: 4 })).cause', 4],
    ['headers', '[...new Headers({ a: "b" })]', [['a', 'b']]],
    ['headers', '[...new Headers({ a: "b" }).keys()]', ['a']],
    ['headers', '[...new Headers({ a: "b" }).values()]', ['b']],
    ['headers', '(() => { const h = new Headers(); h.append("set-cookie", "c=1"); return h.getSetCookie(); })()', ['c=1']],
    ['url', '[...new URLSearchParams("a=b")]', [['a', 'b']]],
    ['url', '[...new URLSearchParams("a=b").keys()]', ['a']],
    ['url', '[...new URLSearchParams("a=b").values()]', ['b']],
    ['url', 'new URLSearchParams("a=b").getAll("a")', ['b']],
    ['encoding', 'new TextEncoder().encodeInto("hi", new Uint8Array(4))', { read: 2, written: 2 }],
  ])('%s: %s', async (extension, code, expected) => {
    using vm = await QuickJS.create({ wasm: wasmBytes, extensions: [load(extension)] });
    installSetters(vm);
    expect(vm.evalCode(code).consume(h => vm.dump(h))).toEqual(expected);
    expect(vm.evalCode('calls').consume(h => h.toNumber())).toBe(0);
  });

  it('structured-clone: keeps an own "__proto__" key as a data property', async () => {
    using vm = await QuickJS.create({ wasm: wasmBytes, extensions: [load('structured-clone')] });
    expect(vm.evalCode(`
      const clone = structuredClone(JSON.parse('{"__proto__":{"isAdmin":true}}'));
      ({
        own: Object.hasOwn(clone, '__proto__'),
        plainPrototype: Object.getPrototypeOf(clone) === Object.prototype,
        isAdmin: clone.isAdmin,
      })
    `).consume(h => vm.dump(h))).toEqual({ own: true, plainPrototype: true, isAdmin: undefined });
  });

  it('crypto: builds key, algorithm and error properties', async () => {
    using vm = await QuickJS.create({ wasm: wasmBytes, extensions: [load('crypto')] });
    installSetters(vm);
    vm.evalCode(`
      globalThis.out = {};
      crypto.subtle.generateKey({ name: 'HMAC', hash: 'SHA-256', length: 256 }, true, ['sign', 'verify'])
        .then(key => { out.hmac = { algorithm: key.algorithm, usages: key.usages }; });
      crypto.subtle.generateKey({ name: 'ECDSA', namedCurve: 'P-256' }, true, ['sign', 'verify'])
        .then(pair => { out.ec = { curve: pair.publicKey.algorithm.namedCurve, canSign: pair.privateKey.usages.includes('sign') }; });
      crypto.subtle.digest('nope', new Uint8Array(1))
        .catch(error => { out.message = Object.hasOwn(error, 'message'); });
    `).dispose();
    vm.executePendingJobs();
    expect(vm.evalCode('out').consume(h => vm.dump(h))).toEqual({
      hmac: { algorithm: { name: 'HMAC', hash: { name: 'SHA-256' }, length: 256 }, usages: ['sign', 'verify'] },
      ec: { curve: 'P-256', canSign: true },
      message: true,
    });
    expect(vm.evalCode('calls').consume(h => h.toNumber())).toBe(0);
  });
});

function installSetters(vm: QuickJS): void {
  vm.evalCode(`
    globalThis.calls = 0;
    const trap = (target, keys) => {
      for (const key of keys) {
        Object.defineProperty(target, key, { set() { calls++; }, configurable: true });
      }
    };
    trap(Array.prototype, ['0', '1']);
    trap(Error.prototype, ['message']);
    trap(Object.prototype, [
      'secret', 'list', 'cause', 'read', 'written',
      'hash', 'namedCurve', 'privateKey', 'publicKey',
    ]);
  `).dispose();
}
