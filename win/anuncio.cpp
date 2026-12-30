#include "anuncio.h"

#include <oleauto.h>
#include <uiautomationcore.h>
#include <uiautomationcoreapi.h>

#pragma comment(lib, "uiautomationcore.lib")
#pragma comment(lib, "oleaut32.lib")

namespace win {

void anunciar(HWND ventana, const std::wstring& texto) {
  if (!ventana || texto.empty()) return;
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

}  // namespace win
