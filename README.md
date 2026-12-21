



# D-FACE 
**D-FACE**, an 8-in / 8-out USB audio interface built around a **WCH CH32H417** dual-core RISC-V MCU
and a **Raspberry Pi RP2354** that handles the audio I/O and DSP.

- USB Audio Class 2, 8 × 8 channels at 48 or 96 kHz (class compliant, no driver on Windows 10+), plus a USB serial console
- Line outputs, headphones, 2 mic/line inputs with gain and phantom power, 4 × AES3 outputs
- One mic gain control from 0 to +71.5 dB: the pad switches in automatically, so the input never clips before the meter shows it
- Routing, output filters, parametric EQ with presets, direct monitor, loudness meter
- Recording DSP: low cut, EQ (clean, passive, British), compressor (clean, opto, FET) and drive on the direct monitor,
  with no added latency
- Front panel: 1.69" display with rotary encoder menu, LED VU meters / visualizer, real-time analyzer
- Browser settings page (`settings.html`, Web Serial) and browser firmware updater (`updater.html`)
- Ethernet AES67 / RAVENNA (8 channels each way at 100 Mbit/s, PTP slave or master, NMOS discovery): experimental
- The firmware was mostly written with claude code.

**D-FACE Youtube Demo**
[![Watch the demo](Pictures/Thumpnail.jpg)](https://youtu.be/u2mFalV7xSM)
-Youtube-


3D printed case
![Front](Pictures/1795944679656.jpg)
![Front2](Pictures/1795944679680.jpg)
![Back](Pictures/1795946526664.jpg)
  
## Usage

All necessary functions can be accessed via the encoder and the display. 
But for faster controls the interface can be controlled via (`settings.html`, Web Serial).
The xlr output on each connector can be selected in software, either analog (4 ch) or digital AES/EBU (8 ch).

## Install the firmware

Ready-to-flash files are in [`firmware/`](firmware/). The full guide is in **[INSTALL.md](INSTALL.md)**. In short:

1. **New board, once:** flash `AIF-bootloader-<v>.hex` over a 3.3 V USB-UART adapter on header H3 with WCHISPTool.
2. **Firmware and every update:** open `updater.html` in Chrome or Edge, load `AIF-<v>.aifw` and click
   *Install firmware*. If this repository has GitHub Pages enabled (folder `/docs`), the hosted updater loads the
   newest release by itself.

Settings stored on the board survive updates.

## Repository layout

| Folder | Contents |
|---|---|
| `firmware/` | pre-built release: firmware bundle (`.aifw`), bootloader (`.hex` / `.bin`), updater and settings pages |
| `docs/` | GitHub Pages site: the updater (`index.html`) with the newest bundle (`firmware/latest.aifw`) |
| `Boot/` | USB bootloader (CH32H417 V3F core, flash 0x0, USB CDC 1209:A419): updates V3F, V5F and the RP2354 |
| `V3F/` | CH32H417 V3F core: board start-up, front panel UI, settings, RP2354 control and SWD flasher |
| `V5F/` | CH32H417 V5F core: USB audio + console, TDM link to the RP2354, RTA / loudness, Ethernet / AES67 |
| `RP2350/` | RP2354 firmware (Pico SDK): clocks (Si5351), DAC / ADC / AES3 PIO, TDM link, DSP and EQ |
| `Common/` | WCH CH32H417 startup code, core and peripheral library (shared by Boot, V3F and V5F) |
| `tools/` | host tools: updater, settings page, USB flasher, release packaging, console and debug helpers |

### Flash layout (CH32H417 code flash, `V3F/User/bootflag.h`)

| Address | Contents |
|---|---|
| 0x00000 | bootloader (32 KB) |
| 0x08000 | V3F application (224 KB) |
| 0x40000 | user settings, EQ, presets (never touched by the bootloader) |
| 0x48000 | V5F application (256 KB) |

The RP2354 has its own QSPI flash; the CH32H417 programs it over SWD.

## Building

You need Git Bash (Windows) and Python 3 with `pyserial` (`pip install pyserial`).

**CH32H417 (bootloader, V3F, V5F)**: the RISC-V GCC 15 toolchain from **MounRiver Studio 3**. The build scripts
expect it in `C:\MounRiver\MounRiver_Studio3`; set `MRS_ROOT` for another location.

```bash
bash Boot/build_boot.sh      # -> Boot/obj/AIF_Boot.hex / .bin
bash V3F/build_v3f.sh        # -> V3F/obj/CH32H417QEU_V3F.bin
bash V5F/build_v5f.sh        # -> V5F/obj/CH32H417QEU_V5F.bin
```

**RP2354**: Pico SDK 2.3.0 with the ARM toolchain 15_2_Rel1. The easiest route is the *Raspberry Pi Pico* VS Code
extension: open `RP2350/` and build. From the command line, with the SDK in `~/.pico-sdk` and its cmake, ninja and
toolchain on `PATH`:

```bash
cmake -S RP2350 -B RP2350/build -G Ninja -DPICO_SDK_PATH=$HOME/.pico-sdk/sdk/2.3.0
ninja -C RP2350/build        # -> RP2350/build/RP2350.bin
```

`RP2350/flash_stub/build.sh` rebuilds the small RAM stub the CH32H417 uses to program the RP2354 flash and
regenerates `V3F/User/rp_stub_bin.h`. You only need it after changing `flash_stub/stub.c`.

### Flashing your build

- `python tools/usbflash.py all` writes V3F, V5F and RP2354 from the build folders over USB-C. The tool puts the
  interface into update mode itself. Single images: `v3f`, `v5f`, `rp`.
- `python tools/bootflash.py` replaces the bootloader through the running application.
- `python tools/term.py --port auto` opens the USB console.
- Recovery with a WCH-LinkE on SWD: `tools/flash_mcu.sh`. Power the board from a charger, not a PC: the SWD pins
  double as the USB data lines.

### Making a release

1. Set the version in `V3F/User/version.h` and rebuild everything.
2. Run `python tools/make_release.py --pages docs`.

This writes `release/AIF-<v>/` (the contents of `firmware/`) and updates `docs/`. The script refuses images that are
older than their sources or that don't carry the version string. The bundle format is described in `tools/aifw.py`,
the bootloader protocol in `Boot/User/main.c`.

## License

The D-FACE firmware and tools are open source under the **[MIT License](LICENSE)**: you may use, modify, share and
sell them, including in commercial products, as long as the copyright and license notice stay with the code.
The third-party parts below keep their own licenses.

## Third-party code

| Part | License |
|---|---|
| `Common/` – WCH's CH32H417 startup code and peripheral library, from the official CH32H417 EVT package | © Nanjing Qinheng Microelectronics (WCH); their notice limits use to WCH microcontrollers |
| Display font – Selawik Bold (`tools/fonts/selawkb.ttf`), rendered into `V3F/User/font_aa4.h` and `Boot/User/font_boot.h` | © Microsoft, [SIL Open Font License 1.1](tools/fonts/OFL-Selawik.txt) |
| Raspberry Pi Pico SDK (used by `RP2350/`, not included: install it with the VS Code Pico extension or point `PICO_SDK_PATH` at a copy) | BSD-3-Clause |
