#include "mime.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include "util.h"

namespace src {

std::vector<Header> parse_headers(const std::string& block) {
  std::vector<Header> out;
  std::string line;
  std::vector<std::string> lines = split(block, '\n');
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string l = lines[i];
    if (!l.empty() && l.back() == '\r') l.pop_back();
    if (l.empty()) break;
    if ((l[0] == ' ' || l[0] == '\t') && !out.empty()) {
      out.back().value += " " + trim(l);
      continue;
    }
    size_t c = l.find(':');
    if (c == std::string::npos) continue;
    Header h;
    h.name = l.substr(0, c);
    h.value = trim(l.substr(c + 1));
    out.push_back(h);
  }
  return out;
}

std::string Part::header(const std::string& name) const {
  std::string want = to_lower(name);
  for (const auto& h : headers)
    if (to_lower(h.name) == want) return h.value;
  return std::string();
}

// Parses "type/subtype; name=value; name="quoted value"" parameters.
static void parse_params(const std::string& value, std::string* main, std::vector<std::pair<std::string, std::string>>* params) {
  size_t semi = value.find(';');
  std::string head = trim(semi == std::string::npos ? value : value.substr(0, semi));
  if (main) *main = to_lower(head);
  size_t i = (semi == std::string::npos) ? value.size() : semi;
  while (i < value.size()) {
    ++i;  // skip ';'
    while (i < value.size() && std::isspace((unsigned char)value[i])) ++i;
    size_t eq = value.find('=', i);
    if (eq == std::string::npos) break;
    std::string name = to_lower(trim(value.substr(i, eq - i)));
    size_t j = eq + 1;
    while (j < value.size() && std::isspace((unsigned char)value[j])) ++j;
    std::string val;
    if (j < value.size() && value[j] == '"') {
      ++j;
      while (j < value.size() && value[j] != '"') {
        if (value[j] == '\\' && j + 1 < value.size()) ++j;
        val.push_back(value[j]);
        ++j;
      }
      if (j < value.size()) ++j;  // closing quote
    } else {
      size_t end = value.find(';', j);
      val = trim(value.substr(j, end == std::string::npos ? std::string::npos : end - j));
      j = (end == std::string::npos) ? value.size() : end;
    }
    if (params) params->push_back({name, val});
    i = j;
  }
}

std::string Part::media_type() const {
  std::string v = header("Content-Type");
  if (v.empty()) return "text/plain";
  std::string main;
  parse_params(v, &main, nullptr);
  if (main.empty()) return "text/plain";
  return main;
}

std::string Part::param(const std::string& name) const {
  std::string v = header("Content-Type");
  if (v.empty()) return std::string();
  std::string main;
  std::vector<std::pair<std::string, std::string>> params;
  parse_params(v, &main, &params);
  std::string want = to_lower(name);
  for (const auto& p : params)
    if (p.first == want) return p.second;
  return std::string();
}

std::string Part::disposition() const {
  std::string v = header("Content-Disposition");
  if (v.empty()) return std::string();
  std::string main;
  parse_params(v, &main, nullptr);
  return main;
}

std::string Part::filename() const {
  std::string v = header("Content-Disposition");
  std::string name;
  if (!v.empty()) {
    std::string main;
    std::vector<std::pair<std::string, std::string>> params;
    parse_params(v, &main, &params);
    for (const auto& p : params) {
      if (p.first == "filename") { name = p.second; break; }
      if (p.first == "filename*" && name.empty()) {
        // RFC 2231: charset'lang'percent-encoded
        std::string s = p.second;
        size_t q1 = s.find('\'');
        size_t q2 = (q1 == std::string::npos) ? std::string::npos : s.find('\'', q1 + 1);
        if (q2 != std::string::npos) {
          std::string cs = s.substr(0, q1);
          std::string enc = s.substr(q2 + 1);
          name = utf8_from_charset(qp_decode(enc), cs);
        }
      }
    }
  }
  if (name.empty()) name = param("name");
  return decode_rfc2047(name);
}

