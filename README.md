<div align="center">

<img src="docs/images/metalsharp-wine.svg" alt="" width="100%">

# MetalSharp Wine

[![Release](https://img.shields.io/github/v/release/metalsharp/MetalSharp-Wine?style=for-the-badge)](https://github.com/metalsharp/MetalSharp-Wine/releases/latest)
[![License: AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-purple.svg?style=for-the-badge)](LICENSE)
<a href="https://discord.gg/H3YrTQ9ZJU"><img src="https://img.shields.io/badge/Discord-Join%20Chat-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Discord"></a>
<a href="https://github.com/metalsharp/MetalSharp-Wine/releases"><img src="https://img.shields.io/github/downloads/metalsharp/MetalSharp-Wine/total?style=for-the-badge" alt="Downloads"></a>

**Run Windows games and programs on Apple Silicon**

The open-source Wine behind [MetalSharp](https://github.com/metalsharp/MetalSharp). Also used in [LeviLauncher](https://github.com/LiteLDev/LeviLauncher), [Blockintosh](https://www.blockintosh.org)
</div>

---

MetalSharp Wine runs Windows games and programs on a Mac, with their graphics on Metal. It is Wine 12.0-rc1 with many changes of its own, and it aims to cover what other Wine builds for the Mac leave out.

| App | For | How it runs x86 programs |
|---|---|---|
| **arm64** | macOS 27 and later | [FEX](https://github.com/FEX-Emu/FEX), without Rosetta |
| **x86_64** | macOS 15 and later | Rosetta 2 |

| Graphics | What it runs on Metal |
|---|---|
| **[Mullion](https://github.com/dttdrv/mullion)** | Direct3D 10, 11 and 12, and Direct3D 9 in the arm64 app |
| **[MetalVulkan](https://github.com/metalsharp/MetalVulkan)** | Vulkan, and Direct3D 3 to 12 through VKD3D-Proton, DXVK and d7vk |
| **D3DMetal** | Direct3D 10, 11 and 12 in 64-bit programs. It is Apple's |
| **[WineMetalGL](https://github.com/metalsharp/WineMetalGL)** | OpenGL 1.0 to 4.6 |

## Get started

| How to | Page |
|---|---|
| Pick a download and install it | [Install](docs/INSTALL.md) |
| Run a Windows program or installer | [Run a program](docs/USAGE.md) |
| Pick a graphics lane | [Graphics lanes](docs/USAGE.md#graphics-lanes) |

## Play games from a store

| How to play games from | Page |
|---|---|
| Steam | [Steam](docs/stores/steam.md) |
| Epic Games | [Epic Games](docs/stores/epic-games.md) |
| GOG | [GOG](docs/stores/gog.md) |
| Battle.net | [Battle.net](docs/stores/battlenet.md) |
| Ubisoft Connect | [Ubisoft Connect](docs/stores/ubisoft-connect.md) |
| EA app | [EA app](docs/stores/ea-app.md) |
| Rockstar Games Launcher | [Rockstar](docs/stores/rockstar.md) |
| Game Jolt, itch.io and other downloads | [Downloads](docs/stores/game-jolt.md) |

## Change how a game runs

| How to | Page |
|---|---|
| Set options and environment variables | [Options](docs/OPTIONS.md) |
| Give one game its own settings | [Settings for one game](docs/OPTIONS.md#settings-for-one-game) |
| Fix a common problem | [Common fixes](docs/OPTIONS.md#common-fixes) |
| Play a game with Easy Anti-Cheat | [Easy Anti-Cheat games](docs/ANTI-CHEAT.md) |
| Report a problem | [Report a problem](docs/REPORTING.md) |

## About MetalSharp Wine

| What you want to know | Page |
|---|---|
| What changed in each release | [What's new](docs/CHANGES.md) |
| What is included, and its limits | [Features](docs/FEATURES.md) |
| How fast it is | [Performance](docs/PERFORMANCE.md) |
| How it works | [Design](docs/STATUS.md) |
| What the x86_64 app is made of | [The x86_64 build](docs/X86_64.md) |

## Work on it

| How to | Page |
|---|---|
| Build both apps | [Building](docs/BUILDING.md) |
| Send a change | [Contributing](CONTRIBUTING.md) |
| See the results of Wine's own tests | [Conformance testing](docs/TESTING.md) |
| Find where each part comes from | [Provenance](docs/PROVENANCE.md) |
| Find a part's license | [Licenses](docs/LICENSES.md) |
| Report a security problem | [Security](SECURITY.md) |

## License

[AGPL-3.0](LICENSE) for MetalSharp Wine's own material. Wine, FEX and the other parts keep [their own licenses](docs/LICENSES.md). The Linux engine is the work of Zagrios and the contributors of [Obelisk](https://github.com/Zagrios/Obelisk).
