// Autorización de Google desde la app: abre el navegador, escucha la vuelta en
// 127.0.0.1 y cambia el código por tokens. Sin contraseña de aplicación.
#pragma once
#include <string>

namespace win {

struct GoogleAuthResult {
  bool ok = false;
  std::string access_token;
  std::string refresh_token;
  long expires_in = 0;
  std::string error;
};

// Proceso completo. Bloquea hasta que el usuario autoriza o se agota el tiempo.
// Debe llamarse desde un hilo aparte, nunca desde el hilo de la ventana.
GoogleAuthResult google_authorize(const std::string& email_sugerido, int timeout_seconds = 300);

// Cambia el token de renovación por uno de acceso nuevo.
bool google_refresh(const std::string& refresh_token, std::string& access_token, long& expires_in,
                    std::string& err);

// POST x-www-form-urlencoded a un servidor HTTPS. Devuelve el cuerpo de la respuesta.
bool https_post_form(const std::string& host, const std::string& path, const std::string& body,
                     std::string& response, std::string& err);

}  // namespace win
