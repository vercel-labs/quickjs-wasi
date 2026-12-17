// Compare Clang's view of the actual WASI translation unit (including the
// checkpoint patch) with the reviewed field inventory. Paths, source lines
// and compiler-generated IDs are deliberately excluded.
import { readFileSync } from 'node:fs';
import { spawn } from 'node:child_process';
import { once } from 'node:events';

const records = new Map();

function fields(record, prefix = '') {
  const result = [];
  let nested;
  for (const child of record.inner ?? []) {
    if (child.kind === 'RecordDecl' && child.completeDefinition && !child.name) {
      nested = child;
    }
    if (child.kind !== 'FieldDecl') continue;
    const name = prefix + (child.name ?? '<anonymous>');
    if (nested) {
      result.push(`${name}: ${nested.tagUsed}`, ...fields(nested, `${name}.`));
      nested = undefined;
    } else {
      const bits = child.isBitfield ? ` : ${child.inner[0].value}` : '';
      result.push(`${name}: ${child.type.qualType}${bits}`);
    }
  }
  return result;
}

// With -ast-dump-filter Clang emits one top-level JSON document per
// declaration. Ignore function bodies instead of loading the full AST.
const [mode, compiler, ...args] = process.argv.slice(2);
for (const prefix of ['JS', 'BC']) {
  const clang = spawn(compiler, [...args, '-fsyntax-only', '-Xclang', '-ast-dump=json',
    '-Xclang', `-ast-dump-filter=${prefix}`], { stdio: ['ignore', 'pipe', 'inherit'] });
  const done = once(clang, 'close');
  let buffer = '';
  clang.stdout.setEncoding('utf8');
  for await (const chunk of clang.stdout) {
    buffer += chunk;
    let end;
    while ((end = buffer.indexOf('\n}\n')) >= 0) {
      const item = buffer.slice(0, end + 2);
      buffer = buffer.slice(end + 3);
      if (!item.slice(0, 128).includes('"RecordDecl"')) continue;
      const record = JSON.parse(item);
      if (record.completeDefinition && record.name) {
        records.set(record.name, fields(record));
      }
    }
  }
  if ((await done)[0] !== 0 || buffer.trim()) throw new Error('Incomplete Clang AST');
}

// Payloads reached through JSObject's union and the bytecode codec also
// matter when the checkpoint code doesn't name the type directly.
const source = readFileSync('c/quickjs-checkpoint.c', 'utf8');
const tracked = new Set([
  'JSClosureVar', 'JSVarDef', 'JSRegExp', 'JSDisposableResource', 'JSStringRope',
  'JSRuntime', 'JSObject', 'JSContext', 'JSStackFrame', 'JSFunctionBytecode',
]);
for (const name of source.match(/\b(?:JS|BC)[A-Z]\w+/g)) {
  if (records.has(name) && !name.startsWith('JSRealm') && !name.startsWith('JSCheckpoint') &&
      !name.startsWith('JSContinuation') && name !== 'JSPointerTable') tracked.add(name);
}

const actual = [];
for (const name of [...tracked].sort()) {
  if (!records.has(name)) throw new Error(`Missing Clang record: ${name}`);
  actual.push(`[${name}]`, ...records.get(name));
}
if (mode === 'print-checkpoint-fields') {
  console.log(actual.join('\n'));
} else {
  const expected = readFileSync('test/checkpoint-fields.txt', 'utf8')
    .split('\n').filter(line => line && !line.startsWith('#')).map(line => {
      if (line.startsWith('[')) return line;
      const match = /^(save|rebuild|reset|realm|host|unsupported) +(.+)$/.exec(line);
      if (!match) throw new Error(`Missing checkpoint policy: ${line}`);
      return match[2];
    });
  if (actual.join('\n') !== expected.join('\n')) {
    const i = actual.findIndex((line, index) => line !== expected[index]);
    const at = i === -1 ? actual.length : i;
    const record = actual.slice(0, at + 1).reverse().find(line => line.startsWith('['));
    throw new Error(`QuickJS layout changed in ${record}: expected "${expected[at]}", got "${actual[at]}". ` +
      'Review the codec and update test/checkpoint-fields.txt. Run make print-checkpoint-fields for the current layout.');
  }
  console.log(`Checked ${actual.length - tracked.size} fields across ${tracked.size} QuickJS records.`);
}
