import { describe, it, expect } from 'vitest';
import { QuickJS, JSException, MAX_STACK_SIZE, type QuickJSOptions } from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

// Since quickjs-ng v0.18.0, out-of-memory errors are uncatchable by guest
// code: `catch`/`finally` blocks are skipped and the error propagates to the
// host as a JSException.
function expectUncaughtOOM(fn: () => unknown): void {
  try {
    fn();
    expect.unreachable('should have thrown');
  } catch (err) {
    try {
      expect(err).toBeInstanceOf(JSException);
      expect((err as JSException).name).toBe('InternalError');
      expect((err as JSException).message).toBe('out of memory');
    } finally {
      if (err instanceof JSException) err.dispose();
    }
  }
}

describe('memoryLimit', () => {
  it('should throw when memory limit is exceeded', async () => {
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      memoryLimit: 512 * 1024, // 512 KB
    });

    // Progressively allocate until we hit the limit. The guest catch block
    // must not swallow the OOM.
    expectUncaughtOOM(() => vm.evalCode(`
      try {
        var arr = [];
        for (var i = 0; i < 100000; i++) {
          arr.push("x".repeat(1000));
        }
        "ok";
      } catch (e) {
        globalThis.caught = true;
      }
    `));
    expect(vm.evalCode('typeof caught').consume(h => h.toString())).toBe('undefined');
    expect(vm.evalCode('1 + 2').consume(h => h.toNumber())).toBe(3);
  });

  it('bounds RETAINED ArrayBuffer/TypedArray memory (issue #30)', async () => {
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      memoryLimit: 8 * 1024 * 1024, // 8 MiB
    });

    // Regression: quickjs-ng's default usable-size returns 0 on
    // wasm32-wasi, so allocations were recorded as overhead only: the
    // per-allocation limit check saw each incoming size, but nothing
    // accumulated in malloc_size. Many sub-limit buffers (each well
    // under 8 MiB) therefore grew real linear memory without bound:
    // this exact loop reached ~150 MiB resident under the 8 MiB limit
    // with no exception. With wasi-libc's malloc_usable_size wired into
    // the runtime's malloc functions, retention is accounted and the
    // loop must throw close to the limit.
    expectUncaughtOOM(() => vm.evalCode(`
      globalThis.keep = [];
      for (var i = 0; i < 300; i++) {
        var b = new Uint8Array(512 * 1024);
        b[0] = 1;
        keep.push(b);
      }
    `));
    // 8 MiB limit / 512 KiB buffers ⇒ must stop well before 32 pushes
    // (heap baseline eats some budget; the pre-fix behavior was 300).
    const count = vm.evalCode('keep.length').consume((h) => h.toNumber());
    expect(count).toBeGreaterThan(0);
    expect(count).toBeLessThan(32);

    // The accounting is real: mallocSize reflects the retained bytes.
    const usage = vm.getMemoryUsage();
    expect(usage.mallocSize).toBeGreaterThan(4 * 1024 * 1024);
    expect(usage.mallocSize).toBeLessThanOrEqual(9 * 1024 * 1024);
  });

  it('throws InternalError: out of memory, not null, on exhaustion (issue #38)', async () => {
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      memoryLimit: 4 * 1024 * 1024, // 4 MiB
    });

    // Regression: once #33 made the accounting real, a guest that filled
    // memory with small objects left no room for JS_ThrowOutOfMemory to
    // allocate the "out of memory" InternalError: the engine's limit
    // check refused that allocation too, and quickjs fell back to
    // throwing a bare JS_NULL. In-guest catch saw `null` and the host
    // JSException had name/message "<null>", indistinguishable from a
    // guest `throw null`. The malloc layer now reserves headroom below
    // memoryLimit so the error object can always be constructed. The
    // guest catch block is skipped because OOM errors are uncatchable.
    expectUncaughtOOM(() => vm.evalCode(`
      (() => {
        try {
          const c = [];
          for (;;) c.push({ i: c.length, s: 'x' + c.length });
        } catch (e) {
          globalThis.caught = e === null ? 'NULL' : e.name + ': ' + e.message;
        }
      })()
    `));
    expect(vm.evalCode('typeof caught').consume((h) => h.toString())).toBe('undefined');

    // Uncaught OOM surfaces host-side with a real name/message too.
    using vm2 = await QuickJS.create({
      wasm: wasmBytes,
      memoryLimit: 4 * 1024 * 1024,
    });
    try {
      vm2.evalCode('const c = []; for (;;) c.push({ i: c.length })');
      expect.unreachable('should have thrown');
    } catch (err) {
      expect(err).toBeInstanceOf(JSException);
      expect((err as JSException).name).toBe('InternalError');
      expect((err as JSException).message).toBe('out of memory');
      (err as JSException).dispose();
    }
  });

  it('should allow normal operations within the limit', async () => {
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      memoryLimit: 4 * 1024 * 1024, // 4 MB
    });

    expect(vm.evalCode('1 + 2').consume(h => h.toNumber())).toBe(3);

    const arrResult = vm.evalCode(`
      const arr = [];
      for (let i = 0; i < 100; i++) arr.push(i);
      arr.length;
    `).consume(h => h.toNumber());
    expect(arrResult).toBe(100);
  });

  it('should re-apply after snapshot restore', async () => {
    const vm1 = await QuickJS.create({
      wasm: wasmBytes,
      memoryLimit: 4 * 1024 * 1024,
    });
    vm1.evalCode('globalThis.x = 1').dispose();
    const snapshot = vm1.snapshot();
    vm1.dispose();

    // Restore with a tighter limit
    using vm2 = await QuickJS.restore(snapshot, {
      wasm: wasmBytes,
      memoryLimit: 512 * 1024,
    });

    expect(vm2.evalCode('x').consume(h => h.toNumber())).toBe(1);

    // Should hit the tighter limit
    expectUncaughtOOM(() => vm2.evalCode(`
      var arr = [];
      for (var i = 0; i < 100000; i++) {
        arr.push("x".repeat(1000));
      }
    `));
    expect(vm2.evalCode('arr.length').consume(h => h.toNumber())).toBeLessThan(100000);
  });
});