bool Part::is_multipart() const { return istarts_with(media_type(), "multipart/"); }

bool Part::is_text() const { return istarts_with(media_type(), "text/"); }

std::string Part::decoded_body() const {
  std::string cte = to_lower(trim(header("Content-Transfer-Encoding")));
  std::string raw = body;
  if (cte == "base64") raw = base64_decode(raw);
  else if (cte == "quoted-printable") raw = qp_decode(raw);
  if (is_text()) {
    std::string cs = param("charset");
    return utf8_from_charset(raw, cs);
  }
  return raw;
}

// Splits a multipart body on its boundary. Returns the raw parts in order.
static std::vector<std::string> split_multipart(const std::string& body, const std::string& boundary) {
  std::vector<std::string> out;
  if (boundary.empty()) return out;
  const std::string dash = "--" + boundary;
  size_t pos = body.find(dash);
  while (pos != std::string::npos) {
    size_t line_end = body.find('\n', pos);
    if (line_end == std::string::npos) break;
    // Closing delimiter?
    std::string rest = body.substr(pos + dash.size(), line_end - pos - dash.size());
    if (starts_with(rest, "--")) break;
    size_t start = line_end + 1;
    size_t next = body.find("\n" + dash, start - 1);
    size_t end;
    if (next == std::string::npos) end = body.size();
    else end = next + 1;  // start of the "\n--boundary" line, exclusive of the newline
    std::string piece = body.substr(start, end - start);
    // Trim the CRLF that belongs to the delimiter line.
    if (!piece.empty() && piece.back() == '\n') piece.pop_back();
    if (!piece.empty() && piece.back() == '\r') piece.pop_back();
    out.push_back(piece);
    if (next == std::string::npos) break;
    pos = next + 1;
  }
  return out;
}

Part parse_entity(const std::string& raw) {
  size_t sep = raw.find("\r\n\r\n");
  size_t seplen = 4;
  if (sep == std::string::npos) {
    sep = raw.find("\n\n");
    seplen = 2;
  }
  if (sep == std::string::npos) return parse_part(raw, std::string());
  return parse_part(raw.substr(0, sep), raw.substr(sep + seplen));
}

Part parse_part(const std::string& headers_block, const std::string& body) {
  Part p;
  p.headers = parse_headers(headers_block);
  p.body = body;
  if (p.is_multipart()) {
    std::string boundary = p.param("boundary");
    for (const auto& piece : split_multipart(body, boundary)) p.parts.push_back(parse_entity(piece));
  }
  return p;
}

static void walk(const Part& p, Message& m, bool& got_text, bool& got_html) {
  if (p.is_multipart()) {
    for (const auto& c : p.parts) walk(c, m, got_text, got_html);
    return;
  }
  std::string disp = p.disposition();
  std::string fname = p.filename();
  bool is_attachment = (disp == "attachment") || (!fname.empty() && disp != "inline" && !p.is_text());
  if (is_attachment) {
    Attachment a;
    a.filename = fname.empty() ? "adjunto" : fname;
    a.media_type = p.media_type();
    a.data = p.decoded_body();
    m.attachments.push_back(a);
    return;
  }
  std::string mt = p.media_type();
  if (mt == "text/plain" && !got_text) {
    m.body_text = p.decoded_body();
    got_text = true;
  } else if (mt == "text/html" && !got_html) {
    m.body_html = p.decoded_body();
    got_html = true;
  } else if (!fname.empty()) {
    Attachment a;
    a.filename = fname;
    a.media_type = mt;
    a.data = p.decoded_body();
    m.attachments.push_back(a);
  }
}

