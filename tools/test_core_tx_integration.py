"""Guard the four Core paths against bypassing the completion-paced dispatcher."""
from pathlib import Path
s = (Path(__file__).resolve().parents[1]/'src/WiFiOps.cpp').read_text()
assert s.count('esp_now_send(') == 2, 'Only Node wrapper and Core dispatcher may call the driver'
for kind in ['RecordAck', 'Assignment', 'Reply', 'DeliveryAck']:
    assert f'CoreTx::Kind::{kind}' in s
callback = s.split('esp_now_register_send_cb(', 1)[1].split('collectionTransportReady = true;', 1)[0]
assert 'coreTxAwaiting.exchange(false' in callback
assert 'coreTxCompletion.store(' in callback
assert 'esp_now_del_peer' not in callback and 'esp_now_mod_peer' not in callback
stop = s.split('bool WiFiOps::stopCollectionTransport()', 1)[1].split('bool WiFiOps::resumeCollectionRadio()', 1)[0]
assert stop.index('esp_now_deinit()') < stop.index('coreTx.transportStopped(')
peer = s.split('bool WiFiOps::addPeerWithMode(', 1)[1].split('bool WiFiOps::sendAdminToNodeSlot(', 1)[0]
assert 'coreTxPeerBusy(mac)' in peer and 'esp_now_del_peer' not in peer
request = s.split('if (msgType == MSG_CORE_REQUEST)', 1)[1].split('if (msgType == MSG_HEARTBEAT)', 1)[0]
assert 'addPeerWithMode' not in request, 'Encrypted upgrade must wait for plaintext reply completion'
sketch = (Path(__file__).resolve().parents[1]/'src/src.ino').read_text()
assert 'wifi_ops.serviceCoreRepliesDuringWrite();' in sketch, 'SD writes block Core completion service'
wait = sketch.split('static void serviceBufferedLogs(bool core) {', 1)[1].split('\n}', 1)[0]
assert wait.index('xTaskNotifyGive(writer)') < wait.index('xSemaphoreTake(finished, 1)') < wait.index('wifi_ops.serviceCoreRepliesDuringWrite();')
pump = s.split('void WiFiOps::serviceCoreRepliesDuringWrite() {', 1)[1].split('\n}', 1)[0]
assert 'servicePendingDeliveryReplies(millis())' in pump and 'serviceCoreTx(false)' in pump
assert 'buffer.' not in pump and 'drainClusterReceives' not in pump, 'The SD task owns the live buffer until it signals completion'
print('PASS: Core sends are centralized; callbacks defer peer cleanup; teardown precedes queue recovery')
