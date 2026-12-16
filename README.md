<div align="center">

<img width="80" height="80" alt="MetalSharp Wine" src="https://github.com/user-attachments/assets/87d1a9ab-a9dd-46d6-ad4b-db646ef07b7a" />

# MetalSharp Wine

[![Release](https://img.shields.io/github/v/release/metalsharp/MetalSharp-Wine?style=for-the-badge)](https://github.com/metalsharp/MetalSharp-Wine/releases/latest)
[![License: AGPL-3.0](https://img.shields.io/badge/License-AGPL--3.0-purple.svg?style=for-the-badge)](LICENSE)
<a href="https://discord.gg/H3YrTQ9ZJU"><img src="https://img.shields.io/badge/Discord-Join%20Chat-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Discord"></a>
<a href="https://github.com/metalsharp/MetalSharp-Wine/releases"><img src="https://img.shields.io/github/downloads/metalsharp/MetalSharp-Wine/total?style=for-the-badge" alt="Downloads"></a>

**Run Windows games and programs on Apple Silicon**

The open-source Wine behind [MetalSharp](https://github.com/metalsharp/MetalSharp). Also used in [LeviLauncher](https://github.com/LiteLDev/LeviLauncher), [Blockintosh](https://www.blockintosh.org) and [PearSilicon](https://github.com/denizomer10/PearSilicon).

</div>

---

## General Overview; 

**Metalsharp Wine** has two versions: Arm64 Wine with FEX for MacOS 27+, and x86_64 Wine For MacOS 15+. They are both Wine 12.0-Rc1, heavily modified with many improvements to cover a large surface of applications. 

> We attempt to cover graphics from the lowest available options to the highest available options: 

**[MetalVulkan](https://github.com/metalsharp/MetalVulkan)**: Translates Vkd3d-Proton, Dxvk, & D7vk on a single lane using Metalsharps universal modified MoltenVK. D3D12 -> D3D3 graphics on a single lane. 

**[WineMetalGL](https://github.com/metalsharp/WineMetalGL)**: Supports running games on OpenGL 1.0 -> 4.6, translated to Metal. 

**[Mullion](https://github.com/dttdrv/mullion)**: A DXMT fork that supports D3D12/11/10 x86/x64 to Metal, on x86_64 and Arm64. 

**D3DMetal**: Supports D3D12/11/10 x64 to Metal, on Arm64/x86_64. Includes Apple's `crossarchitecure.framework` as a toggle-on option. 

___

_MetalSharp Wine is a heavily developed research project meant to cover as much as possible that other Wine projects usually fail to cover / miss. The goal is to support the entire ecosystem of Windows programs._

___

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
| What the x86_64 app is made of | [The x86_64 build](docs/X86_64.md) |

## Work on it

| How to | Page |
|---|---|
| Build both apps | [Building](docs/BUILDING.md) |
| Send a change | [Contributing](CONTRIBUTING.md) |
| Find where each part comes from | [Provenance](docs/PROVENANCE.md) |
| Report a security problem | [Security](SECURITY.md) |

## License

[AGPL-3.0](LICENSE) for MetalSharp Wine's own material. Wine, FEX and the other parts keep [their own licenses](docs/LICENSES.md). The Linux engine is the work of Zagrios and the contributors of [Obelisk](https://github.com/Zagrios/Obelisk).
