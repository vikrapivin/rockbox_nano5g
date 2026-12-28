# Installing Rockbox on the iPod nano 5G

These steps build Rockbox and its bootloader for the iPod nano 5th
generation and install both with the restore tool in `utils/mks5lboot`.
Run them from the top of the Rockbox source tree.

Installing erases everything on the iPod.

## 1. Build Rockbox

Rockbox's build expects the `arm-elf-eabi-` toolchain; set it up by
following the [Rockbox development guide](https://www.rockbox.org/wiki/DevelopmentGuide).
On a system that has the distribution's `arm-none-eabi-` toolchain instead,
you can link its tools under the names the build looks for:

```sh
mkdir -p ~/bin
for t in /usr/bin/arm-none-eabi-*; do
    ln -sf "$t" ~/bin/"$(basename "$t" | sed 's/arm-none-eabi/arm-elf-eabi/')"
done
export PATH=~/bin:$PATH
```

Build in its own directory and make the zip:

```sh
mkdir build-n5g && cd build-n5g
../tools/configure --target=ipodnano5g --type=n
make -j"$(nproc)"
make zip
cd ..
```

This gives `build-n5g/rockbox.zip`. Unpack it; the restore step copies its
`.rockbox` folder to the iPod:

```sh
mkdir rockbox-n5g && unzip build-n5g/rockbox.zip -d rockbox-n5g
```

## 2. Download Apple's firmware

Download the nano 5G firmware 1.0.2 and the two recovery files, and
extract each of them (they are zip archives):

* Firmware 1.0.2:
  <http://appldnld.apple.com/iPod/SBML/osx/bundles/061-7408.20091109.Kef5t/iPod_1.0.2_34A20020.ipsw>
* WTF (DFU stage 1):
  <http://appldnld.apple.com/iPod/SBML/osx/bundles/061-7408.20091109.Kef5t/x12310000_Recovery.ipsw>
* Restore firmware (DFU stage 2):
  <http://appldnld.apple.com/iPod/SBML/osx/bundles/061-7408.20091109.Kef5t/x12460000_Recovery.ipsw>

```sh
mkdir apple && cd apple
unzip ../iPod_1.0.2_34A20020.ipsw -d fw
unzip ../x12310000_Recovery.ipsw -d wtf
unzip ../x12460000_Recovery.ipsw -d dfu
cd ..
```

The files used below are `apple/fw/Firmware.MSE`,
`apple/fw/N33.bootloader.release.rb3`,
`apple/wtf/Firmware/dfu/WTF.x1231.RELEASE.dfu` and
`apple/dfu/Firmware/dfu/FIRMWARE.x1246.RELEASE.dfu`.

## 3. Build the bootloader

Build it in a separate directory, then package it into the firmware image
with `make rsrc`, giving it the extracted `Firmware.MSE`:

```sh
mkdir build-n5g-boot && cd build-n5g-boot
../tools/configure --target=ipodnano5g --type=b
make
make rsrc MSE=../apple/fw/Firmware.MSE
cd ..
```

This gives `build-n5g-boot/Firmware.patched.MSE`.

## 4. Restore the iPod

Build the restore tool (Linux; needs libusb-1.0 and zlib development
packages):

```sh
make -C utils/mks5lboot
```

Put the iPod in DFU mode: connect it to the computer, slide the Hold switch
on and off, then press and hold SELECT and MENU for about 12 seconds until
the screen stays black. Then run, as root:

```sh
sudo utils/mks5lboot/mks5lboot --n5g-restore \
    --wtf apple/wtf/Firmware/dfu/WTF.x1231.RELEASE.dfu \
    --firmware-dfu apple/dfu/Firmware/dfu/FIRMWARE.x1246.RELEASE.dfu \
    --firmware build-n5g-boot/Firmware.patched.MSE \
    --bootloader apple/fw/N33.bootloader.release.rb3 \
    --rockbox-build-dir rockbox-n5g/.rockbox
```

The tool loads WTF and the restore firmware, repartitions the flash, writes
the firmware image and Apple's boot loader, formats the data partition,
copies `.rockbox` to it and ejects the iPod, which then reboots. If the
desktop mounts the iPod's disk during the restore, unmount it. See
`utils/mks5lboot/README` ("iPod Nano 5G restore") for all options.

## 5. Wait for the iPod to boot after the restore

After the restore, wait for the iPod to boot. It will show a screen
telling you to restore it. This is expected.

Once you see that screen, reboot the iPod by holding MENU and SELECT.
When the screen turns off, hold SELECT and PLAY, as if booting into disk
mode. You may need to keep holding for a little while until the Rockbox
bootloader starts.
