// Transport: the only thing the mail engine needs from the platform.
// Windows uses SChannel (win/transport_schannel.cpp); tests use an in-memory fake.
#pragma once
#include <string>

namespace src {

class Transport {
 public:
  virtual ~Transport() {}
  // Opens a connection. implicit_tls means TLS from the first byte (IMAPS/SMTPS).
  virtual bool open(const std::string& host, int port, bool implicit_tls, std::string& err) = 0;
  // Upgrades an open plain connection with STARTTLS.
  virtual bool start_tls(const std::string& host, std::string& err) = 0;
  virtual bool write_all(const std::string& data, std::string& err) = 0;
  // Returns bytes read, 0 at end of stream, -1 on error.
  virtual int read_some(char* buf, int n, std::string& err) = 0;
  virtual void close() = 0;
};

}  // namespace src
