"""Guard early-record ACK queueing and temporary peer ownership."""
from pathlib import Path
source = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
text_path = source.split('if (msgType == MSG_TEXT)', 1)[1].split('// Unknown / unhandled type on CORE', 1)[0]
gate = text_path.split('// Defer the ACK', 1)[1].split('PendingRecordAck pending', 1)[0]
assert 'esp_now_is_peer_exist' not in gate, 'Early valid records still skip the ACK queue'
assert '!wifi_ops.use_encryption && g_record_ack_queue' in gate
drain = source.split('static void drainRecordAcks()', 1)[1].split('enum class AdminSerialAction', 1)[0]
assert 'queueCoreFrame(pending.dest' in drain
assert 'CoreTx::Kind::RecordAck, false, true' in drain
assert 'esp_now_send(' not in drain and 'esp_now_del_peer(' not in drain
assert drain.index('break;') < drain.index('xQueueReceive(g_record_ack_queue')
assert 'touchNode' not in drain, 'ACK routing must not change channel allocation'
service = source.split('static void serviceCoreTx(', 1)[1].split('static void drainRecordAcks()', 1)[0]
assert service.index('if (completion && coreTx.active())') < service.index('esp_now_del_peer(frame->destination)')
assert 'coreTxTemporary = !existed && frame->retireIfCreated' in service
assert 'coreTx.complete(completion == 1, now)' in service
print('PASS: early ACKs use completion-retired temporary peers and retain queue backpressure')
