// Avisos hablados para el lector de pantalla, sin globos ni centro de notificaciones.
#pragma once
#include <windows.h>
#include <string>

namespace win {

// Manda un texto al lector de pantalla por la via de notificaciones de UIA.
// No crea ninguna notificacion de Windows, no suena y no deja rastro en el
// centro de notificaciones.
void anunciar(HWND ventana, const std::wstring& texto);

}  // namespace win
