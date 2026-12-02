#include "../src/BenchFixture.h"
#include "../src/DeliveryObservation.h"
#include "../src/DeliveryQueue.h"
#include <cassert>
#include <cstring>

int main() {
  assert(BenchFixture::logPath("/wardrive_117.log"));
  assert(BenchFixture::logPath("/wigle-20261124_3.log"));
  assert(BenchFixture::logPath("/wigle-2026-11-24T075500+0000_3.log"));
  assert(!BenchFixture::logPath("/.log") && !BenchFixture::logPath("/../settings.log"));
  assert(!BenchFixture::logPath("/folder/test.log") && !BenchFixture::logPath("/wardrive_117.bin"));
  Delivery::Frame f; f.id={1,1};
  assert(BenchFixture::format(0x12345678,0,f));
  assert(Delivery::validObservation(f.payload,f.length));
  assert(!std::strcmp(reinterpret_cast<char*>(f.payload),"02:12:34:56:78:00,C5TEST-12345678-00,[OPEN],6,-42,W"));
  uint8_t wire[Delivery::MaxFrame];
  const size_t size=Delivery::encode(f,wire,sizeof(wire));
  Delivery::Frame decoded; assert(size && Delivery::decode(wire,size,decoded));
  assert(decoded.length==f.length && !std::memcmp(decoded.payload,f.payload,f.length));
  assert(BenchFixture::format(0xffffffff,31,f));
  assert(Delivery::validObservation(f.payload,f.length));
  assert(!BenchFixture::format(1,BenchFixture::SaturationOffers,f) && !BenchFixture::format(0,0,f));
  BenchFixture::Rows rows;
  for (const char ch : "ordinary,row\n") if (ch) assert(!rows.feed(ch));
  const char sample[]="02:12:34:56:78:00,C5TEST-12345678-00,[OPEN],2026-11-23 22:00:00,6,2437,-42,1,2,3,4,,0,WIFI";
  for (const char ch : sample) if (ch) assert(!rows.feed(ch));
  assert(!rows.feed('\r'));
  const char* result=rows.feed('\n'); assert(result && !std::strcmp(result,sample));
  for (const char ch : ",C5TEST-overlong") if (ch) rows.feed(ch);
  for (unsigned i=0;i<600;++i) rows.feed('x');
  assert(!rows.feed('\n'));
  for (const char ch : sample) if (ch) rows.feed(ch);
  assert(rows.feed('\n')); // Reader recovers after overflow.
  Delivery::RetryQueue<16> queue;
  for (unsigned index=0;index<BenchFixture::SaturationOffers;++index) {
    Delivery::Frame item; item.id={42,index+1};
    assert(BenchFixture::format(123,index,item));
    assert(queue.enqueue(item,100)==(index<16 ? Delivery::Admission::Accepted : Delivery::Admission::Full));
  }
  assert(queue.size()==16 && queue.counts.admitted==16 && queue.counts.full==BenchFixture::SaturationOffers-16);
  BenchFixture::AckDrop drop;
  uint8_t source[6]={1,2,3,4,5,6}, other[6]={1,2,3,4,5,7};
  Delivery::Frame target; target.id={42,1}; assert(BenchFixture::format(123,0,target));
  drop.arm(100); drop.observe(target,source,101);
  assert(!drop.consume(target.id,source,Delivery::Status::Received,102));
  assert(!drop.consume({42,2},source,Delivery::Status::Persisted,102));
  assert(!drop.consume(target.id,other,Delivery::Status::Persisted,102));
  assert(drop.consume(target.id,source,Delivery::Status::Persisted,103));
  assert(!drop.consume(target.id,source,Delivery::Status::DuplicatePersisted,104));
  drop.arm(UINT32_MAX-9); drop.observe(target,source,0);
  assert(!drop.consume(target.id,source,Delivery::Status::Persisted,59990));
  drop.arm(100); target.payload[18]='X'; drop.observe(target,source,101);
  assert(!drop.consume(target.id,source,Delivery::Status::Persisted,102));
}
