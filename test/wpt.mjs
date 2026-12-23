// Runs the official web-platform-tests for an extension inside a QuickJS VM.
//
//   node test/wpt.mjs <extension> [filter]   (after `pnpm run build`)
//
// The pinned WPT revision is fetched into build/wpt on first use. Set WPT_DIR to
// use an existing checkout. Unexpected failures and unexpected passes both exit
// nonzero, so the exclusions below cannot go stale.
import { execFileSync } from 'node:child_process';
import { existsSync, globSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, isAbsolute, join, relative } from 'node:path';
import { availableParallelism } from 'node:os';
import { fileURLToPath } from 'node:url';
import { Worker, isMainThread, parentPort } from 'node:worker_threads';
import { QuickJS } from '../dist/index.js';

const revision = 'fd54c708796e1c4d0e49fbd9635a5e90b6bf4e59';
const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const wpt = process.env.WPT_DIR ?? join(root, 'build/wpt');
const verbose = process.argv.includes('--verbose');
const [extension, filter = ''] = process.argv.slice(2).filter((arg) => !arg.startsWith('--'));

/**
 * What to run for each extension.
 * - files: globs in the WPT repository
 * - skipped: not applicable. Matched against "/file: test name".
 * - expectedFailures: known differences, as [file pattern, test name pattern]
 */
