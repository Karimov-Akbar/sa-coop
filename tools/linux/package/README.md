# SA:COOP Linux AppImage

Experimental x86-64 distribution based on SA:COOP v0.3.5.

## Included components

- Qt 6 Linux launcher.
- Native Linux dedicated server.
- Installation, update, uninstall and restore tools.
- Diagnostics and integrity verification.
- Required application libraries.

## External requirements

- Compatible GTA San Andreas installation.
- Working ASI loader.
- Original SA:COOP release ZIP.
- Wine, Python 3 and Bash.

## Usage

Make the AppImage executable and open it.

Select the game directory and Wine prefix.
Install SA:COOP if necessary and run diagnostics.

Use the Native Server tab to host a local server.
Connect through the in-game F9 menu.

## Build

From the repository root:

    podman build --format docker --jobs 1 --ignorefile tools/linux/package/container.ignore -f tools/linux/package/Containerfile -t sa-coop-package:0.7.0-alpha .

## Validation

Tested on CachyOS x86-64 with KDE Plasma.

- Diagnostics: zero errors and warnings.
- Integrity: 833 files checked, zero failures.
- GTA and SA:COOP menu launched successfully.
- Game exited with code zero.
- Bundled native server detected automatically.
- Server startup and graceful shutdown passed.
- AppImage reopened successfully.

## Limitations

Experimental alpha, not a stable release.
GTA and the client mod are not bundled.
Wine remains necessary for the game client.
Automatic ASI loader installation is not implemented.
WAN connectivity and Windows regression remain pending.
Packaging tool versions and third-party redistribution
licenses require review before public distribution.
