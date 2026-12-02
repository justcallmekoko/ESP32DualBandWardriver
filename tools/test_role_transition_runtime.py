"""Execute real role transaction body with injected queue/radio/storage failures."""
import argparse
from pathlib import Path
import subprocess
ROOT=Path(__file__).resolve().parents[1]


def main():
    p=argparse.ArgumentParser()
    p.add_argument('--compiler',default='g++')
    p.add_argument('--compiler-arg',action='append',default=[])
    p.add_argument('--out',type=Path,required=True)
    args=p.parse_args()
    source=(ROOT/'src/WiFiOps.cpp').read_text()
    policy=source[source.index('bool WiFiOps::roleUsesBle('):source.index('bool WiFiOps::finishStartup(')]
    body=source[source.index('bool WiFiOps::transitionRole('):source.index('void WiFiOps::derive_key_16(')]
    assert 'settings.' not in body and 'saveSetting' not in body, 'Role transaction must remain RAM-only'
    harness=r'''
#include <cassert>
#include <cstdint>
#include "CoreChannelPopularity.h"
static CoreChannelPopularity corePopularity;
static const uint8_t scan_channels[] = {1, 6, 11};
static constexpr size_t NUM_SCAN_CHANNELS = sizeof(scan_channels);
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
enum {SOLO_MODE=1, CORE_MODE=3, NODE_MODE=2, DOCK_STATE_NONE=0, WIFI_STA=1,
      WIFI_SCAN_RUNNING=-1, ESP_OK=0, WARN_MSG=1, ESPNOW_CHANNEL=6};
#define WIFI_STANDBY 0
using wifi_second_chan_t=int;
static constexpr int WIFI_SECOND_CHAN_NONE=0;
static int deliveryMux=0, rxDepth=0, ackDepth=0;
static int* g_cluster_rx_queue=&rxDepth;
static int* g_record_ack_queue=&ackDepth;
unsigned uxQueueMessagesWaiting(int* p) {return unsigned(*p);}
static bool collectionTransportReady=true, g_force_display_redraw=false;
static bool stopScanOk=true, drainBlocked=false;
static constexpr unsigned CLUSTER_RX_DEPTH=64;
static constexpr unsigned SoloBleDepth=32;
static void serviceSoloBle(unsigned limit){assert(limit==SoloBleDepth);}
static unsigned drained=0;
static int actualChannel=6;
struct WifiStub { int mode=WIFI_STA, scan=0;
  int getMode(){return mode;} int scanComplete(){return scan;} void scanDelete(){scan=0;}
} WiFi;
int esp_wifi_get_channel(uint8_t* c,int*){*c=actualChannel;return ESP_OK;}
int esp_wifi_scan_stop(){if(stopScanOk)WiFi.scan=0;return stopScanOk?ESP_OK:1;}
uint32_t millis(){return 100;}
struct Logger {static void log(int,const char*){}};
struct SerialStub {template<class... T>void printf(const char*,T...){}} Serial;
struct DeliveryStub {unsigned depth=0; unsigned size(){return depth;}} nodeDelivery;
struct BufferStub {bool ok=true;unsigned flushes=0;bool flushPending(){++flushes;return ok;}} buffer;
struct HistoryStub {unsigned clears=0;void clear(){++clears;}} observationHistory;
static const char* LOG_FILE_NAME="log";
static int scanObject;
namespace Bench { int mode=0; int nodeMode(){return mode;} }
struct WiFiOps {
  explicit WiFiOps(int role=CORE_MODE): ble_initialized(role!=CORE_MODE), run_mode(role), pBLEScan(ble_initialized ? &scanObject : nullptr) {}
  bool serving=false, ble_initialized, roleTransitionFailed=false;
  int dock_state=0, run_mode;
  uint8_t current_scan_mode=1;
  int* pBLEScan;
  bool collectionLogStarted=true;
  bool roleUsesBle(int) const;
  bool initialLogPending=false;uint32_t lastInitialLogAttempt=0;
  unsigned starts=0, stops=0, logs=0;
  int failStartRole=-1, failBleRole=-1;
  bool stopBleOk=true, stopRadioOk=true, logOk=true;
  bool deinitBLE(){if(!stopBleOk)return false;ble_initialized=false;pBLEScan=nullptr;return true;}
  bool initBLE(){if(run_mode==failBleRole)return false;ble_initialized=true;pBLEScan=&scanObject;return true;}
  bool stopCollectionTransport(){++stops;if(!stopRadioOk)return false;collectionTransportReady=false;return true;}
  bool resumeCollectionRadio(){++starts;if(run_mode==failStartRole)return false;collectionTransportReady=run_mode!=SOLO_MODE;actualChannel=6;return true;}
  void serviceCoreDelivery(){} void clearMacHistory(){observationHistory.clear();} void resetSoloYieldScan(){}
  void drainClusterReceives(){if(!drainBlocked && rxDepth){--rxDepth;++drained;}}
  void serviceNodeDelivery(bool transmit){assert(!transmit);}
  bool startLog(const char*){assert(!collectionTransportReady);++logs;if(logOk)collectionLogStarted=true;return logOk;}
  bool transitionRole(int);
};
void reset(){Bench::mode=0;collectionTransportReady=true;rxDepth=ackDepth=0;nodeDelivery.depth=0;buffer={};observationHistory={};WiFi={};actualChannel=6;stopScanOk=true;drainBlocked=false;drained=0;}
'''
    tests=r'''
int main(){
  {reset();WiFiOps w;assert(!w.transitionRole(9)&&w.starts==0);w.serving=true;assert(!w.transitionRole(NODE_MODE));}
  {reset();WiFiOps w;assert(w.transitionRole(CORE_MODE)&&w.starts==0&&w.stops==0);}
  {reset();WiFiOps w;assert(w.transitionRole(SOLO_MODE));assert(w.run_mode==SOLO_MODE&&!collectionTransportReady&&w.ble_initialized);assert(w.current_scan_mode==1);assert(observationHistory.clears==1);assert(w.transitionRole(CORE_MODE)&&collectionTransportReady&&!w.ble_initialized);}
  {reset();WiFiOps w;assert(w.transitionRole(NODE_MODE)&&w.ble_initialized);assert(w.transitionRole(CORE_MODE)&&!w.ble_initialized);assert(w.logs==0);}
  for(int fault=0;fault<3;++fault){reset();WiFiOps w;if(fault==0)nodeDelivery.depth=1;if(fault==1){rxDepth=1;drainBlocked=true;}if(fault==2)ackDepth=1;assert(!w.transitionRole(NODE_MODE));assert(w.run_mode==CORE_MODE&&!w.roleTransitionFailed&&collectionTransportReady);assert(observationHistory.clears==0);}
  {reset();WiFiOps w(NODE_MODE);nodeDelivery.depth=1;assert(!w.transitionRole(CORE_MODE));assert(w.starts==0&&w.stops==0&&w.ble_initialized&&w.current_scan_mode==1&&nodeDelivery.depth==1);nodeDelivery.depth=0;assert(w.transitionRole(CORE_MODE));}
  {reset();WiFiOps w(NODE_MODE);w.collectionLogStarted=false;assert(w.transitionRole(CORE_MODE));assert(w.logs==1&&w.collectionLogStarted);}
  {reset();WiFiOps w(NODE_MODE);w.collectionLogStarted=false;w.logOk=false;assert(!w.transitionRole(CORE_MODE));assert(w.run_mode==NODE_MODE&&collectionTransportReady&&!w.roleTransitionFailed);}
  {reset();WiFiOps w;collectionTransportReady=false;WiFi.mode=0;w.ble_initialized=false;w.pBLEScan=nullptr;w.failStartRole=CORE_MODE;assert(!w.transitionRole(CORE_MODE));assert(w.roleTransitionFailed&&!collectionTransportReady&&w.current_scan_mode==WIFI_STANDBY&&w.starts==1);}
#ifdef C5_BENCH_MODE
  {reset();WiFiOps w;Bench::mode=1;assert(w.transitionRole(NODE_MODE));assert(!w.ble_initialized&&!w.pBLEScan);const auto stops=w.stops;assert(w.transitionRole(NODE_MODE)&&w.stops==stops);}
#endif
  {reset();WiFiOps w;rxDepth=64;assert(w.transitionRole(NODE_MODE));assert(rxDepth==0&&drained==64);}
  {reset();WiFiOps w;buffer.ok=false;assert(!w.transitionRole(NODE_MODE));assert(w.run_mode==CORE_MODE&&!w.roleTransitionFailed&&buffer.flushes==1);}
  {reset();WiFiOps w;w.stopBleOk=false;assert(!w.transitionRole(NODE_MODE)&&w.stops==0&&w.current_scan_mode==1);}
  {reset();WiFiOps w;WiFi.scan=WIFI_SCAN_RUNNING;stopScanOk=false;assert(!w.transitionRole(NODE_MODE)&&w.run_mode==CORE_MODE);}
  {reset();WiFiOps w;w.failStartRole=NODE_MODE;assert(!w.transitionRole(NODE_MODE));assert(w.run_mode==CORE_MODE&&collectionTransportReady&&!w.roleTransitionFailed);}
  {reset();WiFiOps w;w.failBleRole=NODE_MODE;assert(!w.transitionRole(NODE_MODE));assert(w.run_mode==CORE_MODE&&!w.ble_initialized&&!w.roleTransitionFailed);}
  {reset();WiFiOps w;buffer.ok=false;w.failStartRole=CORE_MODE;assert(!w.transitionRole(NODE_MODE));assert(w.roleTransitionFailed&&w.current_scan_mode==WIFI_STANDBY);}
  {reset();WiFiOps w;corePopularity.reset(scan_channels,NUM_SCAN_CHANNELS);
   corePopularity.observe(6,false);assert(w.transitionRole(CORE_MODE));
   assert(corePopularity.hits(1)==1);assert(w.transitionRole(NODE_MODE));
   assert(w.transitionRole(CORE_MODE));assert(corePopularity.hits(1)==0);}
  {reset();WiFiOps w;actualChannel=11;assert(w.transitionRole(CORE_MODE)&&actualChannel==6&&w.starts==1);}
}
'''
    out=args.out.resolve();out.mkdir(parents=True,exist_ok=True)
    cpp=out/'role_transition_runtime.cpp';exe=out/'role_transition_runtime.exe'
    cpp.write_text(harness+policy+body+tests)
    for flags in ([], ['-DC5_BENCH_MODE']):
        subprocess.run([args.compiler,*args.compiler_arg,*flags,'-std=c++17','-Wall','-Wextra','-Werror','-I',str(ROOT/'src'),str(cpp),'-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
    print('PASS role validation, idempotence, queue preservation, flush rejection and rollback tests')


if __name__=='__main__':main()
