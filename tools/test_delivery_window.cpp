#include "../src/DeliveryQueue.h"
#include <cassert>
#include <initializer_list>

using namespace Delivery;
Frame observation(uint32_t seq) {
  Frame f; f.type = Observation; f.id = {1, seq};
  f.length = 3; std::memcpy(f.payload, "abc", 3); return f;
}
Frame ack(uint32_t seq, Status status) {
  Frame f; f.type = Ack; f.id = {1, seq}; f.status = status; return f;
}
static void testUnsentTurn() {
  NodeQueue queue;
  constexpr uint32_t start = UINT32_MAX - 2000;
  for (uint32_t seq = 1; seq <= 12; ++seq)
    assert(queue.enqueue(observation(seq), start) == Admission::Accepted);
  unsigned sends[12] = {};
  uint32_t firstTurn[12] = {};
  Frame frame;
  Expiry reason;
  // Twelve simultaneous offers per Node on the hardware. Withhold replies to
  // expose credit starvation, independently of the Core's SD and radio timing.
  for (uint32_t elapsed = 0; elapsed < queue.MaxAgeMs; elapsed += 10) {
    const uint32_t now = start + elapsed;
    assert(!queue.expire(now, frame, reason));
    if (queue.next(now, frame)) {
      assert(queue.sent(frame.id, now, 0));
      if (!sends[frame.id.sequence - 1]) firstTurn[frame.id.sequence - 1] = elapsed;
      assert(++sends[frame.id.sequence - 1] <= queue.MaxAttempts);
      assert(queue.unacknowledged() <= queue.MaxUnacknowledged);
    }
  }
  for (auto n : sends) assert(n > 0);
  assert(queue.size() == 12 && queue.counts.persisted == 0);
  for (uint32_t elapsed = 0; elapsed < queue.MaxAgeMs && queue.size(); elapsed += 10) {
    while (queue.expire(start + queue.MaxAgeMs + elapsed, frame, reason))
      assert(firstTurn[frame.id.sequence - 1] == elapsed);
  }
  assert(queue.counts.expiredUnsent == 0 && queue.size() == 0);

  for (bool pressure : {false, true}) {
    RetryQueue<3> three;
    for (uint32_t seq = 1; seq <= 3; ++seq)
      assert(three.enqueue(observation(seq), 0) == Admission::Accepted);
    for (uint32_t t : {0U, 250U, 750U, 1750U})
      assert(three.sent({1, 1}, t, 0));
    assert(three.sent({1, 2}, 3700, 0));
    if (pressure)
      assert(three.acknowledge(ack(1, Status::RejectedFull), 1750) == AckResult::Backpressure);
    assert(!three.next(3749, frame));
    assert(three.next(3750, frame) && frame.id.sequence == (pressure ? 1U : 3U));
    assert(three.sent(frame.id, 3750, 0) && three.unacknowledged() == 2);
    assert(three.acknowledge(ack(1, Status::Persisted), 4000) == AckResult::Persisted);
    assert(three.unacknowledged() == (pressure ? 1U : 2U) && three.size() == 2);
  }
}
static void testFirstSendAfterSlotReuse() {
  RetryQueue<4> q;
  Frame frame;
  const uint32_t start = UINT32_MAX - 15;
  for (uint32_t seq = 1; seq <= 4; ++seq) {
    assert(q.enqueue(observation(seq), start) == Admission::Accepted);
    assert(q.next(start, frame) && frame.id.sequence == seq);
    assert(q.sent(frame.id, start, 0));
    assert(q.acknowledge(ack(seq, Status::Received), start) == AckResult::Received);
  }
  // Out-of-order completions leave a later arrival in a lower physical slot.
  assert(q.acknowledge(ack(3, Status::Persisted), start + 10) == AckResult::Persisted);
  assert(q.enqueue(observation(5), start + 10) == Admission::Accepted);
  assert(q.acknowledge(ack(1, Status::Persisted), start + 20) == AckResult::Persisted);
  assert(q.enqueue(observation(6), start + 20) == Admission::Accepted);
  assert(q.next(start + 21, frame) && frame.id.sequence == 5);
  assert(q.defer(frame.id, start + 21, 0));
  assert(q.next(start + 22, frame) && frame.id.sequence == 6);
}
static void testRetryAfterLendingCredit() {
  RetryQueue<4> q;
  Frame frame;
  const uint32_t start = UINT32_MAX - 2000;
  for (unsigned seq : {1U, 2U})
    assert(q.enqueue(observation(seq), start) == Admission::Accepted);
  for (unsigned elapsed : {0U, 250U, 750U, 1750U}) {
    for (unsigned seq : {1U, 2U}) {
      const auto now = start + elapsed + (seq - 1) * 5;
      assert(q.next(now, frame) && frame.id.sequence == seq);
      assert(q.sent(frame.id, now, 0));
    }
  }
  for (unsigned seq : {3U, 4U})
    assert(q.enqueue(observation(seq), start + 1900) == Admission::Accepted);
  assert(q.next(start + 3750, frame) && frame.id.sequence == 3);
  assert(q.sent(frame.id, start + 3750, 0));
  assert(q.acknowledge(ack(1, Status::RejectedFull), start + 3800) == AckResult::Backpressure);
  assert(q.acknowledge(ack(2, Status::Persisted), start + 3900) == AckResult::Persisted);
  assert(q.acknowledge(ack(3, Status::Persisted), start + 3950) == AckResult::Persisted);
  // The earlier response deadline wins the next free credit after backoff.
  assert(q.next(start + 6000, frame) && frame.id.sequence == 1);
}
int main() {
  testRetryAfterLendingCredit();
  testFirstSendAfterSlotReuse();
  testUnsentTurn();
  NodeQueue burst;
  constexpr uint32_t observedBurst = 33;  // 24 occupied slots and nine refused offers.
  for (uint32_t seq = 1; seq <= observedBurst; ++seq) {
    Frame observed = observation(seq);
    observed.length = MaxPayload;
    assert(burst.enqueue(observed, 0) == Admission::Accepted);
  }
  assert(burst.highWaterMark() == observedBurst && burst.counts.full == 0);
  for (uint32_t seq = observedBurst + 1; seq <= NodeQueueCapacity; ++seq)
    assert(burst.enqueue(observation(seq), 0) == Admission::Accepted);
  assert(burst.enqueue(observation(NodeQueueCapacity + 1), 0) == Admission::Full);
  assert(burst.counts.full == 1 && NodeQueue::MaxUnacknowledged == 2);
  RetryQueue<16> q;
  for (uint32_t n = 1; n <= 16; ++n)
    assert(q.enqueue(observation(n), 0) == Admission::Accepted);
  Frame f;
  assert(q.next(0, f) && f.id.sequence == 1);
  assert(q.sent(f.id, 0, 0));
  assert(q.next(5, f) && f.id.sequence == 2);
  assert(q.sent(f.id, 5, 0));
  // Two occupied credits leave the radio listening for the queued backlog.
  assert(q.waitForCredit(300, 0));
  assert(q.waitForCredit(1099, UINT32_MAX - 99));
  assert(!q.waitForCredit(1100, UINT32_MAX - 99));
  // Driver completion permits another send, but two records still lack a
  // Core response. Do not flood the Core with the fourteen remaining records.
  assert(!q.next(10, f));
  assert(q.acknowledge(ack(1, Status::Received), 11) == AckResult::Received);
  assert(!q.waitForCredit(310, 0));
  assert(q.size() == 16); // Receipt releases transport credit, not ownership.
  assert(q.next(12, f) && f.id.sequence == 3);
  assert(q.sent(f.id, 12, 0));
  assert(!q.next(13, f));
  assert(q.acknowledge(ack(2, Status::RejectedFull), 14) == AckResult::Backpressure);
  assert(!q.next(15, f)); // Congested Core must not trigger fresh admissions.
  assert(q.next(262, f) && f.id.sequence == 3); // Lost ACK can still retry.
  assert(q.sent(f.id, 262, 0));
  assert(q.acknowledge(ack(3, Status::Persisted), 263) == AckResult::Persisted);
  assert(q.next(264, f) && f.id.sequence == 4);
  assert(q.defer(f.id, 264, 0)); // Local rejection consumes no transport credit.
  assert(q.next(265, f) && f.id.sequence == 5);
  assert(q.sent(f.id, 265, 0));
  assert(!q.next(266, f));
  assert(q.unacknowledged() == 2);
  assert(q.acknowledge(ack(99, Status::Received), 267) == AckResult::Unknown);
  assert(q.unacknowledged() == 2);
  Expiry reason;
  while (q.expire(60000, f, reason)) assert(reason == Expiry::Age);
  assert(q.size() == 2 && !q.expire(60004, f, reason));
  assert(q.expire(60005, f, reason) && f.id.sequence == 2 && reason == Expiry::Age);
  assert(!q.expire(60264, f, reason));
  assert(q.expire(60265, f, reason) && f.id.sequence == 5 && reason == Expiry::Age);
  assert(q.size() == 0 && q.unacknowledged() == 0);
  assert(!q.waitForCredit(300, 0));
  for (uint32_t seq = 1; seq <= 2; ++seq) {
    assert(q.enqueue(observation(seq), 0) == Admission::Accepted);
    assert(q.sent({1, seq}, 5, 0));
  }
  assert(!q.waitForCredit(300, 0));

  // A receipt whose terminal ACK is lost must reacquire transport credit to
  // retry. Repeated receipt ACKs cannot produce extra credits.
  RetryQueue<16> received;
  for (uint32_t n = 1; n <= 3; ++n) {
    assert(received.enqueue(observation(n), 0) == Admission::Accepted);
    assert(received.next(0, f) && f.id.sequence == n);
    assert(received.sent(f.id, 0, 0));
    assert(received.acknowledge(ack(n, Status::Received), 1) == AckResult::Received);
  }
  assert(received.unacknowledged() == 0 && received.size() == 3);
  for (unsigned n = 0; n < 2; ++n) {
    assert(received.next(2001, f));
    assert(received.sent(f.id, 2001, 0));
  }
  assert(!received.next(2001, f) && received.unacknowledged() == 2);
  assert(received.acknowledge(ack(1, Status::Received), 2002) == AckResult::Received);
  assert(received.acknowledge(ack(1, Status::Received), 2002) == AckResult::Received);
  assert(received.unacknowledged() == 1);
  assert(received.next(2002, f) && f.id.sequence == 3);
  assert(received.sent(f.id, 2002, 0));
  assert(received.unacknowledged() == 2);
}
