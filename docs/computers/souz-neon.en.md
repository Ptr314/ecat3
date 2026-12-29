# Soyuz-Neon PK-11/16

[Русский](souz-neon.md) | [Български](souz-neon.bg.md)

The PK-11/16 has an 8 MHz N1806VM2 processor, 16 KiB of ROM, an 832 × 300
colour display, three-channel sound and an MS7007 keyboard.

## First boot

Select the [512 KiB](../../deploy/computers/souz-neon/pk11-16-512.en.md)
or [4096 KiB](../../deploy/computers/souz-neon/pk11-16-4096.en.md) configuration.
The series 1 ROM and `SOUZ-NEON_DEMO_.dsk` are included. After the memory
test, the machine boots RT-11SJ V05.04 from FD0.

Wait for the dot prompt in the VT-100 window. Type `@DEM` and press Enter
to start the demo. Use `DIR` to list the files on the disk. Press Shift+2
in Latin mode to type `@`.

In eCat3 a short turquoise bar appears above the VT-100 window on the right.
It occupies part of the two extra rows that the emulator displays at the
top of the frame. The bottom two rows of the desktop fall outside the visible area.

Both drives are empty in the [1024 KiB](../../deploy/computers/souz-neon/pk11-16.en.md)
and [2048 KiB](../../deploy/computers/souz-neon/pk11-16-2048.en.md) debug
configurations. Insert the floppy from `software/souz-neon/` into FD0.
The loader checks the drives again, so you can boot without restarting.

## Keyboard and mouse

| Host keys | PK-11/16 action |
|---|---|
| F1–F5 | К1–К5 |
| F6 | Toggle upper and lower case |
| Shift+F6 | Switch between Cyrillic and Latin |
| F10 | Reset |
| F12 or Pause | Stop |
| Ctrl+Alt or middle mouse button | Release the pointer in the desktop version |

Click the screen to capture the pointer while a program polls the mouse.
The XP7 menu lets you replace the MSX mouse with a joystick. Use the arrow
keys for direction and End and Home as the two buttons.

## Floppies and the ready-to-boot hard disk

FD0 and FD1 accept DSK and HFE images. A standard floppy holds 800 KiB
(80 cylinders, two sides, ten 512-byte sectors per track). DSK images can
also have 81 or 82 cylinders. Use HFE for non-standard layouts.

Look for `souz-neon` in the [software library](https://ecat.emuverse.ru/library/).
Each image comes with a `.lst` file containing a directory listing and instructions.

| Image | Contents |
|---|---|
| `rt11-st225.p11hd` | Bootable hard disk with RT-11 on HD1 and HD2 |
| `Work.dsk` | Hard disk formatting and initialisation of eight volumes |
| `SOUZ-NEON_SYSTEM_0B_IMG.DSK` | RT-11 installation for HD1 and HD2 |
| `sf001.dsk` | Keyboard test with `R KEY100` |
| `SOUZ-NEON_ASPEKT_GAMES_.dsk` | Games and memory test with `R MEMSUP` |
| `System-ioscan.dsk` | Device address scan with `R IOSCAN` |

**To boot the prepared image**, mount a copy of `rt11-st225.p11hd` in HD,
eject both floppies and select **Emulation / Cold restart**. The machine
boots HD1 first, then `STARTS.COM` boots HD2. Run `SHOW ALL` to display
system information. Writes to HD change the image file.

## How to create a hard disk image

### 1. Create a blank ST-225

You need Python 3 and [mfm.py](../../tools/pk11-logic/mfm.py) from the eCat3
source tree. On the host computer, open a terminal in the repository root and run

```console
python tools/pk11-logic/mfm.py new.p11hd
```

This creates an unformatted 23,931,392-byte image with 615 cylinders
and four heads in the current directory. The utility refuses to overwrite
an existing file. The new disk cannot boot yet.

### 2. Format the disk and install RT-11

**Warning! `@HDINIT` erases the entire hard disk.** Use only a new image.
Enter the following commands at the RT-11 dot prompt inside the emulator.

1. Mount `new.p11hd` in HD. Insert `Work.dsk` into FD0, leave FD1 empty
   and perform a cold restart.
2. Run `@HDINIT`. The `HARD.225` utility formats the disk, then the script
   initialises HD0 through HD7. Wait for the HD7 directory listing and
   the RT-11 prompt.
3. Make two separate copies of `SOUZ-NEON_SYSTEM_0B_IMG.DSK`. Replace
   `Work.dsk` in FD0 with one copy and insert the other into FD1. Leave HD
   mounted and perform a cold restart to boot from FD0.
4. Run `@HD1`, wait for the prompt and run `@HD2`. Each script reinitialises
   its own volume and copies the system to it. Some files come from FD1.
5. Once `@HD2` finishes, eject both floppies and perform a cold restart.
   After booting, check the volumes with `DIR HD1:` and `DIR HD2:`.

### Import a linear HARD.225 dump

For an existing dump of exactly 22,671,360 bytes in standard HARD.225
sector order, run this command on the host computer.

```console
python tools/pk11-logic/mfm.py imported.p11hd --hard225 copy.img
```

A `.p11hd` image stores physical sector IDs alongside the data. The utility
adds the standard layout. A linear dump cannot preserve custom sector order
or defect flags. Skip formatting and installation to keep the existing data.
