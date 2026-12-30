#include "tray.h"

#ifndef NIF_SHOWTIP
#define NIF_SHOWTIP 0x00000080
#endif
#ifndef NOTIFYICON_VERSION_4
#define NOTIFYICON_VERSION_4 4
#endif

namespace win {
namespace {
NOTIFYICONDATAW g_nid = {};
bool g_added = false;
const wchar_t* kTip = L"Servicios de Radio Mail";

void fill(NOTIFYICONDATAW& nid, HWND hwnd) {
  memset(&nid, 0, sizeof nid);
  nid.cbSize = sizeof nid;
  nid.hWnd = hwnd;
  nid.uID = 1;
  nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
  nid.uCallbackMessage = WM_TRAY;
  nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  wcsncpy_s(nid.szTip, kTip, _TRUNCATE);
}
}  // namespace

bool tray_add(HWND hwnd, const std::wstring& tip) {
  fill(g_nid, hwnd);
  wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);
  if (!Shell_NotifyIconW(NIM_ADD, &g_nid)) return false;
  g_nid.uVersion = NOTIFYICON_VERSION_4;
  Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
  g_added = true;
  return true;
}

void tray_update(const std::wstring& tip) {
  if (!g_added) return;
  fill(g_nid, g_nid.hWnd);
  wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);
  Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

void tray_remove() {
  if (!g_added) return;
  Shell_NotifyIconW(NIM_DELETE, &g_nid);
  g_added = false;
}

void tray_balloon(const std::wstring& title, const std::wstring& text) {
  if (!g_added) return;
  NOTIFYICONDATAW nid = g_nid;
  nid.uFlags = NIF_INFO;
  nid.dwInfoFlags = NIIF_INFO;
  wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
  wcsncpy_s(nid.szInfo, text.c_str(), _TRUNCATE);
  Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void tray_menu(HWND hwnd, bool notify_enabled) {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, L"Abrir Servicios de Radio Mail");
  AppendMenuW(menu, MF_STRING, ID_TRAY_CHECK, L"Comprobar correo ahora");
  AppendMenuW(menu, MF_STRING | (notify_enabled ? MF_CHECKED : 0), ID_TRAY_NOTIFY, L"Avisar de correo nuevo");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Salir");
  POINT pt;
  GetCursorPos(&pt);
  SetForegroundWindow(hwnd);
  TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
  DestroyMenu(menu);
}

}  // namespace win
