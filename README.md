# petsafe-sniff

ESP32 + CC1101 that captures and replays the 433 MHz RF packet from a PetSafe **Electronic Pet Door** SmartKey (FCC ID `KE3-320084`, model PAC00-11045), so the door can be opened from Home Assistant without a collar-mounted key.

The SmartKey sends a static 12-bit OOK packet whenever it's powered — no rolling code. This project:

1. Sniffs the packet with a CC1101 parked next to the door,
2. Decodes the edge timing,
3. Retransmits the same packet over a Home Assistant switch,
4. Lets any HA automation (wet-dog alert, alarm-dismiss, fire-alarm, voice assistant, etc.) open the door.

Developed and deployed on a specific installation of the PPA11 family (PPA111079 / PPA11-710 / PPA11-10711 — large / medium / small). Same SmartKey FCC ID covers all three.

## Captured signal

- **Frequency:** 433.85 MHz (nominal 433.92 per product design; measured 433.843 per FCC test report)
- **Modulation:** OOK / ASK, 20 dB BW 320 kHz
- **Packet:** 13-edge PWM pattern, alternating HIGH / LOW starting from HIGH
  ```
  2980  1080   985  2095  2040  1075  1000  2080  1025  1035  1025  1035  2045   µs
  ```
- **Repeat:** 4 packets per burst with ~20 ms gaps, burst repeats every ~1.5 s while powered
- **Data:** 12 bits after the wakeup (`S`→0, `L`→1) — for this door the ID is `0x321`. Update `KEY_PATTERN_US` in `src/main.cpp` to match your own key.

## Hardware

| Part | Notes |
|---|---|
| ESP32 DevKit V1 (30-pin) | Any ESP32 works; pin numbers in firmware are for DevKit V1 |
| CC1101 module, 8-pin with SMA antenna | E07-style. VCC is **3.3 V only** — do not use 5 V |
| USB wall adapter, ≥500 mA | Power banks tend to auto-shut-off on ESP32's low idle draw |

### Pinout

| CC1101 pin | Name | ESP32 GPIO |
|---|---|---|
| 1 | GND | GND |
| 2 | VCC | 3V3 |
| 3 | GDO0 | 4 |
| 4 | CSN | 5 |
| 5 | SCK | 18 |
| 6 | MOSI | 23 |
| 7 | MISO / GDO1 | 19 |
| 8 | GDO2 | 16 |

## Firmware

PlatformIO project. Build + upload:

```bash
cp src/wifi_secrets.example.h src/wifi_secrets.h
# edit wifi_secrets.h with your SSID and PSK
pio run -t upload           # over USB serial
```

After the first flash, future updates go over HTTP self-flash — no more serial:

```bash
# serve firmware.bin from any reachable web server, then:
curl -X POST "http://petsafe-sniff.local/update?url=http://<server>/firmware.bin"
```

## HTTP API

All endpoints are plain HTTP on port 80:

| Method | Path | Purpose |
|---|---|---|
| POST | `/key/on`           | Start continuous replay (4 packets every 1.5 s until `/key/off`) |
| POST | `/key/off`          | Stop replay |
| POST | `/key/once`         | Transmit N × 4-packet bursts at 1.5 s spacing (default 3 cycles). `?cycles=N` |
| GET  | `/status`           | JSON: `{tx_active, last_send_ms_ago, rssi_wifi, uptime_s}` |
| POST | `/update?url=URL`   | Download firmware.bin from URL, self-flash, reboot |

ArduinoOTA is also enabled on port 3232 for in-LAN flashing.

## Home Assistant integration

Drop `ha/petsafe_replay.yaml` into `/config/packages/` and restart HA. It adds:

- `rest_command.petsafe_sniff_on` / `.petsafe_sniff_off` / `.petsafe_sniff_once`
- `binary_sensor.petsafe_sniff_online` — connectivity class, 60 s RESTful poll of `/status`
- Two automations that mirror any existing `switch.doggie_door_1` state change to the CC1101 TX endpoint, so the door can remain fully controlled through the one switch regardless of which physical method (Zen17 relay + SmartKey, or CC1101 replay) is present.

The mirror automations assume you already have a `switch.doggie_door_1` (e.g. from a Zen17 relay driving the door's key-detection circuit or battery leads). If you don't have a wired key at all, retarget the automations at whatever triggers your replay.

## Capturing your own key

The SmartKey ID baked into `src/main.cpp` (`KEY_PATTERN_US`) is specific to one physical SmartKey. For your own, you need to sniff its transmission first. The repo ships a diagnostic "sniffer" firmware variant in git history and capture logs under `tools/` — see `docs/testing.md` for the procedure.

1. Place the CC1101 within a few inches of the SmartKey.
2. Flash the sniffer firmware (earlier git tag; also available as `main.cpp.sniffer` in `tools/`). It streams edge timings over TCP :3333 any time it sees RSSI > −70 dBm.
3. Power the SmartKey (shorting its battery contacts). Capture ≥10 bursts.
4. Each burst should decode to the same 13-edge pattern. Paste those values into `KEY_PATTERN_US`.

## Documentation

- `docs/00-background.md` — the installation this was built for (original motivation, FCC findings, wiring constraints)
- `docs/testing.md` — test procedure for a remote assistant (HTTP calls + HA automation checks)

## Known: ArduinoOTA library occasionally silent

On at least one unit (ESP32 DevKit V1 + Arduino framework 3.20017) the `ArduinoOTA` server calls `begin()` but never responds to invitations on UDP 3232. HTTP `/status` and `ping` both work — the device is healthy, but OTA via `espota.py` or PlatformIO's `upload_protocol = espota` fails silently.

The HTTP `/update?url=...` endpoint added in this firmware bypasses the Arduino library entirely and is the reliable update path. After the first serial flash, all subsequent updates should use `/update`. If you need to flash a pre-`/update` firmware and OTA is silent, plan for one serial flash to bootstrap.

## Failure mode on power loss

The PetSafe door itself **fails secure**: on any power loss and restore, the door boots into Locked mode and ignores all RF packets until someone physically presses the mode button on the door to return it to Automatic. Powering the CC1101 replay transmitter back up alone will not reopen the door. Put the door, the Zen17, and the ESP32 on UPS-backed power, and treat a "petsafe-sniff offline + door expected open" alert as "go press the door buttons" — not "remote reboot."

The `ha/petsafe_replay.yaml` watchdog automation encodes this: when `binary_sensor.petsafe_sniff_online` is off/unavailable for 3 minutes AND `switch.doggie_door_1` is ON, it fires a critical push notification stating that physical reset may be required.

## FCC filing

`FCC ID KE3-320084` — Radio Systems Corp (PetSafe parent). Test report at https://fcc.report/FCC-ID/KE3-320084. The filing confirms the SmartKey is a low-power 433 MHz transmitter (peak −82 dBm at 3 m) and also acts as a receiver; for the shipped product that probably means challenge-response, but a bench test on a SmartKey wired through a relay (as in this installation) showed unconditional transmission on battery connect — no challenge needed.

## License

MIT. See `LICENSE`.

## Credit

Built iteratively by Don Jackson with Claude (Anthropic Opus 4.7, 1M-context model) in one sitting on 2026-04-17. Full conversation was a fairly detailed walkthrough of RF reverse-engineering from an FCC filing — see the project docs or the parent network-project repo for the journey.
