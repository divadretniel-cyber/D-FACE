# Installing the D-FACE firmware

A board needs two things:

1. **The bootloader** – once per board, over a USB-UART adapter. A fresh CH32H417 has an empty flash,
   and its USB-C port only works once the bootloader is on it.
2. **The firmware** – over USB-C with the web updater. The same page installs every later update.

Settings stored on the board (inputs, EQ, presets, LEDs) survive firmware updates.

## What you need

| | |
|---|---|
| Release files | `AIF-bootloader-<v>.hex` and `AIF-<v>.aifw` from the `firmware/` folder of the repository |
| USB-UART adapter | any **3.3 V** adapter (CH340, CP2102, FT232 …) with three jumper wires |
| WCHISPTool | WCH's free flashing tool for Windows (wch-ic.com → *WCHISPTool*) |
| Browser | **Chrome** or **Edge** on a desktop computer (Web Serial) |
| USB-C cable | data cable, to a PC |

## Step 1 – bootloader (once per board)

**Wiring** – header **H3** next to the encoder:

| Adapter | Board |
|---|---|
| TX | H3 **PB7** (MCU RX) |
| RX | H3 **PB6** (MCU TX) |
| GND | **ENCODER1 pin 1** (GND, right next to H3) |

Do **not** connect the adapter's 3.3 V / 5 V pin. Power the board from USB-C (a charger or the PC).

**Flashing**

1. Start WCHISPTool, select the **CH32H4** series and the chip **CH32H417**, download interface **Serial**,
   and the adapter's COM port.
2. Load `AIF-bootloader-<v>.hex` as the (V3F) code-flash image.
3. Leave the option bytes as they are – especially never clear the boot / *key-free download* option.
4. Click **Download**. A blank chip enters the serial bootloader by itself. On a chip that already has firmware,
   use key-free mode: start the download, then power-cycle the board.
5. Disconnect the adapter and power-cycle the board.

The display now shows **Firmware update – No valid app**. That is expected: the bootloader waits for the firmware.

## Step 2 – firmware (and every later update)

1. Connect the board to the PC with USB-C.
2. Open the updater: the project's hosted updater page, or `firmware/updater.html` (double-click it,
   it works from the disk).
3. Drop `AIF-<v>.aifw` on the page (the hosted page loads the newest release by itself).
4. Click **Install firmware** and select the device in the browser's list:
   - a new board appears as **AudioIF Bootloader**,
   - a running interface appears as **D-FACE**. The page restarts it into update mode. The first time, the
     browser asks once more: click **Select the bootloader** and pick **AudioIF Bootloader**.
5. Wait for **Done** (one to two minutes; the RP2354 is the slow part). The interface restarts by itself.

If an update is interrupted (cable pulled, PC asleep), the board stays in update mode – run the update again.

## Troubleshooting

| Problem | Fix |
|---|---|
| The browser lists no device | Use a USB-C **data** cable to a PC. Close other programs that hold the COM port (terminal, the settings page in another tab). |
| Linux: "Failed to open serial port" | Add yourself to the serial group (`sudo usermod -aG dialout $USER`, then log in again). |
| "needs a newer bootloader" | The release changed the flash layout. Update the bootloader (`tools/bootflash.py`, or Step 1 again), then run the update. |
| The board starts without USB / the display stays dark | Hold the **encoder button** while powering up: this always enters update mode. Then run Step 2. |
| Nothing works at all | Repeat Step 1. It rewrites the bootloader and doesn't touch the settings. |

## For developers

- Build: `Boot/build_boot.sh`, `V3F/build_v3f.sh`, `V5F/build_v5f.sh`, `ninja -C RP2350/build`
  (toolchains: see "Building" in `README.md`).
- Set the version in `V3F/User/version.h`, rebuild V3F, then `python tools/make_release.py` →
  `release/AIF-<v>/` (bundle, bootloader, updater, settings page, this file). The script refuses images that are
  older than their sources or that don't contain the version string.
- GitHub Pages: `python tools/make_release.py --pages docs`, commit `docs/`, set Pages to *Deploy from branch, /docs*.
  `docs/index.html` is the updater; it loads `docs/firmware/latest.aifw`. Any bundle URL works with `?fw=<url>`.
- Command line: `python tools/usbflash.py bundle release/AIF-<v>/AIF-<v>.aifw` (same order and checks as the page).
- Bundle format: `tools/aifw.py`. Bootloader protocol: `Boot/User/main.c`.
- Recovery without the UART: WCH-Link on SWD, `tools/flash_mcu.sh` (USB-C on a charger, not a PC: the SWD pins are the USB data lines).
