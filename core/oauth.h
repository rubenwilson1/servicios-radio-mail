// OAuth 2.0 para Gmail (XOAUTH2): lo que se puede probar sin red ni ventanas.
// Genera la dirección de autorización, el comprobante PKCE, el cuerpo de las
// peticiones al servidor de tokens y lee su respuesta.
#pragma once
#include <string>

namespace src {

struct OAuthTokens {
  std::string access_token;
  std::string refresh_token;
  long expires_in = 0;
  std::string token_type;   // "Bearer"
  std::string scope;
};

// SHA-256 en crudo (32 bytes) y su variante base64url sin relleno.
std::string sha256(const std::string& in);
std::string base64url(const std::string& in);

// PKCE (RFC 7636): comprobante aleatorio y su reto.
std::string oauth_code_verifier();
std::string oauth_code_challenge(const std::string& verifier);

// Percent-encoding de un valor para la cadena de consulta.
std::string url_encode(const std::string& in);

// Dirección que se abre en el navegador para que el usuario autorice.
std::string oauth_auth_url(const std::string& client_id, const std::string& redirect_uri,
                           const std::string& scope, const std::string& state,
                           const std::string& challenge, const std::string& login_hint = "");

// De "/oauth2callback?code=...&state=..." saca el código. Devuelve false si no hay.
bool oauth_parse_callback(const std::string& target, std::string& code, std::string& state);

// Cuerpos de las peticiones al servidor de tokens (x-www-form-urlencoded).
std::string oauth_body_authorization_code(const std::string& client_id, const std::string& client_secret,
                                          const std::string& code, const std::string& verifier,
                                          const std::string& redirect_uri);
std::string oauth_body_refresh(const std::string& client_id, const std::string& client_secret,
                               const std::string& refresh_token);

// Lee la respuesta JSON del servidor de tokens. Devuelve false y rellena err si trae error.
bool oauth_parse_tokens(const std::string& json, OAuthTokens& out, std::string& err);

}  // namespace src
