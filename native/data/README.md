# PeriRing HID catalog

The executable includes `devices.json`. At startup and on each scan, it applies an optional `data/devices.json` next to the executable, followed by `custom-devices.json` in the resolved PeriRing data directory. The default data directory is `%LOCALAPPDATA%\PeriRing`. A `portable.txt` beside the executable selects that executable's `data` directory.

A rule is keyed by `vendor`, `product`, and `protocol`. IDs accept decimal integers or hexadecimal strings prefixed with `0x`. A new rule needs a `brand`. An override can omit any field it inherits. For a protocol change, set `replaces` to the existing protocol for that same VID/PID. Unknown protocols and malformed rules are skipped.

```json
{
  "devices": [
    {"vendor": "0x3554", "product": "0xF58A", "protocol": "compx", "name": "My VXE R1"},
    {"vendor": "0x1234", "product": "0x5678", "protocol": "compx",
     "brand": "Example", "name": "Example mouse", "type": "mouse", "transport": "2.4G"}
  ]
}
```

`interface`, `usage_page`, `usage`, `marker`, and `descriptor_names` narrow a match to a particular HID collection. The protocol must also accept that collection's report sizes and usages. `identify` records a known hardware identity for diagnostics without sending a vendor command. It is included in the catalog statistics.

NearLink rules specify exact receiver IDs. The ATK variant reads the vendor battery response on the 0xFFB2 collection. The compatible passive variant uses `parameter: 1`. Keychron stock firmware may expose battery data over Bluetooth while leaving raw HID battery queries unanswered.

After editing the built-in catalog, regenerate the embedded copy with `python native/data/embed_catalog.py`.

## Protocol and identity references

- Legacy PeriRing `DeviceCatalog.json`, the legacy C# adapters, and their recorded-report tests.
- [HeadsetControl device definitions](https://github.com/Sapd/HeadsetControl/tree/master/lib/devices) and the [Linux Corsair Void driver](https://github.com/torvalds/linux/blob/master/drivers/hid/hid-corsair-void.c) for headset commands and voltages.
- [BatteryHub device references](https://github.com/ferloom/Wireless-Device-Battery-Monitor/tree/main/src/drivers) for supplemental USB identities and cross-checks. The `batteryhub/` source labels refer to individual driver files in that directory.
- [BrimDeck device references](https://github.com/MoFeng2223/BrimDeck/blob/main/docs/en-US/devices.md) for vendor web-driver findings, including ATK NearLink.
- [Darmoshark M3 protocol notes](https://github.com/Barba2k2/darmoshark-m3-configurator/blob/main/PROTOCOL.md) for the Telink bond and identity reports.
- [Keychron firmware definitions](https://github.com/Keychron/qmk_firmware/tree/wireless_playground/keyboards/keychron), [libratbag device profiles](https://github.com/libratbag/libratbag/tree/master/data/devices), and [rivalcfg device profiles](https://github.com/flozz/rivalcfg/tree/master/rivalcfg/devices) for product IDs and device layouts.
