# 3DS Input Redirection Client

A Nintendo 3DS homebrew app (`.3dsx`) that sends **this** console's inputs over Wi-Fi to
**another** 3DS running Luma3DS Input Redirection (UDP port 4950).

It sends: buttons, circle pad, touch screen, ZL / ZR / C-Stick (New 3DS built in, or a
Circle Pad Pro on Old 3DS/2DS), and raw accelerometer + gyroscope data.

The packet format comes from [cc3dsfs](https://github.com/fvig2001/cc3dsfs)
(`source/InputRedirection.cpp`); the motion extension is the one documented by
[Luma3DSConsolizer](https://github.com/fvig2001/Luma3DSConsolizer).

## Building

Requires [devkitPro](https://devkitpro.org/wiki/Getting_Started) with the `3ds-dev` group:

```
sudo dkp-pacman -S 3ds-dev          # (or: sudo pacman -S 3ds-dev)
make
```

Output: `InputRedirectionClient3DS.3dsx` (+ `.smdh` for the icon). Copy it to
`sdmc:/3ds/` and launch from the Homebrew Launcher.

## Using it

**On the target 3DS** start Input Redirection: Rosalina menu (`L+Down+Select`) →
Miscellaneous options → Input Redirection → Start. For motion data the target needs the
Luma3DS *Consolizer* build.

**On this 3DS:**

| Screen | Controls |
| --- | --- |
| IP entry | **Up / Down** = +1 / -1 on the selected number, **Left / Right** = select number, **R / L** = +10 / -10 (hold to repeat), **A** = confirm, save and connect, **Start** = exit |
| Connected | Top screen shows *Connected* and packets sent per second. Hold **Up + L + Start** to stop. |

* The IP is saved to `sdmc:/3ds/InputRedirectionClient/config.ini` when you confirm it, and
  loaded on the next launch.
* After stopping, you land back on the IP screen; press **A** to connect again. An idle frame
  is sent on stop/exit so the target does not keep a button "stuck".
* The bottom screen is plain white and its touches are forwarded to the target.
* A key that is already held when you connect (e.g. the confirming **A**) is not forwarded
  until it has been released.
* HOME and POWER can't be read by homebrew and are not forwarded.

`config.ini` also has `motion=1`; set it to `0` to send 20-byte packets only (no gyro/accel),
e.g. if the target runs a stock Luma3DS.

## Circle Pad Pro / New 3DS

* **New 3DS / New 2DS XL:** ZL, ZR and the C-Stick are built in and always sent.
* **Old 3DS / 2DS:** the app starts the `ir:rst` service itself (libctru only does this on
  New 3DS). That makes the console poll an attached Circle Pad Pro / Loopy-style board over
  infrared, so its ZL, ZR and right stick are read and sent. The status line shows
  *connected* once the board looks alive, otherwise *enabled, not detected*.

ZL/ZR/C-Stick travel in the `cpp` word of the packet: header byte `0x81`, ZR = bit 9, ZL = bit 10,
rotated stick values in the upper 16 bits, exactly as cc3dsfs does. Idle value: `0x80800081`.

## Packet format (little endian)

| Offset | Type | Contents |
| --- | --- | --- |
| 0 | u32 | buttons, active-low: A B Select Start Right Left Up Down R L X Y (bits 0-11), idle `0xFFF` |
| 4 | u32 | touch: idle `0x2000000`, pressed `1<<24 \| y12<<12 \| x12` |
| 8 | u32 | circle pad `y12<<12 \| x12`, idle `0x7FF7FF` |
| 12 | u32 | C-Stick / CPP `y8<<24 \| x8<<16 \| (ZL<<2 \| ZR<<1)<<8 \| 0x81` |
| 16 | u32 | HOME/POWER flags (always 0) |
| 20 | s16[3] | accelerometer x, y, z (raw HID units, sent as is) |
| 26 | s16[3] | gyroscope x (roll), y (pitch), z (yaw) (raw HID units, sent as is) |
| 32 | u32 | flags: bit0 accel valid, bit1 gyro valid |

Packets are sent at 120 Hz (`SEND_RATE_HZ` in `source/main.c`, cc3dsfs' default). The number
shown on screen is what was actually sent in the last second.

## Tests

`tests/test_packet.cpp` compares the encoder in `source/packet.c` with the original cc3dsfs
functions (excerpt in `tests/cc3dsfs_ref.inc`) on millions of random inputs, and checks the
motion byte layout and the gyro axis round trip through Luma's receive code:

```
cd tests && g++ -O2 -I../source test_packet.cpp -x c ../source/packet.c -o test_packet -lm && ./test_packet
```

## Known limitations

* Not yet run on real hardware. The packet code is tested on a PC and the 3DS code compiles
  cleanly against libctru's headers, but it has not been linked with devkitARM or run on a console.
* Stick scaling: raw values are normalised with `IR_CPAD_RANGE` (156) and `IR_CSTICK_RANGE`
  (145) in `source/packet.h`. If the target never reaches full deflection, lower the value.
* One deliberate difference from cc3dsfs: its C-Stick clamp returns 0 instead of 255 at the
  extreme corner of the stick range; this client saturates correctly. All other values are identical.
* Circle Pad Pro detection (`connected` / `not detected`) is a heuristic used for the status
  line only; it does not change what is sent.

## License

MIT. Packet encoding is ported from cc3dsfs (MIT, © 2024 Lorenzooone).
