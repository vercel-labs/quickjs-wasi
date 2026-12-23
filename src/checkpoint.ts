import type { JSValueHandle, QuickJS } from './index.js';

/** @experimental */
export interface CheckpointOptions {
  /** Optional classic script to compile once and reference by position. */
  code?: string;
  /** Part of the script's identity. Defaults to `<checkpoint>`. */
  filename?: string;
  /** Additional stable references created by the host, in the same order in every VM. */
  references?: JSValueHandle;
}

/** @experimental */
export interface CheckpointContext extends Disposable {
  /** Evaluate the prepared script once, returning its completion value. */
  run(): JSValueHandle;
  /** Save the root, suspended frames, queued jobs and changes to the realm. */
  capture(root: JSValueHandle): Uint8Array;
  /** Restore trusted bytes into a fresh, identically prepared VM instead of calling run(). */
  restore(bytes: Uint8Array): JSValueHandle;
  /** Release this handle. The prepared baseline lives as long as the VM. */
  dispose(): void;
}

/** @internal */
export function prepareRealm(vm: QuickJS, options: CheckpointOptions = {}): JSValueHandle {
  const { code, filename = '<checkpoint>', references = vm.undefined } = options;
  if (references.vm !== vm || references.disposed) throw new Error('Invalid checkpoint references handle');
  using factory = vm.evalCode(PREPARE_REALM, 'quickjs-wasi:checkpoint');
  const helper = vm.callFunction(factory, vm.undefined, references);
  try {
    using values = helper.getProp('references');
    vm.experimental_setContinuationRealmReferences(values);
    if (code !== undefined) vm.experimental_loadContinuationCode(code, filename);
    return helper;
  } catch (error) {
    helper.dispose();
    throw error;
  }
}

/** @internal */
export function checkpointContext(
  vm: QuickJS,
  helper: JSValueHandle,
  assertHostIdle: () => void,
): CheckpointContext {
  function call(name: string, ...args: JSValueHandle[]): JSValueHandle {
    if (helper.disposed || !vm._getExports()) throw new Error('Checkpoint context has been disposed');
    using fn = helper.getProp(name);
    return vm.callFunction(fn, helper, ...args);
  }

  return {
    run() {
      call('start').dispose();
      return vm.experimental_runContinuationCode();
    },
    capture(root) {
      if (helper.disposed) throw new Error('Checkpoint context has been disposed');
      if (root.vm !== vm || root.disposed) throw new Error('Invalid checkpoint root handle');
      assertHostIdle();
      using changed = vm.experimental_getChangedContinuationRealmReferences();
      using lexical = vm.experimental_getGlobalLexicalObject();
      // One graph preserves aliases between the root, globals and lexical bindings.
      using state = call('capture', root, changed, lexical);
      return vm.experimental_writeContinuation(state);
    },
    restore(bytes) {
      call('start').dispose();
      using state = vm.experimental_readContinuation(bytes);
      call('restore', state).dispose();
      using lexical = state.getProp('lexical');
      vm.experimental_restoreGlobalLexicalObject(lexical);
      return state.getProp('root');
    },
    dispose() { helper.dispose(); },
    [Symbol.dispose]() { helper.dispose(); },
  };
}