Message parse_message(const std::string& raw) {
  Part root = parse_entity(raw);
  Message m;
  m.subject = decode_rfc2047(root.header("Subject"));
  m.from = decode_rfc2047(root.header("From"));
  m.to = decode_rfc2047(root.header("To"));
  m.cc = decode_rfc2047(root.header("Cc"));
  m.date = root.header("Date");
  m.message_id = trim(root.header("Message-ID"));
  m.reply_to = decode_rfc2047(root.header("Reply-To"));
  bool got_text = false, got_html = false;
  walk(root, m, got_text, got_html);
  if (!got_text && got_html) m.body_text = html_to_text(m.body_html);
  return m;
}

std::string decode_html_entities(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '&') { out.push_back(s[i]); continue; }
    size_t semi = s.find(';', i);
    if (semi == std::string::npos || semi - i > 10) { out.push_back(s[i]); continue; }
    std::string ent = s.substr(i + 1, semi - i - 1);
    // Latin-1 and typographic entities that show up in real mail.
    struct Named { const char* name; unsigned cp; };
    static const Named kNamed[] = {
        {"aacute", 0xE1}, {"eacute", 0xE9}, {"iacute", 0xED}, {"oacute", 0xF3}, {"uacute", 0xFA},
        {"Aacute", 0xC1}, {"Eacute", 0xC9}, {"Iacute", 0xCD}, {"Oacute", 0xD3}, {"Uacute", 0xDA},
        {"ntilde", 0xF1}, {"Ntilde", 0xD1}, {"uuml", 0xFC}, {"Uuml", 0xDC}, {"ouml", 0xF6},
        {"Ouml", 0xD6}, {"auml", 0xE4}, {"Auml", 0xC4}, {"euml", 0xEB}, {"iuml", 0xEF},
        {"ccedil", 0xE7}, {"Ccedil", 0xC7}, {"szlig", 0xDF}, {"iquest", 0xBF}, {"iexcl", 0xA1},
        {"laquo", 0xAB}, {"raquo", 0xBB}, {"mdash", 0x2014}, {"ndash", 0x2013}, {"hellip", 0x2026},
        {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"bull", 0x2022},
        {"deg", 0xB0}, {"euro", 0x20AC}, {"copy", 0xA9}, {"reg", 0xAE}, {"middot", 0xB7},
        {"ordf", 0xAA}, {"ordm", 0xBA}, {"frac12", 0xBD}, {"times", 0xD7}, {"shy", 0xAD}};
    unsigned named_cp = 0;
    for (const auto& n : kNamed)
      if (ent == n.name) { named_cp = n.cp; break; }
    if (named_cp) {
      unsigned cp = named_cp;
      if (cp < 0x80) out.push_back((char)cp);
      else if (cp < 0x800) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
      } else {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
      }
      i = semi;
      continue;
    }
    if (ent == "amp") out.push_back('&');
    else if (ent == "lt") out.push_back('<');
    else if (ent == "gt") out.push_back('>');
    else if (ent == "quot") out.push_back('"');
    else if (ent == "apos") out.push_back('\'');
    else if (ent == "nbsp") out.push_back(' ');
    else if (!ent.empty() && ent[0] == '#') {
      unsigned cp = 0;
      if (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X')) cp = (unsigned)strtoul(ent.c_str() + 2, nullptr, 16);
      else cp = (unsigned)strtoul(ent.c_str() + 1, nullptr, 10);
      if (cp && cp < 0x80) out.push_back((char)cp);
      else if (cp < 0x800) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
      } else if (cp < 0x10000) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
      }
    } else { out.push_back(s[i]); continue; }
    i = semi;
  }
  return out;
}

