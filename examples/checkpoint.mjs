// Run each phase in a separate Node.js 24+ process. See README.md.
import { readFile, writeFile } from 'node:fs/promises';
import { QuickJS } from 'quickjs-wasi';

const wasmBytes = await readFile(new URL(import.meta.resolve('quickjs-wasi/quickjs.wasm')));
const baselinePath = 'build/baseline.bin';
const runPath = 'build/run-123.bin';

async function build() {
  using vm = await QuickJS.create(wasmBytes);
  using prepared = vm.experimental_prepareCheckpoint({
    filename: 'order.js',
    code: `
      (subtotal => {
        const gate = Promise.withResolvers();
        const state = { resume: gate.resolve };
        (async () => {
          const shipping = await gate.promise;
          state.total = subtotal + shipping;
        })();
        return state;
      })
    `,
  });
  // Compile once, without running the script or supplying order data.
  await writeFile(baselinePath, vm.snapshotBytes());
}

async function openVM() {
  const baseline = QuickJS.deserializeSnapshot(await readFile(baselinePath));
  return QuickJS.restore(baseline, wasmBytes);
}

async function start() {
  using vm = await openVM();
  using checkpoint = vm.experimental_prepareCheckpoint();
  using order = checkpoint.run();
  using subtotal = vm.newNumber(40);
  using state = vm.callFunction(order, vm.undefined, subtotal);
  vm.executePendingJobs();
  await writeFile(runPath, checkpoint.capture(state));
}

async function resume() {
  using vm = await openVM();
  using checkpoint = vm.experimental_prepareCheckpoint();
  using state = checkpoint.restore(await readFile(runPath));
  using resolve = state.getProp('resume');
  using shipping = vm.newNumber(2);
  vm.callFunction(resolve, vm.undefined, shipping).dispose();
  vm.executePendingJobs();
  using total = state.getProp('total');
  console.log(total.toNumber()); // 42
}

switch (process.argv[2]) {
  case 'build': await build(); break;
  case 'start': await start(); break;
  case 'resume': await resume(); break;
  default: throw new Error('Usage: node examples/checkpoint.mjs <build|start|resume>');
}
