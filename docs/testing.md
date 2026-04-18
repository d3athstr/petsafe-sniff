# PetSafe RF Replay — Test Procedure for Claude.ai

**Instructions for the other Claude:** Don is at the door. You are remote. Run these tests in order and write the results to `/mnt/DATA/Home/!Network Project/docs/petsafe-replay-test-results.md` (Don's NFS share, `nas.local:/mnt/DATA/Home/!Network Project/`). Don will read each step and report what happens physically at the door. For each test, capture: Don's observation, any HTTP/HA tool responses, and the timestamp.

## Setup facts

- **Device:** `petsafe-sniff` ESP32+CC1101 at the door, DMZ petsafe-sniff.local, hostname `petsafe-sniff.local` (also `petsafe-sniff.local` mDNS)
- **HTTP control:** port 80. Endpoints:
  - `POST /key/once`   — transmit one 4-packet key burst (~340 ms total)
  - `POST /key/on`     — start continuous replay (4 packets every 1.5 s until /key/off)
  - `POST /key/off`    — stop continuous replay
  - `GET  /status`     — JSON: `{tx_active, last_send_ms_ago, rssi_wifi, uptime_s}`
- **HA entity wiring (package `/config/packages/petsafe_replay.yaml`):**
  - `rest_command.petsafe_sniff_on` / `.petsafe_sniff_off` / `.petsafe_sniff_once`
  - `binary_sensor.petsafe_sniff_online` (connectivity, polls /status every 60s)
  - Two automations auto-mirror `switch.doggie_door_1` ON/OFF → `rest_command.petsafe_sniff_on` / `_off`
- **Hardware interaction:** `switch.doggie_door_1` still drives the wired Zen17 relay (original behavior). The new automations fire the CC1101 replay IN ADDITION. Both transmit the same RF signal. Expected effect: the door opens as before. Eventually Don can disconnect the Zen17 and rely only on the CC1101.

## Test plan

### Test 1 — device reachable

```bash
curl -s http://petsafe-sniff.local/status
```

Expected: JSON with `tx_active:false` and a plausible `rssi_wifi`. Record the response.

### Test 2 — single RF replay (bypass HA)

```bash
curl -s -X POST http://petsafe-sniff.local/key/once
```

Expected response: `{"ok":true,"sent":1}`
Ask Don: **did the door open within 1–2 seconds?**

Record:
- Timestamp
- Don's observation
- HTTP response

### Test 3 — HA automation path

Use the HA MCP tool `HassTurnOn` on `switch.doggie_door_1` (or call HA REST `POST /api/services/switch/turn_on {"entity_id":"switch.doggie_door_1"}` with token from Vault `<org>/homeassistant`).

Then immediately:

```bash
curl -s http://petsafe-sniff.local/status
```

Expected:
- Door opens (from BOTH the Zen17-wired SmartKey and the CC1101 replay firing in parallel)
- `/status` returns `tx_active:true` because the mirror automation just fired `petsafe_sniff_on`
- 1.5–6 s after the turn_on, the ESP32 begins repeating key packets every 1.5 s

Wait 10 seconds, then:

```bash
# turn off via HA
curl -s http://petsafe-sniff.local/status
```

(or use `HassTurnOff` on `switch.doggie_door_1`)

Expected: `/status` returns `tx_active:false`.

### Test 4 — CC1101-only (optional, stress test)

Disconnect the Zen17 relay wiring physically (Don does this — unplug the wires to the SmartKey battery leads). Then repeat Test 3. If the door still opens, the CC1101 replay works standalone and the Zen17 is redundant. (If it does not, reconnect Zen17 and leave as belt-and-braces.)

## Where to write results

Create or overwrite `/mnt/DATA/Home/!Network Project/docs/petsafe-replay-test-results.md` with structured results:

```markdown
# PetSafe Replay Test Results — <date>

Tester: Don + Claude.ai

## Test 1 — Status
- Time: <wall clock>
- HTTP response: <paste>
- Pass/fail: <>

## Test 2 — /key/once
- Time:
- Don observed door: <opened / did not open / partial>
- HTTP response:
- Pass/fail:

## Test 3 — HA path
- Time:
- Don observed door on turn_on:
- /status after: <paste>
- Don observed door on turn_off:
- /status after: <paste>
- Pass/fail:

## Test 4 — CC1101 alone (if run)
- Time:
- Don observed: <>
- Pass/fail:

## Notes / anomalies
```

## Troubleshooting

- **No RF reaction** (door silent for `/key/once`): try `POST /key/on` and leave it for 5+ seconds — the door may need multiple repeats to latch. Check `/status` shows `tx_active:true`.
- **HA automation didn't fire:** `grep -r petsafe /config/automations.yaml /config/packages/` on HA, and `ha core check` + `ha core restart` to reload.
- **Device unreachable:** `ping petsafe-sniff.local`. If ping succeeds but HTTP doesn't, the firmware may have crashed — power-cycle. If ping fails, check WiFi RSSI from UniFi controller.
- **Firmware update needed:** `curl -X POST "http://petsafe-sniff.local/update?url=http://<server>/firmware.bin"` (device self-flashes from URL). No more serial reflash needed.

## Files

- Firmware source: `/tmp/cc1101-wiring-test/src/main.cpp` on ops (v5)
- PIO project on RAZORCREST: `C:\Users\donja\cc1101-test\`
- HA package: `/config/packages/petsafe_replay.yaml`
- Reference: `/mnt/DATA/Home/!Network Project/docs/doggie-door-automation.md`
