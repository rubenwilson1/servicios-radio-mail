// OAuth de Google con el navegador del sistema y un receptor en 127.0.0.1.
// Sin dependencias: SChannel para el HTTPS y winsock para el receptor.
#include "oauth_flow.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "../core/oauth.h"
#include "../core/util.h"
#include "oauth_secret.h"
#include "transport_schannel.h"

namespace win {
namespace {

const char* kAuthHost = "oauth2.googleapis.com";
const char* kAuthPath = "/token";
const char* kScope = "https://mail.google.com/";
const char* kClientId =
    "8925872399-8g4sfs1nk8rvmdpoik8fe70rsq6kve6j.apps.googleusercontent.com";

std::string wide_to_utf8(const std::wstring& w) {
  if (w.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string out((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &out[0], n, nullptr, nullptr);
  return out;
}

// Arranca winsock una sola vez por proceso.
bool ensure_winsock(std::string& err) {
  static bool started = false;
  static std::string why;
  if (started) return true;
  WSADATA d;
  if (WSAStartup(MAKEWORD(2, 2), &d) != 0) {
    why = "no se pudo iniciar winsock";
    err = why;
    return false;
  }
  started = true;
  return true;
}

// Decodifica el troceado (chunked) de una respuesta HTTP.
std::string dechunk(const std::string& body) {
  std::string out;
  size_t p = 0;
  while (p < body.size()) {
    size_t eol = body.find("\r\n", p);
    if (eol == std::string::npos) break;
    std::string len_str = body.substr(p, eol - p);
    size_t semi = len_str.find(';');
    if (semi != std::string::npos) len_str = len_str.substr(0, semi);
    long len = strtol(len_str.c_str(), nullptr, 16);
    if (len <= 0) break;
    p = eol + 2;
    if (p + (size_t)len > body.size()) { out += body.substr(p); break; }
    out += body.substr(p, (size_t)len);
    p += (size_t)len + 2;
  }
  return out;
}

std::string http_body(const std::string& raw) {
  size_t sep = raw.find("\r\n\r\n");
  if (sep == std::string::npos) return std::string();
  std::string head = raw.substr(0, sep);
  std::string body = raw.substr(sep + 4);
  std::string lower = src::to_lower(head);
  if (lower.find("transfer-encoding: chunked") != std::string::npos) return dechunk(body);
  return body;
}

}  // namespace

bool https_post_form(const std::string& host, const std::string& path, const std::string& body,
                     std::string& response, std::string& err) {
  SchannelTransport t;
  if (!t.open(host, 443, true, err)) return false;
  std::string req = "POST " + path + " HTTP/1.1\r\nHost: " + host + "\r\n";
  req += "Content-Type: application/x-www-form-urlencoded\r\n";
  req += "Accept: application/json\r\n";
  req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  req += "Connection: close\r\n\r\n";
  req += body;
  if (!t.write_all(req, err)) { t.close(); return false; }
  std::string raw;
  char buf[4096];
  for (;;) {
    int n = t.read_some(buf, (int)sizeof(buf), err);
    if (n < 0) { t.close(); return false; }
    if (n == 0) break;
    raw.append(buf, (size_t)n);
    if (raw.size() > 1024 * 1024) break;
  }
  t.close();
  if (raw.empty()) {
    err = "respuesta vacia del servidor";
    return false;
  }
  response = http_body(raw);
  if (response.empty()) {
    err = "respuesta sin cuerpo del servidor";
    return false;
  }
  return true;
}

namespace {

// Espera la vuelta del navegador en el puerto ya abierto.
bool wait_for_callback(SOCKET listener, int timeout_seconds, std::string& target, std::string& err) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(listener, &set);
  timeval tv;
  tv.tv_sec = timeout_seconds;
  tv.tv_usec = 0;
  int ready = select((int)listener + 1, &set, nullptr, nullptr, &tv);
  if (ready <= 0) {
    err = "se acabo el tiempo de espera sin que el navegador volviera";
    return false;
  }
  SOCKET c = accept(listener, nullptr, nullptr);
  if (c == INVALID_SOCKET) {
    err = "no se pudo aceptar la conexion del navegador";
    return false;
  }
  std::string req;
  char buf[2048];
  for (;;) {
    int n = recv(c, buf, (int)sizeof(buf), 0);
    if (n <= 0) break;
    req.append(buf, (size_t)n);
    if (req.find("\r\n\r\n") != std::string::npos || req.size() > 16384) break;
  }
  // Primera línea: GET /oauth2callback?code=... HTTP/1.1
  size_t sp1 = req.find(' ');
  size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : req.find(' ', sp1 + 1);
  if (sp1 == std::string::npos || sp2 == std::string::npos) {
    closesocket(c);
    err = "el navegador no envio una peticion valida";
    return false;
  }
  target = req.substr(sp1 + 1, sp2 - sp1 - 1);

  const char* html =
      "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n"
      "<!doctype html><html lang=\"es\"><head><meta charset=\"utf-8\"><title>Servicios de Radio "
      "Mail</title></head><body style=\"font-family:Segoe UI,Arial,sans-serif;margin:3em\">"
      "<h1>Listo</h1><p>La cuenta ya esta autorizada. Puedes cerrar esta ventana y volver a "
      "Servicios de Radio Mail.</p></body></html>";
  send(c, html, (int)strlen(html), 0);
  closesocket(c);
  return true;
}

}  // namespace

GoogleAuthResult google_authorize(const std::string& email_sugerido, int timeout_seconds) {
  GoogleAuthResult res;
  std::string err;
  if (!ensure_winsock(err)) { res.error = err; return res; }

  SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) {
    res.error = "no se pudo abrir el puerto de espera";
    return res;
  }
  sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;  // el sistema elige uno libre
  if (bind(listener, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
    closesocket(listener);
    res.error = "no se pudo abrir el puerto de espera";
    return res;
  }
  if (listen(listener, 1) == SOCKET_ERROR) {
    closesocket(listener);
    res.error = "no se pudo escuchar en el puerto de espera";
    return res;
  }
  int len = sizeof(addr);
  getsockname(listener, (sockaddr*)&addr, &len);
  int port = ntohs(addr.sin_port);

  std::string redirect = "http://127.0.0.1:" + std::to_string(port) + "/oauth2callback";
  std::string verifier = src::oauth_code_verifier();
  std::string challenge = src::oauth_code_challenge(verifier);
  std::string state = src::oauth_code_verifier();  // valor aparte, solo para emparejar
  std::string url = src::oauth_auth_url(kClientId, redirect, kScope, state, challenge, email_sugerido);

  std::wstring wurl(url.begin(), url.end());
  ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);

