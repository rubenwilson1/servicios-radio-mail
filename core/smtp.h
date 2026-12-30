// SMTP client: send a message over any Transport (TLS provided there).
#pragma once
#include <string>
#include <vector>

#include "transport.h"

namespace src {

class SmtpClient {
 public:
  explicit SmtpClient(Transport* t) : t_(t) {}
  bool start(std::string& err);            // reads the 220 greeting
  bool ehlo(std::string& capabilities, std::string& err);
  bool supports(const std::string& capability) const;
  bool start_tls(const std::string& host, std::string& err);  // STARTTLS when advertised
  bool auth(const std::string& user, const std::string& password, std::string& err);
  bool auth_xoauth2(const std::string& user, const std::string& access_token, std::string& err);
  bool send_mail(const std::string& from, const std::vector<std::string>& recipients,
                 const std::string& message, std::string& err);
  bool quit(std::string& err);

 private:
  bool read_reply(int& code, std::string& text, std::string& err);
  bool cmd(const std::string& line, int expect, std::string& text, std::string& err);
  bool write_dot_stuffed(const std::string& message, std::string& err);

  Transport* t_;
  std::string capabilities_;
};

}  // namespace src
