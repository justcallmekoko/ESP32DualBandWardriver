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
methods = source[source.index("void WiFiOps::handleDockConnecting()"):source.index("void WiFiOps::departDock()")]

fixture = r"""
#include <cassert>
#include <cstdint>
#include <string>

struct String : std::string {
  using std::string::string;
  String(const std::string& value) : std::string(value) {}
  String(int value) : std::string(std::to_string(value)) {}
};
enum { SOLO_MODE, CORE_MODE, NODE_MODE, WIFI_STANDBY, DOCK_STATE_NONE,
       DOCK_STATE_CONNECTING, DOCK_STATE_UPLOADING, DOCK_STATE_MONITORING, DOCK_STATE_FAILED };
enum { TRIGGER_SSID_NAME, TRIGGER_PASS_NAME, ST77XX_CYAN, ST77XX_BLACK, ST77XX_WHITE,
       ST77XX_RED, ST77XX_YELLOW, ST77XX_GREEN, STD_MSG, GUD_MSG, WARN_MSG, WIFI_OFF,
       WIFI_STA, WL_CONNECTED, DOCK_CONNECT_ATTEMPTS=3, DOCK_DEPART_SCANS=3,
       DOCK_SCAN_INTERVAL=30000, STANDBY_SCAN_INTERVAL=30000, DOCK_FAIL_DISPLAY_MS=5000,
       DOCK_CONNECT_TIMEOUT=10000 };
uint32_t now = 60000;
uint32_t millis() { return now; }
void delay(unsigned ms) { now += ms; }
struct { bool fix=false; bool getFixStatus() { return fix; } } gps;
struct { bool supported=true; } sd_obj;
struct { template<class T> T loadSetting(int key) { return key == TRIGGER_SSID_NAME ? "dock" : "pass"; } } settings;
struct { bool online=true; bool mode(int) { return true; } void begin(const char*,const char*) {}
  void disconnect(bool) {} int status() { return online ? int(WL_CONNECTED) : -1; }
  struct IP { String toString() { return "192.0.2.1"; } }; IP localIP() { return {}; } } WiFi;
struct Logger { static void log(int,const String&) {} };
struct TFT { void setCursor(int,int) {} void setTextSize(int) {} void setTextColor(int,int) {}
  void println(const String&) {} } tft;
struct { TFT* tft; void clearScreen() {} } display{&tft};
struct { void handleClient() {} } server;
struct { void main(uint32_t) {} } battery;

struct WiFiOps {
  int run_mode=SOLO_MODE,current_scan_mode=WIFI_STANDBY,dock_state=DOCK_STATE_NONE;
  unsigned dock_connect_attempts=0,dock_depart_count=0;
  uint32_t standby_scan_time=0,dock_depart_time=0,dock_last_scan_time=0,dock_fail_time=0,last_web_client_activity=0;
  String dock_ip;
  bool visible=true,serving=false;
  unsigned uploadPasses=0;
  bool scanForTriggerSSID() { return visible; }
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
    w.visible=false;
    w.standby(now);
    assert(w.dock_state==DOCK_STATE_NONE);
    w.visible=true;
    now += STANDBY_SCAN_INTERVAL;
    w.standby(now);
    assert(w.dock_state==DOCK_STATE_CONNECTING);
    w.handleDockConnecting();
    assert(w.serving && w.dock_state==DOCK_STATE_UPLOADING);
    w.handleDockUploading();
    assert(w.uploadPasses==1 && w.dock_state==DOCK_STATE_MONITORING);
    for (bool fix : {false,true,true}) {
      gps.fix=fix;
      now += DOCK_SCAN_INTERVAL;
      w.handleDockMonitoring(now);
      assert(w.uploadPasses==1 && w.dock_state==DOCK_STATE_MONITORING);
    }
  }
  WiFiOps node;
  node.run_mode=NODE_MODE;
  node.standby(now);
  assert(node.dock_state==DOCK_STATE_NONE);

  WiFiOps noCard;
  sd_obj.supported=false;
  noCard.standby(now);
  noCard.handleDockConnecting();
  assert(noCard.serving && noCard.dock_state==DOCK_STATE_MONITORING && !noCard.uploadPasses);

  WiFiOps unreachable;
  sd_obj.supported=true;
  WiFi.online=false;
  unreachable.standby(now);
  for (unsigned i=0; i<DOCK_CONNECT_ATTEMPTS; ++i) unreachable.handleDockConnecting();
  assert(unreachable.dock_state==DOCK_STATE_FAILED && !unreachable.uploadPasses);
}
"""
args.out.mkdir(parents=True, exist_ok=True)
cpp = args.out / "dock.cpp"
exe = args.out / "dock.exe"
cpp.write_text(fixture + standby + "\n  }\n};\n" + methods + checks, encoding="utf-8")
subprocess.run([args.compiler, *args.compiler_arg, "-std=c++17", str(cpp), "-o", str(exe)], check=True)
subprocess.run([str(exe.resolve())], check=True)
print("PASS Solo/Core dock before GPS, one upload pass, no card, unavailable network, Node and SD menu")
