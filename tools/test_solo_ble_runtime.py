"""Exercise the actual Solo callback and worker with a bounded host queue."""
import argparse
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--compiler', default='g++')
parser.add_argument('--compiler-arg', action='append', default=[])
parser.add_argument('--out', type=Path, required=True)
args = parser.parse_args()
source = (root/'src/WiFiOps.cpp').read_text()
worker = source[source.index('struct SoloBleObservation'):source.index('class scanCallbacks')]
worker = worker.replace('String(observation.rssi)', 'std::to_string(observation.rssi)')
worker = worker.replace('String(wifi_ops.mac_history_cursor)', 'std::to_string(wifi_ops.mac_history_cursor)')
start = source.index('uint8_t macBytes[6];', source.index('class scanCallbacks'))
callback = source[start:source.index('\n  }\n};', start)]
callback = callback.replace('String(advertisedDevice->getRSSI())', 'std::to_string(advertisedDevice->getRSSI())')
callback = callback.replace('(String)wifi_ops.mac_history_cursor', 'std::to_string(wifi_ops.mac_history_cursor)')
main = source[source.index('void WiFiOps::main'):].split('serviceRoleRequest();', 1)[0]
assert 'serviceSoloBle(' in main
transition = source[source.index('bool WiFiOps::transitionRole'):source.index('void WiFiOps::derive_key_16')]
assert transition.index('!deinitBLE()') < transition.index('serviceSoloBle(SoloBleDepth)') < transition.index('!buffer.flushPending()')
harness = r'''
#include "BenchDiagnostics.h"
#include "QueueHighWater.h"
#include <cassert>
#include <deque>
#include <string>
using String = std::string;
using QueueHandle_t = int*;
enum { SOLO_MODE=1, NODE_MODE=2, GUD_MSG=1, pdTRUE=1 };
enum { BLE_ADDR_PUBLIC=0, BLE_ADDR_RANDOM=1, BLE_ADDR_PUBLIC_ID=2, BLE_ADDR_RANDOM_ID=3 };
struct ble_addr_t { unsigned char val[6]; unsigned char type; };
struct NimBLEAddress {
  ble_addr_t value;
  const ble_addr_t* getBase() const { return &value; }
  uint8_t getType() const { return value.type; }
  std::string toString() const {
    assert(value.val[5]==2);
    return "02:00:00:00:00:11";
  }
  explicit NimBLEAddress(ble_addr_t address) : value(address) {}
};
struct Device {
  NimBLEAddress address{ble_addr_t{{17,0,0,0,0,2},1}};
  const NimBLEAddress& getAddress() const { return address; }
  int getRSSI() const { return -42; }
};
static uint32_t counts[Bench::Count]{};
void Bench::add(Counter c, uint32_t n) { counts[c]+=n; }
void Bench::observeHighWater(Counter c, uint32_t n){ if(n>counts[c])counts[c]=n; }
struct Gps {
  bool fix=true;
  bool getGpsModuleStatus(){return true;} bool getFixStatus(){return fix;}
  String getDatetime(){return "time";} String getLat(){return "lat";} String getLon(){return "lon";}
  String getAltitudeCsv(){return "alt";} String getAccuracy(){return "acc";}
} gps;
struct { bool supported=true; } sd_obj;
struct { bool stringToMac(const char*,uint8_t* m){m[0]=2;return true;} } utils;
struct WiFiOps {
  String transmitted;
  bool seenNodeObservation(const uint8_t*,bool ble){assert(ble);return false;}
  void sendNodeObservation(const uint8_t*,const String& line){transmitted=line;}
  bool geo=false,seen=false;
  int run_mode=SOLO_MODE,mac_history_cursor=0, current=0,total=0;
  bool checkGeofences(){return geo;} bool seen_mac(const uint8_t* m,bool ble){assert(ble && m[0]==2);return seen;}
  int getCurrentBLECount(){return current;} void setCurrentBLECount(int n){current=n;}
  int getTotalBLECount(){return total;} void setTotalBLECount(int n){total=n;}
  void save_mac(uint8_t*,bool ble){assert(ble);seen=true;}
} wifi_ops;
struct { bool accepts=true;int calls=0;String last;
  bool append(String s){++calls;last=s;return accepts;} } buffer;
struct Logger { static void log(int,const String&){} };
struct SoloBleObservation;
unsigned uxQueueMessagesWaiting(QueueHandle_t);
int xQueueReceive(QueueHandle_t,SoloBleObservation*,unsigned);
'''
queue = r'''
static std::deque<SoloBleObservation> fifo;
unsigned uxQueueMessagesWaiting(QueueHandle_t){return unsigned(fifo.size());}
int xQueueSend(QueueHandle_t,const SoloBleObservation* item,unsigned wait){
  assert(!wait);
  if(fifo.size()==SoloBleDepth)return 0;
  fifo.push_back(*item);return pdTRUE;
}
int xQueueReceive(QueueHandle_t,SoloBleObservation* item,unsigned wait){
  assert(!wait);
  if(fifo.empty())return 0;
  *item=fifo.front();fifo.pop_front();return pdTRUE;
}
'''
tests = r'''
int main(){
  Device d;
  int storage;
  soloBleQueue=&storage;
  for(unsigned i=0;i<SoloBleDepth+1;++i) offer(&d);
  assert(buffer.calls==0 && !wifi_ops.seen);
  assert(counts[Bench::SoloBleQueueFull]==1 && counts[Bench::SoloBleQueueHighUpper]==SoloBleDepth);
  gps.fix=false; serviceSoloBle(1);
  gps.fix=true; wifi_ops.geo=true; serviceSoloBle(1);
  wifi_ops.geo=false; sd_obj.supported=false; serviceSoloBle(1);
  assert(buffer.calls==0 && counts[Bench::SoloBleIneligible]==3 && fifo.size()==SoloBleDepth-3);
  sd_obj.supported=true; buffer.accepts=false;serviceSoloBle(1);
  assert(!wifi_ops.seen && counts[Bench::SoloBleAppendFailed]==1);
  buffer.accepts=true;serviceSoloBle(SoloBleDepth);
  assert(wifi_ops.seen && buffer.calls==2 && fifo.empty());
  assert(buffer.last=="02:00:00:00:00:11,,[BLE][ADDR=RANDOM],time,0,0,-42,lat,lon,alt,acc,,0,BLE\n");
  assert(counts[Bench::SoloBleAppended]==1 && counts[Bench::SoloBleDuplicate]==SoloBleDepth-5);
  assert(counts[Bench::SoloBleOffered]==counts[Bench::SoloBleQueueFull]+counts[Bench::SoloBleIneligible]+
    counts[Bench::SoloBleAppendFailed]+counts[Bench::SoloBleAppended]+counts[Bench::SoloBleDuplicate]);
  const unsigned char types[] = {0,1,2,3,255};
  const char* markers[] = {"[BLE][ADDR=PUBLIC]", "[BLE][ADDR=RANDOM]", "[BLE][ADDR=PUBLIC_ID]",
                           "[BLE][ADDR=RANDOM_ID]", "[BLE]"};
  for (unsigned i=0;i<5;++i) {
    d.address.value.type=types[i];
    const String prefix=String("02:00:00:00:00:11,,")+markers[i]+",";
    wifi_ops.run_mode=SOLO_MODE;wifi_ops.seen=false;
    offer(&d);serviceSoloBle(1);
    assert(buffer.last==prefix+"time,0,0,-42,lat,lon,alt,acc,,0,BLE\n");
    wifi_ops.run_mode=NODE_MODE;
    offer(&d);
    assert(wifi_ops.transmitted==prefix+"0,-42,B");
  }
}
'''
out = args.out.resolve()
out.mkdir(parents=True, exist_ok=True)
cpp, exe = out/'solo_ble.cpp', out/'solo_ble.exe'
cpp.write_text(harness+worker+queue+'void offer(Device* advertisedDevice){'+callback+'}\n'+tests)
subprocess.run([args.compiler,*args.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror','-I',str(root/'src'),str(cpp),'-o',str(exe)],check=True)
subprocess.run([str(exe)],check=True)
print('PASS Solo BLE callback handoff, queue saturation, eligibility, retry, dedupe and exact CSV')
