#include <cassert>
#include <cstdio>
#include <string>

#include "../core/imap.h"
#include "../core/mime.h"
#include "../core/smtp.h"
#include "../core/util.h"

static int g_failures = 0;
static void check(bool ok, const std::string& what) {
  if (!ok) {
    printf("FALLO: %s\n", what.c_str());
    ++g_failures;
  }
}
static void eq(const std::string& got, const std::string& want, const std::string& what) {
  if (got != want) {
    printf("FALLO: %s\n  esperado: [%s]\n  obtenido: [%s]\n", what.c_str(), want.c_str(), got.c_str());
    ++g_failures;
  }
}
