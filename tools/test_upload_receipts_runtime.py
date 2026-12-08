"""Run the production upload/receipt decisions against an in-memory SD card."""
import argparse
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("--out", type=Path, required=True)
parser.add_argument("--compiler", default="g++")
parser.add_argument("--compiler-arg", action="append", default=[])
args = parser.parse_args()
source = (Path(__file__).resolve().parents[1] / "src/WiFiOps.cpp").read_text(encoding="utf8")
methods = source[source.index("WiFiOps::UploadMark WiFiOps::readUploadMark"):source.index("// Scan the SD card root for all .log files")]
fixture = r"""
#include <cassert>
#include <cstdio>
#include <map>
#include <string>
#include <initializer_list>
#include <cstdint>
struct String : std::string {
 using std::string::string;
 String(const std::string& s):std::string(s){}
 bool isEmpty() const {return empty();}
 bool startsWith(const char* s) const {return find(s)==0;}
};
enum {WIGLE_UPLOAD,WDG_UPLOAD,BOTH_UPLOAD,ST77XX_WHITE,ST77XX_BLACK,STD_MSG,GUD_MSG,WARN_MSG,FILE_WRITE};
const char* LOG_FILE_NAME="drive";
std::map<String,String> files;
bool allowRename=true, allowRoll=true;
struct File {
 String path;
 explicit operator bool() const {return files.count(path);}
 size_t size() const {return files.at(path).size();}
 String readStringUntil(char c){return files.at(path).substr(0,files.at(path).find(c));}
 String readString(){return files.at(path);}
 size_t print(const String& s){files[path]=s;return s.size();}
 void close(){}
};
struct {
 File open(String path,int mode=0){if(mode==FILE_WRITE)files[path]="";return {path};}
 bool exists(const String& path){return files.count(path);}
 bool remove(const String& path){return files.erase(path);}
 bool rename(const String& from,const String& to){if(!allowRename)return false;files[to]=files.at(from);files.erase(from);return true;}
} SD;
struct {String active;String getFileName(){return active;}} buffer;
struct TFT {void setTextSize(int){} void setCursor(int,int){} void setTextColor(int,int){} void println(const String&){} } tft;
struct {TFT* tft; void clearScreen(){} void drawCenteredText(const String&, bool){} } display{&tft};
struct Logger{static void log(int,const String&){}};
void delay(int){}
String logSignature(File& f){return f ? "sha256="+files.at(f.path) : "";}
struct WiFiOps {
 enum class UploadMark{Missing,Matches,Legacy};
 String uploadReceipt="receipt-id",uploadResult[2];
 unsigned sends[2]{};
 bool startLog(const char*){if(!allowRoll)return false;buffer.active="/new.log";return true;}
 bool sendCsvUpload(const String&,bool wigle){int i=wigle?0:1;++sends[i];uploadResult[i]="Accepted";return true;}
 UploadMark readUploadMark(const String&,const char*,const String&);
 bool writeSidecar(const String&,const char*,const String&);
 bool uploadFile(String,bool,uint8_t);
};
"""
checks = r"""
int main(){
 WiFiOps w;
 const String p="/drive_0.log";
 files[p]="first";buffer.active=p;
 allowRoll=false;assert(!w.uploadFile(p,false,BOTH_UPLOAD));assert(!w.sends[0]);
 allowRoll=true;assert(w.uploadFile(p,false,BOTH_UPLOAD));assert(buffer.active!=p);
 assert(w.sends[0]==1 && w.sends[1]==1);
 assert(w.uploadFile(p,false,BOTH_UPLOAD));assert(w.sends[0]==1 && w.sends[1]==1);
 files[p]="other";assert(w.uploadFile(p,false,BOTH_UPLOAD));assert(w.sends[0]==2 && w.sends[1]==2);
 assert(files[p+".wdg"].find("receipt=receipt-id")!=String::npos);
 files[p+".wigle"]="uploaded=old\n";assert(!w.uploadFile(p,false,BOTH_UPLOAD));assert(w.sends[0]==2);
 assert(w.uploadFile(p,true,WIGLE_UPLOAD));assert(w.sends[0]==3);
 allowRename=false;files[p]="third";assert(!w.uploadFile(p,false,WDG_UPLOAD));assert(w.uploadResult[1]=="Receipt not saved");
}
"""
args.out.mkdir(exist_ok=True, parents=True)
cpp=args.out/"receipts.cpp"
exe=args.out/"receipts.exe"
cpp.write_text(fixture+methods+checks,encoding="utf8")
subprocess.run([args.compiler,*args.compiler_arg,"-std=c++17",str(cpp),"-o",str(exe)],check=True)
subprocess.run([str(exe.resolve())],check=True)
print("PASS active rollover, same-name replacement, exact receipt, legacy receipt and SD failure")
