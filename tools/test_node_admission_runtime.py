"""Execute the real Node admission method and reconcile every return path."""
import argparse,subprocess
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('--compiler',default='g++');p.add_argument('--compiler-arg',action='append',default=[]);p.add_argument('--out',type=Path,required=True);a=p.parse_args()
root=Path(__file__).resolve().parents[1];s=(root/'src/WiFiOps.cpp').read_text()
method=s[s.index('bool WiFiOps::sendNodeObservation('):s.index('void WiFiOps::drainNodeTxFailures(')]
fixture=r'''#include <cassert>
#include <atomic>
#include <string>
#include "BenchDiagnostics.h"
#include "DeliveryQueue.h"
using uint=unsigned;
struct String:std::string {using std::string::string;bool isEmpty()const{return empty();}bool endsWith(const char* s)const{std::string end=s;return size()>=end.size()&&compare(size()-end.size(),end.size(),end)==0;}};
namespace Bench {unsigned counts[2][unsigned(NodeAdmissionEvent::Count)]={};
void nodeAdmission(bool b,NodeAdmissionEvent e){++counts[b][unsigned(e)];}}
struct Console {void println(const char*){}template<class...T>void printf(const char*,T...){}} Serial;
std::atomic<bool> nodeCollectionAllowed{true},nodeBleAllowed{true},coreDeliveryV2{true};
uint64_t nodeDeliverySession=1;uint32_t nodeDeliverySequence=0;
int deliveryMux=0,locks=0;void portENTER_CRITICAL(int*){++locks;}void portEXIT_CRITICAL(int*){--locks;}
uint32_t millis(){return 100;}
enum class ObservationKind{Wifi,Ble};
enum class HistorySource{Observation,LegacySend};
struct History {void clearLegacy(){} bool duplicate=false;bool seen(unsigned char*,ObservationKind,uint32_t){return duplicate;}void remember(unsigned char*,ObservationKind,uint32_t,uint32_t){}} observationHistory;
struct Queue {Delivery::Admission result=Delivery::Admission::Accepted;Delivery::Admission enqueue(const Delivery::Frame&,uint32_t){return result;}} nodeDelivery;
#ifdef C5_BENCH_MODE
bool nodeDeliveryPaused=false;int nodeSendTestResult=-1;unsigned nodeSendTestCalls=0;uint8_t nodeSendTestMac[6]={};
#endif
struct WiFiOps {bool use_encryption=false,nodeTxFailures=true,legacySeen=false,legacySend=true;
unsigned remembered=0,nodeTxCounter=0,mac_history_cursor=0;static constexpr unsigned mac_history_len=8;unsigned nodeTxGeneration[8]={};
bool seen_mac(unsigned char*,bool){return legacySeen;}void save_mac(unsigned char*){++remembered;}void clearMacHistory(){}
bool sendEncryptedStringToCore(const String&,unsigned){return legacySend;}bool sendBroadcastStringPlain(const String&,unsigned){return legacySend;}
bool sendNodeObservation(unsigned char*,const String&);
};
void rememberMacLocked(WiFiOps& w, unsigned char*, ObservationKind, uint32_t, uint32_t, HistorySource=HistorySource::Observation){assert(locks==1);++w.remembered;}
void reset(){nodeCollectionAllowed=true;nodeBleAllowed=true;coreDeliveryV2=true;nodeDeliverySession=1;nodeDeliverySequence=0;observationHistory={};nodeDelivery={};locks=0;memset(Bench::counts,0,sizeof(Bench::counts));
#ifdef C5_BENCH_MODE
nodeDeliveryPaused=false;nodeSendTestResult=-1;
#endif
}
void check(WiFiOps& w,const String& line,bool ble,Bench::NodeAdmissionEvent outcome,bool accepted=false){
unsigned char mac[6]={1};assert(w.sendNodeObservation(mac,line)==accepted);assert(locks==0);
assert(Bench::counts[ble][0]==1);unsigned sum=0;
for(unsigned i=1;i<unsigned(Bench::NodeAdmissionEvent::Count);++i){sum+=Bench::counts[ble][i];assert(Bench::counts[ble][i]==unsigned(i==unsigned(outcome)));}
assert(sum==1);for(auto c:Bench::counts[!ble])assert(c==0);
assert(w.remembered==unsigned(accepted));}
'''
tests=r'''int main(){using E=Bench::NodeAdmissionEvent;
for(bool ble:{false,true}){String line=ble?"record,B":"record,W";
 {reset();WiFiOps w;check(w,line,ble,E::QueueAccepted,true);}
 {reset();WiFiOps w;nodeCollectionAllowed=false;check(w,line,ble,E::CollectionBlocked);}
 if(ble){reset();WiFiOps w;nodeBleAllowed=false;check(w,line,ble,E::BleUnassigned);}
 {reset();WiFiOps w;String longLine(201,'x');longLine+=ble?",B":",W";check(w,longLine,ble,E::InvalidLength);}
 {reset();WiFiOps w;nodeDeliverySession=0;check(w,line,ble,E::NoSession);}
 {reset();WiFiOps w;nodeDeliverySequence=UINT32_MAX;check(w,line,ble,E::SequenceExhausted);}
 {reset();WiFiOps w;observationHistory.duplicate=true;check(w,line,ble,E::Duplicate);}
#ifdef C5_BENCH_MODE
 {reset();WiFiOps w;nodeDeliveryPaused=true;check(w,line,ble,E::Paused);}
#endif
 for(auto admission:{Delivery::Admission::Full,Delivery::Admission::Invalid,Delivery::Admission::Duplicate}){
 reset();WiFiOps w;nodeDelivery.result=admission;
 check(w,line,ble,admission==Delivery::Admission::Full?E::QueueFull:admission==Delivery::Admission::Invalid?E::QueueInvalid:E::QueueDuplicate);}
 {reset();WiFiOps w;coreDeliveryV2=false;w.legacySeen=true;check(w,line,ble,E::Duplicate);}
 {reset();WiFiOps w;coreDeliveryV2=false;w.nodeTxFailures=false;check(w,line,ble,E::LegacyUnavailable);}
 for(bool encrypted:{false,true}){
 {reset();WiFiOps w;coreDeliveryV2=false;w.use_encryption=encrypted;w.legacySend=false;check(w,line,ble,E::LegacyRejected);}
 {reset();WiFiOps w;coreDeliveryV2=false;w.use_encryption=encrypted;check(w,line,ble,E::LegacyAccepted,true);}}
}
{reset();WiFiOps w;check(w,"",false,E::InvalidLength);}
}'''
a.out.mkdir(parents=True,exist_ok=True);cpp=a.out/'node_admission.cpp';cpp.write_text(fixture+method+tests)
for bench in [False,True]:
 exe=a.out/('bench.exe' if bench else 'normal.exe')
 subprocess.run([a.compiler,*a.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror','-I',str(root/'src'),*(['-DC5_BENCH_MODE'] if bench else []),str(cpp),'-o',str(exe)],check=True)
 subprocess.run([str(exe.resolve())],check=True)
print('PASS actual Node admission: each Wi-Fi/BLE offer has exactly one outcome, all returns unlock, rejection preserves history; normal and bench')