static bool alfanum(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// Valor de un atributo dentro de una etiqueta ya pasada a minusculas.
static std::string atributo(const std::string& tag, const std::string& nombre) {
  std::string low = to_lower(tag);
  std::string clave = nombre + "=";
  size_t p = low.find(clave);
  while (p != std::string::npos) {
    bool suelto = (p == 0) || !(alfanum(low[p - 1]) || low[p - 1] == '-');
    if (suelto) break;
    p = low.find(clave, p + 1);
  }
  if (p == std::string::npos) return "";
  size_t v = p + clave.size();
  if (v >= tag.size()) return "";
  std::string out;
  if (tag[v] == '"' || tag[v] == '\'') {
    char q = tag[v++];
    size_t e = tag.find(q, v);
    if (e == std::string::npos) e = tag.size();
    out = tag.substr(v, e - v);
  } else {
    size_t e = tag.find_first_of(" \t\r\n", v);
    if (e == std::string::npos) e = tag.size();
    out = tag.substr(v, e - v);
  }
  return decode_html_entities(out);
}

std::string html_to_text(const std::string& html, std::vector<std::string>* enlaces) {
  std::string out;
  std::string lower = to_lower(html);
  size_t i = 0;
  size_t ancla_inicio = std::string::npos;
  std::string ancla_href;
  while (i < html.size()) {
    char c = html[i];
    if (c != '<') { out.push_back(c); ++i; continue; }
    size_t close = html.find('>', i);
    if (close == std::string::npos) break;
    std::string tag_orig = trim(html.substr(i + 1, close - i - 1));
    std::string tag = to_lower(tag_orig);
    bool cierre = !tag.empty() && tag[0] == '/';
    std::string cuerpo_tag = cierre ? trim(tag.substr(1)) : tag;
    // Cut attributes for the comparison.
    size_t sp = cuerpo_tag.find_first_of(" \t\r\n/");
    std::string name = (sp == std::string::npos) ? cuerpo_tag : cuerpo_tag.substr(0, sp);
    if (cierre) {
      // Al cerrar un enlace, se apunta la direccion si el texto no era ya la
      // direccion: asi los correos en HTML dejan ver y copiar el enlace.
      if (name == "a" && ancla_inicio != std::string::npos) {
        std::string visible = trim(out.substr(ancla_inicio));
        if (!ancla_href.empty()) {
          std::string href = ancla_href;
          if (to_lower(href).rfind("mailto:", 0) == 0) href = href.substr(7);
          bool igual = to_lower(trim(visible)) == to_lower(href);
          if (visible.empty()) {
            out += href;
          } else if (!igual) {
            out += " <" + href + ">";
          }
          if (enlaces && to_lower(ancla_href).rfind("http", 0) == 0) {
            bool ya = false;
            for (const auto& e : *enlaces)
              if (to_lower(e) == to_lower(ancla_href)) ya = true;
            if (!ya) enlaces->push_back(ancla_href);
          }
        }
        ancla_inicio = std::string::npos;
        ancla_href.clear();
      }
      i = close + 1;
      continue;
    }
    if (name == "br" || name == "p" || name == "div" || name == "tr" || name == "li" ||
        name == "h1" || name == "h2" || name == "h3" || name == "h4" || name == "blockquote") {
      if (!out.empty() && out.back() != '\n') out.push_back('\n');
    } else if (name == "td" || name == "th") {
      if (!out.empty() && out.back() != '\n' && out.back() != ' ') out.push_back(' ');
    } else if (name == "a") {
      ancla_href = atributo(tag_orig, "href");
      ancla_inicio = out.size();
    } else if (name == "style" || name == "script" || name == "head") {
      // Skip the element content entirely.
      std::string endtag = "</" + name;
      size_t e = lower.find(endtag, close);
      if (e == std::string::npos) { i = html.size(); break; }
      size_t e2 = html.find('>', e);
      i = (e2 == std::string::npos) ? html.size() : e2 + 1;
      continue;
    }
    i = close + 1;
  }
  out = decode_html_entities(out);
  // Collapse runs of blank lines and trailing spaces.
  std::string cleaned;
  int blank = 0;
  for (size_t k = 0; k < out.size(); ++k) {
    char c = out[k];
    if (c == '\r') continue;
    if (c == '\n') {
      size_t j = cleaned.size();
      while (j > 0 && (cleaned[j - 1] == ' ' || cleaned[j - 1] == '\t')) cleaned.pop_back(), --j;
      ++blank;
      if (blank > 2) continue;
      cleaned.push_back('\n');
    } else {
      if (c != ' ' && c != '\t') blank = 0;
      cleaned.push_back(c);
    }
  }
  return trim(cleaned);
}

// Caracteres con los que puede seguir una direccion partida en dos lineas.
static bool sigue_url(char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '/' || c == '%' ||
         c == '&' || c == '=' || c == '?' || c == '-' || c == '_' || c == '.' ||
         c == '~' || c == '+' || c == '#';
}

static bool corta_url(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '<' || c == '>' ||
         c == '"' || c == '\'';
}

std::string unir_urls_partidas(const std::string& texto) {
  std::string low = to_lower(texto);
  std::string out;
  size_t i = 0;
  while (i < texto.size()) {
    size_t mejor = std::string::npos;
    for (const char* pre : {"https://", "http://", "www."}) {
      size_t p = low.find(pre, i);
      if (p != std::string::npos && (mejor == std::string::npos || p < mejor)) mejor = p;
    }
    if (mejor == std::string::npos) {
      out.append(texto, i, std::string::npos);
      break;
    }
    out.append(texto, i, mejor - i);
    size_t j = mejor;
    std::string url;
    while (j < texto.size() && !corta_url(texto[j])) {
      url.push_back(texto[j]);
      ++j;
    }
    // Si la direccion acaba justo al final de la linea y la siguiente empieza
    // como una continuacion (minuscula, numero o signo), se pega.
    while (j < texto.size() && (texto[j] == '\r' || texto[j] == '\n')) {
      size_t k = j;
      while (k < texto.size() && (texto[k] == '\r' || texto[k] == '\n')) ++k;
      if (k >= texto.size() || !sigue_url(texto[k])) break;
      size_t f = k;
      while (f < texto.size() && !corta_url(texto[f])) ++f;
      if (f - k < 2) break;
      std::string siguiente = texto.substr(k, f - k);
      bool signo = false;
      for (char c : siguiente)
        if (c == '/' || c == '.' || c == '-' || c == '_' || c == '=' || c == '?' ||
            c == '&' || c == '%' || c == '+' || c == '#')
          signo = true;
      char ult = url.empty() ? ' ' : url.back();
      bool por_signo = !alfanum(ult);
      // Una palabra corriente detras de una direccion completa no se pega;
      // una continuacion cortada a mitad si (sin mayuscula, sin acentos y con
      // la ultima parte de la ruta sin punto).
      bool solo_minusculas = siguiente.size() >= 3;
      for (char c : siguiente) {
        bool vale = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '/' || c == '-';
        if (!vale) solo_minusculas = false;
      }
      size_t barra = url.rfind('/');
      std::string ultima_parte = (barra == std::string::npos) ? url : url.substr(barra + 1);
      bool sin_punto = ultima_parte.find('.') == std::string::npos;
      if (!signo && !por_signo && !(solo_minusculas && sin_punto)) break;
      url += siguiente;
      j = f;
    }
    out += url;
    i = j;
  }
  return out;
}

std::vector<std::string> sacar_enlaces(const std::string& texto) {
  std::vector<std::string> out;
  std::string junto = unir_urls_partidas(texto);
  std::string low = to_lower(junto);
  size_t i = 0;
  while (i < low.size()) {
    size_t mejor = std::string::npos;
    for (const char* pre : {"https://", "http://", "www."}) {
      size_t p = low.find(pre, i);
      if (p != std::string::npos && (mejor == std::string::npos || p < mejor)) mejor = p;
    }
    if (mejor == std::string::npos) break;
    size_t j = mejor;
    std::string url;
    while (j < junto.size() && !corta_url(junto[j])) {
      url.push_back(junto[j]);
      ++j;
    }
    while (!url.empty() && (url.back() == '.' || url.back() == ',' || url.back() == ';' ||
                            url.back() == ')' || url.back() == ':'))
      url.pop_back();
    if (url.size() > 8) {
      std::string completa = (to_lower(url).rfind("www.", 0) == 0) ? ("http://" + url) : url;
      bool ya = false;
      for (const auto& e : out)
        if (to_lower(e) == to_lower(completa)) ya = true;
      if (!ya) out.push_back(completa);
    }
    i = (j > mejor) ? j : mejor + 1;
  }
  return out;
}

std::string format_rfc2822_date(long long unix_seconds) {
  time_t t = (time_t)unix_seconds;
  struct tm tmv;
#ifdef _WIN32
  gmtime_s(&tmv, &t);
#else
  gmtime_r(&t, &tmv);
#endif
  static const char* kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  char buf[64];
  snprintf(buf, sizeof buf, "%s, %02d %s %04d %02d:%02d:%02d +0000",
           kDays[tmv.tm_wday % 7], tmv.tm_mday, kMonths[tmv.tm_mon % 12],
           tmv.tm_year + 1900, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
  return buf;
}

static std::string encode_header_value(const std::string& v, const std::string& name) {
  return is_ascii(v) ? v : encode_rfc2047(v, name);
}

std::string build_message(const OutgoingMessage& m, const std::string& date_rfc2822,
                          const std::string& message_id) {
  std::string out;
  out += "From: " + m.from + "\r\n";
  out += "To: " + m.to + "\r\n";
  if (!m.cc.empty()) out += "Cc: " + m.cc + "\r\n";
  if (!m.reply_to.empty()) out += "Reply-To: " + m.reply_to + "\r\n";
  out += "Subject: " + encode_header_value(m.subject, "Subject") + "\r\n";
  out += "Date: " + date_rfc2822 + "\r\n";
  out += "Message-ID: " + message_id + "\r\n";
  if (!m.in_reply_to.empty()) out += "In-Reply-To: " + m.in_reply_to + "\r\n";
  if (!m.references.empty()) out += "References: " + m.references + "\r\n";
  out += "MIME-Version: 1.0\r\n";

  std::string body = m.body;
  // Normalise to CRLF.
  std::string norm;
  for (size_t i = 0; i < body.size(); ++i) {
    if (body[i] == '\r') continue;
    if (body[i] == '\n') norm += "\r\n";
    else norm.push_back(body[i]);
  }
  bool text_needs_encoding = !is_ascii(norm);

  if (m.attachments.empty()) {
    out += "Content-Type: text/plain; charset=UTF-8\r\n";
    out += std::string("Content-Transfer-Encoding: ") + (text_needs_encoding ? "quoted-printable" : "8bit") + "\r\n";
    out += "\r\n";
    out += text_needs_encoding ? qp_encode(norm) : norm;
    return out;
  }

  std::string boundary = "=_src_" + message_id.substr(0, 24);
  for (char& c : boundary)
    if (!isalnum((unsigned char)c)) c = '-';
  out += "Content-Type: multipart/mixed; boundary=\"" + boundary + "\"\r\n";
  out += "\r\n";
  out += "--" + boundary + "\r\n";
  out += "Content-Type: text/plain; charset=UTF-8\r\n";
  out += std::string("Content-Transfer-Encoding: ") + (text_needs_encoding ? "quoted-printable" : "8bit") + "\r\n";
  out += "\r\n";
  out += text_needs_encoding ? qp_encode(norm) : norm;
  out += "\r\n";
  for (const auto& a : m.attachments) {
    std::string mt = a.media_type.empty() ? "application/octet-stream" : a.media_type;
    std::string fname = a.filename.empty() ? "adjunto" : a.filename;
    out += "--" + boundary + "\r\n";
    out += "Content-Type: " + mt + "\r\n";
    out += "Content-Disposition: attachment; filename=\"" + fname + "\"\r\n";
    out += "Content-Transfer-Encoding: base64\r\n";
    out += "\r\n";
    out += base64_wrap(a.data, 76);
  }
  out += "--" + boundary + "--\r\n";
  return out;
}

}  // namespace src
