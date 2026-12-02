"""Exercise the real GPS service, fix publication and MicroNMEA against a simulated UART."""
from pathlib import Path
import argparse
import subprocess
import sys

src = Path(__file__).resolve().parents[1] / 'src'
cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument('--out', required=True, type=Path)
cli.add_argument('--micronmea', required=True, type=Path, help='MicroNMEA library with extras/test headers')
cli.add_argument('--compiler', default='g++')
cli.add_argument('--compiler-arg', action='append', default=[])
cli.add_argument('--bench', action='store_true')
args = cli.parse_args()
out = args.out.resolve()
library = args.micronmea.resolve()
out.mkdir(exist_ok=True, parents=True)
source = (src/'GpsInterface.cpp').read_text()
header = (src/'GpsInterface.h').read_text()
def method(name):
    start = source.index(name)
    return source[start:source.index('\n}', start)+2]

code = r"""
#include "MicroNMEA.h"
#include "GpsAltitude.h"
#include "GpsTimestamp.h"
#include <string>
#include <cstdio>
#include <cstdint>
#include <cstring>
struct String : std::string {
  using std::string::string;
  String(float value,int digits) { char msg[100]; std::snprintf(msg,sizeof(msg),"%.*f",digits,value); assign(msg); }
};
enum {GUD_MSG,WARN_MSG};
struct Logger { static void log(int,const char*) {} };
uint32_t now=0;
uint32_t millis() { return now; }
char buffer[100];
MicroNMEA nmea(buffer, sizeof(buffer));
struct SerialInput {
  std::string data;
  size_t pos=0;
  bool available() { return pos<data.size(); }
  char read() { return data[pos++]; }
  void feed(const char* body,bool corrupt=false) {
    int sum=0; for(const char* p=body;*p;++p) sum^=*p;
    char end[8]; std::snprintf(end,sizeof(end),"*%02X\r\n",sum^int(corrupt));
    data+="$"; data+=body; data+=end;
  }
} GPS;
struct GpsInterface {
 void main();
 bool getFixStatus();
 String dt_string_from_gps();
 """
if args.bench:
    start = header.index('    void holdBenchInput(')
    code += header[start:header.index('}', start)+1]+'\n'
code += header[header.index('    String gps_text'):header.index('    type_t type_flag')]
code += header[header.index('    void setGPSInfo('):header.index(';',header.index('    void setGPSInfo('))+1]+'\n};\n'
for name in ('String GpsInterface::dt_string_from_gps(', 'void GpsInterface::setGPSInfo(', 'bool GpsInterface::getFixStatus(', 'void GpsInterface::main('):
    code += method(name)+'\n'
code += r"""
int main() {
 GpsInterface gps;
 const char* valid="GPGGA,120000.00,0000.000,N,00000.000,E,1,08,0.9,12.345,M,46.9,M,,";
 const char* active="GPRMC,120000.00,A,0000.000,N,00000.000,E,0.0,0.0,231126,,,A";
 const char* invalid="GPRMC,120001.00,V,0000.000,N,00000.000,E,0.0,0.0,231126,,,N";
 const char* empty="GPGGA,120002.00,0000.000,N,00000.000,E,0,00,99.9,,M,,M,,";
 unsigned failures=0;
 auto check=[&](const char* name,bool expected) {
   gps.main(); bool actual=gps.getFixStatus(); failures+= actual!=expected;
   std::printf("%s parser=%u satellites=%u published=%u expected=%u %s\n",
     name,nmea.isValid(),nmea.getNumSatellites(),actual,expected,actual==expected?"PASS":"FAIL");
 };
 check("startup",false); GPS.feed(active); check("no_satellite_evidence",false);
 GPS.feed(valid); check("valid_fix",true);
 GPS.feed(invalid); check("void_RMC_with_last_GGA_8",false);
 GPS.feed(valid); check("reacquired",true);
 now+=GpsAltitude::MaxAgeMs-1; GPS.feed("GPXXX,1"); GPS.feed(active,true); check("fresh",true);
 ++now; check("silent_timeout_after_bad_or_unknown_sentences",false);
 now=UINT32_MAX-40; GPS.feed(valid); check("fix_before_wrap",true);
 now+=99; check("fresh_across_wrap",true);
 now+=GpsAltitude::MaxAgeMs-99; check("expired_across_wrap",false);
 GPS.feed(empty); check("no_fix_GGA",false);
 GPS.feed(active); check("RMC_after_zero_satellites",false);
 GPS.feed(valid); GPS.feed(invalid); check("two_sentences_in_one_service",false);
 GPS.feed(valid); check("final_reacquisition",true);
#ifdef C5_BENCH_MODE
 gps.holdBenchInput(true);
 now+=GpsAltitude::MaxAgeMs;
 GPS.feed(valid); check("held_UART_drains_and_expires",false);
 gps.holdBenchInput(false); check("held_bytes_are_not_replayed",false);
 GPS.feed(active); check("fresh_data_after_release",true);
#endif
 return failures?1:0;
}
"""
(out/'probe.cpp').write_text(code)
exe = out/'gps_fix.exe'
flags = ['-DC5_BENCH_MODE'] if args.bench else []
subprocess.run([args.compiler,*args.compiler_arg,*flags,'-std=c++17','-DMICRONMEA_DEBUG','-include',str(library/'extras/test/arduino_compat.h'),'-I'+str(library/'extras/test'),'-I'+str(library/'src'),'-I'+str(src),str(out/'probe.cpp'),str(library/'src/MicroNMEA.cpp'),'-o',str(exe)],check=True)
result=subprocess.run([str(exe)],capture_output=True,text=True)
(out/'results.txt').write_text(result.stdout)
print(result.stdout,end='')
sys.exit(result.returncode)
