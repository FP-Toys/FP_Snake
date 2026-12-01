# FP_Snake

The original Nokia 105 Snake running on a **Nokia 215 4G**.

> This project is for fun only and is not useful in any way.

<p align="center">
  <img src="phone-snake.png" alt="Nokia 105 Snake on Nokia 215 4G" height="400">
</p>

An emulator for the NAI platform (Infineon C166 CPU) ported to bare-metal ARM using the [FPDoom](https://github.com/ilyakurdyukov/fpdoom) runtime. It runs the **original game binary** extracted from a Nokia 105 firmware — the same code that ran on the original phone.

## How it works

The emulator translates C166 CPU instructions and provides high-level emulation (HLE) of the NAI environment: canvas, menus, strings, record storage, and timers. The game binary (`snake_niff.bin`) is loaded from the NIFF container format used by Nokia Series 30 phones.

```
PC (spd_dump) ──USB──▶ BootROM ──▶ t117_fdl1.bin ──▶ nai.bin
                                                        │
                                                        ▼
                                                   C166 emulation
                                                   NAI environment → Snake
```

The game runs at ~5 million C166 instructions per second. The 128×128 game screen is scaled up to fit the phone's 240×320 display.

## Running

### What you need

1. A Nokia 215 4G (2024 model) with a USB cable.
2. The **WinUSB driver** for the phone's download mode (`1782:4D00`). If FPDoom already works from this PC, the driver is installed.
3. The game binary `snake_niff.bin` — extracted from a Nokia 105 (RM-908) firmware using [snake_re](https://github.com/AshiVered/snake_re). Place it in `workdir/`.

### Boot

1. Double-click `run_snake.bat`. A window says "waiting for phone".
2. Disconnect the cable, remove and reinsert the battery (don't turn the phone on).
3. Hold `*` and connect the cable.

High scores are saved on the PC in `workdir/snake_records.dat`.

## Keys

| Key | In menu | In game |
|---|---|---|
| Arrows or 2/4/6/8 | Navigate | Move |
| Center, left softkey or 5 | Select | — |
| Right softkey | Back | Pause (shows Continue) |

## Building from source

The emulator source is in `src/`. It builds on top of [FPDoom](https://github.com/ilyakurdyukov/fpdoom):

```bash
cd src
NDK=/path/to/ndk/toolchains/llvm/prebuilt/windows-x86_64 sh build.sh
```

This downloads FPDoom, copies the emulator code into its tree, and builds `nai.bin` for the phone and `nai_test` for PC testing. See `src/README.md` for details.

## Credits

- [FPDoom](https://github.com/ilyakurdyukov/fpdoom) by Ilya Kurdyukov — bare-metal runtime for feature phones (Unlicense)
- [spreadtrum_flash](https://github.com/ilyakurdyukov/spreadtrum_flash) by Ilya Kurdyukov — USB loader tools (Unlicense)
- Font from FPDoom's `fpmenu` (Unlicense)

## License

Emulator source code: GPL-3.0.
FPDoom runtime and loader tools: Unlicense (public domain).
The game binary (`snake_niff.bin`) is **not included** — it must be extracted from a Nokia 105 firmware.
