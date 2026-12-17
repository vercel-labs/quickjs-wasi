import { readFile } from 'node:fs/promises';
import { it, expect } from 'vitest';
import { QuickJS } from '../src/index.ts';

const wasmPath =
  process.env.QUICKJS_COMPACT_WASM ??
  new URL('../quickjs.wasm', import.meta.url).pathname;

async function createWithReferences(wasm: Uint8Array) {
  const vm = await QuickJS.create({ wasm });
  using references = vm.evalCode('[Object]');
  vm.setContinuationRealmReferences(references);
  return vm;
}

it.skipIf(!wasmPath)('restores a suspended promise and its Error stack in a fresh WASI VM', async () => {
  const wasm = await readFile(wasmPath!);
  let bytes: Uint8Array;
  let originalStack: string;

  {
    using vm = await createWithReferences(wasm);
    expect(vm.supportsContinuations).toBe(true);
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
    bytes = vm.writeContinuation(root);
    expect(bytes.byteLength).toBeGreaterThan(0);
  }

  using vm = await createWithReferences(wasm);
  using root = vm.readContinuation(bytes);
  using gate = root.getProp('gate');
  using resolve = gate.getProp('resolve');
  using resolved = vm.callFunction(resolve, vm.undefined);
  vm.executePendingJobs();
  using result = root.getProp('result');
  expect(result.toString()).toBe(originalStack);
});

it.skipIf(!wasmPath)('rebinds a reachable host callback by name in the restored WASI VM', async () => {
  const wasm = await readFile(wasmPath!);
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
    bytes = vm.writeContinuation(root);
  }

  using vm = await createWithReferences(wasm);
  vm.registerHostCallback('workflow:resume', () => vm.newString('fresh host'));
  using root = vm.readContinuation(bytes);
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

const extensionsPath = process.env.QUICKJS_COMPACT_EXTENSIONS;
it.skipIf(!wasmPath || !extensionsPath)('initializes the workflow native extensions in the compact reactor', async () => {
  const wasm = await readFile(wasmPath!);
  const names = ['url', 'encoding', 'headers', 'structured-clone', 'crypto'];
  const extensions = await Promise.all(names.map(async name => ({
    name,
    wasm: await readFile(`${extensionsPath}/${name}.so`),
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

it.skipIf(!wasmPath)('reports realm references that changed, also after a memory snapshot', async () => {
  const wasm = await readFile(wasmPath!);
  using vm = await QuickJS.create({ wasm });
  expect(() => vm.getChangedContinuationRealmReferences()).toThrow('have not been set');
  using references = vm.evalCode(`
    globalThis.kept = { a: 1 };
    globalThis.edited = { a: 1 };
    [kept, edited]
  `);
  vm.setContinuationRealmReferences(references);
  using before = vm.getChangedContinuationRealmReferences();
  expect(vm.dump(before)).toEqual([]);

  using clone = await QuickJS.restore(vm.snapshot(), { wasm });
  clone.evalCode('edited.a = 2').dispose();
  using changed = clone.getChangedContinuationRealmReferences();
  expect(clone.dump(changed)).toEqual([1]);
  using original = vm.getChangedContinuationRealmReferences();
  expect(vm.dump(original)).toEqual([]);
});

it.skipIf(!wasmPath)('refers to loaded code from checkpoints, also after a memory snapshot', async () => {
  const wasm = await readFile(wasmPath!);
  const code = `
    globalThis.makeCounter = (n) => ({ next: () => { /* counter-source */ return ++n; } });
    globalThis.counter = makeCounter(40);
  `;
  const create = async (source?: string) => {
    const vm = await createWithReferences(wasm);
    if (source) vm.loadContinuationCode(source, 'bundle.js');
    return vm;
  };

  using vm = await create();
  expect(() => vm.runContinuationCode()).toThrow('has not been loaded');
  expect(() => vm.loadContinuationCode('let = ;', 'bundle.js')).toThrow();
  vm.loadContinuationCode(code, 'bundle.js');

  let bytes: Uint8Array;
  {
    using clone = await QuickJS.restore(vm.snapshot(), { wasm });
    clone.runContinuationCode().dispose();
    using counter = clone.evalCode('counter.next(); counter');
    bytes = clone.writeContinuation(counter);
    expect(Buffer.from(bytes).includes('counter-source')).toBe(false);
  }
  // The script ran in the clone only.
  using untouched = vm.evalCode('typeof counter');
  expect(untouched.toString()).toBe('undefined');

  using reader = await create(code);
  using counter = reader.readContinuation(bytes);
  using next = counter.getProp('next');
  using result = reader.callFunction(next, reader.undefined);
  expect(result.toNumber()).toBe(42);

  using other = await create(code.replace('++n', '--n'));
  expect(() => other.readContinuation(bytes)).toThrow('do not match');
  using plain = await create();
  expect(() => plain.readContinuation(bytes)).toThrow('do not match');
});
