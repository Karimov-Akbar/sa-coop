# SA:COOP Linux Support

Experimental Linux support for SA:COOP v0.3.5.

## Requirements

- Linux x86_64
- Wine
- Python 3.9 or newer
- Bash and GNU coreutils
- Compatible GTA San Andreas installation
- Existing working ASI loader
- Official SA:COOP release archive

## Diagnostics

    python3 tools/linux/doctor.py --game /path/to/gta

## Installation

Preview:

    python3 tools/linux/install.py \
        --game /path/to/gta \
        --archive /path/to/SA-COOP.zip \
        --existing-loader

Install:

    python3 tools/linux/install.py \
        --game /path/to/gta \
        --archive /path/to/SA-COOP.zip \
        --existing-loader --apply

## Launch

    tools/linux/run.sh /path/to/gta /path/to/wine-prefix

## Integrity verification

    python3 tools/linux/verify.py --game /path/to/gta

## Update

    python3 tools/linux/update.py \
        --game /path/to/gta \
        --archive /path/to/new-release.zip \
        --apply

## Uninstall

    python3 tools/linux/uninstall.py \
        --game /path/to/gta --apply

The installation is moved into a local backup.

## Restore

    python3 tools/linux/uninstall.py \
        --game /path/to/gta \
        --restore BACKUP_ID --apply

## Tests

    python3 -m unittest discover -s tools/linux/tests -v

## Limitations

- Experimental release.
- The Windows client and server run through Wine.
- A working ASI loader must already be installed.
- Automatic loader installation is not supported.
- Close the game before installation, update or removal.
- Concurrent installation operations are unsupported.
- Abrupt interruption recovery is not guaranteed.
- Modified package files may block updates.
- Internet multiplayer, Windows interoperability,
  voice communication and full campaign synchronization
  require further validation.
- Wine exit status 13 and a recovered startup watchdog
  timeout were observed during local testing.

## Validated environment

- CachyOS x86_64
- Wine 11.23
- KDE Plasma Wayland
- AMD Ryzen 5 5600GT
- AMD Radeon RX 6600

Local two-player multiplayer has been validated.

This project does not distribute GTA San Andreas game files.
