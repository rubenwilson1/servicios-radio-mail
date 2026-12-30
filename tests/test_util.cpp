#include "test_common.h"

using namespace src;

int main() {
  // Base64
  eq(base64_encode("Hola"), "SG9sYQ==", "base64 encode");
  eq(base64_decode("SG9sYQ=="), "Hola", "base64 decode");
  eq(base64_decode("SG9s\nYQ=="), "Hola", "base64 decode con salto");
  eq(base64_encode(""), "", "base64 vacío");
  eq(base64_decode(base64_encode("Rob\xc3\xa9n")), "Rob\xc3\xa9n", "base64 ida y vuelta UTF-8");

  // Quoted-printable
  eq(qp_decode("Hola, ma=F1ana"), "Hola, ma\xf1" "ana", "qp decode latin1");
  eq(qp_decode("linea=\r\nseguida"), "lineaseguida", "qp soft break");
  eq(qp_decode(qp_encode("canci\xc3\xb3n")), "canci\xc3\xb3n", "qp ida y vuelta UTF-8");

  // Charsets
  eq(utf8_from_charset("ma\xf1" "ana", "iso-8859-1"), "ma\xc3\xb1" "ana", "latin1 a utf8");
  eq(utf8_from_charset("Hola", "UTF-8"), "Hola", "utf8 passthrough");

  // RFC 2047
  eq(decode_rfc2047("=?UTF-8?B?Um9iw6lu?="), "Rob\xc3\xa9n", "2047 base64");
  eq(decode_rfc2047("=?UTF-8?Q?Prueba_de_acentos_=C3=A9?="), "Prueba de acentos \xc3\xa9", "2047 Q");
  eq(decode_rfc2047("=?ISO-8859-1?Q?Ma=F1ana?="), "Ma\xc3\xb1" "ana", "2047 latin1 Q");
  eq(decode_rfc2047("= ? no"), "= ? no", "2047 texto normal");
  eq(decode_rfc2047("a =?UTF-8?B?Yg==?= =?UTF-8?B?Yw==?= d"), "a bc d", "2047 palabras seguidas");
  eq(decode_rfc2047(encode_rfc2047("Programa de ma\xc3\xb1" "ana")), "Programa de ma\xc3\xb1" "ana",
     "2047 codificar y decodificar");
  check(is_ascii("hola"), "ascii detectado");
  check(!is_ascii("canci\xc3\xb3n"), "no ascii detectado");

  // IMAP modified UTF-7
  eq(ImapClient::utf7_decode("Enviados"), "Enviados", "utf7 ascii");
  eq(ImapClient::utf7_decode("&AOE-"), "\xc3\xa1", "utf7 a acentuada");
  eq(ImapClient::utf7_decode("&AOk-xito"), "\xc3\xa9xito", "utf7 palabra acentuada");
  eq(ImapClient::utf7_decode("A&-B"), "A&B", "utf7 ampersand");
  eq(ImapClient::utf7_decode(ImapClient::utf7_encode("Espa\xc3\xb1" "a")), "Espa\xc3\xb1" "a",
     "utf7 ida y vuelta");

  // Quoting for IMAP commands
  eq(ImapClient::quote("a\"b\\c"), "\"a\\\"b\\\\c\"", "comillas IMAP");

  if (g_failures) {
    printf("%d fallos en util\n", g_failures);
    return 1;
  }
  printf("util: todo correcto\n");
  return 0;
}
