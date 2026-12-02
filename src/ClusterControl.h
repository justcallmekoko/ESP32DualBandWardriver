#pragma once
#include "DeliveryProtocol.h"
#include "NodeAssignment.h"

// Separate from observation delivery and legacy types 1..6. All integers LE.
namespace ClusterControl {
constexpr uint8_t Assignment = 18, Applied = 19, HelloType = 20;
constexpr size_t WireSize = 36, HelloSize = 28, CapabilitySize = 20;
constexpr uint16_t LeaseMs = 15000;
constexpr uint32_t RenewalContactIntervalMs = 1500;
constexpr uint32_t LivenessMs = 20000;

struct Capability { uint64_t nodeSession = 0; uint32_t request = 0; bool ble = false; };
struct Hello { uint64_t coreSession = 0, nodeSession = 0; uint32_t request = 0; };
struct Message {
  uint8_t type = Assignment;
  uint64_t coreSession = 0;
  uint64_t nodeSession = 0;
  uint32_t generation = 0;
  NodeAssignment range = {};
  uint16_t leaseMs = LeaseMs;
  bool ble = false;
};
inline bool valid(const Message& m) {
  return (m.type == Assignment || m.type == Applied) && m.coreSession && m.nodeSession && m.generation &&
    validNodeAssignment(m.range, 40, 24) && m.leaseMs >= 5000 && m.leaseMs <= 60000;
}
inline bool same(const Message& a, const Message& b) {
  return a.coreSession == b.coreSession && a.nodeSession == b.nodeSession && a.generation == b.generation &&
    !nodeAssignmentChanged(a.range, b.range) && a.leaseMs == b.leaseMs && a.ble == b.ble;
}
inline bool prefix(const uint8_t* p, size_t n, uint8_t type) {
  return p && n == (type == HelloType ? HelloSize : WireSize) && !std::memcmp(p, "ENOW", 4) && p[4] == type && p[5] == 1;
}
inline size_t encode(const Message& m, uint8_t* p, size_t n) {
  if (!p || n < WireSize || !valid(m)) return 0;
  std::memset(p, 0, WireSize); std::memcpy(p, "ENOW", 4);
  p[4] = m.type; p[5] = 1; p[6] = m.ble ? 1 : 0;
  Delivery::put(p + 8, m.coreSession, 8); Delivery::put(p + 16, m.generation, 4);
  p[20] = m.range.version; p[21] = m.range.index; p[22] = m.range.count;
  p[23] = m.range.first; p[24] = m.range.last;
  Delivery::put(p + 25, m.leaseMs, 2);
  Delivery::put(p + 28, m.nodeSession, 8);
  return WireSize;
}
inline bool decode(const uint8_t* p, size_t n, Message& m) {
  if (!p || n != WireSize || (!prefix(p,n,Assignment) && !prefix(p,n,Applied)) ||
      p[6] > 1 || p[7] || p[27]) return false;
  Message candidate;
  candidate.type = p[4]; candidate.ble = p[6] != 0;
  candidate.coreSession = Delivery::get(p + 8, 8);
  candidate.generation = uint32_t(Delivery::get(p + 16, 4));
  candidate.nodeSession = Delivery::get(p + 28, 8);
  candidate.range = {p[20],p[21],p[22],p[23],p[24]};
  candidate.leaseMs = uint16_t(Delivery::get(p + 25, 2));
  if (!valid(candidate)) return false;
  m = candidate; return true;
}
inline size_t encodeHello(const Hello& h, uint8_t* p, size_t n) {
  if (!p || n < HelloSize || !h.coreSession || !h.nodeSession || !h.request) return 0;
  std::memset(p,0,HelloSize); std::memcpy(p,"ENOW",4); p[4]=HelloType; p[5]=1;
  Delivery::put(p+8,h.coreSession,8); Delivery::put(p+16,h.nodeSession,8);
  Delivery::put(p+24,h.request,4); return HelloSize;
}
inline bool decodeHello(const uint8_t* p, size_t n, Hello& h) {
  if (!prefix(p,n,HelloType) || p[6] || p[7]) return false;
  Hello candidate;
  candidate.coreSession=Delivery::get(p+8,8); candidate.nodeSession=Delivery::get(p+16,8);
  candidate.request=uint32_t(Delivery::get(p+24,4));
  if (!candidate.coreSession || !candidate.nodeSession || !candidate.request) return false;
  h=candidate; return true;
}
inline size_t encodeCapability(const Capability& c, uint8_t* p, size_t n) {
  if (!p || n < CapabilitySize || !c.nodeSession || !c.request) return 0;
  std::memset(p,0,CapabilitySize); std::memcpy(p,"CTL1",4); p[4]=c.ble ? 1 : 0;
  Delivery::put(p+8,c.nodeSession,8); Delivery::put(p+16,c.request,4);
  return CapabilitySize;
}
inline bool decodeCapability(const uint8_t* p, size_t n, Capability& c) {
  if (!p || n != CapabilitySize || std::memcmp(p,"CTL1",4) || p[4]>1 || p[5] || p[6] || p[7]) return false;
  Capability candidate;
  candidate.ble=p[4]!=0; candidate.nodeSession=Delivery::get(p+8,8);
  candidate.request=uint32_t(Delivery::get(p+16,4));
  if (!candidate.nodeSession || !candidate.request) return false;
  c=candidate; return true;
}

// A new Core session must echo the current Node discovery request. Advance
// that request on rebinding so a delayed old Hello cannot rebind us backward.
class Binding {
public:
  void initialize(uint64_t session, uint32_t request) {
    nodeSession=session; nonce=request ? request : 1; coreSession=0;
  }
  void rediscover() { if (++nonce == 0) ++nonce; }
  bool accept(const Hello& h, bool& changed) {
    changed=false;
    if (!nodeSession || !h.coreSession || h.nodeSession!=nodeSession || h.request!=nonce) return false;
    changed=coreSession!=h.coreSession;
    coreSession=h.coreSession;
    if (changed) rediscover();
    return true;
  }
  uint64_t core() const { return coreSession; }
  Capability capability(bool ble) const {
    Capability c; c.nodeSession=nodeSession; c.request=nonce; c.ble=ble; return c;
  }
private:
  uint64_t nodeSession=0, coreSession=0;
  uint32_t nonce=1;
};

enum class Application { Rejected, Unchanged, Changed };
class Lease {
public:
  void bind(uint64_t session, uint64_t nodeSession) { bound=session; node=nodeSession; have=false; }
  Application apply(const Message& m, uint32_t now) {
    if (!valid(m) || m.type!=Assignment || m.coreSession!=bound || m.nodeSession!=node) return Application::Rejected;
    if (have) {
      if (!active(now)) return Application::Rejected; // Require rediscovery after expiry.
      if (m.generation==current.generation && !same(m,current)) return Application::Rejected;
      if (m.generation!=current.generation && uint32_t(m.generation-current.generation)>=0x80000000U)
        return Application::Rejected;
    }
    const bool changed=!have || !same(m,current);
    current=m; renewed=now; have=true;
    return changed ? Application::Changed : Application::Unchanged;
  }
  bool active(uint32_t now) const { return have && uint32_t(now-renewed)<current.leaseMs; }
  bool waitForLateRenewal(uint32_t now, uint32_t windowStart) const {
    // During the final third, stay reachable until renewal or the original expiry.
    const uint32_t age = now - renewed;
    return have && age >= current.leaseMs / 2 && age < current.leaseMs &&
           (age >= current.leaseMs - current.leaseMs / 3U ||
            uint32_t(now - windowStart) < RenewalContactIntervalMs);
  }
  bool bleAllowed(uint32_t now) const { return active(now) && current.ble; }
  const Message& assignment() const { return current; }
private:
  Message current;
  uint64_t bound=0, node=0;
  uint32_t renewed=0;
  bool have=false;
};

class Retry {
public:
  void configure(const Message& m, uint32_t now) {
    if (!valid(m) || m.type!=Assignment || (configured && same(m,current))) return;
    if (!configured || current.coreSession!=m.coreSession || current.nodeSession!=m.nodeSession)
      bindingConfirmed=false;
    current=m; configured=true; confirmed=false; attempts=0; lastAck=0; next=now;
  }
  bool due(uint32_t now) const { return configured && uint32_t(now-next)<0x80000000U; }
  void queued(uint32_t now, uint32_t jitter) {
    if (!configured) return;
    if (attempts<5) ++attempts;
    uint32_t backoff = 250U << (attempts-1);
    // A bound node checks in every RenewalContactIntervalMs late in its lease.
    // Leave time for the Core to process that heartbeat after a storage write.
    const uint32_t renewalBackoff = RenewalContactIntervalMs / 2;
    if (bindingConfirmed && backoff > renewalBackoff) backoff = renewalBackoff;
    next = now + backoff + jitter % 101;
  }
  void defer(uint32_t now, uint32_t jitter) { next=now+25+jitter%101; }
  bool acknowledge(const Message& m, uint32_t now) {
    if (!configured || !valid(m) || m.type!=Applied || !same(m,current)) return false;
    bindingConfirmed=true;
    // Duplicate ACKs confirm the same application, not a fresh lease renewal.
    if (confirmed) return true;
    confirmed=true; attempts=0; lastAck=now; next=now+current.leaseMs/3; return true;
  }
  bool applied() const { return confirmed; }
  bool needsHello() const { return !bindingConfirmed; }
  const Message& assignment() const { return current; }
  uint32_t acknowledgedAt() const { return lastAck; }
private:
  Message current;
  uint32_t next=0, lastAck=0;
  uint8_t attempts=0;
  bool configured=false, confirmed=false;
  bool bindingConfirmed=false;
};

struct Candidate { uint8_t mac[6]; bool eligible; };
inline bool elect(const Candidate* nodes, size_t count, const uint8_t previous[6], uint8_t out[6]) {
  const uint8_t* choice=nullptr;
  for (size_t i=0;i<count;++i) if (nodes[i].eligible) {
    if (previous && !std::memcmp(previous,nodes[i].mac,6)) { choice=nodes[i].mac; break; }
    if (!choice || std::memcmp(nodes[i].mac,choice,6)<0) choice=nodes[i].mac;
  }
  if (!choice) { std::memset(out,0,6); return false; }
  std::memcpy(out,choice,6); return true;
}
}
