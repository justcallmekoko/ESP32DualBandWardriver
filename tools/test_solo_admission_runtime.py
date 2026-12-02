"""Execute Solo producer admission excerpts against buffer rejection/retry."""
import argparse, re, subprocess
from pathlib import Path
p=argparse.ArgumentParser()
p.add_argument('--compiler',default='g++');p.add_argument('--compiler-arg',action='append',default=[])
p.add_argument('--out',type=Path,required=True);a=p.parse_args()
s=(Path(__file__).resolve().parents[1]/'src/WiFiOps.cpp').read_text()
parts=[s[s.index('uint16_t WiFiOps::processWardrive'):s.index('else if (this->run_mode == NODE_MODE)',s.index('uint16_t WiFiOps::processWardrive'))]]
a.out.mkdir(parents=True,exist_ok=True)
for name,part in zip(['wifi'],parts):
    start=part.index('if (do_save)')
    rest=part[start:]
    brace=rest.find('{');semicolon=rest.find(';')
    if brace>=0 and brace<semicolon:
        depth=0;end=None
        for i,c in enumerate(rest[brace:],brace):
            if c=='{':depth+=1
            if c=='}':
                depth-=1
                if depth==0:end=i+1;break
        assert end
        body=rest[:end]
    else:body=rest[:semicolon+1]
    early='\n'.join(line for line in part[:start].splitlines() if 'save_mac(' in line)
    assert 'buffer.append(' in body
    fixture=r'''#include <cassert>
#include <string>
using String=std::string;
struct Buffer {bool accepts=false;int calls=0;bool append(const String&){++calls;return accepts;}} buffer;
struct Ops {int remembered=0,run_mode=1;static constexpr int SOLO_MODE=1;
 void save_mac(unsigned char*){++remembered;}
 void produce(bool do_save){Ops& wifi_ops=*this; (void)wifi_ops;
 unsigned char address[6]={}; auto macBytes=address; auto this_bssid_raw=address;
 (void)macBytes;(void)this_bssid_raw; String wardrive_line="record";
'''+early+'\n'+body+r'''
 }};
int main(){Ops w;w.produce(false);assert(w.remembered==0&&buffer.calls==0);
 w.produce(true);assert(w.remembered==0&&buffer.calls==1);
 buffer.accepts=true;w.produce(true);assert(w.remembered==1&&buffer.calls==2);}
'''
    cpp=a.out/(name+'.cpp');cpp.write_text(fixture);exe=a.out/(name+'.exe')
    subprocess.run([a.compiler,*a.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe.resolve())],check=True)
print('PASS actual Solo Wi-Fi admission: no save/no history, rejected append/retry, accepted append/history')
