"""Exercise the firmware's dock transitions with a controlled radio, SD and clock."""
import argparse
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("--compiler", default="g++")
parser.add_argument("--compiler-arg", action="append", default=[])
parser.add_argument("--out", type=Path, required=True)
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
source = (root / "src/WiFiOps.cpp").read_text(encoding="utf-8")
main = source[source.index("void WiFiOps::main("):]
standby = main[main.index("#ifndef C5_BENCH_MODE"):main.index("  if (this->run_mode == CORE_MODE) {", main.index("#ifndef C5_BENCH_MODE"))]
methods = source[source.index("int WiFiOps::pollDockScan("):source.index("void WiFiOps::departDock()")]

restore_skip = source[source.index('  watch_dock_return = SPIFFS.exists'):source.index('  this->run_mode = settings.loadSetting<int>("m");', source.index('  watch_dock_return = SPIFFS.exists'))]
active = source[source.index("  if (dock_scan_pending || (watch_dock_return"):source.index("  if ((this->run_mode == SOLO_MODE)", source.index("  if (dock_scan_pending || (watch_dock_return"))]
fixture = r"""
#include <cassert>
#include <cstdint>
#include <string>

struct String : std::string {
  using std::string::string;
  String(const std::string& value) : std::string(value) {}
  bool isEmpty() const { return empty(); }
  String(int value) : std::string(std::to_string(value)) {}
};
enum { SOLO_MODE, CORE_MODE, NODE_MODE, WIFI_STANDBY, DOCK_STATE_NONE,
       DOCK_STATE_CONNECTING, DOCK_STATE_UPLOADING, DOCK_STATE_MONITORING, DOCK_STATE_FAILED, DOCK_STATE_WAITING };
enum { TRIGGER_SSID_NAME, TRIGGER_PASS_NAME, ST77XX_CYAN, ST77XX_BLACK, ST77XX_WHITE,
       ST77XX_RED, ST77XX_YELLOW, ST77XX_GREEN, STD_MSG, GUD_MSG, WARN_MSG, WIFI_OFF,
       WIFI_STA, WL_CONNECTED, DOCK_CONNECT_ATTEMPTS=3, DOCK_DEPART_SCANS=2,
       DOCK_SCAN_INTERVAL=30000, STANDBY_SCAN_INTERVAL=30000, DOCK_FAIL_DISPLAY_MS=5000,
       DOCK_CONNECT_TIMEOUT=10000 };
enum { WIFI_SCAN_RUNNING=-1, WIFI_SCAN_FAILED=-2 };
bool g_force_display_redraw = false;
uint32_t now = 60000;
uint32_t millis() { return now; }
void delay(unsigned ms) { now += ms; }
struct { bool fix=false; bool getFixStatus() { return fix; } } gps;
struct { bool supported=true; } sd_obj;
struct { template<class T> T loadSetting(int key) { return key == TRIGGER_SSID_NAME ? "dock" : "pass"; } } settings;
struct {
  int scan = WIFI_SCAN_FAILED;
  int scanComplete() { return scan; }
  int scanNetworks(bool async,bool,bool,unsigned) {
    assert(async && scan != WIFI_SCAN_RUNNING);
    return scan = WIFI_SCAN_RUNNING;
  }
  String SSID(int) { return "dock"; }
  void scanDelete() { scan=WIFI_SCAN_FAILED; }
  bool online=true; bool mode(int) { return true; } void begin(const char*,const char*) {}
  void disconnect(bool) {} int status() { return online ? int(WL_CONNECTED) : -1; }
  struct IP { String toString() { return "192.0.2.1"; } }; IP localIP() { return {}; } } WiFi;
struct Logger { static void log(int,const String&) {} };
enum {FILE_WRITE, TFT_HEIGHT=80, SMALL_CHAR_HEIGHT=8};
struct {
  bool marked=false;
  bool open(const char*,int){return marked=true;}
  bool exists(const char*){return marked;}
  bool remove(const char*){marked=false;return true;}
} SPIFFS;
struct TFT { void print(const char*) {} void setCursor(int,int) {} void setTextSize(int) {} void setTextColor(int,int) {}
  void printf(const char*,...) {}
  void println(const String&) {} } tft;
struct { TFT* tft; void clearScreen() {} } display{&tft};
struct { void handleClient() {} } server;
struct { void main(uint32_t) {} } battery;

struct WiFiOps {
  int run_mode=SOLO_MODE,current_scan_mode=WIFI_STANDBY,dock_state=DOCK_STATE_NONE;
  unsigned dock_connect_attempts=0,dock_depart_count=0;
  uint32_t dock_connect_started=0,dock_depart_time=0,dock_last_scan_time=0,dock_fail_time=0,last_web_client_activity=0;
  String dock_ip;
  uint8_t dock_misses_needed=0; bool watch_dock_return=false;
  bool dock_scan_pending=false,serving=false;
  unsigned uploadPasses=0;
  int pollDockScan(uint32_t,uint32_t);
  bool dockSearchAllowed(uint32_t now) const { return !dock_depart_time || now-dock_depart_time>=60000; }
  void skipDockWait(uint32_t,bool);
  void runDockMode(uint32_t);
  void pollDockConnection();
  bool resumeCollectionRadio() { return true; }
  bool roleUsesBle(int) { return true; }
  bool initBLE() { return true; }
  bool stopCollectionTransport() { return true; }
  bool deinitBLE() { return true; }
  void initWiFi() {}
  void serveConfigPage() {}
  void uploadAllPending() { ++uploadPasses; }
  void departDock() { dock_state=DOCK_STATE_NONE; }
  void handleDockConnecting();
  void handleDockUploading();
  void handleDockMonitoring(uint32_t);
  void standby(uint32_t currentTime, bool in_sd_files=false) {
"""
checks = r"""
int main() {
  for (int role : {CORE_MODE, SOLO_MODE}) {
    gps.fix=false;
    WiFiOps w;
    w.run_mode=role;
    w.standby(now,true);
    assert(w.dock_state==DOCK_STATE_NONE);
    assert(!w.dock_scan_pending);
    w.standby(now);
    assert(w.dock_state==DOCK_STATE_NONE);
    assert(w.dock_scan_pending);
    WiFi.scan=0;
    w.standby(now);
    assert(!w.dock_scan_pending && w.dock_state==DOCK_STATE_NONE);
    now += STANDBY_SCAN_INTERVAL;
    w.standby(now);
    assert(w.dock_scan_pending);
    w.standby(now); // still running
    WiFi.scan=1;
    w.standby(now);
    assert(w.dock_state==DOCK_STATE_CONNECTING);
    w.runDockMode(now);
    assert(w.dock_state==DOCK_STATE_WAITING);
    w.runDockMode(now);
    assert(w.serving && w.dock_state==DOCK_STATE_UPLOADING);
    w.handleDockUploading();
    assert(w.uploadPasses==1 && w.dock_state==DOCK_STATE_MONITORING);
    for (bool fix : {false,true,true}) {
      gps.fix=fix;
      now += DOCK_SCAN_INTERVAL;
      w.handleDockMonitoring(now);
      assert(w.dock_scan_pending);
      w.handleDockMonitoring(now); // a pending scan is never a miss
      assert(w.dock_depart_count==0);
      WiFi.scan=1;
      w.handleDockMonitoring(now);
      assert(w.uploadPasses==1 && w.dock_state==DOCK_STATE_MONITORING);
    }
  }
  for(int role : {SOLO_MODE,CORE_MODE}) {
    WiFiOps w;
    w.run_mode=role;
    w.dock_state=DOCK_STATE_MONITORING;
    w.skipDockWait(now,false);
    assert(w.dock_state==DOCK_STATE_MONITORING);
    w.skipDockWait(now,true);
    assert(w.dock_state==DOCK_STATE_NONE && SPIFFS.marked && w.watch_dock_return);
    auto observe = [&](int result) {
      now += STANDBY_SCAN_INTERVAL;
      w.standby(now);
      assert(w.dock_scan_pending);
      WiFi.scan=result;
      w.standby(now);
    };
    for (int result : {1,1,0,int(WIFI_SCAN_FAILED),1,0}) {
      observe(result);
      assert(w.dock_state==DOCK_STATE_NONE && w.dock_misses_needed && SPIFFS.marked);
    }
    observe(0);
    assert(!SPIFFS.marked && !w.dock_misses_needed && w.dock_state==DOCK_STATE_NONE);
    observe(1);
    assert(w.dock_state==DOCK_STATE_CONNECTING);
  }
  {
    WiFiOps core;
    core.run_mode=CORE_MODE;
    SPIFFS.marked=true;
    core.restoreSkip();
    for (int result : {1,0,1,0,0,1}) {
      now += DOCK_SCAN_INTERVAL;
      core.active(now);
      assert(core.dock_scan_pending);
      WiFi.scan=result;
      core.active(now);
      if (SPIFFS.marked || !result) assert(core.dock_state==DOCK_STATE_NONE);
    }
    assert(!SPIFFS.marked && core.dock_state==DOCK_STATE_CONNECTING);
  }
  WiFiOps node;
  node.run_mode=NODE_MODE;
  node.standby(now);
  assert(node.dock_state==DOCK_STATE_NONE);

  WiFiOps noCard;
  sd_obj.supported=false;
  noCard.standby(now);
  WiFi.scan=1;
  noCard.standby(now);
  noCard.runDockMode(now);
  noCard.runDockMode(now);
  assert(noCard.serving && noCard.dock_state==DOCK_STATE_MONITORING && !noCard.uploadPasses);

  WiFiOps unreachable;
  sd_obj.supported=true;
  WiFi.online=false;
  unreachable.standby(now);
  WiFi.scan=1;
  unreachable.standby(now);
  now=UINT32_MAX-50;
  for (unsigned i=0; i<DOCK_CONNECT_ATTEMPTS; ++i) {
    unreachable.runDockMode(now);
    assert(unreachable.dock_state==DOCK_STATE_WAITING);
    now+=DOCK_CONNECT_TIMEOUT-1;
    unreachable.runDockMode(now);
    assert(unreachable.dock_state==DOCK_STATE_WAITING);
    ++now;
    unreachable.runDockMode(now);
  }
  assert(unreachable.dock_state==DOCK_STATE_FAILED && !unreachable.uploadPasses);
  for (int state : {DOCK_STATE_FAILED, DOCK_STATE_WAITING, DOCK_STATE_CONNECTING}) {
    WiFiOps skipped;
    skipped.dock_state=state;
    skipped.skipDockWait(now,false);
    skipped.runDockMode(now);
    assert(skipped.dock_state==DOCK_STATE_NONE && g_force_display_redraw);
    skipped.standby(now);
    assert(!skipped.dock_scan_pending);
  }
}
"""
args.out.mkdir(parents=True, exist_ok=True)
cpp = args.out / "dock.cpp"
exe = args.out / "dock.exe"
cpp.write_text(fixture + standby + "\n  }\nvoid restoreSkip(){\n" + restore_skip + "}\nint active(uint32_t currentTime){int scan_status=-1;\n" + active + "return scan_status;}\n};\n" + methods + checks, encoding="utf-8")
subprocess.run([args.compiler, *args.compiler_arg, "-std=c++17", str(cpp), "-o", str(exe)], check=True)
subprocess.run([str(exe.resolve())], check=True)
print("PASS Solo/Core dock before GPS, one upload pass, no card, unavailable network, Node and SD menu")
