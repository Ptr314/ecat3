# DVK-3 with 15IE

The DVK-3 MS1201.02 board (KM1801VM2), MX and MY floppy drives and DW hard
disk are paired with a 15IE-00-013 serial terminal and a 15VVV-97-006 keyboard.
The KSM and KGD boards are absent. Choose this variant for software that
uses native 15IE commands, such as XONIX.

## Booting RT-11

At the `@` prompt, type `BMY` to boot from MY0 or `BMX` for MX0 and press
Enter. Both floppy images are included. Monitor ROM 279 also supports
booting from the hard disk with `BDW`. If you select monitor 055 in the
configuration editor, only MX boot is available.

## Terminal and keyboard

The 15IE powers up in its native mode. For the SL line editor and other
software that expects VT52, press СДВ (F6) before booting, then the right
arrow seven times, «Уст. след.» on the on-screen keyboard and СДВ again.
Powering off clears this setting.

* Caps Lock switches between РУС and ЛАТ. The on-screen keyboard has separate keys for each.
* Enter maps to ВК, Backspace to ЗБ, Ctrl to СУ and Esc to АР2.
* The configuration editor offers five-chip (default) and six-chip terminal firmware.

## XONIX

1. Attach `rt11-dw.dsk` from the [software library](https://ecat.emuverse.ru/library/dvk/) to DW and type `BDW`.
2. Press Enter in DAY. At the RT-11 prompt, type `R XONIX`.
3. Press Enter at the sound prompt. When the title appears, press ЛАТ on the on-screen keyboard.

The game switches between VT52 and native 15IE mode automatically.
