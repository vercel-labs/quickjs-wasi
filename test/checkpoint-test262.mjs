// Exercise a pinned subset of Test262, without modifying its checkout.
// Run the original script as the oracle, then insert one suspension before
// a top-level assertion. Both restored runs must execute the remaining
// Test262 assertions and reach the end of the test.
import { readFileSync, readdirSync } from 'node:fs';
import { join } from 'node:path';
import ts from 'typescript';
import { QuickJS } from '../dist/index.js';

const dir = 'quickjs-ng/test262';
const wasm = new WebAssembly.Module(readFileSync('quickjs.wasm'));
const harness = ['sta.js', 'assert.js'].map(file => readFileSync(join(dir, 'harness', file), 'utf8')).join('\n');
const suites = [
  'ArrayIteratorPrototype', 'MapIteratorPrototype', 'SetIteratorPrototype',
  'StringIteratorPrototype', 'GeneratorPrototype', 'Iterator/prototype',
  'Array/prototype/entries', 'Array/prototype/values', 'ArrayBuffer/prototype/resize',
  'SharedArrayBuffer/prototype/byteLength', 'SharedArrayBuffer/prototype/slice',
  'Map/prototype', 'Set/prototype', 'WeakMap/prototype', 'WeakSet/prototype',
  'RegExp/prototype/exec', 'Symbol', 'Proxy/revocable', 'Object/freeze',
];

function suspend(file, source) {
  const header = source.match(/\/\*---([\s\S]*?)---\*\//)?.[1];
  // Only self-contained synchronous, positive, classic-script tests that
  // can run with function-local bindings and the standard assertion harness.
  if (!header || /^(negative|flags|includes):/m.test(header) ||
      /\$262|\$DONE|\b(?:eval|arguments)\b/.test(source)) return;
  const ast = ts.createSourceFile(file, source, ts.ScriptTarget.Latest, true, ts.ScriptKind.JS);
  const points = [];
  let initialized = false;
  for (const stmt of ast.statements) {
    if (ts.isVariableStatement(stmt) || ts.isClassDeclaration(stmt) || ts.isFunctionDeclaration(stmt)) {
      initialized = true;
    }
    if (!initialized || !ts.isExpressionStatement(stmt) || !ts.isCallExpression(stmt.expression)) continue;
    if (/^assert(?:\.\w+)?$/.test(stmt.expression.expression.getText(ast))) points.push(stmt.getStart(ast));
  }
  if (!points.length) return;
  const pos = points[Math.floor(points.length / 2)];
  return `${harness}
    const __gate = Promise.withResolvers();
    (async function () {
      ${source.slice(0, pos)}
      ;__gate.paused = true;
      await __gate.promise;
      ${source.slice(pos)}
    }).call(globalThis).then(
      () => { __gate.result = 'passed'; },
      error => { __gate.result = 'failed: ' + error; }
    );
    __gate`;
}

function resume(vm, gate) {
  using resolve = gate.getProp('resolve');
  vm.callFunction(resolve, vm.undefined).dispose();
  vm.executePendingJobs();
  using result = gate.getProp('result');
  if (result.toString() !== 'passed') throw new Error(`after resume: ${result.toString()}`);
}

async function compare(file, source, code) {
  {
    using vm = await QuickJS.create(wasm);
    vm.evalCode(`${harness}\n${source}`, file).dispose();
    vm.executePendingJobs();
  }
  const options = { code, filename: file };
  let full, token, compact;
  {
    using vm = await QuickJS.create(wasm);
    using checkpoint = vm.experimental_prepareCheckpoint(options);
    using gate = checkpoint.run();
    vm.executePendingJobs();
    using paused = gate.getProp('paused');
    if (!paused.toBoolean()) throw new Error(`did not suspend: ${gate.getProp('result').toString()}`);
    token = vm.exportHandle(gate);
    full = vm.snapshot();
    compact = checkpoint.capture(gate);
  }
  {
    using vm = await QuickJS.restore(full, wasm);
    using gate = vm.importHandle(token);
    resume(vm, gate);
  }
  {
    using vm = await QuickJS.create(wasm);
    using reader = vm.experimental_prepareCheckpoint(options);
    using gate = reader.restore(compact);
    resume(vm, gate);
  }
}

let total = 0, failed = 0;
for (const suite of suites) {
  const base = join(dir, 'test/built-ins', suite);
  let count = 0;
  for (const path of readdirSync(base, { recursive: true }).sort()) {
    if (!path.endsWith('.js')) continue;
    const file = join(base, path);
    const source = readFileSync(file, 'utf8');
    const code = suspend(file, source);
    if (!code) continue;
    count++;
    try {
      await compare(file, source, code);
    } catch (err) {
      failed++;
      console.error(`${file}: ${err.message}`);
    }
  }
  if (!count) throw new Error(`No checkpoint cases selected in ${suite}`);
  total += count;
}
console.log(`Test262: ${total} checkpoint cases across ${suites.length} suites, ${failed} failures`);
if (failed || total < 300) process.exitCode = 1;
