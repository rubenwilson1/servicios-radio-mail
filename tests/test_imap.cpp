#include "fake_transport.h"
#include "test_common.h"

using namespace src;

static std::string header_block() {
  return
      "From: =?UTF-8?B?Um9iw6lu?= <ruben@example.com>\r\n"
      "To: info@serviciosderadio.com\r\n"
      "Subject: =?UTF-8?Q?Aviso_de_prueba?=\r\n"
      "Date: Tue, 30 Dec 2026 04:00:00 +0100\r\n"
      "Message-ID: <m1@example.com>\r\n"
      "Content-Type: text/plain; charset=UTF-8\r\n"
      "\r\n";
}

static std::string body_message() {
  return
      "From: ruben@example.com\r\n"
      "To: info@serviciosderadio.com\r\n"
      "Subject: Aviso de prueba\r\n"
      "\r\n"
      "Cuerpo del mensaje.\r\n";
}

int main() {
  FakeTransport t;
  std::string hb = header_block();
  std::string bm = body_message();
  bool saw_plain_auth = false;
  bool saw_logout = false;

  t.on_line = [&](const std::string& line) -> std::string {
    if (line.find("CAPABILITY") != std::string::npos)
      return "* CAPABILITY IMAP4rev1 AUTH=PLAIN IDLE\r\n" + line.substr(0, 5) + " OK done\r\n";
    if (line.find("AUTHENTICATE PLAIN") != std::string::npos) {
      saw_plain_auth = true;
      return "+ \r\n";
    }
    if (saw_plain_auth && line.find("A000") == std::string::npos) {
      // Base64 credentials line.
      std::string decoded = base64_decode(line);
      if (decoded != std::string("\0ruben@example.com\0secreto", 26)) return "A0002 NO bad\r\n";
      return "A0002 OK logged in\r\n";
    }
    if (line.find("LIST") != std::string::npos)
      return "* LIST (\\HasNoChildren) \"/\" \"INBOX\"\r\n"
             "* LIST (\\HasNoChildren) \"/\" \"Enviados\"\r\n"
             "* LIST (\\HasNoChildren) \"/\" \"&AOk-xito\"\r\n" +
             line.substr(0, 5) + " OK done\r\n";
    if (line.find("SELECT") != std::string::npos)
      return "* 3 EXISTS\r\n"
             "* OK [UIDVALIDITY 777] valid\r\n" +
             line.substr(0, 5) + " OK [READ-WRITE] done\r\n";
    if (line.find("UID FETCH") != std::string::npos && line.find("HEADER.FIELDS") != std::string::npos) {
      char len[32];
      snprintf(len, sizeof len, "%zu", hb.size());
      return "* 1 FETCH (UID 101 FLAGS (\\Seen) RFC822.SIZE 500 BODY[HEADER.FIELDS (FROM TO SUBJECT DATE "
             "MESSAGE-ID CONTENT-TYPE)] {" +
             std::string(len) + "}\r\n" + hb + ")\r\n" + line.substr(0, 5) + " OK done\r\n";
    }
    if (line.find("UID FETCH") != std::string::npos && line.find("BODY.PEEK[]") != std::string::npos) {
      char len[32];
      snprintf(len, sizeof len, "%zu", bm.size());
      return "* 1 FETCH (UID 101 BODY[] {" + std::string(len) + "}\r\n" + bm + ")\r\n" + line.substr(0, 5) +
             " OK done\r\n";
    }
    if (line.find("STORE") != std::string::npos) return "* 1 FETCH (UID 101 FLAGS (\\Seen \\Deleted))\r\n" + line.substr(0, 5) + " OK done\r\n";
    if (line.find("EXPUNGE") != std::string::npos) return "* 1 EXPUNGE\r\n" + line.substr(0, 5) + " OK done\r\n";
    if (line.find("LOGOUT") != std::string::npos) {
      saw_logout = true;
      return "* BYE adios\r\n" + line.substr(0, 5) + " OK done\r\n";
    }
    return line.substr(0, 5) + " BAD desconocido\r\n";
  };
  t.pending = "* OK [CAPABILITY IMAP4rev1 AUTH=PLAIN] servidor listo\r\n";

  ImapClient c(&t);
  std::string err;
  check(c.start(err), "saludo inicial: " + err);
  check(c.login("ruben@example.com", "secreto", err), "login: " + err);
  check(saw_plain_auth, "usó AUTHENTICATE PLAIN");

  std::vector<ImapFolder> folders;
  check(c.list_folders(folders, err), "list: " + err);
  check(folders.size() == 3, "tres carpetas");
  if (folders.size() == 3) {
    eq(folders[0].name, "INBOX", "carpeta 1");
    eq(folders[1].display, "Enviados", "carpeta 2");
    eq(folders[2].display, "\xc3\xa9xito", "carpeta acentuada");
  }

  int exists = 0;
  long uidvalidity = 0;
  check(c.select_folder("INBOX", exists, uidvalidity, err), "select: " + err);
  check(exists == 3, "tres mensajes");
  check(uidvalidity == 777, "uidvalidity");

  std::vector<ImapHeaderInfo> heads;
  check(c.fetch_headers(0, 0, heads, err), "fetch cabeceras: " + err);
  check(heads.size() == 1, "una cabecera");
  if (heads.size() == 1) {
    check(heads[0].uid == 101, "uid de la cabecera");
    check(heads[0].seen, "marcado como leído");
    check(heads[0].size == 500, "tamaño");
    eq(heads[0].from, "Rob\xc3\xa9n <ruben@example.com>", "remitente");
    eq(heads[0].subject, "Aviso de prueba", "asunto");
    eq(heads[0].message_id, "<m1@example.com>", "message id");
  }

  std::string raw;
  check(c.fetch_body(101, raw, err), "fetch cuerpo: " + err);
  eq(raw, bm, "cuerpo completo");
  Message parsed = parse_message(raw);
  eq(parsed.body_text, "Cuerpo del mensaje.\r\n", "cuerpo leído");

  check(c.store_flags(101, {"\\Seen", "\\Deleted"}, true, err), "store: " + err);
  check(c.expunge(err), "expunge: " + err);
  check(c.logout(err), "logout: " + err);
  check(saw_logout, "envió LOGOUT");

  // Un servidor que rechaza las credenciales debe dar error, no colgarse.
  FakeTransport bad;
  bad.pending = "* OK listo\r\n";
  bad.on_line = [](const std::string& line) -> std::string {
    if (line.find("CAPABILITY") != std::string::npos) return "* CAPABILITY IMAP4rev1\r\n" + line.substr(0, 5) + " OK\r\n";
    return line.substr(0, 5) + " NO [AUTHENTICATIONFAILED] credenciales incorrectas\r\n";
  };
  ImapClient c2(&bad);
  check(c2.start(err), "saludo del segundo servidor");
  check(!c2.login("a@b.c", "mala", err), "login rechazado devuelve error");
  check(err.find("credenciales") != std::string::npos, "mensaje de error del servidor");

  if (g_failures) {
    printf("%d fallos en imap\n", g_failures);
    return 1;
  }
  printf("imap: todo correcto\n");
  return 0;
}
