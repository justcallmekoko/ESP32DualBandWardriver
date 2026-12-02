#include "../src/ObservationHistory.h"
#include <cassert>
#include <initializer_list>
int main() {
  const uint8_t mac[6] = {1,2,3,4,5,6}, other[6] = {6,5,4,3,2,1};
  ObservationHistory<2> history;
  history.remember(mac, ObservationKind::Wifi, 100, 1);
  assert(history.seen(mac, ObservationKind::Wifi, 101));
  assert(!history.seen(mac, ObservationKind::Ble, 101));
  history.remember(mac, ObservationKind::Ble, 100, 2);
  assert(history.seen(mac, ObservationKind::Ble, 101));
  assert(history.reopen(1, 102));
  assert(!history.seen(mac, ObservationKind::Wifi, 103));
  assert(history.seen(mac, ObservationKind::Ble, 103));
  history.remember(mac, ObservationKind::Wifi, 104, 3);
  assert(!history.reopen(1, 105));
  assert(history.seen(mac, ObservationKind::Wifi, 105));
  assert(history.reopen(3, 106, 5000));
  assert(history.seen(mac, ObservationKind::Wifi, 5105));
  assert(!history.seen(mac, ObservationKind::Wifi, 5106));
  history.remember(other, ObservationKind::Wifi, UINT32_MAX - 99, 4);
  assert(history.seen(other, ObservationKind::Wifi, 119899));
  assert(!history.seen(other, ObservationKind::Wifi, 119900));
  history.remember(mac, ObservationKind::Wifi, 120000);
  assert(!history.reopen(0, 120001));
  history.erase(mac, ObservationKind::Wifi);
  assert(!history.seen(mac, ObservationKind::Wifi, 120001));
  history.remember(mac, ObservationKind::Ble, 120002, 1);
  // Repeatedly overflow each bank without evicting the other radio.
  for (auto kind : {ObservationKind::Wifi, ObservationKind::Ble}) {
    const auto opposite = kind == ObservationKind::Wifi ? ObservationKind::Ble : ObservationKind::Wifi;
    history.clear();
    history.remember(mac, kind, 1, 42);
    uint8_t churn[6] = {2,1,2,3,4,0};
    for (unsigned i = 0; i < 9; ++i) {
      churn[5] = i;
      history.remember(churn, opposite, 2 + i, i + 1);
    }
    assert(history.seen(mac, kind, 11));
    assert(history.seen(churn, opposite, 11));
    churn[5] = 0;
    assert(!history.seen(churn, opposite, 11));
    assert(!history.seen(mac, kind, 120001));
  }
  history.clear();
  history.remember(mac, ObservationKind::Wifi, 10, 18);
  history.remember(other, ObservationKind::Ble, 10, 18, HistorySource::LegacySend);
  assert(history.reopen(18, 11, 0, HistorySource::LegacySend));
  assert(history.seen(mac, ObservationKind::Wifi, 12));
  assert(!history.seen(other, ObservationKind::Ble, 12));
  history.remember(other, ObservationKind::Ble, 12, 19, HistorySource::LegacySend);
  history.clearLegacy();
  assert(!history.seen(other, ObservationKind::Ble, 13));
  assert(history.seen(mac, ObservationKind::Wifi, 13));
  history.clear();
  assert(!history.seen(mac, ObservationKind::Ble, 120003));
}
