# Bluetooth on mainline

State (2026-12-25, kernel #233): **works on the reader** as far as tried: start, controller powered, a 12 s scan (23
devices), WiFi connected at the same time, WiFi off and on while Bluetooth stays on; no repeated frames, no bad packets
(certain). A Bluetooth LE keyboard pairs,
is bonded and its key presses arrive as an input device (kernel #235, 2026-12-26, certain). It reconnects by itself about 3 s
after a wake (two sleeps) and stays connected through WiFi off/on. Not tried: headphones, idle current. Open: single connection attempts fail with reason 0x3e (nothing heard after the
connection request; three seen, one of them with the command list fix); the next attempt worked.

## How it works

The MT6765's Bluetooth is a function of the same chip part as WiFi (CONNSYS, RF chip MT6631, Bluetooth 4.1). Linux
has no driver for this path; `mainline/drivers/b6-consys.c` already powers CONNSYS and talks to it for WiFi.

| Part | Content | Source |
|---|---|---|
| Link | BTIF (0x1100c000) with STP frames; Bluetooth is STP type 0, the control protocol WMT type 4 | stock `stp_exp.h` (certain) |
| Switch | WMT command `01 06 02 00 00 01` (FUNC_CTRL, driver 0, on), `... 00` off | stock `wmt_core_func_ctrl_cmd` (certain) |
| Supply | VCN33 (Bluetooth path), on since CONNSYS power-on | stock `BT_PALDO` (strong evidence) |
| Packets | HCI with the H4 type byte; one packet may span STP frames, one frame may hold several | stock `/dev/stpbt` (certain) |
| Start sequence | 0xfc1a address, 0xfc79 radio `07 00 00 00 05 07`, 0xfc93 TX power offset `ff ff ff`, 0xfc7a sleep `03 04 00 00 00 00 00`, then HCI reset (the kernel's own) | stock `libbluetooth_mtk_pure.so`, table for this chip family (strong evidence); values = the reader's settings file, no per-chip calibration in them |

b6-consys registers the HCI device `hci0`; BlueZ (`bluetooth.service`) follows it.

**Receiving.** WiFi needs CONNSYS answers only during the start, read by polling. Bluetooth events come unasked, so the
receive side uses the AP-DMA channel at 0x11000900 (SPI 133) as stock: the channel writes into an 8 KiB ring and
interrupts. If a CONNSYS start receives nothing this way, the driver polls from then on: WiFi keeps working, Bluetooth
is refused. Sending stays byte by byte by the CPU (about 600 KB/s measured with the patch download).

**STP window.** Up to 7 frames without an acknowledgement; none within 180 ms = resync bytes and all open frames again;
10 repeats without an answer = link dead, Bluetooth restarts (all as stock, except that stock resets the whole chip).

**Together with WiFi.**
- CONNSYS stays powered while WiFi or Bluetooth uses it.
- WiFi off stops the WiFi firmware as gen4m does (command NIC_POWER_CTRL 0x04, power mode 1, then the ready bit
  `MT_CONN_ON_MISC` bit 2 clears; `mt6765_mcu_power_off` in patch 0020). With Bluetooth on, CONNSYS stays powered and the
  next WiFi start loads the firmware again; `hci0` stays (tried twice in a row, 2026-12-25). Only if the ready bit does
  not clear, the driver power-cycles CONNSYS and Bluetooth connections are lost for some seconds.
- System sleep: `b6-suspend` switches Bluetooth off before the first sleep and on after the wake, as WiFi. The driver does
  the same on its own, but after every wake, also the sleep-screen clock's once a minute.

## Use

- `systemctl start|stop b6-bluetooth` (`b6-bluetooth on|off|status`); off after every boot unless enabled.
- The driver does not start Bluetooth before an address was written: systemd-rfkill restores the switch's last state
  early at boot, and a controller without an address is "unconfigured" for BlueZ.
- The chip leaves the LE commands of Bluetooth 4.0 (octets 25-28) out of its command list but has them. Linux takes
  its LE event mask from the list: without "remote features complete" an LE connection never carried data. The driver
  adds them (2026-12-26, checked against a laptop: 1 packet before, 22-26 after).
- The chip reports connectionless broadcast features but rejects their command 0x0c77: the driver clears these bits.
- Address: random, fixed, made on the first use (`/var/lib/b6/bluetooth-address`), handed over through
  `/sys/bus/platform/devices/18002000.wifi-consys/bt_address` before the start.
- Pairing for now: one interactive `bluetoothctl --agent NoInputNoOutput` session, kept open: `default-agent`,
  `pairable on`, `scan le`, `pair ADDR`, `trust ADDR`. One-shot calls (`bluetoothctl pair ADDR`) fail with
  "No agent available": the agent and "pairable" end with their session. The Settings page needs its own agent.
- Diagnostics: `/sys/kernel/debug/b6consys/wmt` (receive path, interrupts, repeats, bad packets); `btif_dma` 0 = polled
  at the next start.

## Open

1. Keyboard in the apps (since 2026-12-26): einkd takes every keyboard that appears in `/dev/input`, applies the
   layout (`einkd/keymap.h`: us (default), de; `einkctl keyboard [us|de]`, Settings → Bluetooth → the keyboard) and
   sends each key with its text to the app in front (`EINKD_KEY`, only to clients with `EINKD_FL_KEYS`). Terminal:
   all keys incl. Ctrl/Alt; Qt apps: text fields, Esc = Back; KOReader: arrows, Space, Page Up/Down turn pages
   (Shift+Space back), Esc = Back, F1 = menu, typing in text fields. Super alone = Home, Esc closes the quick menu.
   Open: check with a real keyboard; hide the on-screen keyboard while one is connected; dead keys; brightness keys.
2. Current drawn while Bluetooth is on and idle (the chip's sleep protocol PSM is not used).
3. Quick-menu switch, status bar icon (dots = a device is connected; from the kernel's uevents and
   `/sys/class/bluetooth`) and Settings → Bluetooth (`qt/settings/bluetooth.*`: BlueZ over D-Bus as user b6, own
   pairing agent only while the page is shown, pairable only during a pairing, never discoverable; a failed first
   connection is repeated once). Tested against a stand-in BlueZ (`tools/tests/fake_bluez.py`,
   `test_qt_bluetooth.py`). Bluetooth is off after a boot until it is switched on.
4. Audio: A2DP needs a sound server; the headset microphone (SCO) goes over the chip's PCM lines and is a separate step.
