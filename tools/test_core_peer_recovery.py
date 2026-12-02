"""Guard the heartbeat recovery and peer retirement paths used after Core restart."""
from pathlib import Path
cpp = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
heartbeat = cpp.split('if (msgType == MSG_HEARTBEAT)', 1)[1].split('if (msgType == MSG_TEXT)', 1)[0]
assert 'addPeerWithMode(info->src_addr, false, nullptr)' in heartbeat, 'Heartbeat does not restore ACK peer'
assert 'slot >= 0 && !wifi_ops.use_encryption' in heartbeat
assert '!esp_now_is_peer_exist(info->src_addr)' in heartbeat, 'Must preserve existing encryption mode'
retire = cpp.split('bool WiFiOps::removeStaleNodes()', 1)[1].split('void WiFiOps::recalculateChannelAssignments()', 1)[0]
assert 'esp_now_del_peer(node_table[i].mac)' in retire, 'Retired nodes must release driver peer capacity'
lookup = cpp.split('int WiFiOps::findNodeByMac(', 1)[1].split('int WiFiOps::allocateNodeSlot(', 1)[0]
assert 'memcmp(node_table[i].mac, mac, 6)' in lookup, 'Peer lifecycle requires full MAC identity'