describe('maxStackSize', () => {
  const recurseUntilOverflow = `
    (() => {
      let depth = 0;
      function recurse() {
        depth++;
        return recurse();
      }
      try {
        recurse();
        return "no-throw";
      } catch (error) {
        return {
          name: error.name,
          message: error.message,
          depth,
        };
      }
    })()
  `;

  it('makes recursive stack exhaustion catchable and keeps the VM usable', async () => {
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      maxStackSize: 64 * 1024,
    });

    const overflow = vm.evalCode(recurseUntilOverflow).consume((handle) => vm.dump(handle));
    expect(overflow).toMatchObject({
      name: 'RangeError',
      message: 'Maximum call stack size exceeded',
    });

    expect(vm.evalCode('1 + 2').consume((handle) => handle.toNumber())).toBe(3);
  });

  it.each([{}, { maxStackSize: undefined }])('makes stack exhaustion catchable by default: %o', async (options) => {
    using vm = await QuickJS.create({ wasm: wasmBytes, ...options });
    expect(vm.evalCode(recurseUntilOverflow).consume((handle) => vm.dump(handle))).toMatchObject({
      name: 'RangeError',
      message: 'Maximum call stack size exceeded',
    });
  });

  it('keeps the original limit when restoring without one', async () => {
    let snapshot;
    {
      using vm = await QuickJS.create({ wasm: wasmBytes, maxStackSize: 32 * 1024 });
      snapshot = vm.snapshot();
    }
    using original = await QuickJS.restore(snapshot, wasmBytes);
    using larger = await QuickJS.restore(snapshot, { wasm: wasmBytes, maxStackSize: 128 * 1024 });
    const depth = (vm: QuickJS) => (vm.evalCode(recurseUntilOverflow)
      .consume((handle) => vm.dump(handle)) as { depth: number }).depth;
    expect(depth(original)).toBeLessThan(depth(larger) / 2);
  });

  // These use much more of the host's stack than of the one that is limited.
  // The parser reports some of them as a SyntaxError.
  it.each([
    ['arrays', `eval('['.repeat(100000))`],
    ['objects', `eval('({a:'.repeat(100000))`],
    ['operators', `eval('!'.repeat(100000) + '1')`],
    ['new expressions', `eval('new '.repeat(100000) + 'x')`],
    ['function expressions', `eval('(function(){'.repeat(100000))`],
    ['arrow functions', `eval('()=>'.repeat(100000) + '1')`],
    ['templates', 'eval("`${".repeat(100000))'],
    ['JSON.parse()', `JSON.parse('['.repeat(100000))`],
    ['JSON.stringify()', `JSON.stringify(nested)`],
    ['Array.prototype.flat()', `nested.flat(Infinity)`],
  ])('makes deep nesting catchable: %s', async (_name, code) => {
    using vm = await QuickJS.create(wasmBytes);
    expect(vm.evalCode(`
      let nested = [];
      for (let i = 0; i < 100000; i++) nested = [nested];
      const names = [];
      for (let i = 0; i < 5; i++) try { ${code} } catch (error) { names.push(error.name) }
      names.join();
    `).consume((handle) => handle.toString())).toMatch(/^((RangeError|SyntaxError),?){5}$/);
    expect(vm.evalCode('1 + 2').consume((handle) => handle.toNumber())).toBe(3);
  });

  it('accepts reasonable nesting', async () => {
    using vm = await QuickJS.create(wasmBytes);
    expect(vm.evalCode(`
      JSON.stringify(JSON.parse('['.repeat(2000) + ']'.repeat(2000))).length +
        eval('('.repeat(200) + '1' + ')'.repeat(200))
    `).consume((handle) => handle.toNumber())).toBe(4001);
  });

  it('re-applies the configured limit after snapshot restore', async () => {
    const vm1 = await QuickJS.create(wasmBytes);
    vm1.evalCode('globalThis.beforeSnapshot = 42').dispose();
    const snapshot = vm1.snapshot();
    vm1.dispose();

    using vm2 = await QuickJS.restore(snapshot, {
      wasm: wasmBytes,
      maxStackSize: 64 * 1024,
    });

    expect(vm2.evalCode('beforeSnapshot').consume((handle) => handle.toNumber())).toBe(42);
    expect(vm2.evalCode(recurseUntilOverflow).consume((handle) => vm2.dump(handle))).toMatchObject({
      name: 'RangeError',
      message: 'Maximum call stack size exceeded',
    });
  });

  it('allows disabling the stack guard with zero', async () => {
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      maxStackSize: 0,
    });

    const depth = vm.evalCode(`
      (function recurse(remaining) {
        return remaining === 0 ? 1000 : recurse(remaining - 1);
      })(1000)
    `).consume((handle) => handle.toNumber());
    expect(depth).toBe(1000);
  });

  it.each([-1, 1.5, MAX_STACK_SIZE + 1])(
    'rejects invalid value %s',
    async (maxStackSize) => {
      await expect(QuickJS.create({ wasm: wasmBytes, maxStackSize })).rejects.toThrow(
        `maxStackSize must be an integer between 0 and ${MAX_STACK_SIZE}`,
      );
    },
  );
});

