#include "../src/ClusterControl.h"
#include <cassert>
using namespace ClusterControl;

static Message assignment(uint64_t session=9, uint32_t generation=1) {
  Message m; m.coreSession=session; m.nodeSession=77; m.generation=generation;
  m.range={7,2,10,8,11}; m.ble=true; return m;
}
static void testLateRenewalWindow() {
  Lease lease;
  Message m = assignment();
  const uint32_t applied = UINT32_MAX - 1000;
  lease.bind(m.coreSession, m.nodeSession);
  assert(!lease.waitForLateRenewal(applied, applied - 300));
  assert(lease.apply(m, applied) == Application::Changed);
  assert(!lease.waitForLateRenewal(applied + 7000, applied + 6700));
  const uint32_t start = applied + 9000;
  assert(lease.waitForLateRenewal(start + 300, start));
  // The original pilot's Core handled a heartbeat as late as 856 ms after
  // the Node logged its rendezvous. Keep listening for this late reply.
  assert(lease.waitForLateRenewal(start + 856, start));
  Lease silent = lease;
  Message wrong = m;
  ++wrong.coreSession;
  assert(lease.apply(wrong, start + 856) == Application::Rejected);
  assert(lease.waitForLateRenewal(start + 856, start));
  assert(lease.apply(m, start + 856) == Application::Unchanged);
  assert(!lease.waitForLateRenewal(start + 861, start));
  assert(!silent.waitForLateRenewal(applied + 9500, applied + 8000));
  // COM25 returned to channel 6 at lease age 10.35 s, then left it 1.5 s later.
  const uint32_t finalWindow = applied + 10350;
  assert(silent.waitForLateRenewal(finalWindow + 1500, finalWindow));
  assert(silent.waitForLateRenewal(finalWindow + 3000, finalWindow));
  assert(silent.waitForLateRenewal(applied + m.leaseMs - 1, finalWindow));
  Lease recovered = silent;
  Message fresh = m;
  ++fresh.generation;
  assert(recovered.apply(fresh, finalWindow + 3100) == Application::Changed);
  assert(!recovered.waitForLateRenewal(finalWindow + 3101, finalWindow));
  assert(!silent.waitForLateRenewal(applied + m.leaseMs, applied + m.leaseMs - 500));
}
// Core heartbeat processing times relative to COM30's last confirmed assignment
// in the ten-node endurance run. The final heartbeat was still inside the lease.
static void testLastRenewalContact() {
  const uint32_t contacts[] = {6768, 8688, 10819, 12425, 13838};
  const uint32_t base = UINT32_MAX - 10000;
  for (uint32_t jitter = 0; jitter <= 100; ++jitter) {
    Retry retry;
    Message m = assignment();
    retry.configure(m, base);
    Message ack = m;
    ack.type = Applied;
    assert(retry.acknowledge(ack, base));
    assert(!retry.due(base + LeaseMs / 3 - 1));
    ++m.generation;
    retry.configure(m, base + contacts[0]);
    for (uint32_t contact : contacts) {
      assert(retry.due(base + contact));
      retry.queued(base + contact, jitter);
      assert(!retry.due(base + contact + 249));
    }
  }
}

