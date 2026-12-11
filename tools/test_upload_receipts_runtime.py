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
methods = source[source.index("WiFiOps::UploadMark WiFiOps::readUploadMark"):source.index("// ============================================================",source.index("void WiFiOps::uploadAllPending("))]
fixture = r"""
#include <cassert>
#include <cstdio>
#include <map>
#include <cstring>
#include <algorithm>
#include <string>
#include <vector>
#include <initializer_list>
#include <cstdint>
struct String : std::string {
 using std::string::string;
 String(const std::string& s):std::string(s){}
 bool isEmpty() const {return empty();}
 bool startsWith(const char* s) const {return find(s)==0;}
 bool endsWith(const char* s) const {size_t n=std::strlen(s);return size()>=n && compare(size()-n,n,s)==0;}
};
enum {WIGLE_UPLOAD,WDG_UPLOAD,BOTH_UPLOAD,ST77XX_WHITE,ST77XX_BLACK,STD_MSG,GUD_MSG,WARN_MSG,FILE_WRITE};
const char* LOG_FILE_NAME="drive";
std::map<String,String> files;
std::vector<String> directory;
struct {bool supported=true;} sd_obj;
bool allowRename=true, allowRoll=true;
struct File {
 String path; size_t pos=0;
 File openNextFile(){return pos<directory.size()?File{directory[pos++]}:File{};}
 String name(){return path.substr(1);}
 bool isDirectory(){return path=="/";}
 bool seek(size_t offset){pos=offset;return true;}
 size_t read(uint8_t* dst,size_t count){size_t n=std::min(count,size()-pos);std::memcpy(dst,files.at(path).data()+pos,n);pos+=n;return n;}
 explicit operator bool() const {return path=="/" || files.count(path);}
 size_t size() const {return files.at(path).size();}
 String readStringUntil(char c){return files.at(path).substr(0,files.at(path).find(c));}
 String readString(){return files.at(path);}
 size_t print(const String& s){files[path]=s;return s.size();}
 void close(){}
};
struct {
 File open(String path,int mode=0){if(mode==FILE_WRITE)files[path]="";return {path};}
 bool exists(const String& path){return path=="/" || files.count(path);}
 bool remove(const String& path){return files.erase(path);}
 bool rename(const String& from,const String& to){if(!allowRename)return false;files[to]=files.at(from);files.erase(from);return true;}
} SD;
struct {String active;String getFileName(){return active;} bool flushPending(){return true;}} buffer;
struct TFT {void setTextSize(int){} void setCursor(int,int){} void setTextColor(int,int){} void print(const String&){} void println(const String&){} template<class... A> void printf(const char*, A...){} } tft;
struct {TFT* tft; void clearScreen(){} void drawCenteredText(const String&, bool){} } display{&tft};
struct Logger{static void log(int,const String&){}};
void delay(int){}
uint32_t millis(){return 1;}
// The host substitutes only the digest primitive; production still reads the file.
struct mbedtls_sha256_context {uint8_t sum=0;};
void mbedtls_sha256_init(mbedtls_sha256_context*){}
int mbedtls_sha256_starts(mbedtls_sha256_context*,int){return 0;}
int mbedtls_sha256_update(mbedtls_sha256_context* ctx,const uint8_t* data,size_t n){
 for(size_t i=0;i<n;++i)ctx->sum=uint8_t(ctx->sum*31+data[i]);return 0;
}
int mbedtls_sha256_finish(mbedtls_sha256_context* ctx,uint8_t* out){std::memset(out,ctx->sum,32);return 0;}
void mbedtls_sha256_free(mbedtls_sha256_context*){}
SIGNATURE_IMPLEMENTATION
struct WiFiOps {
 enum class UploadMark{Missing,Matches,Legacy};
 String dock_ip; void uploadAllPending(uint8_t,bool);
 String uploadReceipt,uploadResult[2],reply[2]={"Accepted","Accepted"}; uint32_t rateLimitUntil[2]{};
 unsigned sends[2]{};
 bool startLog(const char*){if(!allowRoll)return false;buffer.active="/new.log";return true;}
 bool sendCsvUpload(const String&,bool wigle){int i=wigle?0:1;++sends[i];uploadReceipt="receipt-id";uploadResult[i]=reply[i];return reply[i]=="Accepted";}
 UploadMark readUploadMark(const String&,const char*,const String&);
 bool writeSidecar(const String&,const char*,const String&);
 bool uploadFile(String,bool,uint8_t,bool* = nullptr);
};
"""
checks = r"""
int main(){
 WiFiOps w;
 const String p="/drive_0.log";
 files[p]="pre\nhead\nfirst";buffer.active=p;
 allowRoll=false;assert(!w.uploadFile(p,false,BOTH_UPLOAD));assert(!w.sends[0]);
 allowRoll=true;assert(w.uploadFile(p,false,BOTH_UPLOAD));assert(buffer.active!=p);
 assert(w.sends[0]==1 && w.sends[1]==1);
 assert(w.uploadFile(p,false,BOTH_UPLOAD));assert(w.sends[0]==1 && w.sends[1]==1);
 files[p]="pre\nhead\nother";assert(w.uploadFile(p,false,BOTH_UPLOAD));assert(w.sends[0]==2 && w.sends[1]==2);
 assert(files[p+".wdg"].find("receipt=receipt-id")!=String::npos);
 files[p+".wigle"]="uploaded=old\n";assert(!w.uploadFile(p,false,BOTH_UPLOAD));assert(w.sends[0]==2);
 assert(w.uploadFile(p,true,WIGLE_UPLOAD));assert(w.sends[0]==3);
 allowRename=false;files[p]="pre\nhead\nthird";assert(!w.uploadFile(p,false,WDG_UPLOAD));assert(w.uploadResult[1]=="SD receipt failed");
 allowRename=true; files[p]=String(511,'x')+"\r\nhead\r\n  \n";unsigned before=w.sends[1];
 assert(w.uploadFile(p,false,BOTH_UPLOAD));assert(w.sends[1]==before && w.uploadResult[0]=="Empty log");
 files[p]="pre\nhead\nnewer";w.reply[0]="401 credentials";bool paused[2]{};
 assert(!w.uploadFile(p,false,BOTH_UPLOAD,paused));assert(paused[0] && !paused[1]);
 unsigned rejected=w.sends[0];files[p]="pre\nhead\nnext";assert(!w.uploadFile(p,false,BOTH_UPLOAD,paused));
 assert(w.sends[0]==rejected && w.uploadResult[1]=="Accepted");
 for (const char* reason : {"403 forbidden","429 rate limited"}) {
   bool hold[2]{};
   w.reply[0]=reason;assert(!w.uploadFile(p,true,BOTH_UPLOAD,hold));assert(hold[0] && !hold[1]);
 }
 w.reply[0]="Outcome unknown";assert(!w.uploadFile(p,true,WIGLE_UPLOAD));
 unsigned uncertain=w.sends[0];assert(!w.uploadFile(p,false,WIGLE_UPLOAD));assert(w.sends[0]==uncertain);
 w.reply[0]="Accepted";assert(w.uploadFile(p,true,WIGLE_UPLOAD));assert(w.sends[0]==uncertain+1);
 for(int i=0;i<6;++i){
   String path="/wardrive_"+std::to_string(i)+".log"; directory.push_back(path);
   files[path]=i==5?"pre\nheading\nrow":"pre\nheading\n";
 }
 directory.push_back("/unrelated.log");files[directory.back()]="pre\nheading\nother";
 unsigned old0=w.sends[0], old1=w.sends[1];buffer.active=directory[4];
 w.uploadAllPending(BOTH_UPLOAD,true);
 assert(w.sends[0]==old0+1 && w.sends[1]==old1+1 && buffer.active==directory[4]);
 w.uploadAllPending(BOTH_UPLOAD,true);assert(w.sends[0]==old0+1 && w.sends[1]==old1+1);
 w.uploadAllPending(WDG_UPLOAD,false);assert(w.sends[0]==old0+1 && w.sends[1]==old1+2);
}
"""
args.out.mkdir(exist_ok=True, parents=True)
cpp=args.out/"receipts.cpp"
exe=args.out/"receipts.exe"
signature = source[source.index("static String logSignature"):source.index("WiFiOps::UploadMark WiFiOps::readUploadMark")]
cpp.write_text(fixture.replace("SIGNATURE_IMPLEMENTATION", signature)+methods+checks,encoding="utf8")
subprocess.run([args.compiler,*args.compiler_arg,"-std=c++17",str(cpp),"-o",str(exe)],check=True)
subprocess.run([str(exe.resolve())],check=True)
print("PASS active rollover, same-name replacement, exact receipt, legacy receipt and SD failure")
