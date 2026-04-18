# PetSafe Doggie Door Automation

**Status:** ✅ **RF replay working end-to-end** — CC1101 TX replicates the SmartKey; HA automation mirrors `switch.doggie_door_1` → ESP32 HTTP endpoint
**Last Updated:** 2026-04-17

## TL;DR of the solution

The door is opened by an HA switch (`switch.doggie_door_1`) as before. In addition, an ESP32 + CC1101 at the door (`petsafe-sniff`, DMZ petsafe-sniff.local) transmits the captured 433.85 MHz OOK packet over-the-air whenever the switch turns on, so control can eventually move off the Zen17 entirely. See the "RF replay deployment" section below and `petsafe-replay-testing.md`.

## Current Setup

- **Door:** PetSafe Electronic Pet Door, model **PPA111079 (large)** — same SmartKey works across PPA111079 / PPA11-710 (medium) / PPA11-10711 (small). Product family page: https://www.petsafe.com/p/electronic-pet-door/PPA11-10711/
- **SmartKey transmitter model:** Radio Systems Corp **PAC00-11045** (low-power RF transmitter)
- **SmartKey FCC ID:** `KE3-320084` — grantee Radio Systems Corp, approved 2007-07-26, filing https://fcc.report/FCC-ID/KE3-320084 (full exhibits cached 2026-04-17 under `/tmp/petsafe-fcc/`, move to project folder for permanence)

### Measured RF parameters (from FCC test report 2007)

- **Fundamental frequency:** 433.843 MHz (Fig 3a marker) — not 433.920 MHz as the nominal design target suggests
- **Peak radiated field:** 166 µV/m at 3 m horizontal (−82.3 dBm) — extremely low-power, PCB trace antenna on the collar
- **20 dB bandwidth:** 320 kHz (Fig 4) — consistent with **OOK/ASK** modulation, NOT narrow 2-FSK
- **Duty:** tested in "continuous transmit mode" per FCC procedure; **normal operation is event-triggered**
- **Device also has a receiver** — tested under section 2.10 ("Radiated Emissions for Digital Device & Receiver"). This strongly implies the key listens for a wake/challenge from the door's short-range field and only transmits at 433 MHz *in response*. Similar to modern key-fob two-way systems.

### Practical implication (from first capture attempt)

An earlier assumption based on FCC §2.10 was that the SmartKey only transmits in response to a door wake-signal, so RF work on the bench would fail. **This turned out to be wrong for this installation.** Because Don wired a SmartKey directly into a Zooz Zen17 relay at the door, the key transmits its full RF packet every time the Zen17 closes the battery circuit — no door wake required, no rolling code. See "RF replay deployment" for the resulting capture.

## RF replay deployment (2026-04-17)

### Captured signal

A single SmartKey transmission at 433.85 MHz (not 433.92) consisting of a 13-edge OOK-PWM pattern, repeated 4× per wake with ~20 ms gaps, with the whole burst re-fired every ~1.5 s while powered. 14 independent bursts all decoded to the identical symbol string:

```
W S S L L S S L S S S S L
```

where `W` = ~2980 µs wakeup-high, `S` = ~1030 µs, `L` = ~2040 µs (1:2 short:long ratio).

With `S`→0 and `L`→1 the 12-bit payload is `001100100001` = **0x321**. No rolling code; the same bits repeat every transmission. Peak RSSI −33 to −38 dBm at the CC1101 antenna inches from the door.

Canonical replay pattern (µs, alternating HIGH, LOW starting from HIGH):
```
2980  1080  985  2095  2040  1075  1000  2080  1025  1035  1025  1035  2045  [20000 gap]
```

### Hardware

- **ESP32 DevKit V1** (COM3 on RAZORCREST while flashing; USB wall-adapter powered at the door)
- **CC1101 8-pin SMA module** wired: CS=GPIO 5, SCK=18, MISO=19, MOSI=23, GDO0=4, GDO2=16, VCC=**3V3 only**, GND
- Diagnostic test on bare chip returned `PART=0x00 VER=0x14 MARCSTATE=0x01` → SPI good

### Firmware (v5)

