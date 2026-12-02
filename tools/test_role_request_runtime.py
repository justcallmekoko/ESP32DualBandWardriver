"""Execute production queued-role methods with controlled transport/settings failures."""
import argparse
from pathlib import Path
import subprocess
p=argparse.ArgumentParser()
p.add_argument('--compiler',default='g++');p.add_argument('--compiler-arg',action='append',default=[])
p.add_argument('--out',type=Path,required=True);a=p.parse_args()
root=Path(__file__).resolve().parents[1]
s=(root/'src/WiFiOps.cpp').read_text();methods=s[s.index('bool WiFiOps::requestRole('):s.index('bool WiFiOps::transitionRole(')]
h=(root/'src/WiFiOps.h').read_text();fields=h[h.index('    enum class RoleRequestState'):h.index('    void serviceRoleRequest();')]
fixture=r'''#include <cassert>
#include <cstdint>
#include <cstring>
static uint32_t clockMs=0;
uint32_t millis(){return clockMs;}
enum {SOLO_MODE=1,NODE_MODE=2,CORE_MODE=3,WIFI_STANDBY=0,DOCK_STATE_NONE=0};
static bool g_force_display_redraw=false;
struct Console {void println(const char*){}} Serial;
struct Settings {bool ok=true;unsigned calls=0;int saved=0;bool saveRole(int m){++calls;saved=m;return ok;}} settings;
struct WiFiOps {
 bool serving=false,roleTransitionFailed=false;int dock_state=0,run_mode=NODE_MODE;
 uint8_t current_scan_mode=1;unsigned calls=0;bool busy=false;int failRole=0;
'''+fields+r'''
 bool requestRole(int,bool=true);const char* roleRequestStatus() const;void serviceRoleRequest();
 bool transitionRole(int m){++calls;if(busy||m==failRole)return false;run_mode=m;roleTransitionFailed=false;return true;}
};
void reset(){clockMs=0;settings={};g_force_display_redraw=false;}
'''
tests=r'''
int main(){
 {reset();WiFiOps w;assert(!w.requestRole(42));assert(!std::strcmp(w.roleRequestStatus(),"idle"));assert(w.requestRole(CORE_MODE));assert(!w.requestRole(SOLO_MODE));assert(w.calls==0&&settings.calls==0);w.serviceRoleRequest();assert(w.run_mode==CORE_MODE);assert(!std::strcmp(w.roleRequestStatus(),"applied"));
#ifdef C5_BENCH_MODE
 assert(settings.calls==0);
#else
 assert(settings.calls==1&&settings.saved==CORE_MODE);
#endif
 }
 {reset();WiFiOps w;w.serving=true;assert(w.requestRole(CORE_MODE,false));clockMs=9000;w.serviceRoleRequest();assert(w.calls==0);w.serving=false;w.dock_state=1;w.serviceRoleRequest();assert(w.calls==0);w.dock_state=0;w.serviceRoleRequest();assert(w.run_mode==CORE_MODE&&settings.calls==0);}
 {reset();WiFiOps w;w.busy=true;assert(w.requestRole(CORE_MODE));w.serviceRoleRequest();clockMs=99;w.serviceRoleRequest();assert(w.calls==1);clockMs=100;w.serviceRoleRequest();assert(w.calls==2);clockMs=5000;w.serviceRoleRequest();assert(!std::strcmp(w.roleRequestStatus(),"failed"));assert(w.run_mode==NODE_MODE&&w.current_scan_mode==1&&settings.calls==0);assert(w.requestRole(SOLO_MODE));}
 {reset();clockMs=0xfffffff0U;WiFiOps w;w.busy=true;assert(w.requestRole(CORE_MODE));w.serviceRoleRequest();clockMs+=100;w.busy=false;w.serviceRoleRequest();assert(!std::strcmp(w.roleRequestStatus(),"applied"));}
#ifndef C5_BENCH_MODE
 {reset();WiFiOps w;settings.ok=false;assert(w.requestRole(CORE_MODE));w.serviceRoleRequest();assert(w.run_mode==CORE_MODE&&settings.calls==1);assert(!std::strcmp(w.roleRequestStatus(),"pending"));w.current_scan_mode=0;w.serviceRoleRequest();assert(w.run_mode==NODE_MODE&&w.current_scan_mode==1);assert(!std::strcmp(w.roleRequestStatus(),"failed"));assert(settings.calls==1);}
 {reset();WiFiOps w;settings.ok=false;assert(w.requestRole(CORE_MODE));w.serviceRoleRequest();w.failRole=NODE_MODE;w.serviceRoleRequest();clockMs=5000;w.serviceRoleRequest();assert(w.roleTransitionFailed&&w.current_scan_mode==WIFI_STANDBY);assert(!std::strcmp(w.roleRequestStatus(),"failed"));assert(settings.calls==1);}
#endif
}
'''
a.out.mkdir(parents=True,exist_ok=True);cpp=a.out/'role_request.cpp';cpp.write_text(fixture+methods+tests)
for bench in [False,True]:
 exe=a.out/('request-bench.exe' if bench else 'request-normal.exe')
 subprocess.run([a.compiler,*a.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror',*(['-DC5_BENCH_MODE'] if bench else []),str(cpp),'-o',str(exe)],check=True)
 subprocess.run([str(exe.resolve())],check=True)
print('PASS queued role: validation, admin defer, retry timing/wrap, success, persistence rollback/failure, bench RAM-only')
