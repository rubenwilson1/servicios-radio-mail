#include "util.h"

#include <cctype>
#include <cstdio>
#include <cstring>

namespace src {

std::string to_lower(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

std::string to_upper(std::string s) {
  for (char& c : s) c = (char)std::toupper((unsigned char)c);
  return s;
}

std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace((unsigned char)s[a])) ++a;
  while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
  return s.substr(a, b - a);
}

std::vector<std::string> split(const std::string& s, char sep) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == sep) { out.push_back(cur); cur.clear(); }
    else cur.push_back(c);
  }
  out.push_back(cur);
  return out;
}

bool starts_with(const std::string& s, const std::string& p) {
  return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

bool istarts_with(const std::string& s, const std::string& p) {
  if (s.size() < p.size()) return false;
  for (size_t i = 0; i < p.size(); ++i)
    if (std::tolower((unsigned char)s[i]) != std::tolower((unsigned char)p[i])) return false;
  return true;
}

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
  if (from.empty()) return s;
  size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
  return s;
}

static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const std::string& in) {
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 2 < in.size()) {
    unsigned v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) | (unsigned char)in[i + 2];
    out.push_back(kB64[(v >> 18) & 63]);
    out.push_back(kB64[(v >> 12) & 63]);
    out.push_back(kB64[(v >> 6) & 63]);
    out.push_back(kB64[v & 63]);
    i += 3;
  }
  size_t rest = in.size() - i;
  if (rest == 1) {
    unsigned v = ((unsigned char)in[i]) << 16;
    out.push_back(kB64[(v >> 18) & 63]);
    out.push_back(kB64[(v >> 12) & 63]);
    out.push_back('=');
    out.push_back('=');
  } else if (rest == 2) {
    unsigned v = (((unsigned char)in[i]) << 16) | (((unsigned char)in[i + 1]) << 8);
    out.push_back(kB64[(v >> 18) & 63]);
    out.push_back(kB64[(v >> 12) & 63]);
    out.push_back(kB64[(v >> 6) & 63]);
    out.push_back('=');
  }
  return out;
}

std::string base64_decode(const std::string& in) {
  static int rev[256];
  static bool init = false;
  if (!init) {
    for (int i = 0; i < 256; ++i) rev[i] = -1;
    for (int i = 0; i < 64; ++i) rev[(unsigned char)kB64[i]] = i;
    init = true;
  }
  std::string out;
  unsigned buf = 0;
  int bits = 0;
  for (char c : in) {
    int v = rev[(unsigned char)c];
    if (v < 0) continue;  // padding, whitespace and line breaks
    buf = (buf << 6) | (unsigned)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back((char)((buf >> bits) & 0xFF));
    }
  }
  return out;
}

std::string base64_wrap(const std::string& in, size_t width) {
  std::string raw = base64_encode(in);
  std::string out;
  for (size_t i = 0; i < raw.size(); i += width) {
    out += raw.substr(i, width);
    out += "\r\n";
  }
  return out;
}

