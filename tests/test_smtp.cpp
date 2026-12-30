#include "fake_transport.h"
#include "test_common.h"

using namespace src;

int main() {
  FakeTransport t;
  t.pending = "220 mail.serviciosderadio.com ESMTP\r\n";
  std::string received;
  bool in_data = false;
  bool saw_quit = false;

  t.on_line = [&](const std::string& line) -> std::string {
    if (in_data) {
      if (line == ".") {
        in_data = false;
        return "250 2.0.0 Ok: queued as 12345\r\n";
      }
      received += line + "\r\n";
      return "";
    }
    if (line.rfind("EHLO", 0) == 0)
      return "250-mail.serviciosderadio.com\r\n250-SIZE 52428800\r\n250-AUTH PLAIN LOGIN\r\n250 STARTTLS\r\n";
    if (line.rfind("AUTH PLAIN ", 0) == 0) {
      std::string decoded = base64_decode(line.substr(11));
      if (decoded == std::string("\0ruben@example.com\0secreto", 26)) return "235 2.7.0 Authentication successful\r\n";
      return "535 5.7.8 Authentication failed\r\n";
    }
    if (line.rfind("MAIL FROM:", 0) == 0) return "250 2.1.0 Ok\r\n";
    if (line.rfind("RCPT TO:", 0) == 0) return "250 2.1.5 Ok\r\n";
    if (line == "DATA") { in_data = true; return "354 End data with <CR><LF>.<CR><LF>\r\n"; }
    if (line == "QUIT") { saw_quit = true; return "221 2.0.0 Bye\r\n"; }
    return "500 5.5.1 Error\r\n";
  };

  SmtpClient s(&t);
  std::string err, caps;
  check(s.start(err), "saludo SMTP: " + err);
  check(s.ehlo(caps, err), "EHLO: " + err);
  check(s.supports("STARTTLS"), "anuncia STARTTLS");
  check(s.auth("ruben@example.com", "secreto", err), "autenticación: " + err);

  OutgoingMessage m;
  m.from = "ruben@example.com";
  m.to = "info@serviciosderadio.com";
  m.subject = "Prueba";
  m.body = "Una l\xc3\xadnea\n.Otra que empieza por punto\n";
  std::string msg = build_message(m, "Tue, 30 Dec 2026 04:00:00 +0000", "<x@y>");
  std::vector<std::string> rcpts = {"info@serviciosderadio.com"};
  check(s.send_mail("ruben@example.com", rcpts, msg, err), "envío: " + err);
  check(received.find("Subject: Prueba") != std::string::npos, "asunto en el cuerpo enviado");
  check(received.find("\r\n..Otra que empieza por punto") != std::string::npos, "punto duplicado (dot-stuffing)");
  check(s.quit(err), "QUIT: " + err);
  check(saw_quit, "llegó QUIT");

  // STARTTLS: el transporte debe recibir la orden de subir el cifrado.
  FakeTransport t2;
  t2.pending = "220 listo\r\n";
  t2.on_line = [](const std::string& line) -> std::string {
    if (line.rfind("EHLO", 0) == 0) return "250-mail\r\n250 STARTTLS\r\n";
    if (line == "STARTTLS") return "220 Go ahead\r\n";
    return "500 error\r\n";
  };
  SmtpClient s2(&t2);
  std::string e2, c2;
  check(s2.start(e2), "saludo 2");
  check(s2.ehlo(c2, e2), "EHLO 2");
  check(s2.start_tls("mail.serviciosderadio.com", e2), "STARTTLS: " + e2);
  check(t2.tls_active, "el transporte subió a TLS");

  if (g_failures) {
    printf("%d fallos en smtp\n", g_failures);
    return 1;
  }
  printf("smtp: todo correcto\n");
  // XOAUTH2: Gmail contesta con un reto (334) cuando el permiso no vale y hay
  // que cancelar con una linea vacia antes de leer el error definitivo.
  {
    FakeTransport x;
    x.pending = "220 listo\r\n";
    bool cancelado = false;
    x.on_line = [&](const std::string& line) -> std::string {
      if (line.rfind("EHLO", 0) == 0) return "250 hola\r\n";
      if (line.rfind("AUTH XOAUTH2 ", 0) == 0) {
        std::string decoded = base64_decode(line.substr(13));
        if (decoded != std::string("user=ruben@example.com\x01auth=Bearer bueno\x01\x01")) {
          return "334 eyJzdGF0dXMiOiI0MDAifQ==\r\n";
        }
        return "235 2.7.0 Authentication successful\r\n";
      }
      if (line.empty()) { cancelado = true; return "535 5.7.8 Invalid credentials\r\n"; }
      return "500 error\r\n";
    };
    SmtpClient s2(&x);
    std::string e3, caps2;
    check(s2.start(e3), "saludo para XOAUTH2");
    check(s2.ehlo(caps2, e3), "EHLO para XOAUTH2");
    check(s2.auth_xoauth2("ruben@example.com", "bueno", e3), "XOAUTH2 correcto: " + e3);
    check(!s2.auth_xoauth2("ruben@example.com", "caducado", e3), "XOAUTH2 con token malo falla");
    check(cancelado, "cancela el reto con linea vacia");
    check(e3.find("Invalid credentials") != std::string::npos, "cuenta el motivo real: " + e3);
  }

  return 0;
}
