# Packaging & catalog release (#80)

The receiver bundles its own per-system helpers (ffplay + tor + privoxy + libpulse/libtorsocks) into the
`.lgx` for zero-install (#75). This note explains how the flake builds that bundle purely, so the catalog CI
can build it.

## How the flake picks the right helpers per system

The bundle is injected through `mkLogosQmlModule`'s `postInstall` hook, which is a **single string** with
no system argument. Until 0.5.7 the flake picked the bundle with `builtins.currentSystem`, which is impure:
every build needed `--impure`, and the catalog CI (which builds purely) failed with
`error: attribute 'currentSystem' missing`, so releases went to the catalog by hand.

Since 2026-12-07 the flake calls the builder **once per system** (`moduleFor system`), each call with that
system's helper bundle in `postInstall`, and takes every per-system output (`packages`, `devShells`,
`apps`, …) from its own call. Nix evaluates lazily, so building one system only evaluates that system's
helpers. A normal pure build works:

```bash
nix build .#lgx-portable       # linux-amd64 on x86_64-linux, darwin-arm64 on an Apple Silicon Mac
```

Verified: the pure builds are byte-identical to the 0.5.7 release built the old way, on both
x86_64-linux and aarch64-darwin.

## Catalog release

The `Release receiver-basecamp` workflow in `xAlisher/logos-basecamp-modules` builds each variant on its
native runner from the pinned submodule commit, so a normal `/release` propagates: bump the submodule to
the release tag, run the workflow, then sign the catalog `.lgx` and rebuild the index (catalog convention).

The helper bundle covers x86_64-linux and aarch64-darwin. Other systems evaluate, but their helpers are
untested.

## Upstream

`logos-co/logos-module-builder` PR #184 lets `postInstall` be a function `{ system, pkgs }: string`. When it
merges, `moduleFor` can collapse back into a single builder call with the function form:

```nix
postInstall = { system, pkgs }: ''
  mkdir -p $out/lib/bin
  cp -a ${helperBundleFor system}/. $out/lib/bin/
'';
```

## See also
- #75 self-contained bundling · #77 flake-native `postInstall` injection · #81 bundled-deps security · `docs/BUNDLED-DEPS.md`
