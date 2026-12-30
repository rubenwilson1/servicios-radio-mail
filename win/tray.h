// Tray icon: the app stays open there, shows how many unread messages there are and
// announces new mail. Own code, shell API only.
#pragma once
#include <windows.h>
#include <string>

namespace win {

const UINT WM_TRAY = WM_APP + 20;

enum TrayCommand {
  ID_TRAY_OPEN = 41001,
  ID_TRAY_CHECK,
  ID_TRAY_NOTIFY,
  ID_TRAY_EXIT,
};

bool tray_add(HWND hwnd, const std::wstring& tip);
void tray_update(const std::wstring& tip);
void tray_remove();
void tray_balloon(const std::wstring& title, const std::wstring& text);
void tray_menu(HWND hwnd, bool notify_enabled);

}  // namespace win
