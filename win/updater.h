// Auto-updater. Dev and stable channels on the Servicios de Radio hosting.
// Own code, wininet only. Worker threads never touch the UI: they post messages to the main window.
#pragma once
#include <windows.h>
#include <string>

namespace win {

const UINT WM_UPD_ANNOUNCE = WM_APP + 30;
const UINT WM_UPD_QUIT = WM_APP + 31;

extern volatile bool g_update_available;

void updater_check_async(HWND main, bool manual);
void updater_install_async(HWND main);

}  // namespace win
