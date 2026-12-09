"""Exercise physical button sampling while the foreground is unavailable."""
import argparse
from pathlib import Path
import subprocess

p = argparse.ArgumentParser()
p.add_argument("--compiler", default="g++")
p.add_argument("--compiler-arg", action="append", default=[])
p.add_argument("--out", required=True, type=Path)
args = p.parse_args()
src = Path(__file__).resolve().parents[1] / "src"
out = args.out.resolve()
(out / "freertos").mkdir(parents=True, exist_ok=True)
(out / "Arduino.h").write_text("""
#pragma once
#include <cstdint>
enum {LOW,HIGH,INPUT,INPUT_PULLUP,INPUT_PULLDOWN};
extern int level[4];
inline void pinMode(int,int) {}
inline int digitalRead(int pin) { return level[pin]; }
inline uint32_t millis() { return 0; }
""")
(out / "freertos/queue.h").write_text("""
#pragma once
#include <deque>
using StaticQueue_t=std::deque<uint8_t>;
using QueueHandle_t=StaticQueue_t*;
inline auto xQueueCreateStatic(unsigned,unsigned,uint8_t*,StaticQueue_t* q) { return q; }
inline unsigned uxQueueMessagesWaiting(QueueHandle_t q) { return q->size(); }
inline void xQueueReset(QueueHandle_t q) { q->clear(); }
inline void xQueueSend(QueueHandle_t q,const uint8_t* k,int) { if(q->size()<32) q->push_back(*k); }
inline bool xQueuePeek(QueueHandle_t q,uint8_t* k,int) {
  if(q->empty()) return false;
  *k=q->front(); return true;
}
inline bool xQueueReceive(QueueHandle_t q,uint8_t* k,int) {
  if(!xQueuePeek(q,k,0)) return false;
  q->pop_front(); return true;
}
""")
test = out / "buttons.cpp"
test.write_text("""
#include "Switches.h"
#include <cassert>
int level[4]={0,LOW,HIGH,LOW};
int main() {
  Switches up(1,1000,false), down(2,1000,true), absent(-1,1000,true);
  level[1]=HIGH;
  assert(up.justPressed()); // admin still polls directly
  up.primeSample(); down.primeSample(); absent.primeSample(); Switches::setCapture(true);
  auto sample=[&](int ticks){while(ticks--){up.sample();down.sample();absent.sample();}};
  sample(4);
  assert(!up.justPressed()); // Select held across startup must not replay
  level[1]=LOW; sample(2);
  level[1]=HIGH; sample(1); level[1]=LOW; sample(1); // contact bounce
  level[2]=LOW; sample(3); level[2]=HIGH; sample(2);
  level[1]=HIGH; sample(3); level[1]=LOW; sample(2);
  level[1]=HIGH; sample(3000); // 30 seconds without a foreground read
  assert(Switches::hasPendingPress());
  assert(!up.justPressed() && !absent.justPressed());
  assert(down.justPressed() && up.justPressed() && up.justPressed());
  assert(!up.justPressed() && !down.justPressed());
  level[2]=LOW; sample(3); Switches::discardPresses();
  assert(!down.justPressed()); // taps cannot carry into a confirmation menu
}
""")
exe = out / "buttons.exe"
subprocess.run([args.compiler, *args.compiler_arg, "-std=c++17", "-I", str(out),
                "-I", str(src), str(test), str(src / "Switches.cpp"), "-o", str(exe)], check=True)
subprocess.run([str(exe)], check=True)
print("PASS debounced presses during a 30-second foreground stall, FIFO order, hold, absent pin and menu handoff")
