#include "../src/DeliveryLedger.h"
#include <cassert>
int main() {
  using namespace Delivery;
  const uint8_t a[6] = {1,2,3,4,5,6}, b[6] = {6,5,4,3,2,1};
  Ledger<2> ledger;
  auto* first = ledger.reserve(a, {1,1}, 100);
  first->ticket = 20;
  auto* second = ledger.reserve(b, {1,1}, 100);
  second->ticket = 40;
  assert(first != second && ledger.find(a, {2,1}) == nullptr);
  assert(ledger.reserve(a, {1,1}, 100) == first);
  assert(!ledger.reserve(a, {1,2}, 100000)); // Pending entries cannot be evicted.
  ledger.completeThrough(19, 200);
  assert(first->status == Status::Received && !first->ackNeeded);
  ledger.completeThrough(20, 201);
  assert(first->status == Status::Persisted && first->ackNeeded);
  assert(second->status == Status::Received);
  assert(!ledger.reserve(a, {1,2}, 65200));
  assert(ledger.reserve(a, {1,2}, 65201) == first);
  assert(!ledger.find(a, {1,1}) && ledger.find(b, {1,1}) == second);
  ledger.completeThrough(40, 65202);
  assert(first->status == Status::Received); // Reserved but not appended yet.
  assert(second->status == Status::Persisted);
  Ledger<1> late;
  auto* lateEntry = late.reserve(a, {4,1}, UINT32_MAX - 10);
  assert(lateEntry->nextAck == UINT32_MAX - 10);
  Ledger<3> replies;
  assert(!replies.nextPendingAck(10));
  auto* repeated = replies.reserve(a, {2,1}, UINT32_MAX - 3);
  auto* other = replies.reserve(a, {2,2}, UINT32_MAX - 3);
  repeated->ackNeeded = other->ackNeeded = true;
  other->nextAck = 1;
  assert(replies.nextPendingAck(UINT32_MAX - 2) == repeated);
  assert(replies.nextPendingAck(0) == repeated);
  assert(replies.nextPendingAck(1) == other);
  assert(replies.nextPendingAck(1) == repeated);
  repeated->ackNeeded = other->ackNeeded = false;
  assert(!replies.nextPendingAck(1));

  // Fill a Core ledger inside one retention interval, then admit another
  // record after the preceding saves have a durable receipt and a queued ACK.
  Ledger<128> load;
  for (unsigned seq = 1; seq <= 129; ++seq) {
    auto* entry = load.reserve(a, {2, seq}, seq);
    assert(entry);
    entry->ticket = seq;
    load.completeThrough(seq, seq);
    assert(entry->status == Status::Persisted);
    entry->ackNeeded = false;
  }
  assert(!load.find(a, {2, 1}) && load.find(a, {2, 2}));

  Ledger<2> protectedReplies;
  auto* held = protectedReplies.reserve(a, {3, 1}, UINT32_MAX - 10);
  auto* replaceable = protectedReplies.reserve(b, {3, 2}, UINT32_MAX - 9);
  held->status = Status::SuppressedObservation;
  replaceable->status = Status::DuplicatePersisted;
  replaceable->retryOnContact = true;
  assert(!protectedReplies.reserve(a, {3, 3}, 10));
  replaceable->retryOnContact = false;
  assert(protectedReplies.reserve(a, {3, 3}, 10) == replaceable);
  assert(protectedReplies.find(a, {3, 1}) == held);

  // After a GPS outage, recent terminal decisions must leave room for
  // the first valid observation while retaining the result of old retries.
  Ledger<128> gpsLoss;
  for (uint32_t sequence = 1; sequence <= 128; ++sequence) {
    auto* reject = gpsLoss.reserve(a, {7, sequence}, sequence * 100);
    assert(reject);
    reject->status = Status::RejectedGps;
    gpsLoss.ackQueued(*reject, sequence * 100);
  }
  assert(gpsLoss.reserve(a, {7, 129}, 13000));
  assert(gpsLoss.cachedGpsRejection(a, {7, 1}, 13000));
  assert(!gpsLoss.cachedGpsRejection(a, {8, 1}, 13000));
  assert(!gpsLoss.cachedGpsRejection(b, {7, 1}, 13000));
  assert(!gpsLoss.cachedGpsRejection(a, {7, 0}, 13000));
  Frame gpsAck;
  gpsAck.type = Ack; gpsAck.id = {7, 64}; gpsAck.status = Status::RejectedGps;
  uint8_t wire[HeaderSize];
  const size_t bytes = encode(gpsAck, wire, sizeof(wire));
  assert(bytes);
  gpsLoss.noteMissedAck(a, wire, bytes);
  auto* retry = gpsLoss.missedReplyFor(a, 13001);
  assert(retry && retry->id.sequence == 64 && retry->status == Status::RejectedGps);
  gpsLoss.ackQueued(*retry, 13002);
  assert(!gpsLoss.missedReplyFor(a, 13003));
  assert(gpsLoss.cachedGpsRejection(a, {7, 64}, 13002 + Ledger<128>::RetainMs - 1));
  assert(!gpsLoss.cachedGpsRejection(a, {7, 64}, 13002 + Ledger<128>::RetainMs));

  // When every page is live, keep the exact old decision in the regular ledger.
  Ledger<2> sparse;
  const uint32_t nearWrap = UINT32_MAX - 100;
  for (uint32_t session = 1; session <= 21; ++session) {
    auto* entry = sparse.reserve(a, {session, 1}, nearWrap);
    assert(entry);
    entry->status = Status::RejectedGps;
    sparse.ackQueued(*entry, nearWrap);
  }
  assert(sparse.cachedGpsRejection(a, {1, 1}, 10));
  assert(!sparse.cachedGpsRejection(a, {21, 1}, 10));
  assert(sparse.find(a, {21, 1})->status == Status::RejectedGps);
  auto* next = sparse.reserve(b, {22, 1}, nearWrap + Ledger<2>::RetainMs);
  assert(next);
  next->status = Status::RejectedGps;
  sparse.ackQueued(*next, nearWrap + Ledger<2>::RetainMs);
  assert(sparse.cachedGpsRejection(b, {22, 1}, nearWrap + Ledger<2>::RetainMs));
  assert(!sparse.cachedGpsRejection(a, {1, 1}, nearWrap + Ledger<2>::RetainMs));
}
