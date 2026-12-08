#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>

static uint32_t clockMs;
static uint32_t millis() { return clockMs; }
static void delay(uint32_t ms) { clockMs += ms; }
#include "../src/UploadReply.h"

struct Socket {
  std::string bytes;
  uint32_t readyAt = 0;
  bool keepOpen = false;
  size_t pos = 0;
  int available() const { return clockMs < readyAt ? 0 : int(bytes.size()-pos); }
  bool connected() const { return keepOpen || pos < bytes.size(); }
  int read(uint8_t* dest,size_t n) {
    n = std::min(n,size_t(available()));
    memcpy(dest,bytes.data()+pos,n);
    pos += n;
    return int(n);
  }
};

int main() {
  clockMs=0;
  Socket delayed{"HTTP/1.1 200 OK\r\nX-Info: "+std::string(9000,'x')+"\r\nContent-Length: 2\r\n\r\n{}",25000,true};
  UploadReply<Socket> slow(delayed);
  assert(slow.headers()==200 && clockMs >= 25000);
  assert(slow.read()=='{' && slow.read()=='}' && slow.finishJson());

  Socket chunks{"HTTP/1.1 202 Accepted\r\nTransfer-Encoding: chunked\r\n\r\n1\r\n{\r\n1\r\n}\r\n0\r\nX-End: yes\r\n\r\n"};
  UploadReply<Socket> accepted(chunks);
  assert(accepted.headers()==202 && accepted.read()=='{' && accepted.read()=='}' && accepted.finishJson());

  for (const auto& incomplete : {"Content-Length: 3\r\n\r\n{}", "Transfer-Encoding: chunked\r\n\r\n2\r\n{}\r\n"}) {
    Socket closed{std::string("HTTP/1.0 200 OK\r\n")+incomplete};
    UploadReply<Socket> cut(closed);
    assert(cut.headers()==200 && cut.read()=='{' && cut.read()=='}' && !cut.finishJson());
  }
  Socket stalled{"HTTP/1.0 200 OK\r\n\r\n{}",0,true};
  UploadReply<Socket> timeout(stalled);
  assert(timeout.headers()==200 && timeout.read()=='{' && timeout.read()=='}' && !timeout.finishJson());
  Socket limit{"HTTP/1.1 429 Limited\r\nrEtRy-AfTeR: 120\r\n\r\n"};
  UploadReply<Socket> wait(limit);
  assert(wait.headers()==429 && wait.retryAfter==120);
  Socket offline{"",0,true};
  UploadReply<Socket> disconnected(offline);
  assert(disconnected.headers()==0);
}
