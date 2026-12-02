#!/usr/bin/env python3
"""Lock the ESP32-C5 Dock Mode BLE teardown safety contract."""

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CPP = (ROOT / "src" / "WiFiOps.cpp").read_text(encoding="utf-8")
STABLE = (ROOT / ".github" / "workflows" / "wardriver_build_parallel.yml").read_text(encoding="utf-8")
INSTALLER = (ROOT / ".github" / "workflows" / "build_installer_manifest.yml").read_text(encoding="utf-8")


def main() -> None:
    assert STABLE.count('idf_ver: "3.3.13"') == 2
    assert STABLE.count('nimble_ver: "2.5.2"') == 2
    assert 'esp32:esp32@3.3.13' in INSTALLER and 'ref: 2.5.2' in INSTALLER
    assert 'compiler.c.elf.extra_flags=-Wl,-zmuldefs' in STABLE
    assert INSTALLER.count('compiler.c.elf.extra_flags=-Wl,-zmuldefs') == 2

    assert 'static scanCallbacks ble_scan_callbacks;' in CPP
    assert 'setScanCallbacks(&ble_scan_callbacks, false);' in CPP
    assert 'new scanCallbacks()' not in CPP

    assert 'if (!ble_initialized)' in CPP
    assert 'if (ble_initialized)' in CPP
    assert 'NimBLEDevice::deinit(false)' in CPP
    assert 'pBLEScan = nullptr;' in CPP
    assert CPP.index('pBLEScan = nullptr;') < CPP.index('ble_initialized = false;')


if __name__ == "__main__":
    main()
