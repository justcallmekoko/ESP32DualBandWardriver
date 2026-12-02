#include "../src/DeliveryQueue.h"
#include <cassert>

Delivery::Frame observation(uint64_t session, uint32_t sequence) {
  Delivery::Frame f; f.type = Delivery::Observation;
  f.id = {session, sequence}; f.length = 3;
  std::memcpy(f.payload, "abc", 3); return f;
}
Delivery::Frame ack(Delivery::RecordId id, Delivery::Status status) {
  Delivery::Frame f; f.type = Delivery::Ack; f.id = id; f.status = status; return f;
}
int main() {
  using namespace Delivery;
  RetryQueue<2> queue;
  const auto first = observation(1, 1), second = observation(1, 2), other = observation(2, 1);
  assert(queue.enqueue(first, 100) == Admission::Accepted);
  assert(queue.enqueue(first, 100) == Admission::Duplicate);
  assert(queue.enqueue(second, 100) == Admission::Accepted);
  assert(queue.enqueue(other, 100) == Admission::Full);
  assert(queue.size() == 2 && queue.highWaterMark() == 2);
  assert(queue.oldestAge(125) == 25);
  Frame next;
  assert(queue.next(100, next) && sameRecord(next.id, first.id));
  assert(queue.sent(first.id, 100, 0));
  assert(queue.acknowledge(ack(other.id, Status::Persisted), 101) == AckResult::Unknown);
  assert(queue.acknowledge(ack(first.id, Status::Received), 101) == AckResult::Received);
  assert(queue.size() == 2); // Receipt never retires an observation.
  assert(queue.acknowledge(ack(second.id, Status::RejectedFull), 101) == AckResult::Backpressure);
  assert(!queue.next(2100, next));
  assert(queue.next(2101, next));
  assert(next.length == 3 && std::memcmp(next.payload, "abc", 3) == 0);
  assert(queue.acknowledge(ack(first.id, Status::DuplicatePersisted), 2102) == AckResult::Persisted);
  assert(queue.acknowledge(ack(first.id, Status::Persisted), 2103) == AckResult::Unknown);
  assert(queue.acknowledge(ack(second.id, Status::SuppressedObservation), 2103) == AckResult::Suppressed);
  assert(queue.size() == 0 && queue.counts.persisted == 1 && queue.counts.suppressed == 1);

  RetryQueue<1> retries;
  assert(retries.enqueue(first, 0) == Admission::Accepted);
  uint32_t now = 0;
  for (unsigned attempt = 0; attempt < RetryQueue<1>::MaxAttempts; ++attempt) {
    assert(retries.next(now, next) && sameRecord(next.id, first.id));
    assert(retries.sent(first.id, now, 0));
    now += (250U << (attempt > 4 ? 4 : attempt));
    assert(!retries.next(now - 1, next));
  }
  Expiry reason;
  // The last admitted record in a physical burst first reached the radio at
  // age 59.76 s. The Core can reply after the original queue deadline.
  const uint32_t arrival = UINT32_MAX - 59000;
  const uint32_t firstSend = arrival + 59760;
  RetryQueue<1> delayed;
  assert(delayed.enqueue(first, arrival) == Admission::Accepted);
  assert(delayed.next(firstSend, next) && delayed.sent(first.id, firstSend, 0));
  assert(!delayed.expire(arrival + 60000, next, reason));
  assert(delayed.oldestAge(arrival + 77210) == 77210);
  assert(delayed.acknowledge(ack(first.id, Status::Persisted), arrival + 77210) == AckResult::Persisted);
  assert(delayed.size() == 0 && delayed.counts.expiredAge == 0);

  // Retries and temporary full replies cannot restart the response window.
  assert(delayed.enqueue(other, arrival) == Admission::Accepted);
  assert(delayed.next(firstSend, next) && delayed.sent(other.id, firstSend, 0));
  assert(delayed.acknowledge(ack(other.id, Status::RejectedFull), firstSend + 10) == AckResult::Backpressure);
  assert(delayed.next(firstSend + 2010, next) && delayed.sent(other.id, firstSend + 2010, 0));
  assert(!delayed.expire(firstSend + 59999, next, reason));
  assert(!delayed.next(firstSend + 60000, next));
  assert(delayed.expire(firstSend + 60000, next, reason) && reason == Expiry::Age);
  assert(sameRecord(next.id, other.id));
  assert(!retries.expire(now, next, reason));
  assert(!retries.next(now, next));
  assert(retries.expire(RetryQueue<1>::MaxAgeMs, next, reason) && reason == Expiry::Attempts);
  assert(sameRecord(next.id, first.id) && retries.size() == 0);
  assert(!retries.expire(now, next, reason));

  // Two final sends occupy both credits for their response backoff. Then
  // other queued work can proceed while these IDs can still receive a late ACK.
  RetryQueue<3> late;
  const uint32_t start = UINT32_MAX - 10000;
  assert(late.enqueue(first, start) == Admission::Accepted);
  assert(late.enqueue(second, start) == Admission::Accepted);
  now = start;
  for (unsigned n = 0; n < RetryQueue<3>::MaxAttempts; ++n) {
    assert(late.sent(first.id, now, 0) && late.sent(second.id, now, 0));
    now += 250U << (n > 4 ? 4 : n);
  }
  assert(late.enqueue(other, now - 1) == Admission::Accepted);
  assert(!late.expire(now - 1, next, reason));
  assert(late.unacknowledged() == 2 && !late.next(now - 1, next));
  assert(!late.expire(now, next, reason) && late.unacknowledged() == 0);
  assert(late.next(now, next) && sameRecord(next.id, other.id));
  assert(!late.sent(first.id, now, 0)); // No ninth transmission.
  assert(late.sent(other.id, now, 0));
  assert(late.acknowledge(ack(first.id, Status::DuplicatePersisted), now + 1463) == AckResult::Persisted);
  assert(late.acknowledge(ack(second.id, Status::DuplicatePersisted), now + 10043) == AckResult::Persisted);
  assert(late.acknowledge(ack(second.id, Status::DuplicatePersisted), now + 10044) == AckResult::Unknown);
  assert(late.size() == 1 && late.counts.persisted == 2 && late.counts.expiredAttempts == 0);

  RetryQueue<1> wrap;
  assert(wrap.enqueue(first, UINT32_MAX - 99) == Admission::Accepted);
  assert(wrap.sent(first.id, UINT32_MAX - 99, 0));
  assert(!wrap.next(149, next) && wrap.next(150, next));
  assert(wrap.defer(first.id, 150, 0) && !wrap.next(174, next));
  assert(wrap.counts.sent == 1); // Local congestion did not consume an attempt.
  assert(wrap.expire(59900, next, reason) && reason == Expiry::Age);
  assert(wrap.enqueue(other, 60000) == Admission::Accepted);
  assert(wrap.acknowledge(ack(first.id, Status::Persisted), 60001) == AckResult::Unknown);
  assert(wrap.acknowledge(ack(other.id, Status::RejectedGps), 60001) == AckResult::Rejected);
  assert(wrap.size() == 0 && wrap.counts.expiredAge == 1 && wrap.counts.rejected == 1);
  assert(wrap.oldestAge(60002) == 0);
  assert(wrap.counts.expiredUnsent == 0 && retries.counts.expiredUnsent == 0);
  assert(wrap.enqueue(first, 61000) == Admission::Accepted);
  assert(wrap.defer(first.id, 61200, 0));
  assert(wrap.expire(121000, next, reason) && reason == Expiry::Age);
  assert(wrap.counts.expiredAge == 2 && wrap.counts.expiredUnsent == 1);
  // A producer may enqueue between the service task's clock sample and queue lock.
  const uint32_t admissionTimes[] = {100, 0};
  for (uint32_t created : admissionTimes) {
    RetryQueue<1> concurrent;
    assert(concurrent.enqueue(first, created) == Admission::Accepted);
    assert(!concurrent.expire(created - 1, next, reason));
    assert(concurrent.oldestAge(created - 1) == 0);
    assert(!concurrent.expire(created + 59999, next, reason));
    assert(concurrent.oldestAge(created + 59999) == 59999);
    assert(concurrent.expire(created + 60000, next, reason) && reason == Expiry::Age);
  }
}
