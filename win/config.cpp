#include "config.h"

#include <windows.h>
#include <wincrypt.h>
#include <shlobj.h>

#include <cstdio>
#include <fstream>
#include <sstream>

#include "../core/util.h"

namespace win {
namespace {

std::string b64(const std::string& s) { return src::base64_encode(s); }
std::string unb64(const std::string& s) { return src::base64_decode(s); }

std::string join_path(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
  char last = a.back();
  if (last == '\\' || last == '/') return a + b;
  return a + "\\" + b;
}

}  // namespace

std::string app_dir() {
  wchar_t path[MAX_PATH];
  std::string dir;
  if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, path))) {
    char utf8[MAX_PATH * 3];
    WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof utf8, nullptr, nullptr);
    dir = std::string(utf8) + "\\Servicios de Radio Mail";
  } else {
    dir = ".";
  }
  CreateDirectoryA(dir.c_str(), nullptr);
  return dir;
}

static std::string file_path(const char* name) { return join_path(app_dir(), name); }

std::string protect_secret(const std::string& plain) {
  DATA_BLOB in;
  in.pbData = (BYTE*)plain.data();
  in.cbData = (DWORD)plain.size();
  DATA_BLOB out;
  if (!CryptProtectData(&in, L"Servicios de Radio Mail", nullptr, nullptr, nullptr, 0, &out)) return std::string();
  std::string result((char*)out.pbData, out.cbData);
  LocalFree(out.pbData);
  return b64(result);
}

std::string unprotect_secret(const std::string& stored) {
  std::string raw = unb64(stored);
  if (raw.empty()) return std::string();
  DATA_BLOB in;
  in.pbData = (BYTE*)raw.data();
  in.cbData = (DWORD)raw.size();
  DATA_BLOB out;
  if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, 0, &out)) return std::string();
  std::string result((char*)out.pbData, out.cbData);
  LocalFree(out.pbData);
  return result;
}

std::vector<AccountConfig> load_accounts() {
  std::vector<AccountConfig> out;
  std::ifstream f(file_path("accounts.ini"));
  std::string line;
  AccountConfig cur;
  bool have = false;
  auto flush = [&]() {
    if (have) {
      cur.password = unprotect_secret(cur.password);
      cur.refresh_token = unprotect_secret(cur.refresh_token);
      out.push_back(cur);
    }
    cur = AccountConfig();
    have = false;
  };
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line == "[cuenta]") {
      flush();
      have = true;
      continue;
    }
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "nombre") cur.name = v;
    else if (k == "correo") cur.email = v;
    else if (k == "usuario") cur.user = v;
    else if (k == "clave") cur.password = v;
    else if (k == "imap_servidor") cur.imap_host = v;
    else if (k == "imap_puerto") cur.imap_port = atoi(v.c_str());
    else if (k == "imap_ssl") cur.imap_ssl = (v == "1");
    else if (k == "smtp_servidor") cur.smtp_host = v;
    else if (k == "smtp_puerto") cur.smtp_port = atoi(v.c_str());
    else if (k == "smtp_ssl") cur.smtp_ssl = (v == "1");
    else if (k == "smtp_starttls") cur.smtp_starttls = (v == "1");
    else if (k == "activa") cur.enabled = (v == "1");
    else if (k == "ultimo_uid") cur.last_uid = (unsigned)strtoul(v.c_str(), nullptr, 10);
    else if (k == "auto") cur.auto_check = (v == "1");
    else if (k == "minutos") cur.check_minutes = atoi(v.c_str());
    else if (k == "oauth") cur.oauth = (v == "1");
    else if (k == "renovar") cur.refresh_token = v;
  }
  flush();
  return out;
}

void save_accounts(const std::vector<AccountConfig>& accounts) {
  std::ofstream f(file_path("accounts.ini"), std::ios::trunc);
  for (const auto& a : accounts) {
    f << "[cuenta]\n";
    f << "nombre=" << a.name << "\n";
    f << "correo=" << a.email << "\n";
    f << "usuario=" << a.user << "\n";
    f << "clave=" << protect_secret(a.password) << "\n";
    f << "imap_servidor=" << a.imap_host << "\n";
    f << "imap_puerto=" << a.imap_port << "\n";
    f << "imap_ssl=" << (a.imap_ssl ? 1 : 0) << "\n";
    f << "smtp_servidor=" << a.smtp_host << "\n";
    f << "smtp_puerto=" << a.smtp_port << "\n";
    f << "smtp_ssl=" << (a.smtp_ssl ? 1 : 0) << "\n";
    f << "smtp_starttls=" << (a.smtp_starttls ? 1 : 0) << "\n";
    f << "activa=" << (a.enabled ? 1 : 0) << "\n";
    f << "ultimo_uid=" << a.last_uid << "\n";
    f << "auto=" << (a.auto_check ? 1 : 0) << "\n";
    f << "minutos=" << a.check_minutes << "\n";
    f << "oauth=" << (a.oauth ? 1 : 0) << "\n";
    f << "renovar=" << (a.refresh_token.empty() ? std::string() : protect_secret(a.refresh_token)) << "\n";
  }
}

