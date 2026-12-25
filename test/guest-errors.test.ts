import { describe, expect, it } from 'vitest';
import { JSException, QuickJS, type JSValueHandle } from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

function expectGuestError(vm: QuickJS, message: string, read: () => unknown): void {
  try {
    read();
  } catch (error) {
    expect(error).toBeInstanceOf(JSException);
    expect((error as JSException).message).toBe(message);
    (error as JSException).dispose();
    // Nothing is left behind for an unrelated getException() call to find.
    using pending = vm.getException();
    expect(pending.isUndefined).toBe(true);
    return;
  }
  expect.unreachable('expected a guest error');
}

describe('errors thrown while the host reads guest values', () => {
  it.each<[string, (value: JSValueHandle) => unknown, string]>([
    ['keys()', (v) => v.keys(), 'ownKeys'],
    ['getOwnPropertyNames()', (v) => v.getOwnPropertyNames(), 'ownKeys'],
    ['getOwnPropertyKeys()', (v) => v.getOwnPropertyKeys(), 'ownKeys'],
    ['hasOwnProperty()', (v) => v.hasOwnProperty('x'), 'getOwnPropertyDescriptor'],
    ['hasOwnProperty() with a NUL', (v) => v.hasOwnProperty('x\0'), 'getOwnPropertyDescriptor'],
    ['propertyIsEnumerable()', (v) => v.propertyIsEnumerable('x'), 'getOwnPropertyDescriptor'],
    ['getPrototypeOf()', (v) => v.getPrototypeOf(), 'getPrototypeOf'],
    ['getProp()', (v) => v.getProp('x'), 'get'],
    ['getProp() with a NUL', (v) => v.getProp('x\0'), 'get'],
    ['vm.getProp()', (v) => v.vm.getProp(v, v.vm.newSymbolFor('x')), 'get'],
    ['length', (v) => v.length, 'get'],
    ['constructorName', (v) => v.constructorName, 'get'],
    ['toString()', (v) => v.toString(), 'get'],
    ['toNumber()', (v) => v.toNumber(), 'get'],
  ])('%s throws', async (_name, read, trap) => {
    using vm = await QuickJS.create(wasmBytes);
    using proxy = vm.evalCode(`
      new Proxy({}, new Proxy({}, { get: (_, trap) => () => { throw new Error(trap); } }))
    `);
    expectGuestError(vm, trap, () => read(proxy));
  });

  it('getProp() on undefined throws', async () => {
    using vm = await QuickJS.create(wasmBytes);
    expectGuestError(vm, "cannot read property 'x' of undefined", () => vm.undefined.getProp('x'));
  });

  it('the exception outlives the scope it was thrown in', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using value = vm.evalCode('({ get x() { throw new TypeError("kept") } })');
    try {
      vm.withScope(() => value.getProp('x'));
      expect.unreachable();
    } catch (error) {
      using exception = error as JSException;
      expect(exception.handle.getProp('message').consume((h) => h.toString())).toBe('kept');
    }
  });

  it('dump() returns an Error in place of a value that cannot be read', async () => {
    using vm = await QuickJS.create(wasmBytes);
    const dumped = vm.evalCode(`({
      ok: 1,
      get getter() { throw new Error('from getter'); },
      proxy: new Proxy({}, { ownKeys() { throw new Error('from ownKeys'); } }),
      error: Object.defineProperty(new TypeError('hidden'), 'message', {
        get() { throw new Error('from message'); },
      }),
    })`).consume((h) => vm.dump(h)) as Record<string, Error>;
    expect(dumped.ok).toBe(1);
    expect(dumped.getter).toMatchObject({ message: 'Error: from getter' });
    expect(dumped.proxy).toBeInstanceOf(Error);
    expect(dumped.proxy).toMatchObject({ message: 'Error: from ownKeys' });
    expect(dumped.error).toMatchObject({ name: 'TypeError', message: '' });
    expect(vm.getException().consume((h) => h.isUndefined)).toBe(true);
  });

  it.each([
    ['throws from its own getters', '({ get message() { throw this; }, toString() { throw this; } })'],
    ['is a symbol', 'Symbol("s")'],
  ])('converts a thrown value that %s', async (_name, thrown) => {
    using vm = await QuickJS.create(wasmBytes);
    expectGuestError(vm, 'unknown exception', () => vm.evalCode(`throw ${thrown}`));
  });
});

it('reads symbols without running guest code', async () => {
  using vm = await QuickJS.create(wasmBytes);
  using symbols = vm.evalCode(`
    const symbols = [Symbol.for('key'), Symbol('local')];
    Symbol.keyFor = () => { throw new Error('keyFor'); };
    Object.defineProperty(Symbol.prototype, 'description', { get() { throw new Error('description'); } });
    symbols
  `);
  expect(vm.dump(symbols)).toEqual([Symbol.for('key'), undefined]);
  expect(vm.getException().consume((handle) => handle.isNull || handle.isUndefined)).toBe(true);
});

describe('exceptions passing through host functions', () => {
  const owned = (vm: QuickJS) => (vm as unknown as { _ownedHandles: Set<unknown> })._ownedHandles.size;

  it('does not retain exceptions that the guest catches', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using fn = vm.newFunction('toNumber', (value) => vm.newNumber(value.toNumber()));
    vm.global.setProp('toNumber', fn);
    const before = owned(vm);
    const caught = vm.evalCode(`
      const caught = [];
      for (let i = 0; i < 50; i++) {
        try { toNumber({ valueOf() { throw i } }) } catch (error) { caught.push(error) }
      }
      caught
    `).consume((handle) => vm.dump(handle));
    expect(caught).toEqual(Array.from({ length: 50 }, (_, i) => i));
    expect(owned(vm)).toBe(before);
  });

  it('keeps an exception that was created outside the call', async () => {
    using vm = await QuickJS.create(wasmBytes);
    let saved!: JSException;
    try { vm.evalCode(`throw new TypeError('saved')`); } catch (error) { saved = error as JSException; }
    using fn = vm.newFunction('fail', () => { throw saved; });
    vm.global.setProp('fail', fn);
    for (let i = 0; i < 2; i++) {
      expect(() => vm.evalCode('fail()')).toThrow('saved');
      expect(saved.handle.disposed).toBe(false);
    }
    saved.dispose();
  });
});
