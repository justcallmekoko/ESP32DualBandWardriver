# C5 upload and GPS field test

This Core test image works with the existing v2.5.0 cluster nodes and the preceding field-test nodes that support BLE ownership. Leave the nodes on their current firmware.

## Uploads

Use the usual WiGLE or WDG Wars upload action. The Core sends the log as a gzip file inside the regular multipart request when compression saves space. The original CSV stays on the SD card. The Core falls back to plain CSV when the compression workspace is unavailable, compression makes the file larger, or the server explicitly rejects the compressed format. A lost connection does not trigger an automatic second submission. USB serial at 115200 shows the service, encoding and byte counts.

## Compare GPS acquisition

1. Put a plain text file named `BLE-GPS.TXT` in the root of the Core SD card. Its first line should contain just `A` for ordinary elected-node BLE timing or `B` to withhold BLE permission until the Core observes its first valid GPS fix. With no marker the Core uses ordinary timing and skips trial logging.
2. Start the Core and node(s) from power-off together for each run. Powering off the nodes clears any previous BLE assignment. Keep the node count, antennas, sky view and admin startup procedure the same. Alternate A and B, for example A–B–B–A, and repeat. GPS backup power can preserve a warm fix through a power cycle. Compare trials with similar receiver starting conditions.
3. The Core appends trial events to `BLE-GPS.CSV` on the SD card. Group by `run_id`. The `first_fix` row gives milliseconds from GPS software startup and the satellite count. A run with only a start and no fix is an unfinished or no-fix run. The timer excludes the admin window. In B, once a fix is observed, ordinary BLE eligibility returns for the rest of that boot, even if GPS later drops.
4. Check `assignment_applied` and `ble_enabled_applied`. An A run where the node first acknowledges BLE permission after the GPS fix cannot demonstrate pre-fix BLE interference. A B run should have no BLE-enabled acknowledgment before the fix. An acknowledgment confirms the node applied its assignment; it does not count RF transmissions. Use the event timestamps even if rows are flushed together.
5. Remove `BLE-GPS.TXT` and reboot to end the experiment. No settings change is needed.
