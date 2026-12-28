# Bigme B6 Linux

A Linux system for the **Bigme B6** e-ink reader (MediaTek MT6765 / Helio P35, 6" 1448 × 1072 E Ink panel). It replaces
the reader's Android completely: a mainline Linux kernel, Debian 13, and a user interface made for e-ink, with
[KOReader](https://koreader.rocks) for books.

This is an independent project and has no connection to Bigme.

> **Not ready for other readers yet.** The system runs every day on one reader and has never been tested on another one.
> The installer is not finished: so far it can only back up a reader and report whether it is supported
> ([docs/installer.md](docs/installer.md)). Installing by hand needs an unlocked boot loader and files from that reader's own
> firmware, and a mistake can leave a reader that does not start. Bigme publishes no firmware images: **without your own
> full backup there is no way back to Android.**
>
> **Never use packages older than 1.2.1 on another reader:** they set the panel voltage (VCOM) of the one reader they were made
> on, and a wrong one can damage the panel. Since 1.2.1 it is read from the reader itself, and the display stays off if it does not
> match the boot loader's. Read [docs/safety.md](docs/safety.md) before you try anything.

## What works

| Area | State |
|---|---|
| Display | Own kernel driver for the panel, all refresh modes (16 greys, fast, regal, …) per app, rotation by hand or by sensor |
| Reading | KOReader with the reader's display modes, soft keys, frontlight, sleep cover |
| Interface | Home screen with widgets, status bar, quick menu, Settings, terminal; English and German |
| Frontlight, touch, soft keys, cover sensor | Working |
| WiFi | Working, with power save |
| Bluetooth | Keyboards: pairing and reconnecting, layouts US and German; audio is not supported |
| Sleep | About 5.7 mA asleep, roughly two weeks of standby (measured on one reader) |
| Charging, battery level | Own fuel gauge driver, charging limits as in the original firmware |
| USB | Files over MTP, network and serial console |
| Updates | Signed packages through Settings → System updates |
| Rescue | Two kernel slots with fallback, and a second system that starts when the main one does not |

Not working or not tested: Bluetooth audio, microphone, GPS, the pen, USB host mode; the SD card slot has a driver but was never
tried with a card. Open points and known faults: [docs/STATUS.md](docs/STATUS.md).

## How it is built

- **Kernel** (`mainline/`): current mainline Linux with patches and drivers for this reader: e-ink engine, panel power
  supply, fuel gauge, WiFi/Bluetooth chip, CPU frequency and voltage, deep sleep.
- **einkd** (`einkd/`): the display server. Every app draws through it; it chooses the refresh mode, handles input and the
  sleep screen.
- **Interface** (`qt/`): home screen, status bar, menus and Settings with Qt 6. The KOReader port is in `koreader/`.
- **System** (`debian/`, `rootfs/`): Debian packages, services, image build.

The boot loader stays the reader's own. No data of the panel or of a device is in this repository or in the packages: each
reader uses the copy on its own storage.

## Packages

Every push is built and tested by GitHub Actions; version tags are published as a signed APT archive at
<https://niklas389.github.io/bigme-b6-linux>. An installed reader has it set up already. Details:
[docs/packages.md](docs/packages.md).

## Building

The build runs on Linux without root rights and without a reader. The host packages and all steps are in
[`.github/workflows/packages.yml`](.github/workflows/packages.yml), in short:

```sh
sh mainline/fetch.sh      # kernel source and tools, checksums pinned
sh mainline/build.sh      # boot image
sh debian/pkg.sh          # packages
sh tools/run_tests.sh     # all self-tests
```

## Documentation

| Start here | |
|---|---|
| [docs/STATUS.md](docs/STATUS.md) | Current state, open points |
| [docs/safety.md](docs/safety.md) | Rules that protect the reader and its panel |
| [docs/hardware.md](docs/hardware.md) | Chips, buses, display path |
| [docs/mainline.md](docs/mainline.md) | The kernel port |
| [docs/eink-engine.md](docs/eink-engine.md), [docs/eink-driver.md](docs/eink-driver.md) | The e-ink engine, and how the original driver works |
| [docs/debian.md](docs/debian.md) | The system: partitions, start, rescue |

All documents are in [docs/](docs/).

## Layout

| Path | Content |
|---|---|
| `mainline/`, `kmod/`, `initramfs/` | Kernel patches and drivers, trace modules for the original kernel, start-up tools |
| `einkd/`, `qt/`, `koreader/` | Display server, interface, KOReader port |
| `debian/`, `rootfs/` | Packages, services, image |
| `tools/` | Build and analysis tools, self-tests in `tools/tests/` |
| `docs/`, `analysis/` | Findings and documentation; derived, non-sensitive data of the original firmware |

## Contributing

Never commit partition dumps, device identifiers, calibration data, keys, the panel's waveform, firmware or other vendor
files. `.gitignore` covers the usual paths.

## Licence

GPL-3.0-or-later; kernel parts GPL-2.0-only; the KOReader port AGPL-3.0. See [LICENSE](LICENSE) and [LICENSES/](LICENSES).
