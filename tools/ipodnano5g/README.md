# nano 5G rsrc packager

`mkrsrc.c` builds the complete nano 5G firmware MSE from a user-supplied
stock `Firmware.MSE`, the entry stub and the loader payload.  It is a
self-contained C99 host program and needs no external libraries.

## Inputs

* `--mse Firmware.MSE` - the stock firmware image from
  `iPod_1.0.2_34A20020.ipsw`.  The size and SHA-1 are checked.
* `--stub stub.bin` - the font-delivered entry stub (at most 808 bytes,
  word-aligned).
* `--payload bootloader.bin` - the loader payload linked at
  `0x22060000` (at most 27872 bytes, word-aligned).

## Outputs

* `--out FILE` - the complete patched MSE (default
  `Firmware.patched.MSE`).  This is the primary output.  Its length is
  unchanged.  The fixed-size font slot inside the rsrc entry is
  replaced, and the rsrc directory's osos and disk labels are swapped:
  the disk image is presented as osos and the osos image as disk.
* `--rsrc-out FILE` - also write the complete rsrc entry.  Its length,
  IMG1 header and trailer are unchanged.
* `--font-out FILE` - also write the embedded exploit font.

Use `--timestamp HI LO` to override the deterministic `head.modified`
value.  The default is the fixed build stamp `0x00000000e701ad14`.

## Build

The target-82 build wires this into `make rsrc`:

```sh
make rsrc MSE=/path/to/Firmware.MSE
```

It writes `Firmware.patched.MSE` (primary, with the osos/disk labels
swapped), `rsrc.bin` and `rsrc.font` in the build directory.
