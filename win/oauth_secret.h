// Secreto del cliente OAuth de Google. NO se guarda en el repositorio: la
// compilacion de Windows lo escribe desde un secreto de GitHub Actions antes de
// compilar. En una compilacion local queda vacio y la app avisa de que falta.
#pragma once
#ifndef SRM_GOOGLE_CLIENT_SECRET
#define SRM_GOOGLE_CLIENT_SECRET ""
#endif
