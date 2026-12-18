import { readFile } from 'node:fs/promises';
import { it, expect } from 'vitest';
import { JSException, QuickJS } from '../src/index.ts';
import { wasmBytes as wasm } from './helpers.ts';

async function createWithReferences(wasm: Uint8Array) {
  const vm = await QuickJS.create({ wasm });
  using references = vm.evalCode('[Object]');
  vm.experimental_setContinuationRealmReferences(references);
  return vm;
}

it('interrupts native weak collection traversal and can retry in the same VM', async () => {
  let armed = false;
  let polls = 0;
  using vm = await QuickJS.create({
    wasm,
    // Allow the entry check. Cancel while the native writer owns temporary state.
    interruptHandler: () => armed && ++polls === 3,
  });
  using refs = vm.evalCode('[Object]');
  vm.experimental_setContinuationRealmReferences(refs);
  using root = vm.evalCode(`
    const keys = Array.from({ length: 32000 }, () => ({}));
    const cache = new WeakMap(keys.map((key, i) => [key, i]));
    ({ cache, kept: keys[42] })
  `);
  // Keep the other keys alive in the source VM, outside the checkpoint.
  armed = true;
  try {
    vm.experimental_writeContinuation(root);
    expect.unreachable('expected the writer to be interrupted');
  } catch (error) {
    expect(error).toBeInstanceOf(JSException);
    using exception = error as JSException;
    expect(exception.message).toContain('interrupted');
  } finally {
    armed = false;
  }
  expect(polls).toBe(3);
  vm.runGC();
  const bytes = vm.experimental_writeContinuation(root);
  using reader = await createWithReferences(wasm);
  using restored = reader.experimental_readContinuation(bytes);
  reader.global.setProp('restored', restored);
  using result = reader.evalCode('restored.cache.get(restored.kept)');
  expect(result.toNumber()).toBe(42);
});

it('restores a suspended promise and its Error stack in a fresh WASI VM', async () => {
  let bytes: Uint8Array;
  let originalStack: string;

  {
    using vm = await createWithReferences(wasm);
    using root = vm.evalCode(`
      (() => {
        const gate = Promise.withResolvers();
        const state = { gate };
        async function workflow() {
          const error = new Error('before');
          state.expected = error.stack;
          await gate.promise;
          state.result = error.stack;
        }
        workflow();
        return state;
      })()
    `, 'compact-probe.js');
    using stack = root.getProp('expected');
    originalStack = stack.toString();
    expect(originalStack).toContain('workflow');
    bytes = vm.experimental_writeContinuation(root);
    expect(bytes.byteLength).toBeGreaterThan(0);
  }

  using vm = await createWithReferences(wasm);
  using root = vm.experimental_readContinuation(bytes);
  using gate = root.getProp('gate');
  using resolve = gate.getProp('resolve');
  using resolved = vm.callFunction(resolve, vm.undefined);
  vm.executePendingJobs();
  using result = root.getProp('result');
  expect(result.toString()).toBe(originalStack);
});

it('rebinds a reachable host callback by name in the restored WASI VM', async () => {
  let bytes: Uint8Array;
  {
    using vm = await createWithReferences(wasm);
    using callback = vm.newFunction('workflow:resume', () => {
      throw new Error('The original host callback must not run');
    });
    vm.global.setProp('workflowCallback', callback);
    using root = vm.evalCode(`
      (() => {
        const gate = Promise.withResolvers();
        const state = { gate, callback: workflowCallback };
        state.callback.owner = state;
        async function workflow() {
          await gate.promise;
          state.result = state.callback();
        }
        workflow();
        return state;
      })()
    `);
    bytes = vm.experimental_writeContinuation(root);
  }

  using vm = await createWithReferences(wasm);
  vm.registerHostCallback('workflow:resume', () => vm.newString('fresh host'));
  using root = vm.experimental_readContinuation(bytes);
  using callback = root.getProp('callback');
  using owner = callback.getProp('owner');
  using fromOwner = owner.getProp('callback');
  // Calling through both paths exercises the restored cycle and the host name.
  using observed = vm.callFunction(fromOwner, vm.undefined);
  expect(observed.toString()).toBe('fresh host');
  using gate = root.getProp('gate');
  using resolve = gate.getProp('resolve');
  vm.callFunction(resolve, vm.undefined).dispose();
  vm.executePendingJobs();
  using result = root.getProp('result');
  expect(result.toString()).toBe('fresh host');
});

