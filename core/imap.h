// IMAP4rev1 client: enough of the protocol for a real mail client.
// Own implementation, no libraries. Runs over any Transport (TLS provided there).
#pragma once
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "transport.h"

namespace src {

struct ImapFolder {
  std::string name;      // raw name from the server (UTF-7 for non-ASCII)
  std::string display;   // decoded for the UI
  std::string delimiter;
  std::vector<std::string> flags;
  bool selectable = true;
};

struct ImapHeaderInfo {
  unsigned uid = 0;
  unsigned size = 0;
  std::string from;
  std::string to;
  std::string subject;
  std::string date;
  std::string message_id;
  std::string content_type;
  bool seen = false;
  bool flagged = false;
  bool deleted = false;
  bool answered = false;
};

class ImapClient {
 public:
  explicit ImapClient(Transport* t) : t_(t) {}
  // Reads the server greeting. Returns false when the server refuses the connection.
  bool start(std::string& err);
  bool capability(std::string& caps, std::string& err);
  bool login(const std::string& user, const std::string& password, std::string& err);
  // OAuth2 (XOAUTH2): Gmail y otros proveedores sin contraseña de aplicación.
  bool authenticate_xoauth2(const std::string& user, const std::string& access_token, std::string& err);
  bool list_folders(std::vector<ImapFolder>& out, std::string& err);
  bool select_folder(const std::string& name, int& exists, long& uid_validity, std::string& err);
  // Headers of the newest messages: first_uid..last_uid, or 1:* for everything.
  bool fetch_headers(unsigned first_uid, unsigned last_uid, std::vector<ImapHeaderInfo>& out, std::string& err);
  // Headers of the newest messages by sequence number (1 = oldest). Used for the message list.
  // Trae los ultimos 'want' mensajes, por tandas, avisando del avance.
  // avance(hechos, total_pedido) se llama despues de cada tanda.
  bool fetch_recent(int total, int want, std::vector<ImapHeaderInfo>& out, std::string& err,
                    const std::function<void(int, int)>& avance = nullptr);
  bool fetch_body(unsigned uid, std::string& raw, std::string& err);
  // flags: e.g. "\\Seen", "\\Deleted"
  bool store_flags(unsigned uid, const std::vector<std::string>& flags, bool add, std::string& err);
  bool expunge(std::string& err);
  bool logout(std::string& err);

  // Si la bandera se pone a cierto, la descarga en curso se corta.
  void set_cancel_flag(const std::atomic<bool>* bandera) { cancel_ = bandera; }

  static std::string quote(const std::string& s);
  static std::string utf7_decode(const std::string& s);
  static std::string utf7_encode(const std::string& s);

 private:
  struct Seg {
    bool literal;
    std::string text;
  };
  struct Response {
    std::vector<Seg> segs;
    std::string tag;
    std::string status;  // OK / NO / BAD
    std::string text;
    bool untagged = false;
    bool continuation = false;
    std::string all_text() const;
  };
  struct Token {
    enum Kind { Atom, Str, LParen, RParen, Literal } kind;
    std::string text;
  };

  bool read_response(Response& r, std::string& err);
  bool read_line(std::string& line, std::string& err);
  bool read_exact(size_t n, std::string& out, std::string& err);
  bool fill(std::string& err);
  bool send(const std::string& data, std::string& err);
  // Sends a command and collects the untagged responses until the tagged one arrives.
  bool command(const std::string& cmd, std::vector<Response>& untagged, std::string& err);
  bool fetch_headers_cmd(const std::string& range, bool by_uid, std::vector<ImapHeaderInfo>& out, std::string& err);
  static bool parse_fetch(const Response& r, ImapHeaderInfo& info);
  static std::vector<Token> tokenize(const Response& r);
  std::string next_tag();

  Transport* t_;
  std::string buf_;
  int tag_counter_ = 0;
  const std::atomic<bool>* cancel_ = nullptr;
};

}  // namespace src
