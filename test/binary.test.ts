import { describe, it, expect } from 'vitest';
import { Intrinsics, QuickJS } from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

describe('ArrayBuffer', () => {
  it('should create an ArrayBuffer from host data', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using ab = vm.newArrayBuffer(new Uint8Array([1, 2, 3, 4]).buffer);
    vm.setProp(vm.global, 'buf', ab);
    expect(vm.evalCode('buf instanceof ArrayBuffer').consume(h => vm.dump(h))).toBe(true);
    expect(vm.evalCode('buf.byteLength').consume(h => vm.dump(h))).toBe(4);
  });

  it('should accept Uint8Array as input to newArrayBuffer', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using ab = vm.newArrayBuffer(new Uint8Array([10, 20, 30]));
    vm.setProp(vm.global, 'buf', ab);
    expect(vm.evalCode('buf.byteLength').consume(h => vm.dump(h))).toBe(3);
    expect(vm.evalCode('new Uint8Array(buf)[0]').consume(h => vm.dump(h))).toBe(10);
  });

  it('should extract an ArrayBuffer to host', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using ab = vm.evalCode('new ArrayBuffer(4)');
    const hostBuf = ab.toArrayBuffer();
    expect(hostBuf).toBeInstanceOf(ArrayBuffer);
    expect(hostBuf.byteLength).toBe(4);
  });

  it('should round-trip ArrayBuffer data', async () => {
    using vm = await QuickJS.create(wasmBytes);
    const original = new Uint8Array([0xDE, 0xAD, 0xBE, 0xEF]);
    using ab = vm.newArrayBuffer(original);
    vm.setProp(vm.global, 'buf', ab);

    // Modify in QuickJS
    vm.evalCode('new Uint8Array(buf)[1] = 0xFF').dispose();

    // Read back
    using result = vm.evalCode('buf');
    const hostBuf = new Uint8Array(result.toArrayBuffer());
    expect(hostBuf[0]).toBe(0xDE);
    expect(hostBuf[1]).toBe(0xFF); // modified
    expect(hostBuf[2]).toBe(0xBE);
    expect(hostBuf[3]).toBe(0xEF);
  });

  it('should dump() ArrayBuffer values', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using ab = vm.evalCode('new ArrayBuffer(3)');
    const dumped = vm.dump(ab);
    expect(dumped).toBeInstanceOf(ArrayBuffer);
    expect((dumped as ArrayBuffer).byteLength).toBe(3);
  });
});

function expectNoException(vm: QuickJS) {
  using exception = vm.getException();
  expect(exception.isUndefined || exception.isNull).toBe(true);
}