describe('exceptions that escape WebAssembly', () => {
  const recurse = '(function f() { f(); })()';

  it('disposes the VM when the host runs out of stack', async () => {
    const vm = await QuickJS.create({ wasm: wasmBytes, maxStackSize: 0 });
    // Abandoned frames would leave this closure with a dangling reference.
    const read = vm.evalCode(`(function () {
      let local = 'local';
      globalThis.read = () => local;
      return globalThis.read;
    })()`);
    let error: unknown;
    try { vm.evalCode(recurse); } catch (caught) { error = caught; }
    expect(error).toBeInstanceOf(RangeError);
    for (const use of [
      () => vm.evalCode('1'),
      () => vm.callFunction(read, vm.undefined),
      () => read.isFunction,
      () => vm.snapshot(),
    ]) {
      expect(use).toThrow(error as Error);
    }
    read.dispose();
    vm.dispose();
  });

  it('does not return to the guest code that called a host function', async () => {
    const vm = await QuickJS.create({ wasm: wasmBytes, maxStackSize: 0 });
    let error: unknown;
    let continued = false;
    vm.newFunction('nested', () => {
      try { vm.evalCode(recurse); } catch (caught) { error = caught; }
      return vm.undefined;
    }).consume((fn) => vm.global.setProp('nested', fn));
    vm.newFunction('after', () => {
      continued = true;
      return vm.undefined;
    }).consume((fn) => vm.global.setProp('after', fn));
    let outer: unknown;
    try { vm.evalCode('try { nested() } catch {} finally { after() }'); } catch (caught) { outer = caught; }
    expect(error).toBeInstanceOf(RangeError);
    expect(outer).toBe(error);
    expect(continued).toBe(false);
  });

  it('rejects pending observers with the error', async () => {
    const vm = await QuickJS.create({ wasm: wasmBytes, maxStackSize: 0 });
    const pending = vm.resolvePromise(vm.evalCode('new Promise(() => {})'));
    expect(() => vm.evalCode(recurse)).toThrow(RangeError);
    await expect(pending).rejects.toThrow(RangeError);
  });
});

