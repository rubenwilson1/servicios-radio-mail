#include "test_common.h"

using namespace src;

static const char* kRaw =
    "From: =?UTF-8?B?Um9iw6luIEzDs3Bleg==?= <ruben@example.com>\r\n"
    "To: info@serviciosderadio.com\r\n"
    "Subject: =?UTF-8?Q?Prueba_de_acentos_=C3=A9?=\r\n"
    "Date: Tue, 30 Dec 2026 04:00:00 +0100\r\n"
    "Message-ID: <abc123@example.com>\r\n"
    "MIME-Version: 1.0\r\n"
    "Content-Type: multipart/mixed; boundary=\"XX\"\r\n"
    "\r\n"
    "--XX\r\n"
    "Content-Type: multipart/alternative; boundary=\"YY\"\r\n"
    "\r\n"
    "--YY\r\n"
    "Content-Type: text/plain; charset=iso-8859-1\r\n"
    "Content-Transfer-Encoding: quoted-printable\r\n"
    "\r\n"
    "Hola, ma=F1ana nos vemos a las nueve.\r\n"
    "--YY\r\n"
    "Content-Type: text/html; charset=UTF-8\r\n"
    "\r\n"
    "<html><head><style>p{color:red}</style></head><body><p>Hola, <b>ma&ntilde;ana</b> nos vemos.</p></body></html>\r\n"
    "--YY--\r\n"
    "--XX\r\n"
    "Content-Type: application/pdf; name=\"arbol.pdf\"\r\n"
    "Content-Disposition: attachment; filename=\"arbol.pdf\"\r\n"
    "Content-Transfer-Encoding: base64\r\n"
    "\r\n"
    "JVBERi0xLjQK\r\n"
    "--XX--\r\n";

int main() {
  Message m = parse_message(kRaw);
  eq(m.subject, "Prueba de acentos \xc3\xa9", "asunto decodificado");
  eq(m.from, "Rob\xc3\xa9n L\xc3\xb3pez <ruben@example.com>", "remitente decodificado");
  eq(m.message_id, "<abc123@example.com>", "message id");
  eq(m.body_text, "Hola, ma\xc3\xb1" "ana nos vemos a las nueve.", "cuerpo de texto");
  check(m.body_html.find("<b>ma&ntilde;ana</b>") != std::string::npos, "html presente");
  check(m.attachments.size() == 1, "un adjunto");
  if (m.attachments.size() == 1) {
    eq(m.attachments[0].filename, "arbol.pdf", "nombre del adjunto");
    eq(m.attachments[0].media_type, "application/pdf", "tipo del adjunto");
    eq(m.attachments[0].data, "%PDF-1.4\n", "contenido del adjunto");
  }

  // Mensaje simple sin multipart, en ISO-8859-1 con base64.
  std::string simple =
      "From: a@b.c\r\n"
      "Subject: Hola\r\n"
      "Content-Type: text/plain; charset=iso-8859-1\r\n"
      "Content-Transfer-Encoding: base64\r\n"
      "\r\n" +
      base64_encode("Ma\xf1" "ana") + "\r\n";
  Message s = parse_message(simple);
  eq(s.body_text, "Ma\xc3\xb1" "ana", "cuerpo base64 latin1");
  check(s.attachments.empty(), "sin adjuntos");

  // HTML sin texto: se convierte para leerlo.
  std::string html_only =
      "From: a@b.c\r\n"
      "Subject: Aviso\r\n"
      "Content-Type: text/html; charset=UTF-8\r\n"
      "\r\n"
      "<html><body><p>Primera l&iacute;nea</p><p>Segunda</p></body></html>\r\n";
  Message h = parse_message(html_only);
  eq(h.body_text, "Primera l\xc3\xad" "nea\nSegunda", "html convertido a texto");

  // Construir un mensaje con adjunto.
  OutgoingMessage out;
  out.from = "Rub\xc3\xa9n <ruben@example.com>";
  out.to = "info@serviciosderadio.com";
  out.subject = "Prueba de env\xc3\xado";
  out.body = "Primera l\xc3\xadnea\nSegunda l\xc3\xadnea\n";
  OutgoingAttachment a;
  a.filename = "cu\xc3\xb1" "a.txt";
  a.media_type = "text/plain";
  a.data = "contenido";
  out.attachments.push_back(a);
  std::string built = build_message(out, "Tue, 30 Dec 2026 04:00:00 +0000", "<id1@serviciosderadio.com>");
  check(built.find("Subject: =?UTF-8?B?") != std::string::npos, "asunto codificado en el enviado");
  check(built.find("Content-Type: multipart/mixed; boundary=") != std::string::npos, "multipart en el enviado");
  check(built.find("filename=\"cu\xc3\xb1" "a.txt\"") != std::string::npos, "nombre del adjunto en el enviado");
  check(built.find("\r\n") != std::string::npos, "saltos CRLF");
  // Ida y vuelta: lo construido se vuelve a leer igual.
  Message rt = parse_message(built);
  eq(rt.subject, out.subject, "asunto ida y vuelta");
  check(rt.attachments.size() == 1, "adjunto ida y vuelta");
  if (rt.attachments.size() == 1) eq(rt.attachments[0].data, "contenido", "datos del adjunto ida y vuelta");

  // Enlaces: los correos en HTML dejan ver la direccion, y las direcciones
  // partidas en dos lineas se juntan.
  {
    std::vector<std::string> enlaces;
    std::string txt = html_to_text(
        "<p>Mira <a href=\"https://ServiciosDeRadio.com/Software/Updates/X.exe\">la descarga</a></p>"
        "<p>Y esto: <a href=\"https://example.com/a/b\">https://example.com/a/b</a></p>",
        &enlaces);
    check(txt.find("<https://ServiciosDeRadio.com/Software/Updates/X.exe>") != std::string::npos,
          "el texto del enlace aparece en el cuerpo");
    check(txt.find("<https://example.com/a/b>") == std::string::npos,
          "si el texto ya es la direccion, no se repite");
    check(enlaces.size() == 2, "se apuntan los dos enlaces del HTML");
    if (!enlaces.empty())
      eq(enlaces[0], "https://ServiciosDeRadio.com/Software/Updates/X.exe",
         "la direccion conserva mayusculas");

    std::string partida = "Descarga aqui:\nhttps://example.com/ficheros/muy\n/largo/que/seg\nuiendo\n";
    eq(unir_urls_partidas(partida),
       "Descarga aqui:\nhttps://example.com/ficheros/muy/largo/que/seguiendo\n",
       "se junta la direccion partida en varias lineas");

    std::string frase = "Mira esto https://example.com/x\nGracias por todo";
    eq(unir_urls_partidas(frase), frase, "no se pega la palabra siguiente si empieza frase");

    std::vector<std::string> s = sacar_enlaces(
        "Uno https://a.example.com/uno. Otro www.ejemplo.es/dos, y https://a.example.com/uno");
    check(s.size() == 2, "dos enlaces distintos, sin repetir");
    if (s.size() == 2) {
      eq(s[0], "https://a.example.com/uno", "sin el punto final");
      eq(s[1], "http://www.ejemplo.es/dos", "sin la coma y con http delante");
    }
  }

  if (g_failures) {
    printf("%d fallos en mime\n", g_failures);
    return 1;
  }
  printf("mime: todo correcto\n");
  return 0;
}