// Runs once in the pristine guest. Keep this closure private, including the
// original reflection functions: application code can replace any global.
// Inspect descriptors rather than reading properties or invoking getters.
const PREPARE_REALM = `((extra = []) => {
  const global = globalThis;
  const { ownKeys, deleteProperty } = Reflect;
  const { create, defineProperty, getOwnPropertyDescriptor, getPrototypeOf,
    setPrototypeOf, isExtensible, preventExtensions, hasOwn, is } = Object;
  const text = String;
  const Fail = TypeError;
  if (!Array.isArray(extra)) throw new Fail('Expected a guest array of checkpoint references');

  const references = [];
  // Map/Set are optional intrinsics. Only pay for a linear lookup in a VM
  // that omitted them.
  const seen = typeof Set === 'function' ? new Set() : null;
  function visit(value) {
    if (value === null || value === global ||
        (typeof value !== 'object' && typeof value !== 'function')) return;
    if (seen ? seen.has(value) : references.includes(value)) return;
    if (seen) seen.add(value);
    references.push(value);
  }

  // The native fingerprint covers bytecode and object counts. Also check the
  // order and names of the properties used to assign reference indices.
  let layout = 2166136261;
  function note(key) {
    const s = text(key);
    layout = Math.imul(layout ^ s.length, 16777619);
    for (let i = 0; i < s.length; i++)
      layout = Math.imul(layout ^ s.charCodeAt(i), 16777619);
  }
  // Backing bytes travel once in the native codec. Track only expando
  // properties on a view, and register its actual buffer even if the guest
  // has shadowed the 'buffer' property.
  const isView = typeof ArrayBuffer === 'function' && ArrayBuffer.isView;
  const typedBuffer = isView && getOwnPropertyDescriptor(getPrototypeOf(Uint8Array.prototype), 'buffer').get;
  const dataBuffer = isView && getOwnPropertyDescriptor(DataView.prototype, 'buffer').get;
  function isIndex(key) {
    return typeof key === 'string' && (key >>> 0) !== 0xffffffff && text(key >>> 0) === key;
  }
  function remember(object) {
    const proto = getPrototypeOf(object);
    const props = create(null);
    const keys = ownKeys(object);
    const indexed = isView && isView(object) && !(object instanceof DataView);
    if (isView && isView(object)) visit((indexed ? typedBuffer : dataBuffer).call(object));
    visit(proto);
    note(keys.length);
    for (let i = 0; i < keys.length; i++) {
      const key = keys[i];
      if (indexed && isIndex(key)) continue;
      note(key);
      const desc = getOwnPropertyDescriptor(object, key);
      props[key] = { desc, index: i };
      visit(desc.value);
      visit(desc.get);
      visit(desc.set);
    }
    return { object, proto, props, keys, indexed, extensible: isExtensible(object) };
  }

  const globals = remember(global);
  for (const ref of extra) {
    if (ref === null || ref === global || (typeof ref !== 'object' && typeof ref !== 'function'))
      throw new Fail('Invalid checkpoint reference');
    visit(ref);
  }
  // Some prototypes are only reachable through syntax or iterator factories.
  for (const value of [async function(){}, function*(){}, async function*(){},
       [].values(), ''[Symbol.iterator](), Iterator.from({ next() {} }), [].values().take(0)])
    visit(getPrototypeOf(value));
  if (typeof Map === 'function') {
    visit(getPrototypeOf(new Map().values()));
    visit(getPrototypeOf(new Set().values()));
  }
  if (typeof RegExp === 'function') visit(getPrototypeOf(''.matchAll(new RegExp('a', 'g'))));
  // Only reachable through a native getter, which has not been replaced yet.
  if (typeof Crypto === 'function' && crypto instanceof Crypto) visit(crypto.subtle);
  const baseline = [];
  for (let i = 0; i < references.length; i++) baseline.push(remember(references[i]));

  function equal(a, b) {
    if (a.configurable !== b.configurable || a.enumerable !== b.enumerable ||
        hasOwn(a, 'value') !== hasOwn(b, 'value')) return false;
    return hasOwn(a, 'value')
      ? a.writable === b.writable && is(a.value, b.value)
      : a.get === b.get && a.set === b.set;
  }

  function diff({ object, props, keys, indexed, proto, extensible }) {
    const now = ownKeys(object);
    const nextProto = getPrototypeOf(object);
    const nextExtensible = isExtensible(object);
    let changed = proto !== nextProto || extensible !== nextExtensible;
    const remove = create(null);
    const define = create(null);
    for (let i = 0; i < keys.length; i++) {
      if (indexed && isIndex(keys[i])) continue;
      if (!getOwnPropertyDescriptor(object, keys[i])) {
        remove[keys[i]] = true;
        changed = true;
      }
    }
    // Integer indices sort automatically. For strings and symbols keep the
    // longest prefix still in insertion order, then reinsert the suffix.
    let lastString = -1, lastSymbol = -1;
    for (let i = 0; i < now.length; i++) {
      const key = now[i];
      if (indexed && isIndex(key)) continue;
      const old = props[key];
      const desc = getOwnPropertyDescriptor(object, key);
      let moved = false;
      const index = old ? old.index : keys.length;
      if (typeof key === 'symbol') {
        moved = index < lastSymbol;
        lastSymbol = moved ? keys.length : index;
      } else if (!isIndex(key)) {
        moved = index < lastString;
        lastString = moved ? keys.length : index;
      }
      if (moved) remove[key] = true;
      if (moved || !old || !equal(desc, old.desc)) {
        setPrototypeOf(desc, null);
        define[key] = desc;
        changed = true;
      }
    }
    return changed ? { remove, define, proto: nextProto, extensible: nextExtensible } : null;
  }

  function apply(object, patch) {
    if (!patch) return;
    const removed = ownKeys(patch.remove);
    for (let i = 0; i < removed.length; i++) {
      if (!deleteProperty(object, removed[i])) throw new Fail('Cannot restore checkpoint property order');
    }
    const defined = ownKeys(patch.define);
    for (let i = 0; i < defined.length; i++)
      defineProperty(object, defined[i], patch.define[defined[i]]);
    if (getPrototypeOf(object) !== patch.proto) setPrototypeOf(object, patch.proto);
    if (!patch.extensible) preventExtensions(object);
  }

  let started = false;
  return {
    references,
    start() {
      if (started) throw new Fail('Checkpoint requires a fresh VM');
      started = true;
    },
    capture(root, changed, lexical) {
      started = true;
      const realm = create(null);
      for (let i = 0; i < changed.length; i++) {
        const index = changed[i];
        const patch = diff(baseline[index]);
        if (patch) realm[index] = patch;
      }
      return { version: 1, layout, root, lexical, globals: diff(globals), realm };
    },
    restore(state) {
      if (state.version !== 1 || state.layout !== layout)
        throw new Fail('Incompatible checkpoint realm');
      const indices = ownKeys(state.realm);
      for (let i = 0; i < indices.length; i++) {
        const index = indices[i];
        apply(references[index], state.realm[index]);
      }
      apply(global, state.globals);
    },
  };
})`;
