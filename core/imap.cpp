#include "imap.h"

#include <cstdlib>
#include <cstdio>

#include "mime.h"
#include "util.h"

namespace src {

std::string ImapClient::Response::all_text() const {
  std::string s;
  for (const auto& seg : segs)
    if (!seg.literal) s += seg.text;
  return s;
}

std::string ImapClient::next_tag() {
  char buf[16];
  snprintf(buf, sizeof buf, "A%04d", ++tag_counter_);
  return buf;
}

bool ImapClient::fill(std::string& err) {
  if (cancel_ && cancel_->load()) {
    err = "Descarga cancelada";
    return false;
  }
  char b[4096];
  int n = t_->read_some(b, (int)sizeof b, err);
  if (n < 0) return false;
  if (n == 0) {
    err = "La conexión se cerró";
    return false;
  }
  buf_.append(b, (size_t)n);
  return true;
}

bool ImapClient::read_line(std::string& line, std::string& err) {
  for (;;) {
    size_t p = buf_.find("\r\n");
    if (p != std::string::npos) {
      line = buf_.substr(0, p);
      buf_.erase(0, p + 2);
      return true;
    }
    if (!fill(err)) return false;
  }
}

bool ImapClient::read_exact(size_t n, std::string& out, std::string& err) {
  while (buf_.size() < n) {
    if (!fill(err)) return false;
  }
  out = buf_.substr(0, n);
  buf_.erase(0, n);
  return true;
}

bool ImapClient::send(const std::string& data, std::string& err) { return t_->write_all(data, err); }

bool ImapClient::read_response(Response& r, std::string& err) {
  r = Response();
  std::string line;
  if (!read_line(line, err)) return false;
  for (;;) {
    if (!line.empty() && line.back() == '}') {
      size_t open = line.rfind('{');
      if (open != std::string::npos) {
        std::string num = line.substr(open + 1, line.size() - open - 2);
        bool numeric = !num.empty() && num.find_first_not_of("0123456789") == std::string::npos;
        if (numeric) {
          r.segs.push_back({false, line.substr(0, open)});
          std::string lit;
          if (!read_exact((size_t)strtoul(num.c_str(), nullptr, 10), lit, err)) return false;
          r.segs.push_back({true, lit});
          if (!read_line(line, err)) return false;
          continue;
        }
      }
    }
    r.segs.push_back({false, line});
    break;
  }
  std::string text = r.all_text();
  if (starts_with(text, "* ")) {
    r.untagged = true;
    r.text = text.substr(2);
  } else if (!text.empty() && text[0] == '+') {
    r.continuation = true;
    r.text = trim(text.substr(1));
  } else {
    size_t sp = text.find(' ');
    r.tag = (sp == std::string::npos) ? text : text.substr(0, sp);
    std::string rest = (sp == std::string::npos) ? std::string() : trim(text.substr(sp + 1));
    size_t sp2 = rest.find(' ');
    r.status = to_upper(sp2 == std::string::npos ? rest : rest.substr(0, sp2));
    r.text = (sp2 == std::string::npos) ? std::string() : trim(rest.substr(sp2 + 1));
  }
  return true;
}

bool ImapClient::start(std::string& err) {
  Response r;
  if (!read_response(r, err)) return false;
  if (r.untagged && to_upper(r.status) != "OK" && !istarts_with(r.text, "OK")) {
    if (istarts_with(r.text, "BYE") || istarts_with(r.text, "NO")) {
      err = r.text;
      return false;
    }
  }
  return true;
}

bool ImapClient::command(const std::string& cmd, std::vector<Response>& untagged, std::string& err) {
  std::string tag = next_tag();
  if (!send(tag + " " + cmd + "\r\n", err)) return false;
  for (;;) {
    Response r;
    if (!read_response(r, err)) return false;
    if (r.untagged) {
      untagged.push_back(r);
      continue;
    }
    if (r.continuation) {
      // Nobody should be asking us for more data in these commands.
      send("*\r\n", err);
      continue;
    }
    if (r.tag == tag) {
      if (r.status == "OK") return true;
      err = r.text.empty() ? std::string("El servidor rechazó la orden") : r.text;
      return false;
    }
  }
}

bool ImapClient::capability(std::string& caps, std::string& err) {
  std::vector<Response> un;
  if (!command("CAPABILITY", un, err)) return false;
  for (const auto& r : un)
    if (istarts_with(r.text, "CAPABILITY")) caps += " " + trim(r.text.substr(10));
  return true;
}

bool ImapClient::login(const std::string& user, const std::string& password, std::string& err) {
  std::string caps;
  std::string ignore;
  if (capability(caps, ignore)) {
    if (to_upper(caps).find("AUTH=PLAIN") != std::string::npos) {
      std::string tag = next_tag();
      if (!send(tag + " AUTHENTICATE PLAIN\r\n", err)) return false;
      Response r;
      if (!read_response(r, err)) return false;
      if (!r.continuation) {
        err = r.text.empty() ? std::string("El servidor no pidió las credenciales") : r.text;
        return false;
      }
      std::string creds;
      creds.push_back('\0');
      creds += user;
      creds.push_back('\0');
      creds += password;
      if (!send(base64_encode(creds) + "\r\n", err)) return false;
      for (;;) {
        if (!read_response(r, err)) return false;
        if (r.untagged) continue;
        if (r.continuation) continue;
        if (r.tag == tag) {
          if (r.status == "OK") return true;
          err = r.text.empty() ? std::string("Usuario o contraseña incorrectos") : r.text;
          return false;
        }
      }
    }
  }
  std::vector<Response> un;
  return command("LOGIN " + quote(user) + " " + quote(password), un, err);
}

bool ImapClient::authenticate_xoauth2(const std::string& user, const std::string& access_token, std::string& err) {
  std::string tag = next_tag();
  if (!send(tag + " AUTHENTICATE XOAUTH2\r\n", err)) return false;
  Response r;
  if (!read_response(r, err)) return false;
  if (!r.continuation) {
    err = r.text.empty() ? std::string("El servidor no pidió el permiso de Google") : r.text;
    return false;
  }
  std::string payload = "user=" + user + "\x01" + "auth=Bearer " + access_token + "\x01\x01";
  if (!send(base64_encode(payload) + "\r\n", err)) return false;
  for (;;) {
    if (!read_response(r, err)) return false;
    if (r.untagged) continue;
    if (r.continuation) {
      // El servidor manda un reto de error: se cancela con una línea vacía.
      send("\r\n", err);
      continue;
    }
    if (r.tag == tag) {
      if (r.status == "OK") return true;
      err = r.text.empty() ? std::string("Google no aceptó el permiso") : r.text;
      return false;
    }
  }
}

bool ImapClient::list_folders(std::vector<ImapFolder>& out, std::string& err) {
  std::vector<Response> un;
  if (!command("LIST \"\" \"*\"", un, err)) return false;
  for (const auto& r : un) {
    std::vector<Token> tk = tokenize(r);
    size_t i = 0;
    if (i >= tk.size() || to_upper(tk[i].text) != "LIST") continue;
    ++i;
    ImapFolder f;
    if (i < tk.size() && tk[i].kind == Token::LParen) {
      ++i;
      while (i < tk.size() && tk[i].kind != Token::RParen) {
        f.flags.push_back(tk[i].text);
        ++i;
      }
      ++i;  // RParen
    }
    if (i < tk.size()) {
      f.delimiter = (tk[i].kind == Token::Atom && tk[i].text == "NIL") ? std::string() : tk[i].text;
      ++i;
    }
    if (i < tk.size()) f.name = tk[i].text;
    if (f.name.empty()) continue;
    for (const auto& fl : f.flags)
      if (to_upper(fl) == "\\NOSELECT") f.selectable = false;
    f.display = utf7_decode(f.name);
    out.push_back(f);
  }
  return true;
}

bool ImapClient::select_folder(const std::string& name, int& exists, long& uid_validity, std::string& err) {
  std::vector<Response> un;
  exists = 0;
  uid_validity = 0;
  if (!command("SELECT " + quote(name), un, err)) return false;
  for (const auto& r : un) {
    std::string t = r.text;
    size_t sp = t.find(' ');
    if (sp != std::string::npos && to_upper(trim(t.substr(sp + 1))) == "EXISTS") {
      exists = atoi(t.c_str());
    }
    size_t uv = to_upper(t).find("[UIDVALIDITY ");
    if (uv != std::string::npos) {
      uid_validity = atol(t.c_str() + uv + 13);
    }
  }
  return true;
}

std::vector<ImapClient::Token> ImapClient::tokenize(const Response& r) {
  std::vector<Token> out;
  for (const auto& seg : r.segs) {
    if (seg.literal) {
      out.push_back({Token::Literal, seg.text});
      continue;
    }
    const std::string& s = seg.text;
    size_t i = 0;
    while (i < s.size()) {
      char c = s[i];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
      if (c == '(') { out.push_back({Token::LParen, "("}); ++i; continue; }
      if (c == ')') { out.push_back({Token::RParen, ")"}); ++i; continue; }
      if (c == '"') {
        ++i;
        std::string v;
        while (i < s.size() && s[i] != '"') {
          if (s[i] == '\\' && i + 1 < s.size()) ++i;
          v.push_back(s[i]);
          ++i;
        }
        if (i < s.size()) ++i;
        out.push_back({Token::Str, v});
        continue;
      }
      std::string v;
      int bracket = 0;
      while (i < s.size()) {
        char d = s[i];
        if (d == '[') ++bracket;
        else if (d == ']' && bracket > 0) --bracket;
        if (bracket == 0 && (d == ' ' || d == '\t' || d == '(' || d == ')')) break;
        v.push_back(d);
        ++i;
      }
      out.push_back({Token::Atom, v});
    }
  }
  // Untagged responses start with "* "; tagged ones with the tag. Neither belongs to the data.
  if (!out.empty() && out[0].kind == Token::Atom &&
      (out[0].text == "*" || (out[0].text.size() > 1 && out[0].text[0] == 'A' &&
                              out[0].text.find_first_not_of("0123456789", 1) == std::string::npos)))
    out.erase(out.begin());
  return out;
}

bool ImapClient::fetch_headers(unsigned first_uid, unsigned last_uid, std::vector<ImapHeaderInfo>& out,
                               std::string& err) {
  char range[64];
  if (first_uid == 0 && last_uid == 0) snprintf(range, sizeof range, "1:*");
  else if (last_uid == 0) snprintf(range, sizeof range, "%u:*", first_uid);
  else if (first_uid == last_uid) snprintf(range, sizeof range, "%u", first_uid);
  else snprintf(range, sizeof range, "%u:%u", first_uid, last_uid);
  return fetch_headers_cmd(range, true, out, err);
}

bool ImapClient::fetch_recent(int total, int want, std::vector<ImapHeaderInfo>& out, std::string& err,
                              const std::function<void(int, int)>& avance) {
  if (total <= 0) return true;
  // want <= 0 quiere decir «todos los mensajes de la carpeta».
  int start = (want <= 0 || want > total) ? 1 : total - want + 1;
  if (start < 1) start = 1;
  const int tanda = 300;  // se pide por tandas para poder ir avisando
  int pedidos = 0;
  for (int desde = start; desde <= total; desde += tanda) {
    if (cancel_ && cancel_->load()) {
      err = "Descarga cancelada";
      return false;
    }
    int hasta = desde + tanda - 1;
    if (hasta > total) hasta = total;
    char range[64];
    snprintf(range, sizeof range, "%d:%d", desde, hasta);
    std::vector<ImapHeaderInfo> parte;
    if (!fetch_headers_cmd(range, false, parte, err)) return false;
    for (auto& h : parte) out.push_back(h);
    pedidos += hasta - desde + 1;
    if (avance) avance(pedidos, total - start + 1);
  }
  return true;
}

bool ImapClient::parse_fetch(const Response& r, ImapHeaderInfo& info) {
  std::vector<Token> tk = tokenize(r);
  size_t i = 0;
  while (i < tk.size() && !(tk[i].kind == Token::Atom && to_upper(tk[i].text) == "FETCH")) ++i;
  if (i >= tk.size()) return false;
  ++i;
  while (i < tk.size() && tk[i].kind != Token::LParen) ++i;
  if (i >= tk.size()) return false;
  ++i;
  std::string header_block;
  while (i < tk.size() && tk[i].kind != Token::RParen) {
    std::string key = to_upper(tk[i].text);
    ++i;
    if (key == "UID" && i < tk.size()) {
      info.uid = (unsigned)strtoul(tk[i].text.c_str(), nullptr, 10);
      ++i;
    } else if (key == "RFC822.SIZE" && i < tk.size()) {
      info.size = (unsigned)strtoul(tk[i].text.c_str(), nullptr, 10);
      ++i;
    } else if (key == "FLAGS" && i < tk.size() && tk[i].kind == Token::LParen) {
      ++i;
      while (i < tk.size() && tk[i].kind != Token::RParen) {
        std::string f = to_upper(tk[i].text);
        if (f == "\\SEEN") info.seen = true;
        else if (f == "\\FLAGGED") info.flagged = true;
        else if (f == "\\DELETED") info.deleted = true;
        else if (f == "\\ANSWERED") info.answered = true;
        ++i;
      }
      if (i < tk.size()) ++i;
    } else if (istarts_with(key, "BODY[") && i < tk.size()) {
      header_block = tk[i].text;
      ++i;
    } else if (i < tk.size() && tk[i].kind != Token::RParen) {
      ++i;
    }
  }
  if (!header_block.empty()) {
    std::vector<Header> hs = parse_headers(header_block);
    for (const auto& h : hs) {
      std::string n = to_lower(h.name);
      if (n == "from") info.from = decode_rfc2047(h.value);
      else if (n == "to") info.to = decode_rfc2047(h.value);
      else if (n == "subject") info.subject = decode_rfc2047(h.value);
      else if (n == "date") info.date = h.value;
      else if (n == "message-id") info.message_id = trim(h.value);
      else if (n == "content-type") info.content_type = h.value;
    }
  }
  return info.uid != 0;
}

bool ImapClient::fetch_headers_cmd(const std::string& range, bool by_uid, std::vector<ImapHeaderInfo>& out,
                                   std::string& err) {
  std::vector<Response> un;
  std::string cmd = (by_uid ? "UID FETCH " : "FETCH ") + range +
                    " (UID FLAGS RFC822.SIZE BODY.PEEK[HEADER.FIELDS (FROM TO SUBJECT DATE MESSAGE-ID CONTENT-TYPE)])";
  if (!command(cmd, un, err)) return false;
  for (const auto& r : un) {
    ImapHeaderInfo info;
    if (parse_fetch(r, info)) out.push_back(info);
  }
  return true;
}

bool ImapClient::fetch_body(unsigned uid, std::string& raw, std::string& err) {
  std::vector<Response> un;
  char cmd[64];
  snprintf(cmd, sizeof cmd, "UID FETCH %u (BODY.PEEK[])", uid);
  if (!command(cmd, un, err)) return false;
  for (const auto& r : un) {
    std::vector<Token> tk = tokenize(r);
    for (size_t i = 0; i + 1 < tk.size(); ++i) {
      if (tk[i].kind == Token::Atom && istarts_with(to_upper(tk[i].text), "BODY[") &&
          tk[i + 1].kind == Token::Literal) {
        raw = tk[i + 1].text;
        return true;
      }
    }
  }
  err = "El servidor no devolvió el mensaje";
  return false;
}

bool ImapClient::store_flags(unsigned uid, const std::vector<std::string>& flags, bool add, std::string& err) {
  std::string list = "(";
  for (size_t i = 0; i < flags.size(); ++i) {
    if (i) list += " ";
    list += flags[i];
  }
  list += ")";
  std::vector<Response> un;
  char cmd[256];
  snprintf(cmd, sizeof cmd, "UID STORE %u %sFLAGS %s", uid, add ? "+" : "-", list.c_str());
  return command(cmd, un, err);
}

bool ImapClient::expunge(std::string& err) {
  std::vector<Response> un;
  return command("EXPUNGE", un, err);
}

bool ImapClient::logout(std::string& err) {
  std::vector<Response> un;
  std::string tag = next_tag();
  if (!send(tag + " LOGOUT\r\n", err)) return false;
  for (;;) {
    Response r;
    if (!read_response(r, err)) return true;  // server may drop the connection
    if (r.untagged) continue;
    if (r.tag == tag) return true;
  }
}

std::string ImapClient::quote(const std::string& s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '\\' || c == '"') out.push_back('\\');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::string ImapClient::utf7_encode(const std::string& s) {
  std::string out;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = (unsigned char)s[i];
    if (c >= 0x20 && c <= 0x7E) {
      if (c == '&') out += "&-";
      else out.push_back((char)c);
      ++i;
      continue;
    }
    // Collect a run of non-ASCII characters, encode as modified base64 UTF-16BE.
    std::string utf16;
    size_t start = i;
    while (i < s.size() && ((unsigned char)s[i] >= 0x80)) {
      unsigned char b = (unsigned char)s[i];
      unsigned cp = 0;
      int extra = 0;
      if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; extra = 1; }
      else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; extra = 2; }
      else if ((b & 0xF8) == 0xF0) { cp = b & 0x07; extra = 3; }
      else { cp = b; extra = 0; }
      for (int k = 0; k < extra && i + 1 < s.size(); ++k) {
        ++i;
        cp = (cp << 6) | ((unsigned char)s[i] & 0x3F);
      }
      ++i;
      if (cp > 0xFFFF) {
        cp -= 0x10000;
        unsigned hi = 0xD800 + (cp >> 10), lo = 0xDC00 + (cp & 0x3FF);
        utf16.push_back((char)(hi >> 8));
        utf16.push_back((char)(hi & 0xFF));
        utf16.push_back((char)(lo >> 8));
        utf16.push_back((char)(lo & 0xFF));
      } else {
        utf16.push_back((char)(cp >> 8));
        utf16.push_back((char)(cp & 0xFF));
      }
    }
    if (i == start) { ++i; continue; }
    std::string b64 = base64_encode(utf16);
    for (char& ch : b64)
      if (ch == '/') ch = ',';
    while (!b64.empty() && b64.back() == '=') b64.pop_back();
    out += "&" + b64 + "-";
  }
  return out;
}

