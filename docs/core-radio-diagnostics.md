# Core radio investigation controls

These controls exist only in builds compiled with `C5_BENCH_MODE` and require
the Core role. They run from the main loop, not a Wi-Fi callback. They are
manual investigation tools, not an automatic recovery feature.

| Serial command | Action |
| --- | --- |
| `bench core channel` | Reapply the ESP-NOW control channel (6). |
| `bench core ble-stop` | Deinitialize the Core BLE controller and check heap integrity. |
| `bench core ble-start` | Initialize the Core BLE controller. |
| `bench core band-2g` | Select 2.4 GHz only and reapply channel 6. |
| `bench core espnow-restart` | Deinitialize ESP-NOW and register it again. |
| `bench core wifi-restart` | Deinitialize ESP-NOW, stop Wi-Fi, initialize Wi-Fi, then restart ESP-NOW. |

The restart controls retain the application node table, GPS state, and open
log. ESP-NOW deinitialization removes driver peers; the existing plaintext
heartbeat path restores those peers. The tested ten-node fleet uses plaintext.
These controls have not established encrypted-peer recovery.

No control edits the application SPIFFS settings or erases flash. Wi-Fi API
calls can persist SDK configuration in NVS: the band control was observed to
write a `band_mode` entry. This is distinct from application settings, and
must be considered when comparing startup experiments.

Periodic status includes raw Core callback count (before protocol filtering),
channel, band, power-save mode, Wi-Fi mode, promiscuous state, BLE state, query
return codes, and STA MAC. Callback registration return codes are logged
outside the callbacks. Callback instrumentation uses an atomic counter only;
it does not print or wait. Status fields are sampled sequentially, so adjacent
counter values can differ when a packet arrives between prints.

As of the 2026-11-23 investigation, channel reapplication, BLE shutdown, and
2.4 GHz selection did not recover the observed unresponsive Core receiver.
ESP-NOW and full Wi-Fi restarts preserved reception and the log on a healthy
link, but have not yet been tested against that failed state. Passing healthy
controls or repeated boots does not establish a fix or field qualification.
