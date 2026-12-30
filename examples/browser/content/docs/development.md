---
title: Development
description: Build quickjs-wasi from source, run tests and upgrade QuickJS-NG.
---

Build the runtime and its extensions locally to run the tests or work on the [playground](/).

## Prerequisites

- [wasi-sdk](https://github.com/WebAssembly/wasi-sdk) 32. `make setup` installs it in `/tmp/wasi-sdk` unless you set `WASI_SDK`.
- Node.js 24 or later for the docs and examples
- pnpm

## Building locally

```sh
# Clone with submodules
git clone --recursive https://github.com/vercel-labs/quickjs-wasi.git
cd quickjs-wasi

pnpm install
make setup
pnpm build
pnpm test
```

## Run the docs locally

Run `pnpm --dir examples/browser dev` after building the runtime. Edit the Fumadocs pages in `examples/browser/content/docs/` and update the sidebar in `meta.json`. Run `pnpm --dir examples/browser build` to generate the static site in `examples/browser/out/`.

## Upgrading QuickJS-NG

The build copies `quickjs.c` and `quickjs.h` into `build/quickjs-ng/` and applies `c/quickjs-ng-checkpoint.patch` there. The submodule stays unchanged. `c/quickjs-checkpoint.c` uses private engine structures, so review changes to suspended frames, bytecode, GC and object layouts on every upgrade, even if the patch still applies.

CI checks each of these on every PR. To reproduce them locally after updating the submodule:

```sh
make test-checkpoint-native  # Native ASan and UBSan suite
make check-checkpoint-fields # Compare Clang's WASI AST with the reviewed field inventory
pnpm build                   # Build the reactor, standard extensions and TypeScript
pnpm test                    # Includes differential and property-based tests
git -C quickjs-ng submodule update --init --checkout --depth 1 test262
pnpm test:checkpoint:test262
```

`make print-checkpoint-fields` lists current field names, types, bit widths and nested unions. Review each change against the codec before assigning a policy in [the inventory](https://github.com/vercel-labs/quickjs-wasi/blob/main/test/checkpoint-fields.txt). This catches structural changes, not changes to the meaning of an existing field.

The generated tests compare intermediate results across multiple saves, alternating fresh VMs and prepared clones. Reproduce or expand a run with `CHECKPOINT_SEED=6177 CHECKPOINT_RUNS=200 pnpm exec vitest run test/checkpoint-generations.test.ts`. Fast-check reports the seed and shrunk failing sequence.

The [Test262 runner](https://github.com/vercel-labs/quickjs-wasi/blob/main/test/checkpoint-test262.mjs) uses the revision pinned by QuickJS-NG. It selects self-contained synchronous built-in tests, runs the original script, and injects an `await` before a top-level assertion for both restore paths. This is a checkpoint parity suite, not a full Test262 conformance run.
