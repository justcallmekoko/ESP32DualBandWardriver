"""Exercise the actual menu service with a large directory and retained selections."""
import argparse
from pathlib import Path
import subprocess
p=argparse.ArgumentParser();p.add_argument('--compiler',default='g++');p.add_argument('--compiler-arg',action='append',default=[]);p.add_argument('--out',type=Path,required=True);a=p.parse_args()
s=(Path(__file__).resolve().parents[1]/'src/ui.cpp').read_text()
body=s[s.index('void UI::serviceSDFileMenu()'):s.index('void UI::buildNodesMenu(')]
fixture=r'''
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>
#include <functional>
static uint32_t now=0;uint32_t millis(){return now;}
struct String:std::string {
 using std::string::string;
 String(const std::string& s):std::string(s){}
 bool endsWith(const char* s)const{std::string x(s);return size()>=x.size()&&compare(size()-x.size(),x.size(),x)==0;}
 bool startsWith(const char* s)const{return find(s)==0;}
};
static unsigned cursor=0,calls=0,closed=0;
struct File {
 int kind=0;operator bool()const{return kind!=0;}
 File openNextFile(){++calls;now+=75;if(cursor==240)return {};return {int(++cursor)+1};}
 bool isDirectory()const{return kind==1||kind%10==0;}
 String name()const{return kind%2==0?String("wardrive_"+std::to_string(kind)+".log"):String("other.log");}
 unsigned size()const{return 123;}
 void close(){if(kind){++closed;kind=0;}}
};
struct Console {template<class... A>void printf(const char*,A...){}} Serial;
struct SD {String selected_file_name;} sd_obj;
enum {SD_FILES=3,ST77XX_WHITE=1};
struct Menu {String name;};
struct UI {
 File sdMenuDirectory;uint32_t sdMenuStarted=0,sdMenuMaxStep=0;unsigned sdMenuFiles=0;
 int stat_display_mode=SD_FILES;Menu sd_file_menu,action_menu;Menu* current_menu=&sd_file_menu;
 unsigned draws=0;std::vector<std::function<void()>> actions;
 void addNodes(Menu*,String,uint8_t,Menu*,int,std::function<void()> f,uint32_t size){assert(size==123);actions.push_back(f);}
 void drawCurrentMenu(){++draws;}
 void serviceSDFileMenu();
};
'''
test=r'''
int main(){
 UI ui;ui.serviceSDFileMenu();assert(calls==0);ui.sdMenuDirectory={1};
 ui.stat_display_mode=0;ui.serviceSDFileMenu();assert(calls==0);ui.stat_display_mode=SD_FILES;
 ui.current_menu=&ui.action_menu;ui.serviceSDFileMenu();assert(calls==0);ui.current_menu=&ui.sd_file_menu;
 for(unsigned i=0;i<240;++i){unsigned before=calls;ui.serviceSDFileMenu();assert(calls==before+1);assert(ui.sdMenuDirectory);}
 ui.serviceSDFileMenu();assert(!ui.sdMenuDirectory&&closed==241&&calls==241);
 assert(ui.sdMenuFiles==96&&ui.actions.size()==96&&ui.sdMenuMaxStep==75&&ui.draws==1);
 ui.actions.front()();assert(sd_obj.selected_file_name=="wardrive_2.log"&&ui.current_menu==&ui.action_menu);
 ui.serviceSDFileMenu();assert(calls==241);
}
'''
a.out.mkdir(parents=True,exist_ok=True);cpp=a.out/'sd_menu.cpp';exe=a.out/'sd_menu.exe';cpp.write_text(fixture+body+test)
subprocess.run([a.compiler,*a.compiler_arg,'-std=c++17','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
subprocess.run([str(exe.resolve())],check=True)
print('PASS SD menu: 240 entries, one read per pass, filtering, captured selection, closed handles, inactive defer')
