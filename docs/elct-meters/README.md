# elct-meters: house and heat-pump electricity monitoring

One **Adafruit ESP32 Feather V2** reads two electricity meters in the house
distribution board and makes their readings available to Home Assistant over
Wi-Fi. The two meters use independent serial interfaces:

| Meter | What it measures | How readings arrive |
|---|---|---|
| Landis+Gyr E450 | Power and energy imported from and exported to the grid | The meter sends an encrypted DLMS/COSEM telegram over M-Bus every second. |
| Carlo Gavazzi EM340-S1 | Heat-pump power consumption, cumulative energy and grid frequency | ESPHome polls the meter over Modbus RTU on RS485 every 3 seconds. |

The E450 measures exchange at the grid connection, not the sum of individual
loads. The EM340 measures the heat-pump circuit separately.

![DIN-rail installation with the SCHRACK transformer at left and the ArduiBox at right](./photos/Image01.jpg)

## Hardware and enclosure

The **Zihatec ArduiBox Feather** carrier fits in a DIN-rail enclosure inside
the switchboard. A **SCHRACK transformer** in the same switchboard supplies
15 V AC to the carrier's power circuitry, not directly to the ESP32.

| Assembled carrier | Feather removed |
|---|---|
| ![Feather above the separate black RS485 board, with the power circuitry on the left](./photos/Image04.jpg) | ![Green M-Bus FeatherWing exposed beneath the Feather, with the two-wire connector on the right](./photos/Image07.jpg) |

- **Controller:** The [ESP32 Feather V2](./photos/Image06.jpg)
  sits on top of the M-Bus FeatherWing. It runs ESPHome and provides the two
  UARTs and the Wi-Fi connection.
- **E450 interface:** A [Zihatec M-Bus FeatherWing](https://www.hwhardsoft.de/deutsch/projekte/m-bus-featherwing/)
  connects the [E450 customer port](./photos/Image09.jpg)
  to the Feather's serial interface. The two-wire cable terminates at the
  green connector on the right of the stacked board.
- **EM340 interface:** A [Joy-IT UART-TTL to RS485 converter](https://www.reichelt.at/at/de/shop/produkt/entwicklerboard_-_uart-ttl_zu_rs485_converter-316262)
  is mounted separately on the carrier's prototyping area below the Feather.
  [The close-up](./photos/Image05.jpg) shows the UART-side
  jumper wires on the left and the RS485 side marked `A+`, `B-` and `E` on the right.

Other views: [open enclosure](./photos/Image02.jpg) ·
[stack and jumper wiring](./photos/Image03.jpg) ·
[installed behind the cover](./photos/Image08.jpg).

## Serial interfaces

TX and RX are given from the ESP32's perspective. The converters handle the
electrical interfaces; neither meter bus connects directly to ESP32 GPIOs.

| ESPHome UART | TX | RX | Baud rate | Data / parity / stop | Operation |
|---|---|---|---:|---|---|
| `uart_MBUS` | GPIO8 | GPIO7 | 2400 | 8 / even / 1 | Receive E450 telegrams; 2048-byte RX buffer |
| `uart_ModBus_RS485` | GPIO25 | GPIO26 | 9600 | 8 / none / 1 | Query EM340 address `0x01` and receive replies |

The YAML overrides ESPHome's flash-pin warning for GPIO7 and GPIO8 on this
specific Feather V2 board. See the [Feather pin assignment](./ESP32%20Feather%20V2%20Pins%20Used.pdf)
and [ESPHome issue 6022](https://github.com/esphome/issues/issues/6022).

## ESPHome firmware

[elct-meters.yaml](../../elct-meters.yaml) defines the node
`elct-meters` with board profile `adafruit_feather_esp32_v2` and the ESP-IDF
framework. The configuration targets ESPHome 2025.11.0 with Python 3.13.

### Landis+Gyr E450

The local [espdm component](./espdm.md) decodes incoming telegrams and
updates four template sensors and one text sensor. The separate guide covers
the build dependency, meter key, frame handling and OBIS mapping.

| Reading | Grid import | Grid export |
|---|---|---|
| Active power (W) | `LG_E450_active_power_plus` | `LG_E450_active_power_minus` |
| Cumulative active energy (kWh) | `LG_E450_active_energy_plus` | `LG_E450_active_energy_minus` |

`LG_E450_timestamp` reports the meter's clock. Both energy sensors multiply
the incoming Wh value by `0.001` to report kWh.

### Heat-pump EM340-S1

ESPHome's `modbus_controller` reads the following holding registers. The
3-second polling cycle has a minimum interval of 50 ms between commands.
Addresses below are the hexadecimal offsets used in the YAML.

| Sensor | Start address | ESPHome type | Reported value |
|---|---|---|---|
| `EM340_meter_ID` | `0x000B` | `U_WORD` | Meter identifier, unscaled |
| `EM340_grid_freq` | `0x0033` | `S_WORD` | Grid frequency, raw × 0.1 Hz |
| `EM340_energy_cons_total` | `0x0034` | `S_DWORD_R` | Cumulative consumption, raw × 0.1 kWh |
| `EM340_actual_power_used` | `0x0038` | `S_DWORD_R` | Instantaneous heat-pump power, raw × 0.1 W |

`S_DWORD_R` combines two 16-bit registers into a signed 32-bit value with
the low word first. The meter identifier is a reading, not the Modbus address.

### Home Assistant and maintenance

- **Home Assistant:** The encrypted native API exposes power and frequency
  as `measurement` and all three energy counters as `total_increasing`.
- **Network:** The node uses static IP `192.168.0.42/24` and gateway
  `192.168.0.1`. Two Wi-Fi networks are configured. If neither is available,
  the node offers a fallback hotspot with a captive portal.
- **Local access:** [http://192.168.0.42/](http://192.168.0.42/) serves the
  web interface. Firmware updates are enabled through both the web server
  and the password-protected ESPHome OTA platform. Logging is set to `INFO`.
- **Light:** `NeoPixel Light` controls one RGB LED on GPIO0, configured as
  WS2811 with GRB ordering. The YAML defines no automatic status indications.

The build reads Wi-Fi credentials (`wifi_ssid1`, `wifi_ssid2`, `wifi_password`),
fallback credentials (`elct_meters_ap_ssid`, `elct_meters_ap_password`),
`ha_api_key`, `ha_ota_pass` and the E450 meter key (`guek_key`) from
`secrets.yaml`.

## License

This project uses multiple licenses, following the [REUSE](https://reuse.software) convention:

- YAML configuration files: [MIT](LICENSES/MIT.txt)
- Custom C/C++ components (`components/`): [GPL-3.0-or-later](LICENSES/GPL-3.0-or-later.txt)

Each source file carries an SPDX header stating which license applies.
