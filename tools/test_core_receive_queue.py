"""Cluster receive callback copies packets; both roles process in the main loop."""
from pathlib import Path
source = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
callback = source.split('void WiFiOps::OnDataRecv(', 1)[1].split('void WiFiOps::drainClusterReceives()', 1)[0]
assert 'xQueueSend(g_cluster_rx_queue' in callback
assert 'processReceivedData(' not in callback, 'Control processing must not run in the Wi-Fi callback'
assert 'parseWardriveLine' not in callback
assert 'buffer.append' not in callback
assert 'memcpy(packet.data, data, len)' in callback, 'Driver-owned payload must be copied'
assert 'memcpy(packet.source, info->src_addr, 6)' in callback
worker = source.split('void WiFiOps::drainClusterReceives()', 1)[1].split('void WiFiOps::processReceivedData', 1)[0]
assert 'drainRecordAcks();' in worker
assert 'uxQueueSpacesAvailable(g_record_ack_queue)' in worker
assert 'ESP_ERR_ESPNOW_NO_MEM' in source, 'ACK driver backpressure must retain pending ACK'
assert 'run_mode == CORE_MODE && g_record_ack_queue' in worker
assert 'run_mode != CORE_MODE && run_mode != NODE_MODE' in worker
assert 'memcpy(event.source, info->src_addr' in callback
assert 'coreMacMatches(g_core_mac' not in callback, 'Learned Core identity is main-task-owned'
assert 'coreMacMatches(g_core_mac, event.source)' in source
window = source.split('void WiFiOps::runAdminWindowAfterScanCycle()',1)[1].split('void WiFiOps::startNextNodeAssignedScan()',1)[0]
assert 'this->drainClusterReceives();' in window
print('PASS: both roles defer control processing; delivery ACK identity is checked in main')
