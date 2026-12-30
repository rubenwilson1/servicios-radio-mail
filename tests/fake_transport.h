// In-memory transport for tests: answers scripted commands, records what the client sent.
#pragma once
#include <functional>
#include <string>

#include "transport.h"

namespace src {

class FakeTransport : public Transport {
 public:
  std::function<std::string(const std::string&)> on_line;  // full command line -> response text
  std::string sent;                                        // everything the client wrote
  std::string pending;                                     // bytes waiting to be read
  bool tls_active = false;
  int tls_calls = 0;
  bool closed = false;
  bool fail_open = false;

  bool open(const std::string&, int, bool, std::string& err) override {
    if (fail_open) { err = "no se pudo conectar"; return false; }
    return true;
  }

  bool start_tls(const std::string&, std::string&) override {
    tls_active = true;
    ++tls_calls;
    return true;
  }

  bool write_all(const std::string& data, std::string& err) override {
    if (closed) { err = "cerrado"; return false; }
    sent += data;
    inbuf_ += data;
    size_t start = 0;
    for (;;) {
      size_t p = inbuf_.find("\r\n", start);
      if (p == std::string::npos) break;
      std::string line = inbuf_.substr(start, p - start);
      start = p + 2;
      if (on_line) pending += on_line(line);
    }
    inbuf_.erase(0, start);
    return true;
  }

  int read_some(char* buf, int n, std::string&) override {
    if (pending.empty()) return 0;
    int take = (int)pending.size() < n ? (int)pending.size() : n;
    for (int i = 0; i < take; ++i) buf[i] = pending[(size_t)i];
    pending.erase(0, (size_t)take);
    return take;
  }

  void close() override { closed = true; }

 private:
  std::string inbuf_;
};

}  // namespace src
