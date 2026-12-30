// TLS transport for Windows using SChannel (no OpenSSL, no DLLs).
#pragma once
#include <string>
#include "../core/transport.h"

namespace win {

class SchannelTransport : public src::Transport {
 public:
  SchannelTransport();
  ~SchannelTransport() override;

  bool open(const std::string& host, int port, bool implicit_tls, std::string& err) override;
  bool start_tls(const std::string& host, std::string& err) override;
  bool write_all(const std::string& data, std::string& err) override;
  int read_some(char* buf, int n, std::string& err) override;
  void close() override;

 private:
  bool connect_socket(const std::string& host, int port, std::string& err);
  bool handshake(const std::string& host, std::string& err);
  bool verify_certificate(const std::string& host, std::string& err);
  bool recv_raw(std::string& err);
  bool decrypt_once(std::string& err);

  void* sock_ = nullptr;  // SOCKET, kept void* so this header stays free of winsock
  void* cred_ = nullptr;  // CredHandle*
  void* ctx_ = nullptr;   // CtxtHandle*
  bool have_ctx_ = false;
  bool tls_ = false;
  bool closed_ = false;
  std::string tls_info_;  // version y cifrado negociados, para los avisos
  // Tamanos que pide SChannel para cifrar (cabecera, cola y maximo por bloque).
  bool have_sizes_ = false;
  unsigned long sz_header_ = 0;
  unsigned long sz_trailer_ = 0;
  unsigned long sz_max_ = 16384;
  std::string raw_;    // encrypted bytes not yet consumed
  std::string plain_;  // decrypted bytes not yet delivered
};

}  // namespace win
