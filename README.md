# Age of Calamity Recomp — Online Co-op

**Experimental source-only preview. Not yet a tested public release.**

This project contains the co-op modifications and a local build tool. It does not contain game images, keys, saves, generated game code, or a compiled game executable. Each player supplies their own game data and an existing Age of Calamity Recomp installation. Do not commit generated files, build artifacts, logs, network addresses, saves or copyrighted game assets.

The current code targets game 1.3.0 and Recomp 0.5.9. It maintains independent save files and solo cameras. Both players need matching co-op builds; the existing direct UDP/Radmin connection is retained. The Cloudflare connection is not part of this preview.

## Local build preview

The installer is under development. It requires the complete Recomp **0.5.9 source installation including its existing local build artifacts** (`build/win/generated`, `build/win/lib`, and `build/win/host/obj`), the bundled Python, and an MSYS2 UCRT64 clang/LLVM toolchain with the dependencies used to build Recomp. A game-only distribution without those build artifacts is not yet supported. The builder checks source hashes, the version and game build ID, and stops if they do not match. Building locally can take time and requires substantial free RAM; it uses one compiler at a time.

Do not run a build while a game is open. The existing original executable is never modified. The source modifications and translated objects are staged in a temporary directory on the player's PC, and the result is produced there; **do not share that generated executable**. The GUI copies the locally generated co-op executable into the game directory only after a successful build, and preserves any existing co-op executable.

To check compatibility without compiling, run:

```powershell
<recomp-root>\python\python.exe tools\build_local.py --recomp-root "<recomp-root>" --prepare-only
```

The local build tool and installer are not yet validated end-to-end. Do not distribute as a stable release until verified on a clean second machine and in an actual co-op game.

For a custom installer background, place your own `background.jpg` next to the installer. Artwork is optional and is not included in the repository or installer.

## Credits and licensing

This project builds on [AgeOfCalamityRecomp](https://github.com/eliasm4r/AgeOfCalamityRecomp), licensed under GPL-3.0. See [LICENSE](LICENSE). The edit manifest contains offsets and co-op additions rather than copies of generated game files; it applies only after verifying the hashes of the player's own local files. Review third-party attribution and rights before any public release. This project is not affiliated with or endorsed by Nintendo or the original Recomp developers.