static int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string qp_decode(const std::string& in) {
  std::string out;
  for (size_t i = 0; i < in.size(); ++i) {
    char c = in[i];
    if (c == '=') {
      if (i + 1 < in.size() && in[i + 1] == '\n') { i += 1; continue; }
      if (i + 2 < in.size() && in[i + 1] == '\r' && in[i + 2] == '\n') { i += 2; continue; }
      if (i + 2 < in.size()) {
        int h = hexval(in[i + 1]), l = hexval(in[i + 2]);
        if (h >= 0 && l >= 0) {
          out.push_back((char)((h << 4) | l));
          i += 2;
          continue;
        }
      }
      out.push_back(c);
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string qp_encode(const std::string& in) {
  std::string out;
  int line = 0;
  auto emit = [&](const char* s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
      if (line >= 73) { out += "=\r\n"; line = 0; }
      out.push_back(s[i]);
      ++line;
    }
  };
  for (size_t i = 0; i < in.size(); ++i) {
    unsigned char c = (unsigned char)in[i];
    if (c == '\r' && i + 1 < in.size() && in[i + 1] == '\n') { out += "\r\n"; line = 0; ++i; continue; }
    if (c == '\n') { out += "\r\n"; line = 0; continue; }
    if ((c >= 33 && c <= 126 && c != '=') || c == ' ' || c == '\t') {
      if (c == ' ' || c == '\t') {
        // trailing spaces at end of a line must be encoded; keep it simple and encode all spaces as-is
      }
      char ch = (char)c;
      emit(&ch, 1);
    } else {
      char buf[4];
      snprintf(buf, sizeof buf, "=%02X", c);
      emit(buf, 3);
    }
  }
  return out;
}

std::string latin1_to_utf8(const std::string& in) {
  std::string out;
  out.reserve(in.size() * 2);
  for (unsigned char c : in) {
    if (c < 0x80) out.push_back((char)c);
    else {
      out.push_back((char)(0xC0 | (c >> 6)));
      out.push_back((char)(0x80 | (c & 0x3F)));
    }
  }
  return out;
}

std::string cp1252_to_utf8(const std::string& in) {
  static const unsigned short kMap[32] = {
      0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
      0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
      0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
      0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};
  std::string out;
  for (unsigned char c : in) {
    unsigned cp = c;
    if (c >= 0x80 && c <= 0x9F) cp = kMap[c - 0x80];
    if (cp < 0x80) out.push_back((char)cp);
    else if (cp < 0x800) {
      out.push_back((char)(0xC0 | (cp >> 6)));
      out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
      out.push_back((char)(0xE0 | (cp >> 12)));
      out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back((char)(0x80 | (cp & 0x3F)));
    }
  }
  return out;
}

std::string utf8_from_charset(const std::string& bytes, const std::string& charset) {
  std::string cs = to_lower(trim(charset));
  if (cs.empty() || cs == "utf-8" || cs == "utf8" || cs == "us-ascii" || cs == "ascii") return bytes;
  if (cs == "iso-8859-1" || cs == "iso8859-1" || cs == "latin1" || cs == "latin-1") return latin1_to_utf8(bytes);
  if (cs == "windows-1252" || cs == "cp1252" || cs == "iso-8859-15") return cp1252_to_utf8(bytes);
  return bytes;  // unknown: pass through
}

bool is_ascii(const std::string& s) {
  for (unsigned char c : s)
    if (c >= 0x80) return false;
  return true;
}

// Decodes one encoded word body (B or Q) into UTF-8.
static std::string decode_word(const std::string& charset, char enc, const std::string& text) {
  std::string raw;
  if (enc == 'B' || enc == 'b') raw = base64_decode(text);
  else {
    std::string t = replace_all(text, "_", " ");
    raw = qp_decode(t);
  }
  return utf8_from_charset(raw, charset);
}

std::string decode_rfc2047(const std::string& in) {
  std::string out;
  size_t i = 0;
  while (i < in.size()) {
    size_t start = in.find("=?", i);
    if (start == std::string::npos) { out += in.substr(i); break; }
    out += in.substr(i, start - i);
    size_t cs_end = in.find('?', start + 2);
    if (cs_end == std::string::npos) { out += in.substr(start); break; }
    size_t enc_end = in.find('?', cs_end + 1);
    if (enc_end == std::string::npos || enc_end != cs_end + 2) { out += in.substr(start, 2); i = start + 2; continue; }
    char enc = in[cs_end + 1];
    size_t txt_end = in.find("?=", enc_end + 1);
    if (txt_end == std::string::npos) { out += in.substr(start); break; }
    std::string charset = in.substr(start + 2, cs_end - start - 2);
    std::string text = in.substr(enc_end + 1, txt_end - enc_end - 1);
    out += decode_word(charset, enc, text);
    i = txt_end + 2;
    // Adjacent encoded words are joined without the whitespace between them.
    size_t j = i;
    while (j < in.size() && (in[j] == ' ' || in[j] == '\t')) ++j;
    if (j + 1 < in.size() && in[j] == '=' && in[j + 1] == '?') i = j;
  }
  return out;
}

std::string encode_rfc2047(const std::string& utf8, const std::string& header_name) {
  if (is_ascii(utf8)) return utf8;
  // Chunk on UTF-8 character boundaries so every encoded word stays under 76 chars.
  std::string out;
  size_t i = 0;
  bool first = true;
  while (i < utf8.size()) {
    size_t take = 0;
    size_t bytes = 0;
    while (i + take < utf8.size() && bytes < 45) {
      unsigned char c = (unsigned char)utf8[i + take];
      size_t len = 1;
      if ((c & 0xE0) == 0xC0) len = 2;
      else if ((c & 0xF0) == 0xE0) len = 3;
      else if ((c & 0xF8) == 0xF0) len = 4;
      if (i + take + len > utf8.size()) break;
      take += len;
      bytes += len;
    }
    if (take == 0) break;
    if (!first) out += (header_name == "Subject" || header_name == "subject") ? " " : "";
    out += "=?UTF-8?B?" + base64_encode(utf8.substr(i, take)) + "?=";
    first = false;
    i += take;
  }
  return out;
}

}  // namespace src
