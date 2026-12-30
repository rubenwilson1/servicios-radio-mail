#include "updater.h"

#include <wininet.h>
#include <shellapi.h>

#include <string>
#include <thread>

#ifndef SRC_BUILD_ID
#define SRC_BUILD_ID "dev"
#endif

namespace win {
namespace {
const wchar_t* kVersionUrl =
    L"https://serviciosderadio.com/software/updates/serviciosradiomail/dev/version.txt";
const wchar_t* kSetupUrl =
    L"https://serviciosderadio.com/software/updates/serviciosradiomail/dev/ServiciosRadioMail_Setup_DEV.exe";

HWND g_main = 0;
std::string g_remote_id;

void announce(const std::string& s) {
  if (g_main) PostMessageW(g_main, WM_UPD_ANNOUNCE, 0, (LPARAM) new std::string(s));
}

std::string http_get(const wchar_t* url) {
  HINTERNET h = InternetOpenW(L"ServiciosRadioMail", INTERNET_OPEN_TYPE_PRECONFIG, 0, 0, 0);
  if (!h) return "";
  HINTERNET u = InternetOpenUrlW(h, url, 0, 0, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
  std::string out;
  if (u) {
    char buf[4096];
    DWORD n = 0;
    while (InternetReadFile(u, buf, sizeof buf, &n) && n) out.append(buf, n);
    InternetCloseHandle(u);
  }
  InternetCloseHandle(h);
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
  return out;
}

bool http_download(const wchar_t* url, const std::wstring& path) {
  HINTERNET h = InternetOpenW(L"ServiciosRadioMail", INTERNET_OPEN_TYPE_PRECONFIG, 0, 0, 0);
  if (!h) return false;
  HINTERNET u = InternetOpenUrlW(h, url, 0, 0, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
  bool ok = false;
  if (u) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
      char buf[16384];
      DWORD n = 0;
      ok = true;
      while (InternetReadFile(u, buf, sizeof buf, &n) && n) {
        DWORD w = 0;
        if (!WriteFile(f, buf, n, &w, nullptr) || w != n) {
          ok = false;
          break;
        }
      }
      CloseHandle(f);
    }
    InternetCloseHandle(u);
  }
  InternetCloseHandle(h);
  return ok;
}

void check(bool manual) {
  std::string remote = http_get(kVersionUrl);
  if (remote.empty()) {
    if (manual) announce("No se pudo buscar actualizaciones; inténtalo más tarde");
    return;
  }
  if (remote != SRC_BUILD_ID) {
    g_update_available = true;
    g_remote_id = remote;
    announce("Hay una nueva versión. Pulsa Control U para actualizar");
    return;
  }
  g_update_available = false;
  if (manual) announce("El programa ya está actualizado");
}
}  // namespace

volatile bool g_update_available = false;

void updater_check_async(HWND main, bool manual) {
  g_main = main;
  std::thread(check, manual).detach();
}

void updater_install_async(HWND main) {
  g_main = main;
  std::thread([] {
    wchar_t tmp[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n || n >= MAX_PATH) {
      announce("No se pudo descargar la actualización");
      return;
    }
    std::string id = g_remote_id.empty() ? "nueva" : g_remote_id.substr(0, 8);
    std::wstring dst = std::wstring(tmp, n) + L"ServiciosRadioMail-Setup-" +
                       std::wstring(id.begin(), id.end()) + L".exe";
    DeleteFileW(dst.c_str());
    announce("Descargando la nueva versión, espera un momento");
    if (!http_download(kSetupUrl, dst)) {
      announce("No se pudo descargar la actualización; inténtalo más tarde");
      return;
    }
    announce("Descargada. Actualizando en silencio; el programa se cierra y vuelve a abrirse solo");
    HINSTANCE r = ShellExecuteW(nullptr, L"open", dst.c_str(),
                                L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART", 0, SW_HIDE);
    if ((intptr_t)r <= 32) {
      announce("No se pudo abrir el instalador descargado");
      return;
    }
    Sleep(500);
    if (g_main) PostMessageW(g_main, WM_UPD_QUIT, 0, 0);
  }).detach();
}

}  // namespace win
