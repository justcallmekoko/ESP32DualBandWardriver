"""Run web mode validation and enforce response-before-transition caller boundaries."""
import argparse
from pathlib import Path
import subprocess
p=argparse.ArgumentParser();p.add_argument('--compiler',default='g++');p.add_argument('--compiler-arg',action='append',default=[]);p.add_argument('--out',type=Path,required=True);a=p.parse_args()
root=Path(__file__).resolve().parents[1];s=(root/'src/WiFiOps.cpp').read_text()
web=s[s.index('  server.on("/save", HTTP_POST'):s.index('  server.on("/download", HTTP_GET')]
validation=web[web.index('    int requestedMode = 0;'):web.index('    bool anyChange = false;')]
assert web.index('Invalid device mode.')<web.index('settings.saveSetting')
assert 'run_mode =' not in web and 'saveSetting<bool>("m"' not in s
assert web.index('server.send(modeQueued ? 202 : 200')<web.index('this->shutdownAccessPoint();')<web.index('dock_state = DOCK_STATE_NONE;')
monitor=s[s.index('void WiFiOps::handleDockMonitoring('):s.index('void WiFiOps::departDock(')]
assert monitor.index('if (dock_state != DOCK_STATE_MONITORING) return;')<monitor.index('pollDockScan(currentTime, DOCK_SCAN_INTERVAL)')
code=r'''#include <cassert>
#include <string>
enum {SOLO_MODE=1,CORE_MODE=3,NODE_MODE=2};
enum class RoleRequestState {Idle,Pending};
struct String:std::string {using std::string::string;bool isEmpty()const{return empty();}};
struct Server {bool present=true;String input;int status=200;bool hasArg(const char*){return present;}String arg(const char*){return input;}void send(int code,const char*,const char*){status=code;}};
int validate(Server& server,RoleRequestState roleRequestState) {
 int accepted=-1;
 auto handler=[&](){
'''+validation+r'''
 accepted=requestedMode;
 };handler();return accepted;
}
int main(){
 for(const auto mode:{"solo","core","node"}){Server s;s.input=mode;int m=validate(s,RoleRequestState::Idle);assert(m>=1&&m<=3&&s.status==200);}
 for(const auto mode:{"unknown","CORE","4","core "}){Server s;s.input=mode;assert(validate(s,RoleRequestState::Idle)==-1&&s.status==400);}
 {Server s;s.input="core";assert(validate(s,RoleRequestState::Pending)==-1&&s.status==409);}
 {Server s;s.present=false;assert(validate(s,RoleRequestState::Idle)==0&&s.status==200);}
 {Server s;s.input="";assert(validate(s,RoleRequestState::Idle)==0&&s.status==200);}
}
'''
filename_query = s[s.index("static String filenameQuery("):s.index("void WiFiOps::serveConfigPage()")]
code = code.replace("int main(){", filename_query + """
int main(){
 assert(filenameQuery("wigle-120000+0000_0.log")=="wigle-120000%2B0000_0.log");
 assert(filenameQuery("a &%#.log")=="a%20%26%25%23.log");
""")
# Exercise the access point and dock's shared form with each running role.
render = s[s.index("    auto roleOption ="):s.index('    html += "<strong>This Device')]
binding = s[s.index('    if (cur_core_mac =='):s.index("    bool   cur_enc")]
assert "const int cur_mode = run_mode;" in s
assert 'settings.saveSetting<bool>(CORE_MAC_NAME, candidate)' in web
assert 'saveSetting<bool>(CORE_MAC_NAME, "")' not in web
form = """
void checkForm(int cur_mode, String cur_core_mac, const char* expectedMac, const char* expectedRole) {
 String html;
""" + binding + render + """
 assert(cur_core_mac==expectedMac);
 const auto checked=html.find(" checked");
 assert(checked!=String::npos && html.find(" checked",checked+1)==String::npos);
 assert(html.find(std::string("value=\\"")+expectedRole+"\\" checked>")!=String::npos);
}
"""
code = code.replace("int main(){", form + """
int main(){
 checkForm(CORE_MODE,"true","","core");
 checkForm(NODE_MODE,"D0:00:00:00:00:01","D0:00:00:00:00:01","node");
 checkForm(SOLO_MODE,"false","","solo");
""")
a.out.mkdir(parents=True,exist_ok=True);cpp=a.out/'role_web.cpp';exe=a.out/'role_web.exe';cpp.write_text(code)
subprocess.run([a.compiler,*a.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True);subprocess.run([str(exe.resolve())],check=True)
print('PASS web mode validation; pending/bad modes rejected before writes; response and dock exit precede transition')
