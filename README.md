<div align="center">

# AGE OF CALAMITY RECOMP
### ONLINE CO-OP

**Two players. Two screens. One adventure.**

An experimental online co-op mod for [AgeOfCalamityRecomp](https://github.com/eliasm4r/AgeOfCalamityRecomp).

![Co-op version](https://img.shields.io/badge/CO--OP-v1.0.5-cfa654?style=for-the-badge)
![Recomp version](https://img.shields.io/badge/RECOMP-0.5.13-235984?style=for-the-badge)
![Game update](https://img.shields.io/badge/GAME-1.3.0-235984?style=for-the-badge)
![Status](https://img.shields.io/badge/STATUS-EXPERIMENTAL-bc7049?style=for-the-badge)

[Overview](#overview) · [Getting started](#getting-started) · [Known issues](#known-issues) · [Roadmap](#not-yet-synchronized) · [Credits](#credits)

</div>

---

## Overview

Play missions together online, each on your own PC with your own camera. The host starts the mission and the guest follows. Both players need the same co-op version and access to the chosen mission and characters in their own saves.

> **Early development:** Co-op v1.0.5 is experimental. The 0.5.13 port and source-only installer still need an end-to-end test on two PCs. Some gameplay elements are not synchronized yet; see below.

## Getting started

1. Both players need their own copy of the game with update **1.3.0**, and an installation of **AgeOfCalamityRecomp 0.5.13** built from their own game files. No game files or keys are included here.
2. Both players need the same co-op build. The current installer is a **source-only local builder**, not yet a simple drop-in installer: it needs the complete Recomp source installation, its local build artifacts and an MSYS2 UCRT64 clang/LLVM toolchain with the original build dependencies. Building can take time and needs substantial available RAM. A game-only distribution is not sufficient yet.
3. Use a virtual LAN service such as **Radmin VPN, Hamachi or Tailscale**, or another working direct UDP connection. Both players must be reachable over that network; firewall and service configuration may be needed.
4. Launch the co-op game, open **F1 → Coop**, and connect using the host's address. The guest stays on the map while the host selects and starts the mission.

The **AoC Coop** desktop shortcut checks [GitHub Releases](https://github.com/Furancio/AgeOfCalamityRecomp-Coop/releases) before starting the game and offers **Update**, **Not Now**, or **Skip Update**. The update downloads a release installer, verifies its GitHub-provided SHA-256 digest and rebuilds the mod locally before starting the game. If the check is unavailable, the installed game starts normally. This flow still needs end-to-end verification. Downloads and rebuilding require network access, the original local build files, a compatible toolchain, sufficient RAM and the game to be closed. Starting the co-op executable directly bypasses the update check.

For update ordering, v1.0.35 is treated as an interim v1.0.3.5 fix: v1.0.3 < v1.0.35 < v1.0.4. GitHub releases must be marked **Latest** explicitly when needed so the launcher can find them.

### For developers

Compatibility checks, without compiling:

```powershell
<recomp-root>\python\python.exe tools\build_local.py --recomp-root "<recomp-root>" --prepare-only
```

The source-only installer can be built with `installer/build.ps1`. It embeds co-op source and patch metadata, then builds using the player's local Recomp files. Existing executables are backed up before replacement. Do not share generated executables or commit game data, keys, saves, logs, network addresses or build artifacts. Optional `background.jpg` artwork is not included.

## Known issues

- **Character movement animations are unstable:** your friend may slide across the ground or appear to teleport during a dodge or attack.
- Other bugs may occur: not every mission, character and feature has been tested.
- The 0.5.13 port and updater require real-world testing before being treated as a finished release.

## Not yet synchronized

The following are planned for future co-op updates:

- Divine Beast missions
- Koroks
- Chests

Meals selected on the map can now be shared with a player who has no meal selected. This has been tested on two local windows; testing on two PCs is still needed.

## Credits

- **[eliasm4r and AgeOfCalamityRecomp contributors](https://github.com/eliasm4r/AgeOfCalamityRecomp)** — the Recomp project this mod builds upon.
- **Claude and ChatGPT** — AI-assisted development, investigation and implementation. This project was developed using **vibe coding**.

GitHub's automatic contributor list reflects commit authors; AI tools are credited here instead.

## License and attribution

The project is provided under [GPL-3.0](LICENSE), following the upstream Recomp project. This is an independent fan project and is not affiliated with or endorsed by Nintendo or the original Recomp developers.
