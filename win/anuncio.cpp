#include "anuncio.h"

#include <oleauto.h>
#include <uiautomationcore.h>
#include <uiautomationcoreapi.h>

#include <string>

#pragma comment(lib, "uiautomationcore.lib")
#pragma comment(lib, "oleaut32.lib")

namespace win {
namespace {

// Primero se intenta hablar por el cliente controlador de NVDA, que es la via
// que usa el propio NVDA para leer texto de otros programas. Si no esta (o NVDA
// no esta abierto), se cae a la notificacion de UIA.
typedef int (*NvdaSpeak)(const wchar_t*);
typedef int (*NvdaRunning)();

NvdaSpeak g_speak = nullptr;
NvdaRunning g_running = nullptr;
bool g_intentado = false;

void cargar_nvda() {
  if (g_intentado) return;
  g_intentado = true;
  HMODULE modulo = nullptr;
  const wchar_t* nombres[] = {L"nvdaControllerClient64.dll", L"nvdaControllerClient.dll"};
  for (const wchar_t* nombre : nombres) {
    modulo = LoadLibraryW(nombre);
    if (modulo) break;
    wchar_t ruta[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"ProgramFiles", ruta, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
      std::wstring completa = std::wstring(ruta) + L"\\NVDA\\" + nombre;
      modulo = LoadLibraryW(completa.c_str());
      if (modulo) break;
    }
    n = GetEnvironmentVariableW(L"ProgramFiles(x86)", ruta, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
      std::wstring completa = std::wstring(ruta) + L"\\NVDA\\" + nombre;
      modulo = LoadLibraryW(completa.c_str());
      if (modulo) break;
    }
  }
  if (!modulo) return;
  g_speak = (NvdaSpeak)GetProcAddress(modulo, "nvdaController_speakText");
  g_running = (NvdaRunning)GetProcAddress(modulo, "nvdaController_testIfRunning");
}

void por_uia(HWND ventana, const std::wstring& texto) {
  IRawElementProviderSimple* proveedor = nullptr;
  if (FAILED(UiaHostProviderFromHwnd(ventana, &proveedor)) || !proveedor) return;
  BSTR actividad = SysAllocString(texto.c_str());
  BSTR identificador = SysAllocString(L"Servicios de Radio Mail");
  if (actividad) {
    UiaRaiseNotificationEvent(proveedor, NotificationKind_ActionCompleted,
                              NotificationProcessing_ImportantAll, actividad, identificador);
  }
  if (actividad) SysFreeString(actividad);
  if (identificador) SysFreeString(identificador);
  proveedor->Release();
}

}  // namespace

void anunciar(HWND ventana, const std::wstring& texto) {
  if (texto.empty()) return;
  cargar_nvda();
  if (g_speak && (!g_running || g_running() == 0)) {
    if (g_speak(texto.c_str()) == 0) return;  // lo ha dicho NVDA
  }
  if (ventana) por_uia(ventana, texto);
}

}  // namespace win
