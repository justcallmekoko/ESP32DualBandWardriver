"""Run actual inventory service with a large directory and a bounded mock SD step."""
import argparse
from pathlib import Path
import subprocess
p=argparse.ArgumentParser()
p.add_argument('--compiler',default='g++')
p.add_argument('--compiler-arg',action='append',default=[])
p.add_argument('--out',type=Path,required=True)
a=p.parse_args()
s=(Path(__file__).resolve().parents[1]/'src/BenchDiagnostics.cpp').read_text()
start=s.index('static File firmwareRoot;')
end=s.index('static bool fixtureReadback',start)
body=s[start:end]
harness=r'''#include <cassert>
#include <cstdint>
#include <string>
#include <cstdio>
static uint32_t now=0;
uint32_t millis(){return now;}
struct String:std::string {
 using std::string::string;
 bool endsWith(const char* s) const {std::string x(s);return size()>=x.size() && compare(size()-x.size(),x.size(),x)==0;}
};
static unsigned cursor=0,calls=0,closed=0,printedFiles=0;
struct File {
 int kind=0;
 operator bool() const {return kind!=0;}
 File openNextFile(){++calls;now+=75;if(cursor==240)return {};return {int(++cursor)+1};}
 bool isDirectory() const {return kind==1 || kind%10==0;}
 String name() const {return kind%2==0?"image.bin":"log.txt";}
 unsigned size() const {return 123;}
 void close(){if(kind){++closed;kind=0;}}
};
struct Console {
 template<class... A> void printf(const char* fmt,A... args){
   char b[200];std::snprintf(b,sizeof b,fmt,args...);
   if(std::string(b).find("BENCH firmware files=")==0)++printedFiles;
 }
} Serial;
'''
test=r'''
int main(){
 serviceFirmwareInventory();assert(calls==0);
 firmwareRoot={1};firmwareStarted=millis();
 for(unsigned i=0;i<240;++i){
  unsigned before=calls;serviceFirmwareInventory();
  assert(calls==before+1);assert(firmwareRoot);assert(printedFiles==0);
 }
 serviceFirmwareInventory();assert(!firmwareRoot);
 assert(calls==241 && closed==241 && firmwareBins==96);
 assert(firmwareMaxStep==75 && printedFiles==1);
 serviceFirmwareInventory();assert(calls==241 && printedFiles==1);
}
'''
a.out.mkdir(parents=True,exist_ok=True)
cpp=a.out/'inventory.cpp';exe=a.out/'inventory.exe'
cpp.write_text(harness+body+test)
subprocess.run([a.compiler,*a.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
subprocess.run([str(exe.resolve())],check=True)
print('PASS: 240 entries, one SD step per service, exact bin count, closed handles, idle completion')

