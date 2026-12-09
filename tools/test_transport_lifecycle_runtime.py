"""Execute the actual ESP-NOW teardown helper, including pre-init and partial init."""
import argparse
from pathlib import Path
import subprocess
p=argparse.ArgumentParser();p.add_argument('--compiler',default='g++');p.add_argument('--compiler-arg',action='append',default=[]);p.add_argument('--out',type=Path,required=True);a=p.parse_args()
s=(Path(__file__).resolve().parents[1]/'src/WiFiOps.cpp').read_text();body=s[s.index('bool WiFiOps::stopCollectionTransport()'):s.index('bool WiFiOps::resumeCollectionRadio()')]
fixture=r'''
#include <atomic>
#include <cassert>
#include <cstdint>
using esp_err_t=int;enum {ESP_OK=0,ESP_ERR_ESPNOW_NOT_INIT=1,WARN_MSG=1};
bool espNowInitialized=false,collectionTransportReady=false,coreTxNeedsRecovery=false,coreTxTemporary=false;
std::atomic<bool> coreTxAwaiting{false};std::atomic<uint8_t> coreTxCompletion{0},nodeTxPending{0};
unsigned deinitCalls=0;int deinitResult=ESP_OK;
int esp_now_deinit(){++deinitCalls;assert(espNowInitialized && "SDK teardown called before init");return deinitResult;}
uint32_t millis(){return 0;}
struct Logger{static void log(int,const char*){}};
struct Tx {unsigned stopped=0,rejected=0,completed=0;void reject(uint32_t){++rejected;}void complete(bool,uint32_t){++completed;}void transportStopped(uint32_t){++stopped;}} coreTx;
struct WiFiOps {bool dock_scan_pending=false;bool stopCollectionTransport();};
void reset(){espNowInitialized=collectionTransportReady=coreTxNeedsRecovery=coreTxTemporary=false;coreTxAwaiting=false;coreTxCompletion=0;nodeTxPending=0;deinitCalls=0;deinitResult=ESP_OK;coreTx={};}
'''
tests=r'''
int main(){
 WiFiOps w;
 reset();assert(w.stopCollectionTransport());assert(deinitCalls==0&&!espNowInitialized);assert(w.stopCollectionTransport());assert(deinitCalls==0);
 reset();espNowInitialized=collectionTransportReady=true;coreTxAwaiting=true;coreTxCompletion=1;nodeTxPending=1;assert(w.stopCollectionTransport());assert(deinitCalls==1&&!espNowInitialized&&!collectionTransportReady&&!coreTxAwaiting&&nodeTxPending==0&&coreTx.completed==1);assert(w.stopCollectionTransport());assert(deinitCalls==1);
 reset();espNowInitialized=true;assert(!collectionTransportReady);assert(w.stopCollectionTransport());assert(deinitCalls==1&&!espNowInitialized);
 reset();espNowInitialized=collectionTransportReady=true;deinitResult=99;assert(!w.stopCollectionTransport());assert(espNowInitialized&&collectionTransportReady&&coreTx.stopped==0);deinitResult=ESP_OK;assert(w.stopCollectionTransport());assert(deinitCalls==2&&!espNowInitialized);
 reset();espNowInitialized=true;deinitResult=ESP_ERR_ESPNOW_NOT_INIT;assert(w.stopCollectionTransport());assert(!espNowInitialized);
 reset();espNowInitialized=true;coreTxCompletion=3;assert(w.stopCollectionTransport());assert(coreTx.rejected==1);
}
'''
a.out.mkdir(parents=True,exist_ok=True);cpp=a.out/'transport_lifecycle.cpp';exe=a.out/'transport_lifecycle.exe';cpp.write_text(fixture+body+tests)
subprocess.run([a.compiler,*a.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
subprocess.run([str(exe.resolve())],check=True)
print('PASS actual transport teardown: pre-init, repeated stop, partial init, SDK failure/retry, completion retention')
