// OAuth 2.0 para Gmail: sin librerías, igual que el resto del motor.
#include "oauth.h"

#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

#include "util.h"

namespace src {
namespace {

const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void sha256_block(uint32_t h[8], const unsigned char* p) {
  uint32_t w[64];
  for (int i = 0; i < 16; ++i)
    w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
           ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
  for (int i = 16; i < 64; ++i) {
    uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
  for (int i = 0; i < 64; ++i) {
    uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t t1 = hh + S1 + ch + K[i] + w[i];
    uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = S0 + maj;
    hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

std::string json_field(const std::string& json, const std::string& name) {
  std::string needle = "\"" + name + "\"";
  size_t p = json.find(needle);
  if (p == std::string::npos) return std::string();
  p = json.find(':', p + needle.size());
  if (p == std::string::npos) return std::string();
  ++p;
  while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\n' || json[p] == '\r')) ++p;
  if (p < json.size() && json[p] == '"') {
    ++p;
    std::string out;
    while (p < json.size() && json[p] != '"') {
      if (json[p] == '\\' && p + 1 < json.size()) {
        ++p;
        if (json[p] == 'n') out += '\n';
        else if (json[p] == 't') out += '\t';
        else out += json[p];
      } else {
        out += json[p];
      }
      ++p;
    }
    return out;
  }
  std::string num;
  while (p < json.size() && (isdigit((unsigned char)json[p]) || json[p] == '-')) num += json[p++];
  return num;
}

}  // namespace

std::string sha256(const std::string& in) {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::vector<unsigned char> msg(in.begin(), in.end());
  size_t bits = msg.size() * 8;
  msg.push_back(0x80);
  while (msg.size() % 64 != 56) msg.push_back(0);
  for (int i = 7; i >= 0; --i) msg.push_back((unsigned char)((bits >> (i * 8)) & 0xff));
  for (size_t off = 0; off < msg.size(); off += 64) sha256_block(h, &msg[off]);
  std::string out;
  for (int i = 0; i < 8; ++i) {
    out.push_back((char)((h[i] >> 24) & 0xff));
    out.push_back((char)((h[i] >> 16) & 0xff));
    out.push_back((char)((h[i] >> 8) & 0xff));
    out.push_back((char)(h[i] & 0xff));
  }
  return out;
}

std::string base64url(const std::string& in) {
  std::string b = base64_encode(in);
  std::string out;
  for (char c : b) {
    if (c == '+') out += '-';
    else if (c == '/') out += '_';
    else if (c != '=') out += c;
  }
  return out;
}

std::string url_encode(const std::string& in) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : in) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
        c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 0xf];
    }
  }
  return out;
}

std::string oauth_code_verifier() {
  std::random_device rd;
  std::string raw;
  for (int i = 0; i < 32; ++i) raw.push_back((char)(rd() & 0xff));
  return base64url(raw);  // 43 caracteres, dentro de lo que pide la norma
}

std::string oauth_code_challenge(const std::string& verifier) {
  return base64url(sha256(verifier));
}

std::string oauth_auth_url(const std::string& client_id, const std::string& redirect_uri,
                           const std::string& scope, const std::string& state,
                           const std::string& challenge, const std::string& login_hint) {
  std::string u = "https://accounts.google.com/o/oauth2/v2/auth?client_id=" + url_encode(client_id);
  u += "&redirect_uri=" + url_encode(redirect_uri);
  u += "&response_type=code";
  u += "&scope=" + url_encode(scope);
  u += "&access_type=offline&prompt=consent";
  u += "&code_challenge=" + url_encode(challenge) + "&code_challenge_method=S256";
  if (!state.empty()) u += "&state=" + url_encode(state);
  if (!login_hint.empty()) u += "&login_hint=" + url_encode(login_hint);
  return u;
}

bool oauth_parse_callback(const std::string& target, std::string& code, std::string& state) {
  size_t q = target.find('?');
  if (q == std::string::npos) return false;
  std::string query = target.substr(q + 1);
  size_t sp = query.find(' ');
  if (sp != std::string::npos) query = query.substr(0, sp);
  for (const std::string& pair : split(query, '&')) {
    size_t eq = pair.find('=');
    if (eq == std::string::npos) continue;
    std::string key = pair.substr(0, eq);
    std::string val = pair.substr(eq + 1);
    // Google devuelve el código con %2F y %2B; se decodifica lo mínimo.
    std::string dec;
    for (size_t i = 0; i < val.size(); ++i) {
      if (val[i] == '%' && i + 2 < val.size()) {
        auto hexv = [](char c) -> int {
          if (c >= '0' && c <= '9') return c - '0';
          if (c >= 'a' && c <= 'f') return c - 'a' + 10;
          if (c >= 'A' && c <= 'F') return c - 'A' + 10;
          return 0;
        };
        dec += (char)(hexv(val[i + 1]) * 16 + hexv(val[i + 2]));
        i += 2;
      } else if (val[i] == '+') {
        dec += ' ';
      } else {
        dec += val[i];
      }
    }
    if (key == "code") code = dec;
    else if (key == "state") state = dec;
  }
  return !code.empty();
}

std::string oauth_body_authorization_code(const std::string& client_id, const std::string& client_secret,
                                          const std::string& code, const std::string& verifier,
                                          const std::string& redirect_uri) {
  std::string b = "grant_type=authorization_code&code=" + url_encode(code);
  b += "&client_id=" + url_encode(client_id);
  if (!client_secret.empty()) b += "&client_secret=" + url_encode(client_secret);
  b += "&code_verifier=" + url_encode(verifier);
  b += "&redirect_uri=" + url_encode(redirect_uri);
  return b;
}

std::string oauth_body_refresh(const std::string& client_id, const std::string& client_secret,
                               const std::string& refresh_token) {
  std::string b = "grant_type=refresh_token&client_id=" + url_encode(client_id);
  if (!client_secret.empty()) b += "&client_secret=" + url_encode(client_secret);
  b += "&refresh_token=" + url_encode(refresh_token);
  return b;
}

bool oauth_parse_tokens(const std::string& json, OAuthTokens& out, std::string& err) {
  std::string e = json_field(json, "error");
  if (!e.empty()) {
    err = e;
    std::string d = json_field(json, "error_description");
    if (!d.empty()) err += ": " + d;
    return false;
  }
  out.access_token = json_field(json, "access_token");
  out.refresh_token = json_field(json, "refresh_token");
  std::string exp = json_field(json, "expires_in");
  out.expires_in = exp.empty() ? 0 : atol(exp.c_str());
  out.token_type = json_field(json, "token_type");
  out.scope = json_field(json, "scope");
  if (out.access_token.empty()) {
    err = "la respuesta no trae token de acceso";
    return false;
  }
  return true;
}

}  // namespace src
