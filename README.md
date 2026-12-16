# ceiling-fan-esphome

ESPHome firmware that connects a **Ventisol Fênix Inverter** ceiling fan, controlled by an RF remote (433.92 MHz, OOK), to Home Assistant, using a Wemos D1 mini (ESP8266) and a CC1101 radio module.

It both **sends** the remote's signals and **listens** for the physical remote, so Home Assistant stays roughly in sync when someone uses the remote.

> **Compatibility:** this has only been used with one fan and its remote. Other units may need their own signal captures (see [Using a different remote](#using-a-different-remote)).

## Hardware

- Wemos D1 mini (ESP8266)
- CC1101 433 MHz module

| CC1101 | D1 mini | GPIO | Purpose                 |
|--------|---------|------|-------------------------|
| VCC    | 3V3     | -    | Power (**3.3 V only**)  |
| GND    | GND     | -    | Ground                  |
| CSN    | D8      | 15   | SPI chip select         |
| SCK    | D5      | 14   | SPI clock               |
| MISO   | D6      | 12   | SPI data from radio     |
| MOSI   | D7      | 13   | SPI data to radio       |
| GDO0   | D1      | 5    | TX data (ESP to radio)  |
| GDO2   | D2      | 4    | RX data (radio to ESP)  |

## Setup

1. Install ESPHome (tested locally with 2026.11.3):

   ```sh
   python3 -m venv .venv
   source .venv/bin/activate
   pip install esphome
   ```

2. Create `secrets.yaml` in the project root (it is git-ignored):

   ```yaml
   wifi_ssid: "your-network"
   wifi_password: "your-password"
   ```

3. Build and flash (USB the first time, over the air afterwards):

   ```sh
   esphome run ceiling-fan-rf.yaml
   ```

4. In Home Assistant, add the device through the ESPHome integration.

On boot, the log shows the radio's `PARTNUM` and `VERSION`. Expect `0x00` and `0x14` or `0x04`; anything else usually means a wiring problem.

## Home Assistant entities

| Entity                     | Type   | Notes                                             |
|----------------------------|--------|---------------------------------------------------|
| Ceiling fan                | Fan    | 6 speeds; direction forward (fan) or reverse (exhaust) |
| Ceiling fan light          | Light  | On/off; state is assumed                          |
| Ceiling fan light resync   | Button | Flips the light state in HA without transmitting  |
| Ceiling fan wave           | Button | Sends the "wave" command                          |
| Ceiling fan 1h sleep       | Button | Sends the 1 h sleep timer                         |
| Ceiling fan 2h sleep       | Button | Sends the 2 h sleep timer                         |
| Ceiling fan 4h sleep       | Button | Sends the 4 h sleep timer                         |

## State and limitations

RF is one-way: the fan never reports back, so every state in Home Assistant is what was last sent or heard.

- **Light:** the remote only has a toggle. If HA shows the opposite of reality, press **Ceiling fan light resync**.
- **Reboot:** fan and light are restored as off, and direction as forward, whatever the real device is doing.
- **Missed presses:** a remote press that isn't received leaves HA out of date until the next one.
- **Sleep timers:** HA does not track them, so it won't update when the fan turns itself off.
- **Blocking transmit:** the ESP does nothing else while sending (about 1 s per command).
- **WiFi power saving** is disabled on purpose, because light sleep corrupts RF reception.

## How it works

| File                  | Contents                                                        |
|-----------------------|-----------------------------------------------------------------|
| `ceiling-fan-rf.yaml` | ESPHome config: entities, state handling and radio watchdog     |
| `cc1101.h`            | CC1101 register setup, transmit, and receive decoding           |
| `signals.h`           | Pulse timings for each remote button, from captured `.sub` files |

### Signals

Each entry in `signals.h` is a list of pulse durations in microseconds: positive means carrier on, negative means carrier off. Each frame has a fixed 40-entry header, then 12 command bits as mark/space pairs, then a stop pulse.

| Index | Signal   | Index | Signal   |
|-------|----------|-------|----------|
| 0     | power    | 8     | speed 3  |
| 1     | light    | 9     | speed 4  |
| 2     | fan      | 10    | speed 5  |
| 3     | wave     | 11    | speed 6  |
| 4     | exhaust  | 12    | 1h sleep |
| 5     | speed 0 (off) | 13 | 2h sleep |
| 6     | speed 1  | 14    | 4h sleep |
| 7     | speed 2  |       |          |

The YAML and `cc1101.h` refer to these by index, so keep the order. The `power` signal is not exposed as an entity (off is sent as speed 0), but its header is the reference used to align received frames.

### Receiving

1. The CC1101 stays in RX and ESPHome's `remote_receiver` captures pulse timings.
2. `cc_rx_match()` aligns each capture against the header and discards noise.
3. The 12 command bits are matched against `signals.h`, allowing for the bit pairs the remote flips depending on its internal state.
4. If a single frame doesn't match, the frames from the same press are combined by majority vote.
5. Captures within 800 ms of a transmission are ignored.

A watchdog checks the radio every second and reconfigures it if it has left RX.

## Using a different remote

The signals were captured from the Ventisol Fênix Inverter remote. For another one, capture each button and replace the arrays in `signals.h`. The decoder also assumes this frame layout, so `cc1101.h` may need changes. The repository does not include the `.sub` captures or a script to convert them.

## Debugging

```sh
esphome logs ceiling-fan-rf.yaml
```

Recognized presses are logged as `RX: <name>`. Rejected frames are logged at `DEBUG` level, which is ESPHome's default.

## License

[MIT](LICENSE)
