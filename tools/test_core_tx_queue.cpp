#include "../src/CoreTxQueue.h"
#include "../src/DeliveryLedger.h"
#include <cassert>
#include <initializer_list>

static CoreTx::Frame frame(CoreTx::Kind kind, uint8_t value) {
  CoreTx::Frame result;
  result.kind = kind; result.destination[0] = 2;
  result.length = 1; result.data[0] = value;
  return result;
}
static Delivery::Ledger<2> records;
static void handleDiscard(const CoreTx::Frame& reply) {
  records.noteMissedAck(reply.destination, reply.data, reply.length);
}
static void testMissedTerminalAck() {
  CoreTx::Queue<4, handleDiscard> radio;
  auto reply = frame(CoreTx::Kind::DeliveryAck, 0);
  Delivery::Frame ack;
  ack.type = Delivery::Ack; ack.id = {3, 4}; ack.status = Delivery::Status::Persisted;
  reply.length = Delivery::encode(ack, reply.data, sizeof(reply.data));
  const uint8_t other[6] = {1};
  auto* entry = records.reserve(reply.destination, ack.id, 0);
  entry->status = ack.status;
  assert(radio.enqueue(reply, 0));
  assert(radio.begin(1)); radio.complete(false, 2);
  assert(radio.begin(52)); radio.complete(false, 53);
  assert(!records.missedReplyFor(reply.destination, 54));
  assert(radio.begin(153)); radio.complete(false, 154);
  assert(records.missedReplyFor(reply.destination, 155) == entry);
  assert(!records.missedReplyFor(other, 155));
  assert(!records.missedReplyFor(reply.destination, records.RetainMs));
  entry->retryOnContact = false;
  assert(radio.enqueue(reply, 160) && radio.begin(160));
  radio.complete(true, 161);
  assert(!entry->retryOnContact);
  assert(radio.enqueue(reply, 162) && !radio.next(2162));
  assert(records.missedReplyFor(reply.destination, 2162) == entry);
  entry->retryOnContact = false;
  ack.status = Delivery::Status::Received;
  reply.length = Delivery::encode(ack, reply.data, sizeof(reply.data));
  assert(radio.enqueue(reply, 2163) && !radio.next(4163));
  assert(!entry->retryOnContact);
  for (auto status : {Delivery::Status::SuppressedObservation, Delivery::Status::RejectedGps,
                      Delivery::Status::RejectedGeofence, Delivery::Status::RejectedInvalid}) {
    entry->status = ack.status = status;
    reply.length = Delivery::encode(ack, reply.data, sizeof(reply.data));
    assert(radio.enqueue(reply, 4200) && !radio.next(6200));
    assert(records.missedReplyFor(reply.destination, 6201) == entry && entry->status == status);
    entry->retryOnContact = false;
  }
  for (auto status : {Delivery::Status::Received, Delivery::Status::RejectedFull,
                      Delivery::Status::RejectedStorage}) {
    entry->status = ack.status = status;
    reply.length = Delivery::encode(ack, reply.data, sizeof(reply.data));
    assert(radio.enqueue(reply, 6300) && !radio.next(8300));
    assert(!records.missedReplyFor(reply.destination, 8301));
  }
}
int main() {
  testMissedTerminalAck();
  using namespace CoreTx;
  // Preserve the entire legacy wire packet, including its unused text tail.
  uint8_t legacy[212] = {};
  std::memcpy(legacy, "ENOW", 4);
  legacy[4] = 6;
  legacy[5] = 42;
  legacy[9] = 8;
  std::memcpy(legacy + 11, "W6,65535", 8);
  Frame packed;
  assert(packed.setPayload(legacy, sizeof(legacy)) && packed.wireSize() == sizeof(legacy));
  uint8_t scratch[MaxWireSize];
  std::memset(scratch, 0xff, sizeof(scratch));
  assert(!std::memcmp(packed.wireBytes(scratch), legacy, sizeof(legacy)));
  legacy[sizeof(legacy) - 1] = 1;
  assert(!packed.setPayload(legacy, sizeof(legacy))); // Never silently truncate.
  assert(packed.setPayload(legacy, 22) && packed.wireBytes(scratch) == packed.data && !packed.padding);

  Queue<SlotCount> cluster;
  for (uint8_t node = 0; node < 10; ++node) {
    auto assignment = frame(Kind::Assignment, node);
    assignment.destination[5] = node;
    assert(cluster.enqueue(assignment, 0));
    assert(cluster.enqueue(frame(Kind::DeliveryAck, node), 0));
  }
  assert(cluster.high() == 20 && cluster.high() < SlotCount && cluster.counts.full == 0);
  for (unsigned i = 0; i < 20; ++i) {
    assert(cluster.begin(i));
    cluster.complete(true, i);
  }
  assert(cluster.size() == 0);
  Queue<4> queue;
  assert(queue.enqueue(frame(Kind::RecordAck, 1), 0));
  assert(queue.enqueue(frame(Kind::DeliveryAck, 2), 0));
  assert(!queue.enqueue(frame(Kind::RecordAck, 3), 0));
  assert(queue.enqueue(frame(Kind::Assignment, 4), 0));
  auto otherReply = frame(Kind::Reply, 5);
  otherReply.destination[5] = 1;
  assert(queue.enqueue(otherReply, 0));
  assert(queue.enqueue(frame(Kind::Assignment, 6), 1));
  assert(queue.size() == 4 && queue.counts.coalesced == 1);
  assert(queue.next(1)->data[0] == 6 && queue.begin(1));
  assert(!queue.begin(2) && !queue.next(10000));
  assert(queue.active()->data[0] == 6 && queue.stalled(2001));
  assert(queue.size() == 4); // timeout cannot permit overlap or free peer data
  queue.complete(true, 10000);
  assert(!queue.next(10000) && queue.size() == 0 && queue.counts.expired == 3);

  Queue<4> retry;
  assert(retry.enqueue(frame(Kind::Reply, 7), UINT32_MAX - 20));
  assert(retry.begin(UINT32_MAX - 20));
  retry.reject(UINT32_MAX - 20);
  assert(retry.counts.sent == 0 && !retry.next(3));
  assert(retry.begin(4));
  retry.complete(false, 5);
  assert(!retry.next(54) && retry.begin(55));
  retry.complete(false, 56);
  assert(retry.begin(156));
  retry.complete(false, 157);
  assert(retry.size() == 0 && retry.counts.exhausted == 1 && retry.counts.sent == 3);

  Queue<4> changes;
  assert(changes.enqueue(frame(Kind::Assignment, 8), 0) && changes.begin(0));
  assert(changes.enqueue(frame(Kind::Assignment, 9), 1));
  assert(changes.active()->data[0] == 8 && changes.size() == 2);
  changes.transportStopped(2);
  assert(!changes.pending() && changes.next(2)->data[0] == 8);
  assert(changes.begin(2));
  changes.complete(true, 3);
  assert(changes.next(3)->data[0] == 9);
  assert(!changes.enqueue(Frame{}, 3));

  // Teardown consumes a known completion before treating any send as unknown.
  Queue<4> teardown;
  assert(teardown.enqueue(frame(Kind::Reply, 10), 0));
  assert(teardown.enqueue(frame(Kind::Reply, 11), 0));
  assert(teardown.begin(0));
  teardown.complete(true, 1);
  teardown.transportStopped(1);
  assert(teardown.size() == 1 && teardown.next(1)->data[0] == 11);
  assert(teardown.counts.interrupted == 0);
  assert(teardown.begin(1));
  teardown.reject(1);
  teardown.transportStopped(1);
  assert(teardown.counts.sent == 1 && teardown.counts.interrupted == 0);
  assert(!teardown.next(2000) && teardown.counts.expired == 1);

  CoreTx::Queue<3> pressure;
  const uint32_t start = UINT32_MAX - 3000;
  for (unsigned offset = 0; offset <= 5000; offset += 1000) {
    pressure.noteSendResult(start + offset, true);
    assert(pressure.stalled(start + offset) == (offset == 5000));
  }
  assert(pressure.enqueue(frame(CoreTx::Kind::Reply, 1), start + 5000));
  assert(!pressure.next(start + 5000));
  pressure.transportStopped(start + 5000);
  assert(!pressure.stalled(start + 5000) && pressure.next(start + 5000));
  pressure.noteSendResult(10000, true);
  pressure.noteSendResult(16000, true); // An idle gap breaks the refusal sequence.
  assert(!pressure.stalled(16000));
  for (uint32_t now = 17000; now < 21000; now += 1000) pressure.noteSendResult(now, true);
  pressure.noteSendResult(21000, false);
  pressure.noteSendResult(21001, true);
  assert(!pressure.stalled(21001));

  Queue<4> pairing;
  auto reply = [&](uint32_t now, uint8_t peer, bool refused) {
    auto message = frame(Kind::Reply, 1);
    message.destination[0] = peer;
    assert(pairing.enqueue(message, now) && pairing.begin(now));
    assert(pairing.active()->destination[0] == peer);
    pairing.noteSendResult(now, refused);
    if (refused) pairing.reject(now);
    else pairing.complete(true, now);
  };
  // Other peers still communicate while one reachable node repeatedly asks
  // to bind. A synchronous refusal has no driver completion callback.
  reply(start, 1, true);
  reply(start + 5, 2, false);
  reply(start + 5000, 1, true);
  assert(pairing.stalled(start + 5000));
  pairing.transportStopped(start + 5000);
  assert(!pairing.stalled(start + 5001));
  reply(20000, 1, true);
  reply(25000, 1, false);
  reply(30000, 1, true);
  assert(!pairing.stalled(30000));
  reply(39000, 1, true); // Old failures from an idle peer do not count.
  assert(!pairing.stalled(39000));
}
