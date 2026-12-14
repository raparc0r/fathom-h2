# Fathom on the H2 hardware revision 2 (stock V1.4 to V1.6)

Fathom 0.27.0 targets the H2 sold from 2023 with stock firmware V1.9 to V2.3
(hardware revision 4). This branch adds the older H2 with stock firmware V1.4
to V1.6, hardware revision 2 (tested on V1.5). Check the stock firmware's
System Settings > About the player > Version. V1.7 and V1.8 are revision 3,
V1.9 and later revision 4; those keep the original hw4 build.

## What differs from hw4

| | hw4 | hw2 |
|---|---|---|
| PMU | AXP2101 (ID 0x4a) | AXP192 (ID 0x03), i2c2 0x34 |
| Power key | PB31 | PB7 |
| Back key | PA18 | PD5 |
| LCD power | none (PB14 is headphone detect) | PB14, active high |
| Bluetooth `BT_REG_ON` | PC18 | PC19 |
| USB-C controller | TCS1421 CFG1:CFG0 (PB30, PD5) | TCS1421 CFG1 only (PB30) |
| Panel | GC9308 (or ILI9342C on some F20 v3.6) | ILI9342C, no colour inversion |
| Headphone / line-out detect | PB14 / PB22 | AXP192 GPIO0 / GPIO1 |

The ES9018K2M DAC, headphone amplifier and output switch pins, the TCU PWM0
backlight on PC25, the microSD slot, the scroll wheel on PB23/PB24 and the
32 kHz clock on PB26 are the same as hw4.

## What changed in the tree

- `buildroot/external/board/h2/patches/linux/0038-...`: a second board option
  and `hifiwalker-h2-hw2.dts`.
- `buildroot/external/board/h2/patches/linux/0039-...`: an AXP192 battery,
  charger and jack monitor (`x-powers,axp192-battery-ro`). It reports
  voltage, charging state, VBUS presence and capacity from the Rockbox OCV
  curve, exposes the headphone and line-out detects as evdev switches, and
  handles power off. It writes only the two GPIO function bits and the
  power-off bit.
- `buildroot/external/board/h2/patches/linux/0040-...`: the forced panel
  inversion from 0034 is now the device-tree property
  `ingenic,invert-panel`. hw4 sets it (for the ILI9342C on a Surfans F20
  v3.6); hw2 does not, so its ILI9342C stays positive.
- `buildroot/external/board/h2/linux-hw2.fragment` and
  `buildroot/external/configs/fathom_h2_hw2_defconfig`: the hw2 kernel
  configuration.
- `bootloader/build.sh` takes `H2_BOOTLOADER_TARGET` (default
  `erosqnative_v4`; hw2 uses `erosqnative`, which covers hw1 and hw2).
- `buildroot/build.sh` takes `FATHOM_DEFCONFIG` and `FATHOM_BR_OUT`.
- `tools/release/make-upt.sh` takes `UPT_MODEL` (default `erosq_2024`; hw2's
  stock updater expects `erosq`).
- `device/usbrole.c`: a missing TCS1421 CFG0 (PD5 is the Back key on hw2)
  leaves the port sink-only instead of failing.

## Build

The normal build is the project's Docker one:

```sh
docker/run.sh sh -c 'FATHOM_DEFCONFIG=fathom_h2_hw2_defconfig buildroot/build.sh'
docker/run.sh sh -c 'H2_BOOTLOADER_TARGET=erosqnative bootloader/build.sh'
docker/run.sh sh -c 'UPT_MODEL=erosq tools/release/make-upt.sh \
    build/bootloader/bootloader.erosq build/bootloader/fathom-hw2-install.upt'
```

The SD files are in `build/images/sd/`: `uImage`, `linux_cmdline.txt` and
`fathom/`. The kernel has the hw2 device tree built in
(`CONFIG_X1000_HIFIWALKER_H2_HW2=y`, `CONFIG_BUILTIN_DTB_ALL=y`).

## Install

1. Use a FAT32 card. Copy `build/images/sd/` to its top and your music into
   `Music/`.
2. Copy `fathom-hw2-install.upt` to the top of the card as `update.upt`.
3. Put the card in the H2 and run System Settings > Firmware Update from the
   stock firmware. It installs Fathom's bootloader and restarts into Fathom.

If the updater refuses a bootloader-only file, build a full update from
HiBy's V1.5 file: keep its `uimage.bin` and `system.ubi`, add Fathom's
`uboot.bin`, and list all three in `update.txt` (`name=erosq`).

Hold Vol+ at power-on for the bootloader menu. Play starts the stock
firmware. The menu's Debug tools > Dump entire flash writes `flash.img` to
the card; do that before relying on the player.

## Recovery

The bootloader installs with HiBy's updater, and the Ingenic USB boot mode
cannot be overwritten. Rockbox's `jztool` can load a bootloader into RAM
(hold Menu while plugging in, then `jztool erosq load bootloader.erosq`).
On Windows, install the WinUSB driver with Zadig first. A Windows build of
jztool is possible with MinGW-w64 and libusb; it is not part of this tree.

## Known limits of this branch

- Wi-Fi is disabled in the hw2 device tree until `WL_REG_ON` is confirmed.
  hw4 has it on PC17 and BT_REG_ON on PC18; hw2's BT_REG_ON is PC19, so the
  likely Wi-Fi pin is PC18. Enable `&msc1` after checking it.
- USB is peripheral only: hw2's TCS1421 has only CFG1, so no USB host, no
  USB DAC plugged into the H2, no 5 V out.
- The AXP192 has no fuel gauge; capacity is the Rockbox open-circuit
  voltage curve, which sags under load.
- Bluetooth uses BT_REG_ON PC19 and the stock BCM4343A1 firmware path; it is
  untested on this unit.
