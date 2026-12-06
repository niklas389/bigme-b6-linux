# CLAUDE.md

Context for coding sessions in this repo.

## Project

Run a native Linux userland on a Bigme B6 e-ink reader (MT6765, Android 14,
stock kernel 4.19.191 with built-in e-ink driver). Current plan: stock kernel +
DTB with our own initramfs/rootfs. Read `docs/` before proposing work;
`docs/porting-options.md` has the plan and its step status.

## Owner preferences

- Ask clarifying questions before large changes; efficient answers, no filler.
- State confidence (certain / strong evidence / guess) for hardware claims.
- Point out gaps in assumptions.

## Rules

- Never commit raw dumps, extracted images, `hwparam.json`, NV/identity
  partitions, `eink_key`, waveform data. Everything raw lives in `work/` or `dumps/` (gitignored).
- `analysis/` holds only derived, non-sensitive text (config, DTS, strings).
- Tools: Python stdlib only where possible; every tool gets a self-test in `tools/tests/`.
- Follow `docs/safety.md`; never generate flash commands for preloader/lk/seccfg/NV partitions.
- Record each new finding in the matching doc with its source file and confidence.

## Tools

- `tools/bootimg_extract.py` — unpack boot (header v0–v2) or dtbo images; writes Image, ramdisk, DTB/DTS, kernel config.
- `tools/lpextract.py` — extract logical partitions from raw `super.bin` (test: `python3 tools/tests/test_lpextract.py`).
- `tools/collect_vendor.sh super.bin [slot]` — extract vendor/odm/system_ext, unpack (erofs/ext4), list eink-related files, build a small archive in `work/`.
- `tools/repack_boot.py` — repack a v0–v2 boot image from a template (new ramdisk/kernel/cmdline); no-op repack reproduces stock `boot_a` byte-for-byte.
- `tools/mkcpio.py` — build a newc initramfs without root (device nodes via `--dev`).
- `initramfs/build.sh boot_a.bin` — build the first-boot test image (see `docs/first-boot.md`).

Run all self-tests: `for t in tools/tests/test_*.py; do python3 $t; done`