  std::string target;
  if (!wait_for_callback(listener, timeout_seconds, target, err)) {
    closesocket(listener);
    res.error = err;
    return res;
  }
  closesocket(listener);

  std::string code, got_state;
  if (!src::oauth_parse_callback(target, code, got_state)) {
    res.error = "la vuelta del navegador no traia el permiso";
    return res;
  }
  if (got_state != state) {
    res.error = "la vuelta del navegador no coincidia con la peticion";
    return res;
  }

  std::string body = src::oauth_body_authorization_code(kClientId, SRM_GOOGLE_CLIENT_SECRET, code,
                                                        verifier, redirect);
  std::string response;
  if (!https_post_form(kAuthHost, kAuthPath, body, response, err)) {
    res.error = err;
    return res;
  }
  src::OAuthTokens tokens;
  if (!src::oauth_parse_tokens(response, tokens, err)) {
    res.error = err;
    return res;
  }
  res.ok = true;
  res.access_token = tokens.access_token;
  res.refresh_token = tokens.refresh_token;
  res.expires_in = tokens.expires_in;
  return res;
}

bool google_refresh(const std::string& refresh_token, std::string& access_token, long& expires_in,
                    std::string& err) {
  std::string body = src::oauth_body_refresh(kClientId, SRM_GOOGLE_CLIENT_SECRET, refresh_token);
  std::string response;
  if (!https_post_form(kAuthHost, kAuthPath, body, response, err)) return false;
  src::OAuthTokens tokens;
  if (!src::oauth_parse_tokens(response, tokens, err)) return false;
  access_token = tokens.access_token;
  expires_in = tokens.expires_in;
  return true;
}

}  // namespace win
