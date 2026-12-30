// MIME: parse incoming messages (headers, multipart, encodings, attachments) and
// build outgoing ones. Plain C++, no third-party code.
#pragma once
#include <string>
#include <vector>

namespace src {

struct Header {
  std::string name;   // as written
  std::string value;  // unfolded, undecoded
};

struct Part {
  std::vector<Header> headers;
  std::string body;             // raw bytes as transmitted (already un-folded by the wire)
  std::vector<Part> parts;      // children when multipart

  std::string header(const std::string& name) const;  // raw value or ""
  std::string media_type() const;                     // lowercase "text/plain"
  std::string param(const std::string& name) const;   // Content-Type parameter, decoded
  std::string disposition() const;                    // lowercase, e.g. "attachment"
  std::string filename() const;                       // decoded, may be empty
  bool is_multipart() const;
  bool is_text() const;
  std::string decoded_body() const;  // transfer-decoded; text converted to UTF-8
};

struct Attachment {
  std::string filename;
  std::string media_type;
  std::string data;  // decoded bytes
};

struct Message {
  std::string subject;
  std::string from;
  std::string to;
  std::string cc;
  std::string date;
  std::string message_id;
  std::string reply_to;
  std::string body_text;  // UTF-8, best plain-text body
  std::string body_html;  // UTF-8, when the message has HTML
  std::vector<Attachment> attachments;
};

std::vector<Header> parse_headers(const std::string& block);
Part parse_part(const std::string& headers_block, const std::string& body);
Part parse_entity(const std::string& raw);  // headers + body together
Message parse_message(const std::string& raw);

// Display helpers
// Convierte HTML a texto. Si se pasa 'enlaces', ademas apunta las direcciones
// de los enlaces (href) para poder abrirlas desde el programa.
std::string html_to_text(const std::string& html, std::vector<std::string>* enlaces = nullptr);
// Junta las direcciones que vienen partidas en varias lineas.
std::string unir_urls_partidas(const std::string& texto);
// Saca las direcciones que aparecen en un texto, sin repetir.
std::vector<std::string> sacar_enlaces(const std::string& texto);
std::string decode_html_entities(const std::string& s);

// Outgoing
struct OutgoingAttachment {
  std::string filename;
  std::string media_type;  // default application/octet-stream
  std::string data;
};

struct OutgoingMessage {
  std::string from;  // "Nombre <cuenta@dominio>" or plain address
  std::string to;
  std::string cc;
  std::string bcc;
  std::string reply_to;
  std::string subject;
  std::string body;  // plain text, UTF-8
  std::string in_reply_to;
  std::string references;
  std::vector<OutgoingAttachment> attachments;
};

std::string build_message(const OutgoingMessage& m, const std::string& date_rfc2822,
                          const std::string& message_id);
std::string format_rfc2822_date(long long unix_seconds);

}  // namespace src
