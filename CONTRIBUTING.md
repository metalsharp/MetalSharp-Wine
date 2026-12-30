<img src="docs/images/contributing.svg" alt="" width="100%">

# Contributing to MetalSharp Wine

Thanks for helping. [Features](docs/FEATURES.md) lists what MetalSharp Wine includes, [Design](docs/STATUS.md) how it works and what is open, and [Building](docs/BUILDING.md) how to build it.

- [Before you start](#before-you-start)
- [Where changes go](#where-changes-go)
- [Building and testing](#building-and-testing)
- [Rules](#rules)

## Before you start

- **Bugs and program reports**: open an issue. [Report a problem](docs/REPORTING.md) says what to include and how to make a log.
- **Security issues**: never in a public issue. See [SECURITY.md](SECURITY.md).
- **Larger changes** (a new backend, a change to the loader policy, the signing or the entitlements, a new bundled component): open an issue first, so the approach is agreed before the work.
- **Elsewhere:** some parts live in other repositories. Contribute those there:

| Part | Repository |
|---|---|
| Mullion | [dttdrv/mullion](https://github.com/dttdrv/mullion) |
| MetalVulkan: VKD3D-Proton, DXVK and MoltenVK | [metalsharp/MetalVulkan](https://github.com/metalsharp/MetalVulkan) |
| WineMetalGL | [metalsharp/WineMetalGL](https://github.com/metalsharp/WineMetalGL) |
| MetalCL | [metalsharp/MetalCL](https://github.com/metalsharp/MetalCL) |
| MetalVR | [metalsharp/MetalVR](https://github.com/metalsharp/MetalVR) |
| The MetalSharp app: its library, stores and settings | [metalsharp/MetalSharp](https://github.com/metalsharp/MetalSharp) |

## Where changes go

| Change | Where |
|---|---|
| Wine, arm64 | a commit on branch `source/wine` (`src/wine`), exported to `patches/wine` with `git format-patch` |
| Wine, x86_64 | the same on `source/wine-x86_64` (`src/wine-x86_64`) and `patches/wine-x86_64`. Most fixes belong in both |
| FEX | a commit on branch `source/fex` (`src/FEX`), exported to `patches/fex`. The FEX fork is never sent upstream: FEX does not accept AI-assisted contributions |
| WineMetalGL's arm64 Wine module | branch `source/winemetalgl`, and upstream as a pull request to WineMetalGL |
| Build, packaging, signing, tests | `scripts/`, `tests/src/` on `main` |

`main` pins every submodule in `src/` to the tip of the branch `.gitmodules` names for it, so `main` always names the commits a release is built from. Merge a change into its `source/*` branch first, then move the pin:

```bash
git config core.hooksPath .githooks   # once: the pre-commit hook moves pins as you commit
python3 scripts/pins.py update        # or by hand: moves stale pins, writes the missing patches
```

- **`scripts/pins.py update`** moves each pin that is behind to its branch's tip. It writes the patches of the commits that brings in to `patches/wine`, `patches/wine-x86_64` or `patches/fex`, staged for the commit. It leaves the checkouts alone (`git submodule update src/wine` moves one).
- **A move of more than 60 commits,** such as a rebase onto a new Wine release, needs its series exported again by hand.
- **The checks:** CI's Script syntax check, which `main` requires, fails a pull request whose pins are behind or lack patches. The Pins workflow checks `main` every hour. `build-all.sh` won't build from stale pins, or from submodule checkouts that aren't at them.

## Building and testing

[Building](docs/BUILDING.md) has the steps:

```bash
git clone --recurse-submodules https://github.com/metalsharp/MetalSharp-Wine.git
zsh scripts/build-all.sh
```

Before you open a pull request:

1. Build it.
2. Run the smoke tests for what you changed, from the unpackaged `install/` tree, on every architecture they cover:

   ```bash
   zsh scripts/build-tests.sh
   install/bin/wine tests/bin/<test>-<arch>.exe
   ```

   32-bit programs need the signed app, built by `scripts/sign-app.sh` with a Developer ID and the provisioning profile.
3. Run Wine's [conformance tests](docs/TESTING.md) only for changes to ntdll, the loader, wineserver or sync, and say which units you ran. The full suites take hours.

## Rules

- **Patches and branches stay in step:** `patches/` and the `source/*` branches describe the same commits.
- **No Rosetta and no hardware TSO** in the arm64 build: nothing in it may depend on either. The x86_64 build runs under Rosetta.
- **Images:** `scripts/docs-images.py` draws the ones in `docs/images`. Change them there.
- **A new component** goes in [Licenses](docs/LICENSES.md), and its license text in the app.
- **Pinned downloads:** every dependency the scripts fetch is pinned to a version and checked against a SHA-256.
- **Prefixes stay private:** no Wine prefixes, user registries or other personal data in commits.
- **Licenses:** MetalSharp Wine's own material is AGPL-3.0 ([LICENSE](LICENSE)). Changes to Wine stay LGPL-2.1-or-later and changes to FEX stay MIT, like the code they change.
