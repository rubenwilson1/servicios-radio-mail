// Prueba de verdad: conecta con imap.gmail.com por TLS, lee el saludo del
// servidor y manda un comando (CAPABILITY). No usa ninguna cuenta ni contraseña.
// Se ejecuta en la compilación de Windows para no publicar a ciegas.
#include <cstdio>
#include <string>

#include "../core/imap.h"
#include "transport_schannel.h"

int main() {
  win::SchannelTransport transporte;
  std::string err;
  if (!transporte.open("imap.gmail.com", 993, true, err)) {
    printf("FALLO al conectar: %s\n", err.c_str());
    return 1;
  }
  src::ImapClient imap(&transporte);
  if (!imap.start(err)) {
    printf("FALLO al leer el saludo del servidor: %s\n", err.c_str());
    return 1;
  }
  std::string capacidades;
  if (!imap.capability(capacidades, err)) {
    printf("FALLO al mandar un comando cifrado: %s\n", err.c_str());
    return 1;
  }
  printf("OK: saludo y comando cifrado contra Gmail.\n");
  printf("Capacidades: %.120s\n", capacidades.c_str());
  imap.logout(err);
  return 0;
}
