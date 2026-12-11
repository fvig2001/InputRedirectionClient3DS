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
| Setup | Three settings: *Target 3DS IP*, *Consolizer (cc3dsfs)* on/off, *Consolizer IP*. **X / Y** = next / previous setting. On an IP: **Up / Down** = +1 / -1 on the selected number, **Left / Right** = select number, **R / L** = +10 / -10 (hold to repeat). On the toggle: any of Up/Down/Left/Right/L/R flips it. **A** = confirm, save and connect. **Start** = exit. |
| Connected | Top screen shows *Connected* and packets sent per second. Hold **Up + L + Start** to stop. **L + R + Start** presses HOME on the target. |

* Everything is saved to `sdmc:/3ds/InputRedirectionClient/config.ini` when you confirm, and loaded on the next launch.
* After stopping, you land back on the setup screen; press **A** to connect again. An idle frame
  is sent on stop/exit so the target does not keep a button "stuck".
* A key that is already held when you connect (e.g. the confirming **A**) is not forwarded
  until it has been released.
* This console's own HOME button can't be forwarded (the system takes it), so **L + R + Start** is sent as a HOME press instead. While it is held, L, R and Start are hidden from the target. POWER is not forwarded.

`config.ini` also has `motion=1` (set `0` to send 20-byte packets only, e.g. for a stock Luma3DS target)
and `keepalive_ms=0` (see below).


## LAN presence discovery (UDP port 4951)

While the app is running, it listens on **UDP port 4951**, including while it is on
the setup screen (it does not need to be connected to a target 3DS). Send the exact
ASCII datagram `IR3DS_DISCOVER_V1`; a running client replies with
`IR3DS_CLIENT_V1`. The endpoint is read-only and does not change input-redirection
state.

The request/reply is intentionally small and versioned so another device can identify
this application without sending controller packets. The sample
[`examples/detect_devices.py`](examples/detect_devices.py) first pings each address,
then performs this UDP request/reply:

- **slave**: ping replied and the discovery response matched.
- **master**: ping replied, but no valid discovery response arrived.
- **not connected**: ping did not reply.

The ping-first classification follows that scheme, so ICMP filtering or a firewall can
make a reachable device appear as `not connected`. Allow ICMP echo and inbound UDP
port 4951 on the 3DS/network for the sample to classify reliably.

## When packets are sent

The client reads the inputs 240 times a second but **only sends a packet when something changed**.
Holding a button or a steady stick position sends nothing; the number on screen is what was
really sent in the last second.

* Buttons, touch, ZL/ZR and HOME go out immediately.
* Continuous values (circle pad, C-Stick, motion) are limited to 120 packets per second.
* With motion on, the current state is repeated every 200 ms if nothing changed. This is required:
  Luma gives the sensors back to the real hardware after 500 ms without a motion packet.
* `keepalive_ms` (default 0 = off) in `config.ini` repeats the state after that many ms of silence.
  Use it if a lost packet ever leaves something stuck: every packet carries the whole state, so
  the next packet of any kind also repairs it.

## Consolizer (cc3dsfs): bottom screen

Turn *Consolizer (cc3dsfs)* on, enter the IP address of the PC that runs cc3dsfs, and connect. **This 3DS is
the only switch**: nothing has to be enabled or set up in cc3dsfs.

* The first 3DS that connects while no other slave is connected becomes the "3DS slave console"; its address is
  written to cc3dsfs's setting (and saved). Several 3DS units can share one cc3dsfs: turn one off (stop the
  redirection, or close the app) and the next one that connects takes over at once. A unit that just vanishes
  (battery, Wi-Fi) is given up after a few seconds. (cc3dsfs: Input Redirection menu -> *Auto Slave IP* turns
  this off, *3DS Slave IP Address* sets the address by hand.)
* While this 3DS is connected, **cc3dsfs pauses its own input redirection** (its settings are kept and its
  virtual mouse keeps working), because Luma applies every packet it receives from any sender, and every packet
  holds the whole controller state: two senders aimed at the same target overwrite each other (buttons go on,
  off, on, off while you hold them). This 3DS sends its inputs straight to the target. When this 3DS stops, it
  says goodbye and cc3dsfs takes its own inputs back immediately: you can use the controller connected to the
  PC again without opening any menu.
* The bottom screen shows the picture of the target's bottom screen that cc3dsfs sends, instead of plain white,
  so you can see where to touch. Touches are forwarded as always. Without it, or whenever cc3dsfs isn't
  sending, the bottom screen is white.
* cc3dsfs has one more setting for this: *Sending Time* (1 to 5000 ms).
* The top screen says what is going on: contacting, no response, another 3DS is the slave, no 3DS video, and the
  picture rate.
* Ports: this 3DS uses UDP **4951**, cc3dsfs uses UDP **4952**. Allow them through the PC firewall.
* The picture is 320x240 RGB565 (153600 bytes) in 128 fragments. A 3DS drops datagrams that arrive faster
  than it can read them, so cc3dsfs starts at about 0.8 MB/s (a picture takes about 0.2 s) and the 3DS asks for
  the fragments that are missing. cc3dsfs slows down by itself when pictures need many repairs and speeds up
  again when they stop needing them. Very small sending times are limited by this, not by the setting.
* The Consolizer IP must be the address the PC sends from (the one this 3DS can reach it at).

The counters on the connected screen show where a problem is: *total / failed / busy* count packets leaving
this console (failed = the socket reported an error, busy = it was full and the packet is retried), and
*pictures / dropped / repairs* count what comes from cc3dsfs (dropped = a picture that was given up because
the next one had started). Roughly one repair per picture is normal on a busy link; many per picture means
the link can't keep up.

