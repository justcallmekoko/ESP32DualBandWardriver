#include "../src/CoreTxQueue.h"
#include <cassert>

static CoreTx::Frame makeFrame(CoreTx::Kind kind, uint8_t node, uint8_t value) {
  CoreTx::Frame f; f.kind = kind; f.destination[0] = 2;
  f.destination[5] = node; f.length = 1; f.data[0] = value;
  return f;
}

int main() {
  using namespace CoreTx;
  Queue<8> q;
  assert(q.enqueue(makeFrame(Kind::DeliveryAck, 1, 1), 0));
  assert(q.begin(0));
  assert(q.enqueue(makeFrame(Kind::Assignment, 2, 2), 1));
  assert(!q.next(1)); // Never preempt a radio send awaiting its callback.
  assert(q.active()->data[0] == 1);
  q.complete(false, 2); // ACK recipient may already be off the control channel.
  const Frame* ready = q.next(3);
  // A fresh assignment for another Node must not wait behind that ACK's
  // retry backoff and miss the Node's short control-channel rendezvous.
  assert(ready && ready->kind == Kind::Assignment && ready->data[0] == 2);
  assert(q.begin(3));
  q.complete(true, 4);
  assert(!q.next(51));
  assert(q.next(52)->data[0] == 1 && q.begin(52));
  q.complete(true, 53);
  assert(q.size() == 0 && q.counts.sent == 3 && q.counts.failed == 1);

  Queue<8> pairing;
  auto reply = makeFrame(Kind::Reply, 1, 10);
  reply.encryptAfter = true;
  assert(pairing.enqueue(reply, 0) && pairing.begin(0));
  pairing.complete(false, 2);
  assert(pairing.enqueue(makeFrame(Kind::Assignment, 1, 11), 3));
  assert(pairing.enqueue(makeFrame(Kind::DeliveryAck, 1, 12), 3));
  assert(pairing.enqueue(makeFrame(Kind::Assignment, 2, 13), 3));
  assert(pairing.next(3)->data[0] == 13 && pairing.begin(3));
  pairing.complete(true, 4);
  assert(!pairing.next(5)); // Same Node cannot bypass its pairing reply.
  assert(pairing.enqueue(makeFrame(Kind::DeliveryAck, 3, 14), 5));
  assert(pairing.next(5)->data[0] == 14 && pairing.begin(5));
  pairing.complete(true, 6);
  assert(!pairing.next(51));
  assert(pairing.next(52)->data[0] == 10 && pairing.begin(52));
  assert(pairing.active()->encryptAfter);
  pairing.complete(true, 53);
  assert(pairing.next(54)->data[0] == 11 && pairing.begin(54));
  pairing.complete(true, 55);
  assert(pairing.next(56)->data[0] == 12 && pairing.begin(56));
  pairing.complete(true, 57);
  assert(pairing.size() == 0);

  Queue<8> rebinding;
  assert(rebinding.enqueue(makeFrame(Kind::Assignment, 1, 30), 0));
  assert(rebinding.enqueue(makeFrame(Kind::Reply, 1, 31), 1));
  assert(rebinding.enqueue(makeFrame(Kind::Assignment, 1, 32), 2));
  // Coalescing the new assignment into the old slot would put it before the
  // new pairing reply, defeating the scheduler's per-Node ordering guarantee.
  assert(rebinding.size() == 3 && rebinding.counts.coalesced == 0);
  for (uint8_t expected = 30; expected <= 32; ++expected) {
    assert(rebinding.next(3)->data[0] == expected && rebinding.begin(3));
    rebinding.complete(true, 3);
  }

  Queue<8> fair;
  assert(fair.enqueue(makeFrame(Kind::DeliveryAck, 1, 20), 0));
  for (uint8_t n = 1; n <= 4; ++n) {
    assert(fair.enqueue(makeFrame(Kind::Assignment, 2, n), n));
    assert(fair.next(n)->data[0] == n && fair.begin(n));
    fair.complete(true, n);
  }
  assert(fair.enqueue(makeFrame(Kind::Assignment, 2, 5), 5));
  assert(fair.next(5)->data[0] == 20 && fair.begin(5));
  fair.complete(true, 5);
  assert(fair.next(6)->data[0] == 5 && fair.begin(6));
  fair.complete(true, 6);

  Queue<8> aged;
  assert(aged.enqueue(makeFrame(Kind::Assignment, 1, 1), 0));
  assert(aged.enqueue(makeFrame(Kind::DeliveryAck, 2, 2), 1));
  assert(aged.enqueue(makeFrame(Kind::Assignment, 1, 3), 1000));
  assert(aged.next(2001)->data[0] == 3);
  assert(aged.size() == 1 && aged.counts.expired == 1);

  Queue<4> wrap;
  for (uint8_t n = 0; n < 50; ++n) {
    assert(wrap.enqueue(makeFrame(Kind::DeliveryAck, 1, n), n));
    assert(wrap.enqueue(makeFrame(Kind::Assignment, 2, n + 100), n));
    assert(wrap.next(n)->data[0] == n + 100 && wrap.begin(n));
    wrap.complete(true, n);
    assert(wrap.next(n)->data[0] == n && wrap.begin(n));
    wrap.complete(true, n);
    assert(wrap.size() == 0);
  }
}
