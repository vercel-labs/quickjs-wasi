# Updating wasi-sdk

Treat any change to `WASI_SDK_VERSION_REQUIRED` in `Makefile` as a **semver major**
change for `quickjs-wasi`. The runtime and native extensions must use the same
SDK version because the ABI can change between releases. Passing tests with the
bundled extensions does not establish compatibility with existing custom binaries.

- Add a `major` changeset naming the old and new SDK versions and telling users
  to rebuild custom native extensions with the new SDK.
- Update the build instructions and native extension documentation.
- Run `make setup`, `make clean`, and `pnpm run build` to rebuild the runtime and
  all bundled extensions. Run `pnpm test` and `pnpm test:wpt <extension>` for
  each bundled extension.
