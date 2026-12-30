#include "test_common.h"
#include "../core/oauth.h"

using namespace src;

int main() {
  // SHA-256 conocido (FIPS 180-2).
  {
    std::string d = sha256("abc");
    std::string hex;
    const char* h = "0123456789abcdef";
    for (unsigned char c : d) { hex += h[c >> 4]; hex += h[c & 0xf]; }
    eq(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 de abc");
  }
  check(sha256("").size() == 32, "sha256 vacio mide 32");

  // PKCE: el reto es el sha256 en base64url, sin relleno ni +/.
  {
    std::string v = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
    eq(oauth_code_challenge(v), "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM", "reto PKCE de ejemplo");
  }
  {
    std::string v = oauth_code_verifier();
    check(v.find('=') == std::string::npos, "comprobante sin relleno");
    check(v.find('+') == std::string::npos, "comprobante sin mas");
    check(v.find('/') == std::string::npos, "comprobante sin barra");
    check(v.size() >= 43, "comprobante suficientemente largo");
    check(v != oauth_code_verifier(), "dos comprobantes distintos");
  }

  // Dirección de autorización.
  {
    std::string u = oauth_auth_url("123-abc.apps.googleusercontent.com", "http://127.0.0.1:8765/oauth2callback",
                                   "https://mail.google.com/", "estado1", "reto1", "ruben@gmail.com");
    check(starts_with(u, "https://accounts.google.com/o/oauth2/v2/auth?"), "empieza por la dirección de Google");
    check(u.find("client_id=123-abc.apps.googleusercontent.com") != std::string::npos, "lleva el cliente");
    check(u.find("scope=https%3A%2F%2Fmail.google.com%2F") != std::string::npos, "lleva el permiso codificado");
    check(u.find("code_challenge_method=S256") != std::string::npos, "usa PKCE S256");
    check(u.find("access_type=offline") != std::string::npos, "pide permiso duradero");
    check(u.find("state=estado1") != std::string::npos, "lleva el estado");
    check(u.find("login_hint=ruben%40gmail.com") != std::string::npos, "sugiere la cuenta");
  }

  // Lectura de la vuelta del navegador.
  {
    std::string code, state;
    check(oauth_parse_callback("/oauth2callback?code=4%2F0AX4XfWjABC%2Bdef&state=xyz", code, state), "lee el codigo");
    eq(code, "4/0AX4XfWjABC+def", "codigo decodificado");
    eq(state, "xyz", "estado leido");
    std::string c2, s2;
    check(!oauth_parse_callback("/favicon.ico", c2, s2), "sin consulta no hay codigo");
    check(!oauth_parse_callback("/oauth2callback?error=access_denied", c2, s2), "un error no es un codigo");
  }

  // Cuerpos de las peticiones.
  {
    std::string b = oauth_body_authorization_code("cid", "secreto", "4/abc", "verif", "http://127.0.0.1:8765/oauth2callback");
    check(b.find("grant_type=authorization_code") == 0, "tipo de concesion");
    check(b.find("code=4%2Fabc") != std::string::npos, "codigo codificado");
    check(b.find("client_secret=secreto") != std::string::npos, "lleva el secreto");
    check(b.find("code_verifier=verif") != std::string::npos, "lleva el comprobante");
    std::string r = oauth_body_refresh("cid", "secreto", "1//refresco");
    check(r.find("grant_type=refresh_token") == 0, "renovacion");
    check(r.find("refresh_token=1%2F%2Frefresco") != std::string::npos, "token de renovacion codificado");
  }

  // Respuesta del servidor de tokens.
  {
    std::string json =
        "{\n  \"access_token\": \"ya29.a0Af\",\n  \"expires_in\": 3599,\n"
        "  \"refresh_token\": \"1//0gRefresh\",\n  \"scope\": \"https://mail.google.com/\",\n"
        "  \"token_type\": \"Bearer\"\n}";
    OAuthTokens t;
    std::string err;
    check(oauth_parse_tokens(json, t, err), "lee los tokens");
    eq(t.access_token, "ya29.a0Af", "token de acceso");
    eq(t.refresh_token, "1//0gRefresh", "token de renovacion");
    check(t.expires_in == 3599, "caducidad");
    eq(t.token_type, "Bearer", "tipo");

    OAuthTokens t2;
    std::string err2;
    check(!oauth_parse_tokens("{\"error\":\"invalid_grant\",\"error_description\":\"Bad Request\"}", t2, err2),
        "un error no es un token");
    check(err2.find("invalid_grant") != std::string::npos, "el error se cuenta");
  }
  return 0;
}
