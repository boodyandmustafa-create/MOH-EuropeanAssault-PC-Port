# Online runtime release checks

Use tools/release_online.py for the multiplayer runtime ZIP. The upstream make_package.py has a different purpose and includes other assets. Run these steps from source/mygame on a trusted Windows x64 build machine with VS 2022 Build Tools (Desktop development with C++, MSVC, MSBuild, bundled CMake and a Windows SDK), PowerShell and Python 3.12 x64. Use a normal writable output directory. Leave protection enabled.

## Build inputs

Use the tracked xboxrecomp-0.16.0 and ENet source in the checkout. The translated USA game sources in src/recomp/gen are private local build inputs. Follow source/README.md and the online generation instructions in NETPLAY.md. Review generated edits against gen_hand_edits.txt, including the online hooks. A bare clone lacks these files. Never commit generated game data, the game disc, or your build receipt.

In PowerShell use an isolated virtual environment. Choose your own reviewed version for a release.

```powershell
$build = "$env:LOCALAPPDATA\MOHEA-Build"
py -3.12 -m venv "$build\venv"
$python = "$build\venv\Scripts\python.exe"
& $python -m pip install --only-binary=:all: --require-hashes -r tools/release-requirements.txt
& $python tools/release_online.py 0.9.4-beta-audit "$build\releases" --enroll
& $python tools/release_online.py 0.9.4-beta-audit "$build\releases"
```

Enrollment is a separate one-time operation. It checks Authenticode publishers and creates tools.json outside the package. Review provenance first. An existing receipt cannot be overwritten by enrollment. Investigate a changed digest before explicitly archiving the old receipt and enrolling a verified upgrade. Use --vs to specify another VS 2022 installation. Keep toolchain directories, PATH and the local profile trusted. The checks cover specific developer tools and do not authenticate the whole machine.

Each build uses an empty staging area, a fixed x64 Release configuration and a strict Python runtime inventory. Changes to setup-runtime.txt or wheel hashes need provenance review. The recipe fixes ZIP ordering, timestamps and compression, not compiler timestamps, SDK revisions or byte-identical output. Keep a separate record of the source revision and build environment. The launcher includes the expected runtime hashes only when built by this packaging path. Ordinary CMake developer builds have no pins. A packaged launcher returns 0 from --verify-install for a complete runtime and 2 for a mismatch. Directly running the game or helpers skips launcher checks.

## Before publication

- Verify the ZIP against its independently distributed SHA-256 and the embedded SHA256SUMS.txt. An attacker replacing the entire archive can replace a bundled checksum. Sign releases when possible.
- Run tests/check_release_server.py on the ZIP and tests/test_release_integrity.py on a clean extracted folder. Run tests/test_netplay.py and tests/test_lan_view.py. Test first-run setup with your own USA game files, then tests/test_lan_hd.py with game/DATA and lan_hd. Also run tests/test_online_update.py on the fork.
- Scan the finished ZIP and clean extraction with Defender. Record scan times, definitions, and detections. Do not restore or distribute a flagged file pending review.
- Check licenses and release rights separately. This is a minimal runtime package, with third-party notices and the corresponding xemu-derived sources. It omits optional artwork, mods, external installers, saved data, generated maps, menu archives, private configuration, logs, dumps, developer tools and PDBs. The game executable includes statically translated code.