describe('binary views', () => {
  it.each([
    ['buf, 1, 2', [8, 7]],
    ['buf', [9, 8, 7, 6]],
    ['buf, 4, 0', []],
  ] as const)('copies only the window of new DataView(%s)', async (args, bytes) => {
    using vm = await QuickJS.create(wasmBytes);
    using view = vm.evalCode(`const buf = new Uint8Array([9,8,7,6]).buffer; new DataView(${args})`);
    expect([...view.toUint8Array()]).toEqual(bytes);
    expect(view.toArrayBuffer().byteLength).toBe(bytes.length);
    const dumped = vm.dump(view) as DataView;
    expect(dumped).toBeInstanceOf(DataView);
    expect([...new Uint8Array(dumped.buffer)]).toEqual(bytes);
    expectNoException(vm);
  });

  it.each(['DataView', 'Uint16Array'])('tracks %s length after resizing', async type => {
    using vm = await QuickJS.create(wasmBytes);
    using view = vm.evalCode(`const buf = new ArrayBuffer(6, { maxByteLength: 12 }); new ${type}(buf, 2)`);
    vm.evalCode('buf.resize(4)').dispose();
    expect(view.toArrayBuffer().byteLength).toBe(2);
    vm.evalCode('buf.resize(10)').dispose();
    expect(view.toArrayBuffer().byteLength).toBe(8);
  });

  it('reads shared buffers and their views', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using buffer = vm.evalCode('const b = new SharedArrayBuffer(3); new Uint8Array(b).set([1,2,3]); b');
    expect([...buffer.toUint8Array()]).toEqual([1, 2, 3]);
    using view = vm.evalCode('new DataView(b, 1)');
    expect([...view.toUint8Array()]).toEqual([2, 3]);
  });

  it.each(['({ a: 1 })', '[1, 2]'])('does not leave an exception after dumping %s', async code => {
    using vm = await QuickJS.create(wasmBytes);
    using value = vm.evalCode(code);
    vm.dump(value);
    expectNoException(vm);
    expect(() => value.toUint8Array()).toThrow('Value is not an ArrayBuffer, typed array or DataView');
    expectNoException(vm);
  });

  it.each(['b', 'new Uint8Array(b)', 'new DataView(b)'])('reports detachment of %s', async source => {
    using vm = await QuickJS.create(wasmBytes);
    using value = vm.evalCode(`const b = new ArrayBuffer(4); const v = ${source}; b.transfer(); v`);
    expect(() => value.toUint8Array()).toThrow('Cannot read a detached ArrayBuffer');
    expectNoException(vm);
  });

  it.each(['Uint8Array', 'DataView'])('reports an out-of-bounds %s', async type => {
    using vm = await QuickJS.create(wasmBytes);
    using view = vm.evalCode(`
      const b = new ArrayBuffer(8, { maxByteLength: 16 });
      const v = new ${type}(b, 2, 4);
      b.resize(4);
      v
    `);
    expect(() => view.toUint8Array()).toThrow('Typed array or DataView is out of bounds');
    expectNoException(vm);
  });

  it('ignores guest replacements of native accessors, including after restore', async () => {
    using vm = await QuickJS.create(wasmBytes);
    vm.evalCode(`
      const b = new Uint8Array([9, 8, 7, 6]).buffer;
      const dv = new DataView(b, 1, 2);
      const ta = new Uint16Array(b).subarray(1);
      let calls = 0;
      for (const proto of [DataView.prototype, Object.getPrototypeOf(Uint16Array.prototype)]) {
        for (const key of ['buffer', 'byteOffset', 'byteLength']) {
          Object.defineProperty(proto, key, { get() { calls++; throw new Error(key); } });
        }
      }
    `).dispose();
    using restored = await QuickJS.restore(vm.snapshot(), wasmBytes);
    for (const runtime of [vm, restored]) {
      using dv = runtime.evalCode('dv');
      using ta = runtime.evalCode('ta');
      expect([...dv.toUint8Array()]).toEqual([8, 7]);
      expect([...ta.toUint8Array()]).toEqual([7, 6]);
      expect(runtime.evalCode('calls').consume(h => runtime.dump(h))).toBe(0);
    }
  });

  it('reads host-created buffers without typed array intrinsics', async () => {
    using vm = await QuickJS.create({ wasm: wasmBytes, intrinsics: Intrinsics.ALL & ~Intrinsics.TYPED_ARRAYS });
    using buffer = vm.newArrayBuffer(new Uint8Array([1, 2]));
    expect([...new Uint8Array(buffer.toArrayBuffer())]).toEqual([1, 2]);
    expectNoException(vm);
  });

  it.each([
    ['Int8Array', '-1', new Int8Array([-1])],
    ['Uint8ClampedArray', '300', new Uint8ClampedArray([255])],
    ['Float32Array', '1.5', new Float32Array([1.5])],
    ['BigInt64Array', '-1n', new BigInt64Array([-1n])],
  ] as const)('preserves %s when dumping', async (type, value, expected) => {
    using vm = await QuickJS.create(wasmBytes);
    using view = vm.evalCode(`new ${type}([${value}])`);
    expect(vm.dump(view)).toStrictEqual(expected);
  });
});