int main() {
  testLastRenewalContact();
  testLateRenewalWindow();
  uint8_t wire[WireSize] = {};
  Message original=assignment(), decoded;
  assert(encode(original,wire,sizeof(wire))==WireSize);
  assert(decode(wire,sizeof(wire),decoded) && same(original,decoded));
  assert(!decode(wire,WireSize-1,decoded));
  wire[7]=1; assert(!decode(wire,WireSize,decoded)); wire[7]=0;
  wire[6]=2; assert(!decode(wire,WireSize,decoded)); wire[6]=1;
  wire[27]=1; assert(!decode(wire,WireSize,decoded)); wire[27]=0;
  wire[22]=0; assert(!decode(wire,WireSize,decoded)); wire[22]=10;
  wire[23]=12; assert(!decode(wire,WireSize,decoded)); wire[23]=8;
  wire[4]=Delivery::Ack; assert(!decode(wire,WireSize,decoded));
  original.leaseMs=4999; assert(!encode(original,wire,WireSize));
  original=assignment(); original.generation=0; assert(!encode(original,wire,WireSize));
  original=assignment(); original.coreSession=0; assert(!encode(original,wire,WireSize));
  original=assignment(); original.nodeSession=0; assert(!encode(original,wire,WireSize));

  Binding binding; binding.initialize(77,123);
  auto cap=binding.capability(true); Capability capDecoded;
  assert(encodeCapability(cap,wire,sizeof(wire))==CapabilitySize);
  assert(decodeCapability(wire,CapabilitySize,capDecoded));
  assert(capDecoded.nodeSession==77 && capDecoded.request==123 && capDecoded.ble);
  wire[5]=1; assert(!decodeCapability(wire,CapabilitySize,capDecoded));
  Hello hello; hello.coreSession=9; hello.nodeSession=77; hello.request=123;
  assert(encodeHello(hello,wire,sizeof(wire))==HelloSize);
  Hello helloDecoded; assert(decodeHello(wire,HelloSize,helloDecoded));
  bool changed=false;
  assert(binding.accept(helloDecoded,changed) && changed && binding.core()==9);
  assert(!binding.accept(helloDecoded,changed)); // old challenge is retired
  hello.request=binding.capability(true).request; hello.coreSession=10;
  assert(binding.accept(hello,changed) && changed && binding.core()==10);
  assert(!binding.accept(helloDecoded,changed)); // delayed prior Core cannot reclaim binding
  hello.request=binding.capability(true).request;
  assert(binding.accept(hello,changed) && !changed);
  binding.rediscover(); assert(!binding.accept(hello,changed));

  Lease lease; lease.bind(9,77);
  auto m=assignment();
  auto wrongBoot=m; wrongBoot.nodeSession=76;
  assert(lease.apply(wrongBoot,100)==Application::Rejected && !lease.active(100));
  assert(lease.apply(m,UINT32_MAX-99)==Application::Changed);
  assert(lease.active(14899) && lease.bleAllowed(14899));
  assert(!lease.active(14900) && !lease.bleAllowed(14900));
  assert(lease.apply(m,15000)==Application::Rejected && !lease.active(15000));
  lease.bind(9,77); // Only a fresh discovery handshake can reopen an expired lease.
  assert(lease.apply(m,15000)==Application::Changed && lease.active(15000));
  assert(lease.apply(m,15001)==Application::Unchanged && lease.active(15001));
  auto conflicting=m; conflicting.ble=false;
  assert(lease.apply(conflicting,16000)==Application::Rejected);
  conflicting.generation=2;
  assert(lease.apply(conflicting,16000)==Application::Changed && !lease.bleAllowed(16000));
  assert(lease.apply(m,16001)==Application::Rejected);
  m=assignment(8,3); assert(lease.apply(m,16002)==Application::Rejected);
  lease.bind(10,77); assert(!lease.active(16003));
  m=assignment(10,UINT32_MAX); assert(lease.apply(m,16004)==Application::Changed);
  m.generation=1; assert(lease.apply(m,16005)==Application::Changed);
  m.type=Applied; assert(lease.apply(m,16006)==Application::Rejected);

  Retry retry; m=assignment(); retry.configure(m,100);
  assert(retry.needsHello());
  assert(retry.due(100) && !retry.applied());
  retry.queued(100,0); assert(!retry.due(349) && retry.due(350));
  retry.queued(350,0); assert(!retry.due(849) && retry.due(850));
  Message ack=m; ack.type=Applied; ack.ble=false;
  assert(!retry.acknowledge(ack,900));
  assert(retry.needsHello()); // Mismatched ACK cannot suppress discovery.
  ack.ble=true; assert(retry.acknowledge(ack,900) && retry.applied());
  assert(!retry.needsHello());
  auto wrongAck=ack; wrongAck.nodeSession=76;
  assert(!retry.acknowledge(wrongAck,901));
  assert(retry.acknowledge(ack,5800)); // duplicate must not postpone renewal
  assert(retry.acknowledgedAt()==900);
  assert(!retry.due(5899) && retry.due(5900));
  m.generation=2; retry.configure(m,1000);
  assert(!retry.needsHello()); // New lease round retains the confirmed binding.
  assert(!retry.applied() && !retry.acknowledge(ack,1001));
  assert(retry.assignment().generation==2 && retry.due(1000));
  ack.generation=2; assert(retry.acknowledge(ack,1002));
  m.generation=3; retry.configure(m,6002); // each renewal has a new generation
  assert(!retry.acknowledge(ack,6003) && !retry.applied());
  retry.defer(UINT32_MAX-9,0); assert(!retry.due(14) && retry.due(15));
  for (unsigned i=0;i<8;++i) retry.queued(10000+i*5000,100);
  assert(!retry.due(45849) && retry.due(45850)); // 750 ms on a bound peer plus jitter
  m.nodeSession=78; retry.configure(m,50000);
  assert(retry.needsHello());
  // Discovery retains the longer retry cap until the new binding is confirmed.
  Retry discovery = retry;
  for (unsigned i=0; i<8; ++i) discovery.queued(50000 + i*5000, 100);
  assert(!discovery.due(89099) && discovery.due(89100));
  ack=m; ack.type=Applied; assert(retry.acknowledge(ack,50001));
  m.coreSession=10; retry.configure(m,50002);
  assert(retry.needsHello());
  ack=m; ack.type=Applied; assert(retry.acknowledge(ack,50003));
  retry=Retry{}; retry.configure(m,50004); // Capability nonce change resets retry state.
  assert(retry.needsHello());

  Candidate candidates[3]={{{2,0,0,0,0,3},true},{{2,0,0,0,0,1},true},{{2,0,0,0,0,2},false}};
  uint8_t elected[6]={};
  assert(elect(candidates,3,nullptr,elected) && elected[5]==1);
  assert(elect(candidates,3,candidates[0].mac,elected) && elected[5]==3); // stable owner
  candidates[0].eligible=false;
  assert(elect(candidates,3,candidates[0].mac,elected) && elected[5]==1);
  candidates[1].eligible=false;
  assert(!elect(candidates,3,elected,elected) && elected[5]==0);
}