Settings load_settings() {
  Settings s;
  std::ifstream f(file_path("ajustes.ini"));
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "minutos") s.check_minutes = atoi(v.c_str());
    else if (k == "avisos") s.notify = (v == "1");
    else if (k == "cerrar_a_bandeja") s.close_to_tray = (v == "1");
    else if (k == "empezar_oculto") s.start_hidden = (v == "1");
    else if (k == "descargar_todo") s.descargar_todo = (v == "1");
  }
  if (s.check_minutes < 1) s.check_minutes = 3;
  return s;
}

void save_settings(const Settings& s) {
  std::ofstream f(file_path("ajustes.ini"), std::ios::trunc);
  f << "minutos=" << s.check_minutes << "\n";
  f << "avisos=" << (s.notify ? 1 : 0) << "\n";
  f << "cerrar_a_bandeja=" << (s.close_to_tray ? 1 : 0) << "\n";
  f << "empezar_oculto=" << (s.start_hidden ? 1 : 0) << "\n";
  f << "descargar_todo=" << (s.descargar_todo ? 1 : 0) << "\n";
}

std::vector<ScheduledMail> load_outbox() {
  std::vector<ScheduledMail> out;
  std::ifstream f(file_path("envios_programados.ini"));
  std::string line;
  ScheduledMail cur;
  bool have = false;
  auto flush = [&]() {
    if (have) {
      cur.body = unb64(cur.body);
      out.push_back(cur);
    }
    cur = ScheduledMail();
    have = false;
  };
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line == "[envio]") {
      flush();
      have = true;
      continue;
    }
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = line.substr(0, eq), v = line.substr(eq + 1);
    if (k == "cuenta") cur.account_email = v;
    else if (k == "para") cur.to = v;
    else if (k == "cc") cur.cc = v;
    else if (k == "asunto") cur.subject = v;
    else if (k == "cuerpo") cur.body = v;
    else if (k == "fichero") cur.files.push_back(v);
    else if (k == "hora") cur.due = _atoi64(v.c_str());
  }
  flush();
  return out;
}

void save_outbox(const std::vector<ScheduledMail>& items) {
  std::ofstream f(file_path("envios_programados.ini"), std::ios::trunc);
  for (const auto& m : items) {
    f << "[envio]\n";
    f << "cuenta=" << m.account_email << "\n";
    f << "para=" << m.to << "\n";
    f << "cc=" << m.cc << "\n";
    f << "asunto=" << m.subject << "\n";
    f << "cuerpo=" << b64(m.body) << "\n";
    for (const auto& file : m.files) f << "fichero=" << file << "\n";
    f << "hora=" << m.due << "\n";
  }
}

void preset_for_email(const std::string& email, AccountConfig& c) {
  std::string domain;
  size_t at = email.find('@');
  if (at != std::string::npos) domain = src::to_lower(email.substr(at + 1));
  c.email = email;
  if (c.user.empty()) c.user = email;
  if (c.name.empty()) c.name = email;
  if (domain == "gmail.com" || domain == "googlemail.com") {
    c.imap_host = "imap.gmail.com"; c.imap_port = 993; c.imap_ssl = true;
    c.smtp_host = "smtp.gmail.com"; c.smtp_port = 465; c.smtp_ssl = true; c.smtp_starttls = false;
  } else if (domain == "outlook.com" || domain == "hotmail.com" || domain == "live.com" || domain == "msn.com") {
    c.imap_host = "outlook.office365.com"; c.imap_port = 993; c.imap_ssl = true;
    c.smtp_host = "smtp.office365.com"; c.smtp_port = 587; c.smtp_ssl = false; c.smtp_starttls = true;
  } else if (domain == "yahoo.com" || domain == "yahoo.es") {
    c.imap_host = "imap.mail.yahoo.com"; c.imap_port = 993; c.imap_ssl = true;
    c.smtp_host = "smtp.mail.yahoo.com"; c.smtp_port = 465; c.smtp_ssl = true; c.smtp_starttls = false;
  } else if (!domain.empty()) {
    // His own domains and most radio hosting: mail.<dominio> works; imap.<dominio> is the usual alternative.
    c.imap_host = "mail." + domain; c.imap_port = 993; c.imap_ssl = true;
    c.smtp_host = "mail." + domain; c.smtp_port = 465; c.smtp_ssl = true; c.smtp_starttls = false;
  }
}

}  // namespace win
