// Accounts, settings and the scheduled-send queue, stored under %APPDATA%.
// Passwords never touch disk in clear: DPAPI (per user) + base64.
#pragma once
#include <string>
#include <vector>

namespace win {

struct AccountConfig {
  std::string name;
  std::string email;
  std::string user;
  std::string password;  // in memory only
  std::string imap_host;
  int imap_port = 993;
  bool imap_ssl = true;
  std::string smtp_host;
  int smtp_port = 465;
  bool smtp_ssl = true;
  bool smtp_starttls = false;
  bool enabled = true;
  bool auto_check = true;   // comprobar el correo sola
  int check_minutes = 3;    // cada cuantos minutos (0 = no comprobar)
  unsigned last_uid = 0;  // newest message already announced
  // Gmail con OAuth: en vez de contraseña de aplicación se guarda un token de
  // renovación (cifrado en disco con DPAPI) y se piden tokens de acceso.
  bool oauth = false;
  std::string refresh_token;  // in memory only; saved protected
};

struct Settings {
  int check_minutes = 3;
  bool notify = true;
  bool close_to_tray = true;
  bool start_hidden = false;
  bool descargar_todo = true;  // al abrir una carpeta, bajar todos los mensajes
};

struct ScheduledMail {
  std::string account_email;
  std::string to;
  std::string cc;
  std::string subject;
  std::string body;
  std::vector<std::string> files;
  long long due = 0;  // unix seconds
};

std::string app_dir();
std::vector<AccountConfig> load_accounts();
void save_accounts(const std::vector<AccountConfig>& accounts);
Settings load_settings();
void save_settings(const Settings& s);
std::vector<ScheduledMail> load_outbox();
void save_outbox(const std::vector<ScheduledMail>& items);

std::string protect_secret(const std::string& plain);
std::string unprotect_secret(const std::string& stored);

// Fills the usual servers for the big providers and for his own domains.
void preset_for_email(const std::string& email, AccountConfig& c);

}  // namespace win
