#include "smtp.h"

#include <cstdio>

#include "util.h"

namespace src {

bool SmtpClient::read_reply(int& code, std::string& text, std::string& err) {
  text.clear();
  code = 0;
  std::string buf;
  for (;;) {
    // Read one line.
    for (;;) {
      size_t p = buf.find("\r\n");
      if (p != std::string::npos) break;
      char b[1024];
      int n = t_->read_some(b, (int)sizeof b, err);
      if (n <= 0) {
        if (err.empty()) err = "La conexión se cerró";
        return false;
      }
      buf.append(b, (size_t)n);
    }
    size_t p = buf.find("\r\n");
    std::string line = buf.substr(0, p);
    buf.erase(0, p + 2);
    if (line.size() < 3) continue;
    int c = atoi(line.substr(0, 3).c_str());
    if (!text.empty()) text += "\n";
    text += line.size() > 4 ? line.substr(4) : std::string();
    if (line.size() > 3 && line[3] == '-') continue;  // multi-line reply continues
    code = c;
    return true;
  }
}

bool SmtpClient::cmd(const std::string& line, int expect, std::string& text, std::string& err) {
  if (!t_->write_all(line + "\r\n", err)) return false;
  int code = 0;
  if (!read_reply(code, text, err)) return false;
  if (code != expect) {
    if (text.empty()) {
      char buf[64];
      snprintf(buf, sizeof buf, "El servidor respondió %d", code);
      err = buf;
    } else {
      err = text;
    }
    return false;
  }
  return true;
}

bool SmtpClient::start(std::string& err) {
  int code = 0;
  std::string text;
  if (!read_reply(code, text, err)) return false;
  if (code != 220) {
    err = text.empty() ? std::string("El servidor no aceptó la conexión") : text;
    return false;
  }
  return true;
}

bool SmtpClient::ehlo(std::string& capabilities, std::string& err) {
  std::string text;
  int code = 0;
  if (!t_->write_all("EHLO serviciosderadiocorreo.local\r\n", err)) return false;
  if (!read_reply(code, text, err)) return false;
  if (code != 250) {
    // Fall back to HELO for old servers.
    if (!cmd("HELO serviciosderadiocorreo.local", 250, text, err)) return false;
    capabilities_.clear();
    capabilities = text;
    return true;
  }
  capabilities_ = to_upper(text);
  capabilities = text;
  return true;
}

bool SmtpClient::supports(const std::string& capability) const {
  return capabilities_.find(to_upper(capability)) != std::string::npos;
}

bool SmtpClient::start_tls(const std::string& host, std::string& err) {
  std::string text;
  if (!cmd("STARTTLS", 220, text, err)) return false;
  if (!t_->start_tls(host, err)) return false;
  capabilities_.clear();
  std::string caps;
  return ehlo(caps, err);
}

bool SmtpClient::auth(const std::string& user, const std::string& password, std::string& err) {
  std::string text;
  if (supports("AUTH") && supports("PLAIN")) {
    std::string creds;
    creds.push_back('\0');
    creds += user;
    creds.push_back('\0');
    creds += password;
    std::string line = "AUTH PLAIN " + base64_encode(creds);
    if (!t_->write_all(line + "\r\n", err)) return false;
    int code = 0;
    if (!read_reply(code, text, err)) return false;
    if (code == 334) {
      if (!cmd(base64_encode(creds), 235, text, err)) return false;
      return true;
    }
    if (code != 235) {
      err = text.empty() ? std::string("El servidor rechazó el usuario o la contraseña") : text;
      return false;
    }
    return true;
  }
  // AUTH LOGIN
  if (!cmd("AUTH LOGIN", 334, text, err)) return false;
  if (!cmd(base64_encode(user), 334, text, err)) return false;
  if (!cmd(base64_encode(password), 235, text, err)) return false;
  return true;
}

bool SmtpClient::auth_xoauth2(const std::string& user, const std::string& access_token, std::string& err) {
  std::string payload = "user=" + user + "\x01" + "auth=Bearer " + access_token + "\x01\x01";
  if (!t_->write_all("AUTH XOAUTH2 " + base64_encode(payload) + "\r\n", err)) return false;
  int code = 0;
  std::string text;
  if (!read_reply(code, text, err)) return false;
  if (code == 235) return true;
  if (code == 334) {
    // Gmail contesta con un reto cuando el permiso no vale: se cancela con una
    // línea vacía para que cierre el intercambio y diga el motivo real.
    if (!t_->write_all("\r\n", err)) return false;
    if (!read_reply(code, text, err)) return false;
    if (code == 235) return true;
  }
  err = text.empty() ? std::string("Google no aceptó el permiso") : text;
  return false;
}

bool SmtpClient::write_dot_stuffed(const std::string& message, std::string& err) {
  std::string out;
  size_t i = 0;
  bool line_start = true;
  while (i < message.size()) {
    char c = message[i];
    if (line_start && c == '.') out.push_back('.');
    if (c == '\r' && i + 1 < message.size() && message[i + 1] == '\n') {
      out += "\r\n";
      i += 2;
      line_start = true;
      continue;
    }
    if (c == '\n') {
      out += "\r\n";
      ++i;
      line_start = true;
      continue;
    }
    out.push_back(c);
    line_start = false;
    ++i;
  }
  if (!out.empty() && out.back() != '\n') out += "\r\n";
  out += ".\r\n";
  return t_->write_all(out, err);
}

bool SmtpClient::send_mail(const std::string& from, const std::vector<std::string>& recipients,
                           const std::string& message, std::string& err) {
  std::string text;
  if (!cmd("MAIL FROM:<" + from + ">", 250, text, err)) return false;
  for (const auto& r : recipients) {
    if (!cmd("RCPT TO:<" + r + ">", 250, text, err)) return false;
  }
  if (!cmd("DATA", 354, text, err)) return false;
  if (!write_dot_stuffed(message, err)) return false;
  int code = 0;
  if (!read_reply(code, text, err)) return false;
  if (code != 250) {
    err = text.empty() ? std::string("El servidor no aceptó el mensaje") : text;
    return false;
  }
  return true;
}

bool SmtpClient::quit(std::string& err) {
  std::string text;
  return cmd("QUIT", 221, text, err);
}

}  // namespace src
