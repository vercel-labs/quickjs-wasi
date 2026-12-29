import { copyFileSync, mkdirSync } from 'node:fs';
import { createMDX } from 'fumadocs-mdx/next';

// Serve the workspace build, including the extensions exposed by the playground.
mkdirSync('public', { recursive: true });
for (const file of [
  'quickjs.wasm',
  'url.so',
  'encoding.so',
  'headers.so',
  'structured-clone.so',
  'crypto.so',
]) {
  copyFileSync(
    new URL(import.meta.resolve(`quickjs-wasi/${file}`)),
    `public/${file}`,
  );
}

export default createMDX()({
  output: 'export',
  trailingSlash: true,
});
