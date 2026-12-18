# espdm: decoding the Landis+Gyr E450

[Back to the dual-meter installation](./README.md)

`espdm` is a local ESPHome component that receives encrypted DLMS/COSEM
telegrams from the E450 customer interface. The M-Bus FeatherWing handles
the electrical connection. `espdm` handles the data arriving on the UART.
It does not poll the E450 or communicate with the EM340.

## Build and configuration

Keep the [component directory](../../external_components/espdm/) alongside
the project on the build machine. The path in
[elct_meters_both.yaml](../../elct_meters_both.yaml) is relative to the YAML,
so copying the YAML alone is not sufficient.

```yaml
external_components:
  - source:
      type: local
      path: ./external_components
    components: [espdm]

espdm:
  uart_id: uart_MBUS
  key: !secret guek_key
  active_power_plus: LG_E450_active_power_plus
  active_power_minus: LG_E450_active_power_minus
  active_energy_plus: LG_E450_active_energy_plus
  active_energy_minus: LG_E450_active_energy_minus
  timestamp: LG_E450_timestamp
```

- `guek_key` is the meter's 16-byte encryption key, distinct from the Home
  Assistant API key. Store it as a quoted string of 32 hexadecimal digits
  in `secrets.yaml`. The validator also accepts spaces, colons or hyphens
  between digits.
- The output names above refer to existing ESPHome template sensor IDs.
  Configure both `plus` and `minus` for each numeric pair: the integration
  binds a pair only when both IDs are supplied. The timestamp is independent.
- The [ESPHome integration](../../external_components/espdm/__init__.py)
  registers the UART device and enables mbedTLS GCM and CTR support for
  ESP-IDF. The project YAML also explicitly enables `CONFIG_MBEDTLS_GCM_C`.

## From telegram to reading

1. **Receive.** The E450 sends a telegram every second. The ESP32 receives
   it at 2400 baud, 8E1. The UART has a 2048-byte receive buffer. The
   component uses a 100 ms read timeout to decide when to process buffered data.
2. **Reassemble.** The decoder locates HDLC frames delimited by `0x7E`,
   extracts their information fields and removes the LLC header if present.
   It joins General Block Transfer (GBT) blocks when a message spans frames.
3. **Decrypt.** The decoder expects a DLMS `general-glo-ciphering` message
   (`0xDB`) with an eight-byte system title. It uses the meter key and
   mbedTLS AES-GCM to decrypt the payload.
4. **Decode and publish.** The decoder identifies readings by their OBIS
   codes and publishes them to the configured sensors. The YAML applies
   the Wh-to-kWh conversion, not the decoder.

## OBIS mapping

The table lists the OBIS fields the decoder matches. For power it compares
groups C and D. For energy it also requires group E to be zero, so individual
tariff counters cannot overwrite the total.

| Medium | OBIS fields | Component output | Meaning |
|---|---|---|---|
| Electricity | `1.7` | `active_power_plus` | Imported active power (W) |
| Electricity | `2.7` | `active_power_minus` | Exported active power (W) |
| Electricity | `1.8.0` | `active_energy_plus` | Total imported energy (Wh) |
| Electricity | `2.8.0` | `active_energy_minus` | Total exported energy (Wh) |
| Abstract | `1.0` | `timestamp` | Date and time from the meter |

The timestamp is formatted as `YYYY-MM-DDTHH:MM:SSZ`. The decoder appends
`Z` without converting the meter's clock to UTC. An advancing timestamp is
a useful check that telegrams are arriving even when power is steady.

## Troubleshooting

| Symptom | Check |
|---|---|
| No E450 readings, but the EM340 updates | Check the E450 customer interface, FeatherWing connection and `uart_MBUS` settings. The two meters use separate UARTs. |
| `HDLC` or `GBT` errors in the log | Check reception of complete frames, including the 2048-byte UART buffer and 8E1 framing. |
| `DLMS` or `OBIS` errors | Check the reported message format against the meter documentation. For unreadable decrypted data, also verify that `guek_key` belongs to this meter. |
| One pair of sensors is missing | Check that both IDs in the pair match the template sensors in the YAML. |

## License

This project uses multiple licenses, following the [REUSE](https://reuse.software) convention:

- YAML configuration files: [MIT](LICENSES/MIT.txt)
- Custom C/C++ components (`components/`): [GPL-3.0-or-later](LICENSES/GPL-3.0-or-later.txt)

Each source file carries an SPDX header stating which license applies.
