# Temperature Logger Firmware

ESP32-C3 firmware for a battery-powered greenhouse temperature logger. Reads up to 6 DS18B20 sensors over a 1-Wire bus, batches readings in RTC memory across deep-sleep cycles to save power, and periodically uploads the batch to a server over WiFi.

Companion project: [temperature-logger](https://github.com/theotherjayntaylor/temperature-logger) — the FastAPI server this firmware uploads to.

## Hardware

- **Board:** Seeed Studio XIAO ESP32-C3
- **Sensors:** DS18B20 (1-Wire / Dallas Temperature), up to 6 on one bus
- **Pin mapping** (`src/pins.h`):

  | Signal | Pin |
  |---|---|
  | Battery monitor | D0 |
  | Sensor power (VCC) | D1 |
  | Sensor power (GND) | D2 |
  | 1-Wire data bus | D3 |

  Sensor power is switched on/off each wake cycle (via D1/D2) rather than wired permanently, to save battery between readings.

## How it works

1. Device wakes from deep sleep, powers the sensor bus, takes one reading per sensor, and stores it in RTC memory (which survives deep sleep).
2. Goes back to sleep.
3. After `SAMPLE_COUNT` wake cycles, it connects to WiFi, POSTs the whole batch to the server's `/api/temperatures` endpoint in one request, then resumes the cycle.

Sensor addresses are discovered once (on the first boot after a real power-up) and cached in RTC memory, so later wake cycles skip the address lookup to save time/power.

### Build modes

`DEBUG_MODE` at the top of `src/main.cpp` controls timing and logging:

| Mode | Behavior |
|---|---|
| `0` | Full debug: serial logging on, short intervals, never actually deep-sleeps (loops instead) |
| `1` | Real sleep + serial logging, short intervals — for bench testing with real power behavior |
| `2` | Production: serial off, 15-minute deep sleep, batches of 16 readings (~4 hour upload interval) |

## Setup

1. Install [PlatformIO](https://platformio.org/) (VS Code extension or CLI).
2. Copy `src/networkinfo.h.example` to `src/networkinfo.h` and fill in:
   - Your WiFi SSID/password
   - The server's IP address and port
   - This device's static IP, subnet, gateway, and DNS

   `src/networkinfo.h` is gitignored — it holds real credentials and never gets committed. It's also written so it **won't compile** until every placeholder has been replaced with a real value, so there's no risk of accidentally flashing a device with the example config.
3. Build and upload:
   ```
   pio run -t upload
   ```
4. Monitor serial output (modes `0`/`1` only):
   ```
   pio device monitor
   ```

## Data format

Each upload POSTs JSON like:

```json
{
  "sensorData": [
    {"order": "0", "id": "<16-char hex sensor address>", "value": "21.5"},
    {"order": "1", "id": "<...>", "value": "21.6"}
  ],
  "intervalms": "901000",
  "lastResetReason": "0"
}
```

- `order` is that sensor's own position in the batch (0 = oldest reading, increasing = more recent) — the server uses it plus `intervalms` to reconstruct an approximate timestamp per reading.
- `lastResetReason` reports the ESP32 reset cause from the *previous* boot (see `src/enums.h`), so the server can flag unexpected resets (crashes, brownouts, watchdog timeouts) separately from normal deep-sleep wakeups.

## Known limitations

- Timestamps the server assigns to each reading are reconstructed from a fixed interval estimate, not measured directly — expect some drift (the server's own column for this is literally named `approx_time`).
- Sensor-to-index mapping is cached once per power cycle; if you physically add/remove/swap a sensor on the bus, fully power-cycle the device afterward (a soft reset alone won't refresh the cache).

## License

Apache License 2.0 — see [LICENSE](LICENSE).