const suites = {
  crypto: {
    files: ['WebCryptoAPI/**/*.any.js'],
    skipped: [
      // Specified outside https://w3c.github.io/webcrypto/
      /\/modern-algos\//, /\.tentative\./, /curve448|Ed448|X448/i,
      // Needs an insecure context
      /\/historical\./,
      // The bundled mbedTLS has no Ed25519. The specification has no mandatory algorithms (4.2).
      /Ed25519|eddsa/i,
    ],
    expectedFailures: [
      // These key usages come from another specification. In this one they are not
      // KeyUsage values (13), so they throw a TypeError instead of a SyntaxError.
      [/failures/, /encapsulate|decapsulate/],
      // Requires the PKCS#8 export of an EC key to omit ECPrivateKey.parameters.
      // The specification says that "the parameters field is present" (23.7.5).
      [/\/ec_importKey\./, /^(Good|PKCS8).*\(pkcs8, .*, true, /],
      // Requires the Web IDL QuotaExceededError class. This throws a DOMException with that name.
      [/\/getRandomValues\./, /^Large length/],
      // There is no WorkerGlobalScope.
      [/\/idlharness\./, /^WorkerGlobalScope interface/],
    ],
  },
  encoding: {
    files: ['encoding/*.any.js'],
    skipped: [
      // Legacy encodings, which TextDecoder does not support
      /\/(iso-2022-jp|single-byte|replacement|unsupported)-/, /-fatal-single-byte\./,
      /\/textdecoder-labels\..*=> (?!UTF-)/, /\/textencoder-constructor-non-utf\..*: (?!UTF-)/,
      /\/textdecoder-mistakes\..*: (?!.*(utf-|UTF-))/,
      // Needs a MessageChannel or streams
      /detached output buffer/, /DecoderStream|EncoderStream/,
    ],
    // These also decode Big5.
    expectedFailures: [[/\/textdecoder-eof\./, /./]],
  },
  headers: {
    files: ['fetch/api/headers/*.any.js'],
    skipped: [
      // Needs fetch(), Request, Response or XMLHttpRequest
      /\.tentative\./, /\/headers-(no-cors|forbidden-override)\./, /-last-event-id\./,
      /: (fetch\(\)|XMLHttpRequest) with /, /Set-Cookie is a forbidden response header/,
    ],
    expectedFailures: [],
  },
  'structured-clone': {
    files: ['html/webappapis/structured-clone/*.any.js'],
    skipped: [
      // Needs platform objects from other APIs
      /: .*(Blob|File|ImageBitmap|MessagePort|OffscreenCanvas|Response|non-serializable platform object)/,
      /: (A detached platform object|Transferring a non-transferable platform object|An object whose interface|A subclass instance)/,
    ],
    // The engine has no growable shared buffers.
    expectedFailures: [[/\/structured-clone\./, /^Growable SharedArrayBuffer$/]],
  },
  url: {
    files: ['url/*.any.js'],
    skipped: [/formData\(\)|, FormData\./],
    expectedFailures: [],
  },
};
const suite = suites[extension];
if (!suite) throw new Error(`Usage: node test/wpt.mjs <${Object.keys(suites).join('|')}> [filter]`);

const directories = [
  'common', 'encoding', 'fetch/api', 'html/webappapis/structured-clone', 'interfaces', 'resources',
  'url', 'WebCryptoAPI',
];
if (isMainThread && !process.env.WPT_DIR) {
  const stamp = join(wpt, '.checked-out');
  const wanted = [revision, ...directories].join('\n');
  if (!existsSync(stamp) || readFileSync(stamp, 'utf8') !== wanted) {
    rmSync(wpt, { recursive: true, force: true });
    const git = (...args) => execFileSync('git', ['-C', wpt, ...args], { stdio: 'inherit' });
    execFileSync('git', ['init', '-q', wpt], { stdio: 'inherit' });
    git('remote', 'add', 'origin', 'https://github.com/web-platform-tests/wpt.git');
    git('sparse-checkout', 'set', ...directories);
    git('fetch', '-q', '--depth=1', '--filter=blob:none', 'origin', revision);
    git('checkout', '-q', 'FETCH_HEAD');
    writeFileSync(stamp, wanted);
  }
}

const isSkipped = (name) => suite.skipped.some((pattern) => pattern.test(name));

// The WPT server rewrites this path.
const read = (path) => readFileSync(
  path.replace('resources/WebIDLParser.js', 'resources/webidl2/lib/webidl2.js'), 'utf8');
const wasm = await WebAssembly.compile(readFileSync(join(root, 'quickjs.wasm')));
const extensions = await Promise.all(['encoding', 'url', 'headers', 'structured-clone', 'crypto'].map(async (name) => ({
  name, wasm: await WebAssembly.compile(readFileSync(join(root, `extensions/${name}/${name}.so`))),
})));

const prelude = `
  globalThis.self = globalThis;
  globalThis.isSecureContext = true;
  globalThis.location = { search: '', href: 'https://web-platform.test/', pathname: '/' };
  globalThis.GLOBAL = { isWindow: () => false, isWorker: () => false, isShadowRealm: () => false };
  // Only used to get a shared buffer.
  globalThis.WebAssembly = { Memory: class { buffer = new SharedArrayBuffer(65536); } };
  globalThis.console = { log() {}, error() {}, warn() {} };
  // The structured clone tests create these while loading. The tests are skipped.
  globalThis.Blob = class {};
  globalThis.File = class extends Blob {};
`;

async function run(file) {
  const source = read(file);
  const resolve = (path) => isAbsolute(path) ? join(wpt, path) : join(dirname(file), path);
  const vm = await QuickJS.create({ wasm, extensions });
  try {
    const load = (code, name) => vm.evalCode(code, name).dispose();
    load(prelude, 'prelude.js');
    using fetchFile = vm.newFunction('__readFile', (path) => vm.newString(read(resolve(path.toString()))));
    vm.global.setProp('__readFile', fetchFile);
    load(`globalThis.fetch = async (path) => ({
      ok: true, text: async () => __readFile(path), json: async () => JSON.parse(__readFile(path)),
    });`, 'fetch.js');
    load(read(join(wpt, 'resources/testharness.js')), 'testharness.js');
    // Defined after testharness.js, which would otherwise expect a real worker.
    load(`
      globalThis.DedicatedWorkerGlobalScope = { [Symbol.hasInstance]: () => true };
      setup({ explicit_timeout: true });
      globalThis.__results = null;
      add_completion_callback((tests, status) => {
        __results = JSON.stringify({
          status: status.status, message: status.message,
          tests: tests.map(t => [t.name, t.status, t.message]),
        });
      });
    `, 'setup.js');
    for (const [, script] of source.matchAll(/^\/\/ META: script=(.*)$/gm)) {
      load(read(resolve(script)), script);
    }
    load(source, relative(wpt, file));
    load('typeof done === "function" && done()', 'done.js');
    vm.executePendingJobs();
    const results = vm.evalCode('__results').consume((h) => vm.dump(h));
    if (results === null) return [['(harness)', 1, 'did not complete']];
    const { status, message, tests } = JSON.parse(results);
    return status === 0 ? tests : [...tests, ['(harness)', 1, message]];
  } catch (error) {
    return [['(harness)', 1, String(error?.message ?? error)]];
  } finally {
    vm.dispose();
  }
}

async function main() {
  const files = globSync(suite.files, { cwd: wpt }).sort()
    .filter((file) => file.includes(filter) && !isSkipped(`/${file}`));
  let next = 0, passed = 0, expected = 0;
  const problems = [];

  function report(file, results, elapsed) {
    const tests = results.filter(([name]) => !isSkipped(`/${file}: ${name}`));
    let failures = 0;
    for (const [name, status, message] of tests) {
      const known = suite.expectedFailures.some(([path, test]) => path.test(`/${file}`) && test.test(name));
      if (status === 0 && !known) passed++;
      else if (status !== 0 && known) expected++;
      else {
        failures++;
        problems.push(status === 0 ? `${file}: unexpected pass: ${name}` : `${file}: ${name}: ${message}`);
      }
    }
    if (verbose || failures) {
      console.log(`${failures ? 'FAIL' : 'ok  '} ${file} (${tests.length - failures}/${tests.length}, ${Math.round(elapsed)} ms)`);
    }
  }

  await Promise.all(Array.from({ length: Math.min(availableParallelism(), files.length) }, async () => {
    const worker = new Worker(new URL(import.meta.url), { argv: process.argv.slice(2) });
    while (next < files.length) {
      const file = files[next++];
      const started = performance.now();
      const results = await new Promise((resolve, reject) => {
        worker.once('message', resolve);
        worker.once('error', reject);
        worker.postMessage(file);
      });
      worker.removeAllListeners('error');
      report(file, results, performance.now() - started);
    }
    await worker.terminate();
  }));

  if (problems.length) console.log(`\n${problems.slice(0, verbose ? undefined : 40).join('\n')}\n`);
  console.log(`${files.length} files: ${passed} passed, ${problems.length} unexpected, ${expected} expected failures`);
  process.exitCode = problems.length || !passed ? 1 : 0;
}

if (isMainThread) await main();
else parentPort.on('message', async (file) => parentPort.postMessage(await run(join(wpt, file))));
