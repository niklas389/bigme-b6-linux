# Bluetooth on mainline

State (2026-12-25): driver, address, on/off unit written; **not yet tried on the reader**. Nothing here is verified
unless marked so.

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
- WiFi switched off and on again while Bluetooth is on: mt76 cannot load its firmware into a running WiFi MCU, so the
  driver power-cycles CONNSYS; Bluetooth connections are lost for some seconds. Open: the stock WiFi function off/on.
- System sleep: Bluetooth goes off before it and comes back after it, as WiFi.

## Use

- `systemctl start|stop b6-bluetooth` (`b6-bluetooth on|off|status`); off after every boot unless enabled.
- Address: random, fixed, made on the first use (`/var/lib/b6/bluetooth-address`), handed over through
  `/sys/bus/platform/devices/18002000.wifi-consys/bt_address` before the start.
- Pairing for now: `bluetoothctl` (`scan on`, `pair`, `trust`, `connect`).
- Diagnostics: `/sys/kernel/debug/b6consys/wmt` (receive path, interrupts, repeats, bad packets); `btif_dma` 0 = polled
  at the next start.

## Open

1. First trial: DMA receive with WiFi, then `hci0`, scan, pairing, keyboard or page turner.
2. Current drawn while Bluetooth is on and idle (the chip's sleep protocol PSM is not used).
3. Switch in the quick menu, pairing page in Settings, status bar icon.
4. Audio: A2DP needs a sound server; the headset microphone (SCO) goes over the chip's PCM lines and is a separate step.
