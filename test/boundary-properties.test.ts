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
});