describe('host handlers that throw', () => {
  const failure = new Error('from the host');
  const handlers: [string, Partial<QuickJSOptions>, string][] = [
    ['interruptHandler', { interruptHandler: () => { if (armed) throw failure; return false; } }, 'while (armed);'],
    ['timezoneOffset', { timezoneOffset: () => { if (armed) throw failure; return 0; } }, 'new Date(0).getHours()'],
    ['onUnhandledRejection', { onUnhandledRejection: () => { throw failure; } }, 'Promise.reject(1); 1'],
    ['a WASI override', { wasi: () => ({ clock_time_get: () => { if (armed) throw failure; return 0; } }) }, 'Date.now()'],
  ];
  let armed = false;

  it.each(handlers)('rethrows from %s and keeps the VM usable', async (_name, options, code) => {
    armed = false;
    using vm = await QuickJS.create({ wasm: wasmBytes, ...options });
    vm.evalCode('globalThis.armed = true').dispose();
    for (let i = 0; i < 3; i++) {
      armed = true;
      expect(() => {
        vm.evalCode(`(function () { let local = ${i}; globalThis.read = () => local; ${code} })()`).dispose();
        vm.executePendingJobs();
      }).toThrow(failure);
      armed = false;
      expect(vm.evalCode('read()').consume((handle) => handle.toNumber())).toBe(i);
      expect(vm.getException().consume((handle) => handle.isUndefined)).toBe(true);
    }
  });
});

describe('interruptHandler', () => {
  it('should interrupt an infinite loop', async () => {
    let calls = 0;
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      interruptHandler: () => {
        calls++;
        return calls > 100;
      },
    });

    try {
      vm.evalCode('while (true) {}');
      expect.unreachable('should have been interrupted');
    } catch (err) {
      expect(err).toBeInstanceOf(JSException);
      (err as JSException).dispose();
    }
    expect(calls).toBeGreaterThan(100);

    // VM is still usable after interrupt
    expect(vm.evalCode('1 + 2').consume(h => h.toNumber())).toBe(3);
  });

  it('should not interrupt normal execution', async () => {
    let calls = 0;
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      interruptHandler: () => {
        calls++;
        return false;
      },
    });

    const result = vm.evalCode('1 + 2').consume(h => h.toNumber());
    expect(result).toBe(3);
    expect(calls).toBeGreaterThan(0);
  });

  it('should support time-based interrupts', async () => {
    const start = Date.now();
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      interruptHandler: () => {
        return Date.now() - start > 100; // 100ms timeout
      },
    });

    try {
      vm.evalCode('while (true) {}');
      expect.unreachable('should have been interrupted');
    } catch (err) {
      expect(err).toBeInstanceOf(JSException);
      (err as JSException).dispose();
    }
    expect(Date.now() - start).toBeLessThan(1000);
  });

  it('should work after snapshot restore', async () => {
    const vm1 = await QuickJS.create(wasmBytes);
    vm1.evalCode('globalThis.x = 1').dispose();
    const snapshot = vm1.snapshot();
    vm1.dispose();

    let calls = 0;
    using vm2 = await QuickJS.restore(snapshot, {
      wasm: wasmBytes,
      interruptHandler: () => {
        calls++;
        return calls > 100;
      },
    });

    expect(vm2.evalCode('x').consume(h => h.toNumber())).toBe(1);

    try {
      vm2.evalCode('while (true) {}');
      expect.unreachable('should have been interrupted');
    } catch (err) {
      expect(err).toBeInstanceOf(JSException);
      (err as JSException).dispose();
    }
  });
});
