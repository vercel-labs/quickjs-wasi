import { describe, expect, it } from 'vitest';
import { JSException, QuickJS } from '../src/index.ts';
import { wasmBytes } from './helpers.ts';

describe('pending job stepping', () => {
  it('reports hasPendingJob() and steps one job at a time via executePendingJob()', async () => {
    using vm = await QuickJS.create(wasmBytes);
    expect(vm.hasPendingJob()).toBe(false);
    expect(vm.executePendingJob()).toBe(false);

    vm.evalCode(`
      globalThis.log = [];
      Promise.resolve().then(() => {
        globalThis.log.push(1);
        Promise.resolve().then(() => globalThis.log.push(3));
      });
      Promise.resolve().then(() => globalThis.log.push(2));
    `).dispose();

    expect(vm.hasPendingJob()).toBe(true);
    expect(vm.executePendingJob()).toBe(true);
    expect(vm.dump(vm.evalCode('globalThis.log'))).toEqual([1]);

    expect(vm.hasPendingJob()).toBe(true);
    expect(vm.executePendingJob()).toBe(true);
    expect(vm.dump(vm.evalCode('globalThis.log'))).toEqual([1, 2]);

    expect(vm.hasPendingJob()).toBe(true);
    expect(vm.executePendingJob()).toBe(true);
    expect(vm.dump(vm.evalCode('globalThis.log'))).toEqual([1, 2, 3]);

    expect(vm.hasPendingJob()).toBe(false);
    expect(vm.executePendingJob()).toBe(false);
  });

  it('stops exactly at top-level promise settlement before trailing queued jobs mutate the result (#71)', async () => {
    const script = `
      (async () => {
        await null;
        const obj = { n: 1 };
        Promise.resolve().then(() => { obj.n = 2; });
        return obj;
      })()
    `;

    // Stepping with executePendingJob() stops at settlement: { n: 1 }.
    {
      using vm = await QuickJS.create(wasmBytes);
      using promise = vm.evalCode(script);

      // 0 = pending, 1 = fulfilled, 2 = rejected
      expect(promise.promiseState).toBe(0);
      while (promise.promiseState === 0 && vm.executePendingJob()) {
        // step one job at a time until top-level promise settles
      }

      expect(promise.promiseState).toBe(1);
      // The trailing mutation job is still queued and has not run.
      expect(vm.hasPendingJob()).toBe(true);

      const settled = await vm.resolvePromise(promise);
      expect('value' in settled).toBe(true);
      if ('value' in settled) {
        using value = settled.value;
        expect(vm.dump(value)).toEqual({ n: 1 });
      }
    }

    // Stepping with executePendingJobs(1) also stops at settlement: { n: 1 }.
    {
      using vm = await QuickJS.create(wasmBytes);
      using promise = vm.evalCode(script);

      while (promise.promiseState === 0 && vm.executePendingJobs(1) > 0) {
        // step one job at a time until top-level promise settles
      }

      expect(promise.promiseState).toBe(1);
      expect(vm.hasPendingJob()).toBe(true);

      const settled = await vm.resolvePromise(promise);
      expect('value' in settled).toBe(true);
      if ('value' in settled) {
        using value = settled.value;
        expect(vm.dump(value)).toEqual({ n: 1 });
      }
    }

    // By contrast, a full drain runs the trailing job and mutates obj to { n: 2 }.
    {
      using vm = await QuickJS.create(wasmBytes);
      using promise = vm.evalCode(script);
      vm.executePendingJobs();
      expect(promise.promiseState).toBe(1);
      expect(vm.hasPendingJob()).toBe(false);

      const settled = await vm.resolvePromise(promise);
      expect('value' in settled).toBe(true);
      if ('value' in settled) {
        using value = settled.value;
        expect(vm.dump(value)).toEqual({ n: 2 });
      }
    }
  });

  it('propagates exceptions thrown during executePendingJob() and executePendingJobs(maxJobs)', async () => {
    let shouldInterrupt = false;
    using vm = await QuickJS.create({
      wasm: wasmBytes,
      interruptHandler: () => shouldInterrupt,
    });
    vm.evalCode(`
      Promise.resolve().then(() => { while (true) {} });
      Promise.resolve().then(() => { globalThis.secondRan = true; });
    `).dispose();

    shouldInterrupt = true;
    expect(() => vm.executePendingJob()).toThrow(JSException);
    shouldInterrupt = false;

    // The second job is still queued and runs cleanly once un-interrupted.
    expect(vm.hasPendingJob()).toBe(true);
    expect(vm.executePendingJobs(1)).toBe(1);
    expect(vm.dump(vm.evalCode('globalThis.secondRan'))).toBe(true);
    expect(vm.hasPendingJob()).toBe(false);
  });

  it('supports maxJobs limit in executePendingJobs(maxJobs)', async () => {
    using vm = await QuickJS.create(wasmBytes);
    vm.evalCode(`
      globalThis.count = 0;
      for (let i = 0; i < 5; i++) {
        Promise.resolve().then(() => { globalThis.count++; });
      }
    `).dispose();

    expect(vm.executePendingJobs(0)).toBe(0);
    expect(vm.executePendingJobs(-1)).toBe(0);
    expect(vm.executePendingJobs(Number.NaN)).toBe(0);
    expect(vm.dump(vm.evalCode('globalThis.count'))).toBe(0);

    expect(vm.executePendingJobs(2)).toBe(2);
    expect(vm.dump(vm.evalCode('globalThis.count'))).toBe(2);
    expect(vm.hasPendingJob()).toBe(true);

    expect(vm.executePendingJobs(10)).toBe(3);
    expect(vm.dump(vm.evalCode('globalThis.count'))).toBe(5);
    expect(vm.hasPendingJob()).toBe(false);
    expect(vm.executePendingJobs()).toBe(0);
  });

  it('throws on a disposed VM', async () => {
    const vm = await QuickJS.create(wasmBytes);
    vm.dispose();
    expect(() => vm.hasPendingJob()).toThrow();
    expect(() => vm.executePendingJob()).toThrow();
    expect(() => vm.executePendingJobs(1)).toThrow();
  });
});
