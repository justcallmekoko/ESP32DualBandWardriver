#!/usr/bin/env python3
"""Lock the C5 Core's minimal Pager integration contract."""

from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
CPP = (ROOT / "src" / "WiFiOps.cpp").read_text(encoding="utf-8")
HEADER = (ROOT / "src" / "WiFiOps.h").read_text(encoding="utf-8")
SKETCH = (ROOT / "src" / "src.ino").read_text(encoding="utf-8")


def main() -> None:
    assert 'strcasecmp(command, "wardrive")' in CPP
    assert 'strcasecmp(command, "mode core")' in CPP
    # Both admin transports queue the serial mode request. The role manager
    # persists it only after successful radio activation.
    callers = re.findall(r'if \(action == AdminSerialAction::CORE\)\s*\{\s*if \(!requestRole\(CORE_MODE\)\)', CPP)
    assert len(callers) == 2
    manager = CPP.split('void WiFiOps::serviceRoleRequest()', 1)[1].split('bool WiFiOps::transitionRole(', 1)[0]
    assert manager.index('transitionRole(roleRequestTarget)') < manager.index('settings.saveRole(roleRequestTarget)')
    assert 'rec.type == "W6"' in CPP
    assert "wigle6GHzFrequencyMHz(rec.channel)" in CPP
    assert "setCurrent6gCount" in CPP
    assert "current_6g_count" in HEADER
    assert "MSG_RECORD_ACK     = 6" in CPP
    assert "xQueueSend(g_record_ack_queue, &pending, 0)" in CPP
    assert "drainRecordAcks();" in CPP
    assert "if (!wifi_ops.use_encryption" in CPP
    assert "snprintf(msg.text" in CPP
    # ACKs now use the completion-owned dispatcher. Immediate peer deletion
    # after enqueue was unsafe; retain the peer until the radio completes.
    service = CPP.split("static void serviceCoreTx(", 1)[1].split("static void drainRecordAcks()", 1)[0]
    drain = CPP.split("static void drainRecordAcks() {", 1)[1].split("enum class AdminSerialAction", 1)[0]
    assert "CoreTx::Kind::RecordAck, false, true" in drain
    assert drain.index("queueCoreFrame(") < drain.index("xQueueReceive(")
    assert "esp_now_del_peer" not in drain
    assert "coreTxTemporary = !existed && frame->retireIfCreated;" in service
    assert service.index("if (completion && coreTx.active())") < service.index("esp_now_del_peer(frame->destination)")
    assert service.index("esp_now_del_peer(frame->destination)") < service.index("coreTx.complete(")
    assert "coreTxCompletion.store(completion" in service  # Cleanup failure retains ownership.
    assert SKETCH.index("wifi_ops.begin(c_btn.justPressed())") < SKETCH.index("gps.begin()")


if __name__ == "__main__":
    main()