describe('Uint8Array', () => {
  it('should create a Uint8Array from host data', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using u8 = vm.newUint8Array(new Uint8Array([5, 6, 7]));
    vm.setProp(vm.global, 'arr', u8);
    expect(vm.evalCode('arr instanceof Uint8Array').consume(h => vm.dump(h))).toBe(true);
    expect(vm.evalCode('arr.length').consume(h => vm.dump(h))).toBe(3);
    expect(vm.evalCode('arr[0]').consume(h => vm.dump(h))).toBe(5);
    expect(vm.evalCode('arr[2]').consume(h => vm.dump(h))).toBe(7);
  });

  it('should extract a Uint8Array to host', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using u8 = vm.evalCode('new Uint8Array([10, 20, 30])');
    const hostArr = u8.toUint8Array();
    expect(hostArr).toBeInstanceOf(Uint8Array);
    expect(Array.from(hostArr)).toEqual([10, 20, 30]);
  });

  it('should round-trip Uint8Array data', async () => {
    using vm = await QuickJS.create(wasmBytes);
    const original = new Uint8Array([1, 2, 3, 4, 5]);
    using u8 = vm.newUint8Array(original);
    vm.setProp(vm.global, 'arr', u8);

    // Reverse in QuickJS
    vm.evalCode('arr.reverse()').dispose();

    // Read back
    using result = vm.evalCode('arr');
    const hostArr = result.toUint8Array();
    expect(Array.from(hostArr)).toEqual([5, 4, 3, 2, 1]);
  });

  it('should dump() Uint8Array values', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using u8 = vm.evalCode('new Uint8Array([1, 2, 3])');
    const dumped = vm.dump(u8);
    expect(dumped).toBeInstanceOf(Uint8Array);
    expect(Array.from(dumped as Uint8Array)).toEqual([1, 2, 3]);
  });

  it('should handle empty Uint8Array', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using u8 = vm.newUint8Array(new Uint8Array(0));
    vm.setProp(vm.global, 'arr', u8);
    expect(vm.evalCode('arr.length').consume(h => vm.dump(h))).toBe(0);
    const hostArr = u8.toUint8Array();
    expect(hostArr.length).toBe(0);
  });

  it('should handle large Uint8Array', async () => {
    using vm = await QuickJS.create(wasmBytes);
    const large = new Uint8Array(65536);
    for (let i = 0; i < large.length; i++) large[i] = i & 0xFF;
    using u8 = vm.newUint8Array(large);
    vm.setProp(vm.global, 'arr', u8);
    expect(vm.evalCode('arr.length').consume(h => vm.dump(h))).toBe(65536);
    expect(vm.evalCode('arr[0]').consume(h => vm.dump(h))).toBe(0);
    expect(vm.evalCode('arr[255]').consume(h => vm.dump(h))).toBe(255);
    expect(vm.evalCode('arr[256]').consume(h => vm.dump(h))).toBe(0);
  });
});

describe('hostToHandle with binary data', () => {
  it('should convert ArrayBuffer via hostToHandle', async () => {
    using vm = await QuickJS.create(wasmBytes);
    const buf = new ArrayBuffer(4);
    new Uint8Array(buf).set([1, 2, 3, 4]);
    using handle = vm.hostToHandle(buf);
    vm.setProp(vm.global, 'buf', handle);
    expect(vm.evalCode('buf instanceof ArrayBuffer').consume(h => vm.dump(h))).toBe(true);
    expect(vm.evalCode('new Uint8Array(buf)[2]').consume(h => vm.dump(h))).toBe(3);
  });

  it('should convert Uint8Array via hostToHandle', async () => {
    using vm = await QuickJS.create(wasmBytes);
    using handle = vm.hostToHandle(new Uint8Array([10, 20, 30]));
    vm.setProp(vm.global, 'arr', handle);
    expect(vm.evalCode('arr instanceof Uint8Array').consume(h => vm.dump(h))).toBe(true);
    expect(vm.evalCode('arr[1]').consume(h => vm.dump(h))).toBe(20);
  });
});