Source `/tmp/cc1101-wiring-test/src/main.cpp` on ops, PIO project `C:\Users\donja\cc1101-test\` on RAZORCREST. Registers: 433.85 MHz OOK, 325 kHz RX BW, MDMCFG2=0x30 (ASK, no sync), PATABLE[0]=0x00 / PATABLE[1]=0xC0 (+10 dBm TX).

Runtime features:
- HTTP :80 — `/key/once`, `/key/on` (continuous replay every 1.5 s), `/key/off`, `/status`, `/update?url=` (HTTP self-flash for future firmware updates — no more walking the device back to RAZORCREST)
- TCP :3333 — serial-log mirror (debug)
- mDNS `petsafe-sniff.local`
- ArduinoOTA on :3232 (works from a client inside DMZ; blocked across VLANs by EdgeRouter)
- WiFi: DMZ `E12-DMZ`, static DHCP reservation on EdgeRouter, NetBox device id 1534

### HA integration

Package `/config/packages/petsafe_replay.yaml` on Home Assistant (`homeassistant.local`) adds:
- `rest_command.petsafe_sniff_on` / `.petsafe_sniff_off` / `.petsafe_sniff_once`
- `binary_sensor.petsafe_sniff_online` — RESTful 60s poll of `/status`, connectivity class
- Two automations (`petsafe_sniff_mirror_on` / `_off`) that mirror `switch.doggie_door_1` state changes to the CC1101 TX endpoint. No new user-facing entity; existing `switch.doggie_door_1` remains the single control surface. Door still opens via the Zen17 as before; the CC1101 TX fires in parallel for redundancy.

Long-term: Don can disconnect the Zen17 entirely and rely on the CC1101 alone (see `petsafe-replay-testing.md` Test 4).

### Next-step options

- **Remove the Zen17 hack.** Standalone CC1101 eliminates the parallel-wired SmartKey, frees up the Zen17, reduces mechanical points of failure.
- **Build a different ID.** The captured ID is static — a second ESP32+CC1101 somewhere else in the house could transmit the same pattern to open the door remotely without any sensor in the door itself.
- **Transmit multiple IDs.** If you ever get a second SmartKey with a different ID, capture it the same way and store both patterns; the firmware can round-robin or accept a `?id=` URL param.
- **Add receive monitoring.** Same firmware could log every 433.85 MHz burst it hears and push to HA (detect unauthorized keys or transmitter failure).
- **Power:** Hardwired (replaced D-cell batteries)
- **Control:** One ultrasonic sensor hardwired to a **Zooz Zen17** relay (`switch.doggie_door_1`)
- **HA Integration:** `input_boolean.dog_door_open` toggle controls two automations:
  - `doggie_door_open_pulse` — repeat while loop: relay ON 7s / OFF 8s (15s cycle)
  - `doggie_door_close` — ensures relay OFF when toggle turned off

## Problem

Newer PetSafe doors use a timer-based open/close cycle (~30s) instead of hold-open-while-signal-present (like older models). Continuous power to the sensor causes an open → close → open stutter loop. The pulse approach re-triggers the door before the 30s timer expires.

## Research Findings (2026-04-07)

### Community Approaches

**1. Relay to Mode Button (most common, proven)**
- Solder wires to mode button PCB pads, relay simulates button press
- Button must be held ~3.4 seconds to advance one mode (Locked → Unlocked → Automatic → Locked)
- Only cycles sequentially — can't jump to a specific mode, requires state tracking
- Documented: Arduino Forum, SmartThings (Invisible Fence Doorman variant)

**2. Replace Entire Mechanism (nuclear option)**
- Multiple people replaced PetSafe guts with linear actuator + ESP32/Shelly
- Best documented: ESP32 + linear actuator + Frigate AI vision + current sensing, 6 safety layers
- Source: https://hackaday.io/project/203231-automated-dog-door

**3. WiFi PetSafe SmartDoor Connected**
- Newer WiFi model with cloud API (~$250)
- HA integration fork by ThomasHFWright (announced April 2026) may support lock/unlock/mode
- Cloud-dependent, no local control

### SmartKey Technology Details

- **Active (battery-powered)** — RFA-67 coin cell, emits pulse trains
- **Not passive RFID** despite marketing
- Detection range ~2 feet (adjustable via sensitivity knob, up to ~3 feet)
- Door unlocks ~3 seconds after key detection
- Can program up to 5 SmartKeys per door
- **Protocol: model-specific — verify against FCC filing for this unit (ID below) before attempting replay/emulation.** Prior research here (now removed) described a different vendor's door and was not applicable.

### Motor Internals (from training data + FCC filings)

- **Motor type:** Small DC gear motor — drives flap up/down via gear rack or cable/pulley
- **Control board:** H-bridge circuit reverses motor polarity for open vs close
- **End-of-travel:** Either limit switches or current sensing (motor stall detection)
- **Voltage:** 6V native (4x D-cells), likely 6-12V range for hardwired
- **Door FCC ID (unconfirmed):** previously listed as SUQ-PPE00-13769 — SUQ is actually OMIZ (Bluetooth headsets), not Radio Systems. Re-read the actual label off the door housing to confirm.
- **Key FCC ID:** `KE3-320084` (Radio Systems Corp) — confirmed on the collar key 2026-04-17

## Potential Project: Direct Motor Control Bypass

### Concept

Bypass the PetSafe control board entirely. Wire an H-bridge module to the motor leads, controlled by an ESP32 integrated with Home Assistant. Clean open/close commands with no RFID pulsing needed.

### Bill of Materials (estimated)

| Component | Purpose | Est. Cost |
|-----------|---------|-----------|
| ESP32 DevKit | Controller, WiFi/BLE to HA | $8 |
| L298N or TB6612 H-bridge | Motor direction control | $5-8 |
| Buck converter (12V→5V or 3.3V) | Power ESP32 from door supply | $3 |
| Limit switches (2x) | End-of-travel detection (if not using current sensing) | $3 |
| ACS712 current sensor (optional) | Detect motor stall for end-of-travel | $4 |

### Implementation Steps

1. **Teardown:** Open door housing, photograph PCB, identify motor leads and voltage
2. **Trace motor:** Find the two wires from motor to PCB, measure voltage/polarity during open and close
3. **Design controller:** ESP32 + H-bridge, ESPHome firmware
4. **ESPHome config:** Cover entity (open/close/stop), current sensing or timed operation
5. **HA integration:** Native ESPHome cover entity — open, close, stop, position
6. **Safety:** Add current limiting, stall detection timeout, manual override

### Questions to Answer Before Starting

- [ ] What voltage does the motor run at? (measure across motor leads during operation)
- [ ] Limit switches or current sensing for end-of-travel?
- [ ] Does the flap have a mechanical lock in the closed position, or just motor holding force?
- [ ] Can the existing hardwired power supply drive the motor directly, or does the PCB regulate voltage?

### Related Resources

- Arduino Forum: https://forum.arduino.cc/t/help-with-remotely-controlled-pet-door/238559
- Hackaday ESP32 + actuator: https://hackaday.io/project/203231-automated-dog-door
- SmartThings Invisible Fence Doorman: https://community.smartthings.com/t/invisible-fence-doorman-pet-door-controlled-with-relay-switch-tracking-its-state/74530
- HA PetSafe integration (feeders only): https://github.com/dcmeglio/homeassistant-petsafe
- HA PetSafe fork (SmartDoor support): https://community.home-assistant.io/t/petsafe-smartdoor-connected-pet-doors-other-petsafe-products/1002123
- FCC filing (SmartKey, this door): https://fcc.report/FCC-ID/KE3-320084 and https://fccid.io/KE3-320084

## Capture Attempt Log (2026-04-17)

First attempt to RX the SmartKey with an ESP32 DevKit V1 + CC1101 8-pin SMA module on RAZORCREST (COM3, PlatformIO / Arduino framework). Wiring verified against CC1101 registers (`PART=0x00`, `VER=0x14`, `MARCSTATE=0x01` IDLE).

Tuned CC1101 to 433.92 MHz (62 kHz above actual SmartKey freq of 433.858), 2-FSK, ~200 kHz RX bandwidth, ~34 kHz deviation, carrier-sense on GDO2, async demod on GDO0. With SmartKey held flat on the SMA antenna and actively waved: **no RSSI spike** — baseline −88 dBm unchanged during wave (`/tmp/rssi-trace.log` recorded 2026-04-17 16:50 UTC).

Why the null result, now that we have the FCC report:
- **Wrong modulation.** Firmware was configured for 2-FSK with ~34 kHz deviation; FCC shows 320 kHz 20-dB BW consistent with **OOK/ASK**.
- **Wrong location.** Section 2.10 of the FCC report documents a receiver on the EUT, strongly implying the SmartKey only transmits when it hears a wake/challenge from the door. No door nearby = silent key. The wave test on RAZORCREST's desk was therefore not a valid signal presence test.

### Next attempt (planned, not yet executed)

1. Reconfigure CC1101 firmware: OOK mode, 433.85 MHz center, 350 kHz RX BW, carrier-sense gate, raw edge-timing capture. Keep async GDO0 output.
2. Physically carry the ESP32 + CC1101 + USB power bank down to the installed pet door.
3. Sit the CC1101 *beside* the door's receiver housing, present the SmartKey in its normal "approach" motion (pet-on-collar simulated), capture.
4. If still silent: try moving the key from ~3 ft → touching the door. If silent across that range, the key may use an RF carrier the CC1101 can't demodulate (sub-MHz ASK, for example) — abandon RF replay.

## Firmware / Workspace

- PlatformIO project: RAZORCREST `C:\Users\donja\cc1101-test\` (main.cpp = current sniffer/diagnostic, platformio.ini = ESP32 DevKit V1, COM3)
- Ops-side source mirror: `/tmp/cc1101-wiring-test/`
- Captured SDR files (ambient 433 MHz during wave test): `/tmp/petsafe-capture/g132*.cu8` etc., pulled from HA rtl_433 addon `/root/` volume.