std::string ImapClient::utf7_decode(const std::string& s) {
  std::string out;
  size_t i = 0;
  while (i < s.size()) {
    if (s[i] != '&') { out.push_back(s[i]); ++i; continue; }
    size_t end = s.find('-', i);
    if (end == std::string::npos) { out.push_back(s[i]); ++i; continue; }
    if (end == i + 1) { out.push_back('&'); i = end + 1; continue; }
    std::string b64 = s.substr(i + 1, end - i - 1);
    for (char& ch : b64)
      if (ch == ',') ch = '/';
    while (b64.size() % 4) b64.push_back('=');
    std::string utf16 = base64_decode(b64);
    for (size_t k = 0; k + 1 < utf16.size(); k += 2) {
      unsigned cp = ((unsigned char)utf16[k] << 8) | (unsigned char)utf16[k + 1];
      if (cp >= 0xD800 && cp <= 0xDBFF && k + 3 < utf16.size()) {
        unsigned lo = ((unsigned char)utf16[k + 2] << 8) | (unsigned char)utf16[k + 3];
        if (lo >= 0xDC00 && lo <= 0xDFFF) {
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          k += 2;
        }
      }
      if (cp < 0x80) out.push_back((char)cp);
      else if (cp < 0x800) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
      } else if (cp < 0x10000) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
      } else {
        out.push_back((char)(0xF0 | (cp >> 18)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
      }
    }
    i = end + 1;
  }
  return out;
}

}  // namespace src