After the console is closed and opened again (or after the HOME menu), the screens are set up and redrawn
from scratch, so no leftovers of the old text stay on them.

Protocol: `source/mirror_proto.h` (identical to `include/BottomMirrorProtocol.h` in the cc3dsfs branch).

## Circle Pad Pro / New 3DS

* **New 3DS / New 2DS XL:** ZL, ZR and the C-Stick are built in and always sent.
* **Old 3DS / 2DS:** a Circle Pad Pro (or compatible) provides the right stick, ZL, ZR and a second **R** button,
  which counts as the R button of the console. The console only talks to it when asked over infrared, so the app
  does what games do (`cpp_iru.c`, `cpp_proto.c`): it opens a connection to the pad through the `ir:USER`
  service, sends the request that starts polling (this is the "signal that the pro controller buttons are
  available"), and reads the pad's reports (two 12-bit stick values plus the button bits) from the
  service's shared memory. If no pad answers, it hangs up and tries again every few seconds, so one attached
  after the app started is found. A pad that stops answering reads as released, never as stuck.
  (`ir:rst`, which I used in an earlier version, is the New 3DS's built-in C-Stick; it does not carry the pad.)

  The protocol comes from the Citra / Azahar emulators' implementation of `ir:USER` and of the pad (written from
  traces of real consoles). **It has not been tried against a real Circle Pad Pro yet.** The connected screen
  shows what is happening: the pad state, the live stick/ZL/ZR/R values, and a line `ir:USER <last failed step>
  <result code> try <n> reports <n>` that is the first thing to look at if it doesn't connect.

ZL/ZR/C-Stick travel in the `cpp` word of the packet: header byte `0x81`, ZR = bit 9, ZL = bit 10,
rotated stick values in the upper 16 bits, exactly as cc3dsfs does. Idle value: `0x80800081`.

## Packet format (little endian)

| Offset | Type | Contents |
| --- | --- | --- |
| 0 | u32 | buttons, active-low: A B Select Start Right Left Up Down R L X Y (bits 0-11), idle `0xFFF` |
| 4 | u32 | touch: idle `0x2000000`, pressed `1<<24 \| y12<<12 \| x12` |
| 8 | u32 | circle pad `y12<<12 \| x12`, idle `0x7FF7FF` |
| 12 | u32 | C-Stick / CPP `y8<<24 \| x8<<16 \| (ZL<<2 \| ZR<<1)<<8 \| 0x81` |
| 16 | u32 | bit0 = HOME (L+R+Start combo), bit1/2 POWER (never set) |
| 20 | s16[3] | accelerometer x, y, z (raw HID units, sent as is) |
| 26 | s16[3] | gyroscope x (roll), y (pitch), z (yaw) (raw HID units, sent as is) |
| 32 | u32 | flags: bit0 accel valid, bit1 gyro valid |


## Tests

All run on a PC (no 3DS toolchain needed). From the `tests` folder:

```
g++ -O2 -I../source test_packet.cpp -x c ../source/packet.c -o test_packet -lm && ./test_packet
gcc -O2 -I../source test_policy.c ../source/packet.c -o test_policy -lm && ./test_policy
gcc -O2 -I../source test_mirror.c ../source/mirror_assembler.c -o test_mirror && ./test_mirror
gcc -O2 -I../source test_cpp.c ../source/cpp_proto.c -o test_cpp && ./test_cpp
```

* `test_packet`: the encoder against the original cc3dsfs functions (excerpt in `cc3dsfs_ref.inc`) on
  millions of random inputs, the motion byte layout and the gyro axis round trip through Luma's receive code.
* `test_policy`: when packets are sent (nothing while idle, buttons never delayed, rate limit, motion keep-alive).
* `test_cpp`: the Circle Pad Pro protocol: report decoding, packet framing, the shared-memory ring (against a
  simulation of the service's writer, including wrap-around, a full ring, bad packets), axis scaling.
* `test_mirror`: the mirror protocol, frame reassembly (shuffled, duplicated, lost and wrapped fragments),
  repair requests, the goodbye packet and the rotation into the 3DS framebuffer layout.
* `test_mirror_net`: (includes the goodbye) the real `mirror.c` talking over UDP to a fake cc3dsfs that loses packets (0, 5, 20%,
  and pictures sent back to back), checking that every picture shown is exactly the one that was sent:
  `gcc -O2 -Itests/shim -Isource tests/test_mirror_net.c source/mirror.c source/mirror_assembler.c -o test_mirror_net`
  (from the project folder; `shim/3ds.h` stands in for libctru's clock).

## Known limitations

* The packet, send-policy, mirror and Circle Pad Pro logic is tested on a PC, and the 3DS code compiles cleanly
  against libctru's headers, but it has not been linked with devkitARM here. The `ir:USER` calls that talk
  to a real Circle Pad Pro are written from the emulators' implementation of that service and have never run
  against the real thing; how fast the Wi-Fi takes the pictures can also only be judged on real consoles.
* Luma applies every packet it receives, from any sender. Two programs sending to the same target (for
  example cc3dsfs and this app) fight over the buttons. That is why cc3dsfs pauses its own input redirection
  while this app is connected to it as the Consolizer; without the Consolizer option the two would compete.
* Luma's receive loop handles one packet per iteration, so a slow target can fall behind any sender.
* Stick scaling: raw values are normalised with `IR_CPAD_RANGE` (156) and `IR_CSTICK_RANGE`
  (145) in `source/packet.h`. If the target never reaches full deflection, lower the value.
* One deliberate difference from cc3dsfs: its C-Stick clamp returns 0 instead of 255 at the
  extreme corner of the stick range; this client saturates correctly. All other values are identical.

## License

MIT. Packet encoding is ported from cc3dsfs (MIT, © 2024 Lorenzooone).
