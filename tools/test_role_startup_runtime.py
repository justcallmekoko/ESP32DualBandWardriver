"""Execute the real startup gate with controlled SD and radio readiness."""
import argparse
from pathlib import Path
import subprocess

p = argparse.ArgumentParser()
p.add_argument('--compiler', default='g++')
p.add_argument('--compiler-arg', action='append', default=[])
p.add_argument('--out', type=Path, required=True)
a = p.parse_args()
root = Path(__file__).resolve().parents[1]
source = (root/'src/WiFiOps.cpp').read_text()
method = source[source.index('bool WiFiOps::finishStartup()'):source.index('bool WiFiOps::requestRole(')]
fixture = r'''
#include <cassert>
#include <cstdint>
enum {SOLO_MODE=1,NODE_MODE=2,CORE_MODE=3,WIFI_STA=1};
static uint32_t clockMs=0;
static unsigned delays=0;
uint32_t millis(){return clockMs;}
int random(int,int){return 100;}
void delay(int){++delays;}
const char* LOG_FILE_NAME="test";
struct Radio {int mode=0;int getMode(){return mode;}} WiFi;
struct WiFiOps {
 enum class RoleRequestState {Idle,Pending,Applied,Failed};
 RoleRequestState roleRequestState=RoleRequestState::Idle;
 bool startupComplete=false,startupStaggered=false,collectionLogStarted=false;
 bool initialLogPending=false,roleTransitionFailed=false,collectionTransportReady=false;
 bool ble_initialized=false,pBLEScan=false,logOk=true,radioOk=true,bleNeeded=true;
 uint32_t lastInitialLogAttempt=0;
 int run_mode=CORE_MODE,roleRequestTarget=CORE_MODE;
 unsigned logs=0,requests=0,services=0;bool persisted=false;
 bool roleUsesBle(int)const{return bleNeeded;}
 bool startLog(const char*){assert(!collectionTransportReady);++logs;collectionLogStarted=logOk;return logOk;}
 bool requestRole(int target,bool persist){++requests;persisted=persist;roleRequestTarget=target;roleRequestState=RoleRequestState::Pending;return true;}
 void serviceRoleRequest(){++services;if(!radioOk)return;run_mode=roleRequestTarget;WiFi.mode=WIFI_STA;collectionTransportReady=run_mode!=SOLO_MODE;ble_initialized=pBLEScan=bleNeeded;roleRequestState=RoleRequestState::Applied;}
 bool finishStartup();
};
void reset(){clockMs=0;delays=0;WiFi={};}
'''
tests = r'''
int main(){
 {reset();WiFiOps w;assert(w.finishStartup());assert(w.logs==1&&w.requests==1&&!w.persisted);assert(w.finishStartup());assert(w.logs==1&&w.services==1);}
 {reset();WiFiOps w;w.logOk=false;assert(!w.finishStartup());assert(w.logs==1&&w.services==0&&w.requests==0);clockMs=4999;assert(!w.finishStartup());assert(w.logs==1);clockMs=5000;w.logOk=true;assert(w.finishStartup());assert(w.logs==2);}
 {reset();clockMs=0xfffffff0U;WiFiOps w;w.logOk=false;assert(!w.finishStartup());clockMs+=4999;assert(!w.finishStartup());assert(w.logs==1);++clockMs;w.logOk=true;assert(w.finishStartup());}
 {reset();WiFiOps w;w.run_mode=NODE_MODE;w.bleNeeded=false;assert(w.finishStartup());assert(w.logs==0&&delays==1&&!w.ble_initialized&&!w.persisted);assert(w.finishStartup());assert(delays==1);}
 {reset();WiFiOps w;w.roleRequestState=WiFiOps::RoleRequestState::Pending;w.roleRequestTarget=NODE_MODE;assert(w.finishStartup());assert(w.run_mode==NODE_MODE&&w.requests==0&&w.logs==0);}
 {reset();WiFiOps w;w.run_mode=NODE_MODE;w.roleRequestState=WiFiOps::RoleRequestState::Pending;w.roleRequestTarget=CORE_MODE;assert(w.finishStartup());assert(w.logs==1&&delays==0&&w.run_mode==CORE_MODE);}
 {reset();WiFiOps w;w.radioOk=false;assert(!w.finishStartup());assert(!w.startupComplete&&w.logs==1);assert(!w.finishStartup());assert(w.logs==1&&w.requests==1);w.radioOk=true;assert(w.finishStartup());}
 {reset();WiFiOps w;w.run_mode=SOLO_MODE;assert(w.finishStartup());assert(!w.collectionTransportReady&&w.ble_initialized);}
 {reset();WiFiOps w;w.run_mode=42;assert(!w.finishStartup());assert(w.logs==0&&w.requests==0);}
}
'''
a.out.mkdir(parents=True, exist_ok=True)
cpp = a.out/'role_startup.cpp'
cpp.write_text(fixture+method+tests)
exe = a.out/'role_startup.exe'
subprocess.run([a.compiler,*a.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
subprocess.run([str(exe.resolve())],check=True)
print('PASS startup gate: SD retry/wrap, no early receiver, queued target, boot RAM-only, BLE-disabled Node, readiness')
