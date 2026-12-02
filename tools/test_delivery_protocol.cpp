#include "../src/DeliveryProtocol.h"
#include <cassert>

int main() {
  using namespace Delivery;
  Frame observation;
  observation.type = Observation;
  observation.id = {0x0807060504030201ULL, 0x0c0b0a09U};
  observation.length = 3;
  std::memcpy(observation.payload, "abc", 3);
  uint8_t bytes[MaxFrame + 1] = {};
  const uint8_t golden[] = {'E','N','O','W',16,2,0,0,1,2,3,4,5,6,7,8,9,10,11,12,3,0,'a','b','c'};
  const size_t size = encode(observation, bytes, sizeof(bytes));
  assert(size == sizeof(golden) && std::memcmp(bytes, golden, size) == 0);
  Frame decoded;
  assert(decode(golden, sizeof(golden), decoded));
  assert(sameRecord(decoded.id, observation.id) && decoded.length == 3);
  for (size_t cut = 0; cut < size; ++cut) assert(!decode(bytes, cut, decoded));
  assert(!decode(bytes, size + 1, decoded));
  assert(!decode(nullptr, size, decoded));
  assert(encode(observation, bytes, size - 1) == 0);
  const size_t badFields[] = {0,4,5,6,7,20,21};
  for (size_t index : badFields) {
    std::memcpy(bytes, golden, size);
    bytes[index] = 255;
    assert(!decode(bytes, size, decoded));
    assert(decoded.type == 0 && decoded.id.session == 0);
  }
  for (unsigned status = 1; status <= 9; ++status) {
    Frame ack;
    ack.type = Ack; ack.status = Status(status); ack.id = observation.id;
    assert(encode(ack, bytes, sizeof(bytes)) == HeaderSize);
    assert(decode(bytes, HeaderSize, decoded) && decoded.status == ack.status);
    assert(persisted(ack.status) == (status == 2 || status == 3));
    ack.length = 1;
    assert(!encode(ack, bytes, sizeof(bytes)));
  }
  observation.length = MaxPayload;
  assert(encode(observation, bytes, sizeof(bytes)) == MaxFrame);
  assert(decode(bytes, MaxFrame, decoded));
  observation.length = MaxPayload + 1;
  assert(!encode(observation, bytes, sizeof(bytes)));
  observation.length = 1; observation.id.sequence = 0;
  assert(!encode(observation, bytes, sizeof(bytes)));
  observation.id.sequence = 1; observation.id.session = 0;
  assert(!encode(observation, bytes, sizeof(bytes)));
  assert(!sameRecord({1,1}, {2,1}));
  assert(!sameRecord({1,1}, {1,2}));
}
