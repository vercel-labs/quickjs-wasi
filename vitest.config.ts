import { configDefaults, defineConfig } from 'vitest/config';

// CI runs each project in its own job: `pnpm test --project crypto`.
const extensions = {
  crypto: ['test/crypto.test.ts'],
  encoding: ['test/encoding.test.ts', 'test/wpt-encoding.test.ts'],
  headers: ['test/headers.test.ts'],
  'structured-clone': ['test/structured-clone.test.ts'],
  url: ['test/extensions.test.ts', 'test/wpt-url.test.ts'],
};

export default defineConfig({
  test: {
    projects: [
      // Everything else, including tests that load several extensions
      {
        test: {
          name: 'core',
          include: ['test/**/*.test.ts'],
          exclude: [...configDefaults.exclude, ...Object.values(extensions).flat()],
        },
      },
      ...Object.entries(extensions).map(([name, include]) => ({ test: { name, include } })),
    ],
  },
});