it('initializes the standard native extensions in the compact reactor', async () => {
  const names = ['url', 'encoding', 'headers', 'structured-clone', 'crypto'];
  const extensions = await Promise.all(names.map(async name => ({
    name,
    wasm: await readFile(new URL(`../extensions/${name}/${name}.so`, import.meta.url)),
  })));
  using vm = await QuickJS.create({ wasm, extensions });
  using result = vm.evalCode(`
    JSON.stringify({
      hostname: new URL('https://example.com/path').hostname,
      utf8: [...new TextEncoder().encode('é')],
      header: new Headers({ 'content-type': 'text/plain' }).get('Content-Type'),
      clone: structuredClone({ n: 7 }).n,
      crypto: typeof crypto.getRandomValues,
    })
  `);
  expect(JSON.parse(result.toString())).toEqual({
    hostname: 'example.com',
    utf8: [195, 169],
    header: 'text/plain',
    clone: 7,
    crypto: 'function',
  });
});

it('reports realm references that changed, also after a memory snapshot', async () => {
  using vm = await QuickJS.create({ wasm });
  expect(() => vm.experimental_getChangedContinuationRealmReferences()).toThrow('have not been set');
  using references = vm.evalCode(`
    globalThis.kept = { a: 1 };
    globalThis.edited = { a: 1 };
    [kept, edited]
  `);
  vm.experimental_setContinuationRealmReferences(references);
  using before = vm.experimental_getChangedContinuationRealmReferences();
  expect(vm.dump(before)).toEqual([]);

  using clone = await QuickJS.restore(vm.snapshot(), { wasm });
  clone.evalCode('edited.a = 2').dispose();
  using changed = clone.experimental_getChangedContinuationRealmReferences();
  expect(clone.dump(changed)).toEqual([1]);
  using original = vm.experimental_getChangedContinuationRealmReferences();
  expect(vm.dump(original)).toEqual([]);
});

it('refers to loaded code from checkpoints, also after a memory snapshot', async () => {
  const code = `
    globalThis.makeCounter = (n) => ({ next: () => { /* counter-source */ return ++n; } });
    globalThis.counter = makeCounter(40);
  `;
  const create = async (source?: string) => {
    const vm = await createWithReferences(wasm);
    if (source) vm.experimental_loadContinuationCode(source, 'bundle.js');
    return vm;
  };

  using vm = await create();
  expect(() => vm.experimental_runContinuationCode()).toThrow('has not been loaded');
  expect(() => vm.experimental_loadContinuationCode('let = ;', 'bundle.js')).toThrow();
  vm.experimental_loadContinuationCode(code, 'bundle.js');

  let bytes: Uint8Array;
  {
    using clone = await QuickJS.restore(vm.snapshot(), { wasm });
    clone.experimental_runContinuationCode().dispose();
    using counter = clone.evalCode('counter.next(); counter');
    bytes = clone.experimental_writeContinuation(counter);
    expect(Buffer.from(bytes).includes('counter-source')).toBe(false);
  }
  // The script ran in the clone only.
  using untouched = vm.evalCode('typeof counter');
  expect(untouched.toString()).toBe('undefined');

  using reader = await create(code);
  using counter = reader.experimental_readContinuation(bytes);
  using next = counter.getProp('next');
  using result = reader.callFunction(next, reader.undefined);
  expect(result.toNumber()).toBe(42);

  using other = await create(code.replace('++n', '--n'));
  expect(() => other.experimental_readContinuation(bytes)).toThrow('do not match');
  using plain = await create();
  expect(() => plain.experimental_readContinuation(bytes)).toThrow('do not match');
});
