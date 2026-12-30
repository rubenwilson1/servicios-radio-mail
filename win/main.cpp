// Servicios de Radio Mail: gestor de correo accesible, multicuenta y multiservidor.
// Win32 nativo, un solo proceso. Controles de Windows para que NVDA los lea sin trucos.
//
// Atajos: F5 actualiza la lista desde el servidor, Ctrl+N mensaje nuevo,
// Ctrl+Mayus+N programar un envio, Ctrl+R responder, Ctrl+Mayus+R reenviar,
// Supr borrar, F6 cambia de panel, Ctrl+U buscar actualizaciones.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../core/imap.h"
#include "../core/mime.h"
#include "../core/smtp.h"
#include "../core/util.h"
#include "config.h"
#include "transport_schannel.h"
#include "tray.h"
#include "updater.h"

using namespace src;

// ---------------------------------------------------------------- ids y mensajes
#define IDM_ADD_ACCOUNT 1001
#define IDM_CHECK_NOW 1002
#define IDM_UPDATE 1003
#define IDM_EXIT 1004
#define IDM_NEW 1010
#define IDM_REPLY 1011
#define IDM_FORWARD 1012
#define IDM_SCHEDULE 1013
#define IDM_DELETE 1014
#define IDM_SAVE_ATT 1015
#define IDM_PANE_TREE 1020
#define IDM_PANE_LIST 1021
#define IDM_PANE_READ 1022
#define IDM_HELP_KEYS 1030
#define IDM_ABOUT 1031

#define WM_APP_RESULT (WM_APP + 10)
#define WM_APP_SHOW (WM_APP + 11)

#define IDC_TREE 2001
#define IDC_LIST 2002
#define IDC_READ 2003
#define IDC_STATUS 2004

// ---------------------------------------------------------------- conversión
static std::wstring W(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  std::wstring w((size_t)n, 0);
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
  return w;
}
static std::string U8(const std::wstring& w) {
  if (w.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s((size_t)n, 0);
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}
static std::string get_text8(HWND h) {
  int n = GetWindowTextLengthW(h);
  if (n <= 0) return std::string();
  std::wstring w((size_t)n + 1, 0);
  GetWindowTextW(h, &w[0], n + 1);
  w.resize((size_t)n);
  return U8(w);
}
static void set_text8(HWND h, const std::string& s) { SetWindowTextW(h, W(s).c_str()); }

// ---------------------------------------------------------------- estado
struct FolderInfo {
  std::string name;
  std::string display;
};

struct MsgInfo {
  unsigned uid = 0;
  std::string from;
  std::string subject;
  std::string date;
  unsigned size = 0;
  bool seen = false;
  std::string message_id;
};

enum JobKind { JOB_FOLDERS = 1, JOB_HEADERS, JOB_BODY, JOB_CHECK, JOB_DELETE, JOB_SEND };

struct Job {
  int kind = 0;
  std::string folder;
  unsigned uid = 0;
  std::shared_ptr<OutgoingMessage> mail;
};

struct Result {
  int kind = 0;
  int account = 0;
  bool ok = false;
  std::string error;
  std::string folder;
  unsigned uid = 0;
  std::vector<ImapFolder> folders;
  std::vector<ImapHeaderInfo> heads;
  std::string raw;
  bool new_mail = false;
  int new_count = 0;
};

struct AccountState {
  win::AccountConfig cfg;
  std::vector<FolderInfo> folders;
  bool folders_loaded = false;
  std::string open_folder;
  std::vector<MsgInfo> messages;
  std::vector<Attachment> attachments;
  std::string last_raw;
  std::unique_ptr<win::SchannelTransport> tr;
  std::unique_ptr<ImapClient> imap;
  std::thread th;
  std::mutex mu;
  std::condition_variable cv;
  std::deque<Job> jobs;
  bool stop = false;
};

static HWND g_main = nullptr;
static HWND g_tree = nullptr;
static HWND g_list = nullptr;
static HWND g_read = nullptr;
static HWND g_status = nullptr;
static std::vector<std::unique_ptr<AccountState>> g_acc;
static win::Settings g_settings;
static int g_cur_account = -1;
static std::wstring g_status_text;

static void say(const std::string& msg) {
  g_status_text = W(msg);
  if (g_status) SendMessageW(g_status, SB_SETTEXTW, 0, (LPARAM)g_status_text.c_str());
  if (g_status) {
    NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, g_status, OBJID_CLIENT, 0);
#ifdef EVENT_OBJECT_LIVEREGIONCHANGED
    NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, g_status, OBJID_CLIENT, 0);
#endif
  }
}

static void enqueue(int account, Job job) {
  AccountState& a = *g_acc[(size_t)account];
  {
    std::lock_guard<std::mutex> lk(a.mu);
    a.jobs.push_back(std::move(job));
  }
  a.cv.notify_one();
}

// ---------------------------------------------------------------- conexión y trabajos
static bool ensure_conn(AccountState& a, std::string& err) {
  if (a.imap) return true;
  a.tr.reset(new win::SchannelTransport());
  if (!a.tr->open(a.cfg.imap_host, a.cfg.imap_port, a.cfg.imap_ssl, err)) {
    a.tr.reset();
    return false;
  }
  a.imap.reset(new ImapClient(a.tr.get()));
  if (!a.imap->start(err) || !a.imap->login(a.cfg.user, a.cfg.password, err)) {
    a.imap.reset();
    a.tr.reset();
    return false;
  }
  return true;
}

static void drop_conn(AccountState& a) {
  a.imap.reset();
  a.tr.reset();
}

static void process_job(int idx, const Job& j, Result& r) {
  AccountState& a = *g_acc[(size_t)idx];
  std::string err;
  r.kind = j.kind;
  r.account = idx;
  switch (j.kind) {
    case JOB_FOLDERS: {
      if (!ensure_conn(a, err)) { r.error = err; drop_conn(a); return; }
      std::vector<ImapFolder> f;
      if (!a.imap->list_folders(f, err)) { r.error = err; drop_conn(a); return; }
      r.folders = f;
      r.ok = true;
      return;
    }
    case JOB_HEADERS: {
      if (!ensure_conn(a, err)) { r.error = err; drop_conn(a); return; }
      int exists = 0;
      long uv = 0;
      if (!a.imap->select_folder(j.folder, exists, uv, err)) { r.error = err; drop_conn(a); return; }
      std::vector<ImapHeaderInfo> heads;
      if (!a.imap->fetch_recent(exists, 100, heads, err)) { r.error = err; drop_conn(a); return; }
      r.heads = heads;
      r.folder = j.folder;
      r.ok = true;
      return;
    }
    case JOB_BODY: {
      if (!ensure_conn(a, err)) { r.error = err; drop_conn(a); return; }
      std::string raw;
      if (!a.imap->fetch_body(j.uid, raw, err)) { r.error = err; drop_conn(a); return; }
      r.raw = raw;
      r.uid = j.uid;
      r.ok = true;
      // Reading marks it as seen on the server.
      std::string ignore;
      a.imap->store_flags(j.uid, {"\\Seen"}, true, ignore);
      return;
    }
    case JOB_CHECK: {
      if (!ensure_conn(a, err)) { r.error = err; drop_conn(a); return; }
      int exists = 0;
      long uv = 0;
      if (!a.imap->select_folder("INBOX", exists, uv, err)) { r.error = err; drop_conn(a); return; }
      std::vector<ImapHeaderInfo> heads;
      unsigned from = a.cfg.last_uid ? a.cfg.last_uid + 1 : 0;
      if (!a.imap->fetch_headers(from, 0, heads, err)) { r.error = err; drop_conn(a); return; }
      unsigned max_uid = a.cfg.last_uid;
      int new_count = 0;
      for (const auto& h : heads) {
        if (h.uid > max_uid) max_uid = h.uid;
        if (!a.cfg.last_uid || h.uid > a.cfg.last_uid) ++new_count;
      }
      r.new_count = new_count;
      r.new_mail = new_count > 0;
      r.ok = true;
      // Remember the newest UID even on the first check, so the next one is exact.
      a.cfg.last_uid = max_uid;
      return;
    }
    case JOB_DELETE: {
      if (!ensure_conn(a, err)) { r.error = err; drop_conn(a); return; }
      if (!a.imap->store_flags(j.uid, {"\\Deleted"}, true, err)) { r.error = err; drop_conn(a); return; }
      if (!a.imap->expunge(err)) { r.error = err; drop_conn(a); return; }
      r.uid = j.uid;
      r.ok = true;
      return;
    }
    case JOB_SEND: {
      std::string smtp_err;
      win::SchannelTransport tr;
      if (!tr.open(a.cfg.smtp_host, a.cfg.smtp_port, a.cfg.smtp_ssl, smtp_err)) { r.error = smtp_err; return; }
      SmtpClient smtp(&tr);
      if (!smtp.start(smtp_err) || !smtp.ehlo(smtp_err, smtp_err)) { r.error = smtp_err; return; }
      if (!a.cfg.smtp_ssl && a.cfg.smtp_starttls && smtp.supports("STARTTLS")) {
        if (!smtp.start_tls(a.cfg.smtp_host, smtp_err)) { r.error = smtp_err; return; }
      }
      if (!smtp.auth(a.cfg.user, a.cfg.password, smtp_err)) { r.error = smtp_err; return; }
      OutgoingMessage& m = *j.mail;
      std::vector<std::string> rcpts;
      for (const auto& part : split(m.to + "," + m.cc, ',')) {
        std::string addr = src::trim(part);
        size_t lt = addr.find('<');
        size_t gt = addr.find('>', lt == std::string::npos ? 0 : lt);
        if (lt != std::string::npos && gt != std::string::npos) addr = addr.substr(lt + 1, gt - lt - 1);
        if (!addr.empty() && addr.find('@') != std::string::npos) rcpts.push_back(addr);
      }
      if (rcpts.empty()) { r.error = "No hay destinatario"; return; }
      std::string from_addr = a.cfg.email;
      time_t now = time(nullptr);
      char idbuf[128];
      snprintf(idbuf, sizeof idbuf, "<%lld.%s@serviciosderadio.com>", (long long)now,
               a.cfg.email.empty() ? "mail" : a.cfg.email.c_str());
      std::string built = build_message(m, format_rfc2822_date((long long)now), idbuf);
      if (!smtp.send_mail(from_addr, rcpts, built, smtp_err)) { r.error = smtp_err; return; }
      std::string ignore;
      smtp.quit(ignore);
      r.ok = true;
      return;
    }
  }
}

static void worker_main(int idx) {
  AccountState& a = *g_acc[(size_t)idx];
  for (;;) {
    Job j;
    {
      std::unique_lock<std::mutex> lk(a.mu);
      a.cv.wait(lk, [&] { return a.stop || !a.jobs.empty(); });
      if (a.stop && a.jobs.empty()) return;
      j = a.jobs.front();
      a.jobs.pop_front();
    }
    Result* r = new Result();
    process_job(idx, j, *r);
    PostMessageW(g_main, WM_APP_RESULT, 0, (LPARAM)r);
  }
}

// ---------------------------------------------------------------- utilidades de ventanas
static HWND mk_ctl(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h,
                   int id) {
  HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent, (HMENU)(INT_PTR)id,
                           (HINSTANCE)GetWindowLongPtrW(parent, GWLP_HINSTANCE), nullptr);
  if (c) {
    HFONT f = (HFONT)SendMessageW(parent, WM_GETFONT, 0, 0);
    if (f) SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
  }
  return c;
}

static void center_on_parent(HWND w, HWND parent) {
  RECT r, pr;
  GetWindowRect(w, &r);
  if (parent && GetWindowRect(parent, &pr)) {
    int x = pr.left + ((pr.right - pr.left) - (r.right - r.left)) / 2;
    int y = pr.top + ((pr.bottom - pr.top) - (r.bottom - r.top)) / 2;
    SetWindowPos(w, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
  }
}

// ---------------------------------------------------------------- ventana de redacción
#define IDC_TO 3001
#define IDC_CC 3002
#define IDC_SUBJECT 3003
#define IDC_BODY 3004
#define IDC_ATTACH 3005
#define IDC_SEND 3006
#define IDC_CANCEL 3007
#define IDC_SCHEDULE 3008
#define IDC_FILES 3009

struct ComposeState {
  int account = -1;
  HWND hwnd = nullptr;
  HWND to = nullptr, cc = nullptr, subject = nullptr, body = nullptr, files_label = nullptr;
  std::vector<std::string> files;
  std::string in_reply_to;
  std::string references;
};

static std::vector<ComposeState*> g_compose;
static HWND g_sending_hwnd = nullptr;

static void compose_layout(ComposeState* st) {
  RECT r;
  GetClientRect(st->hwnd, &r);
  int w = r.right, h = r.bottom;
  int y = 8;
  const int lw = 78;
  MoveWindow(st->to, lw + 8, y, w - lw - 24, 24, TRUE);
  y += 30;
  MoveWindow(st->cc, lw + 8, y, w - lw - 24, 24, TRUE);
  y += 30;
  MoveWindow(st->subject, lw + 8, y, w - lw - 24, 24, TRUE);
  y += 32;
  MoveWindow(st->body, 8, y, w - 16, h - y - 84, TRUE);
  y = h - 76;
  MoveWindow(st->files_label, 8, y, w - 220, 22, TRUE);
  MoveWindow(GetDlgItem(st->hwnd, IDC_ATTACH), w - 200, y - 2, 90, 26, TRUE);
  MoveWindow(GetDlgItem(st->hwnd, IDC_SCHEDULE), w - 104, y - 2, 96, 26, TRUE);
  y = h - 40;
  MoveWindow(GetDlgItem(st->hwnd, IDC_SEND), w - 200, y, 90, 28, TRUE);
  MoveWindow(GetDlgItem(st->hwnd, IDC_CANCEL), w - 104, y, 96, 28, TRUE);
}

static void compose_set_files(ComposeState* st) {
  std::string text;
  for (size_t i = 0; i < st->files.size(); ++i) {
    if (i) text += ", ";
    size_t slash = st->files[i].find_last_of("\\/");
    text += slash == std::string::npos ? st->files[i] : st->files[i].substr(slash + 1);
  }
  if (text.empty()) text = "Sin adjuntos";
  set_text8(st->files_label, text);
}

static bool read_file(const std::string& path, std::string& out) {
  HANDLE f = CreateFileW(W(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD size = GetFileSize(f, nullptr);
  out.resize(size);
  DWORD got = 0;
  bool ok = size == 0 || (ReadFile(f, &out[0], size, &got, nullptr) && got == size);
  CloseHandle(f);
  return ok;
}

static std::string mime_for(const std::string& path) {
  std::string p = src::to_lower(path);
  if (p.size() > 4 && p.substr(p.size() - 4) == ".pdf") return "application/pdf";
  if (p.size() > 4 && (p.substr(p.size() - 4) == ".jpg" || p.substr(p.size() - 5) == ".jpeg")) return "image/jpeg";
  if (p.size() > 4 && p.substr(p.size() - 4) == ".png") return "image/png";
  if (p.size() > 4 && p.substr(p.size() - 4) == ".txt") return "text/plain";
  if (p.size() > 5 && p.substr(p.size() - 5) == ".docx")
    return "application/vnd.openxmlformats-officedocument.wordprocessingml.document";
  if (p.size() > 4 && p.substr(p.size() - 4) == ".mp3") return "audio/mpeg";
  if (p.size() > 4 && p.substr(p.size() - 4) == ".wav") return "audio/wav";
  if (p.size() > 4 && p.substr(p.size() - 4) == ".zip") return "application/zip";
  return "application/octet-stream";
}

static void compose_send(ComposeState* st, long long schedule_at) {
  if (st->account < 0 || st->account >= (int)g_acc.size()) return;
  AccountState& a = *g_acc[(size_t)st->account];
  OutgoingMessage m;
  m.from = a.cfg.name.empty() ? a.cfg.email : a.cfg.name + " <" + a.cfg.email + ">";
  m.to = get_text8(st->to);
  m.cc = get_text8(st->cc);
  m.subject = get_text8(st->subject);
  m.body = get_text8(st->body);
  m.in_reply_to = st->in_reply_to;
  m.references = st->references;
  if (src::trim(m.to).empty()) {
    MessageBoxW(st->hwnd, L"Falta el destinatario.", L"Servicios de Radio Mail", MB_ICONINFORMATION);
    SetFocus(st->to);
    return;
  }
  for (const auto& f : st->files) {
    OutgoingAttachment att;
    size_t slash = f.find_last_of("\\/");
    att.filename = slash == std::string::npos ? f : f.substr(slash + 1);
    att.media_type = mime_for(f);
    if (!read_file(f, att.data)) {
      MessageBoxW(st->hwnd, (L"No se pudo leer el adjunto " + W(att.filename)).c_str(),
                  L"Servicios de Radio Mail", MB_ICONWARNING);
      return;
    }
    m.attachments.push_back(att);
  }
  if (schedule_at > 0) {
    win::ScheduledMail s;
    s.account_email = a.cfg.email;
    s.to = m.to;
    s.cc = m.cc;
    s.subject = m.subject;
    s.body = m.body;
    for (const auto& f : st->files) s.files.push_back(f);
    s.due = schedule_at;
    std::vector<win::ScheduledMail> items = win::load_outbox();
    items.push_back(s);
    win::save_outbox(items);
    SYSTEMTIME t;
    time_t when = (time_t)schedule_at;
    struct tm tmv;
    localtime_s(&tmv, &when);
    char buf[64];
    snprintf(buf, sizeof buf, "%02d/%02d/%04d a las %02d:%02d", tmv.tm_mday, tmv.tm_mon + 1, tmv.tm_year + 1900,
             tmv.tm_hour, tmv.tm_min);
    say(std::string("Envío programado para el ") + buf);
    DestroyWindow(st->hwnd);
    return;
  }
  Job j;
  j.kind = JOB_SEND;
  j.mail = std::make_shared<OutgoingMessage>(m);
  g_sending_hwnd = st->hwnd;
  say("Enviando el mensaje...");
  EnableWindow(GetDlgItem(st->hwnd, IDC_SEND), FALSE);
  enqueue(st->account, j);
}


// ---------------------------------------------------------------- programar un envío
#define IDC_SCH_DATE 3201
#define IDC_SCH_TIME 3202
#define IDC_SCH_OK 3203
#define IDC_SCH_CANCEL 3204

struct ScheduleState {
  HWND hwnd = nullptr;
  HWND date = nullptr;
  HWND time = nullptr;
  long long result = 0;
};

static LRESULT CALLBACK schedule_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  ScheduleState* st = (ScheduleState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
  switch (msg) {
    case WM_CREATE: {
      CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
      st = (ScheduleState*)cs->lpCreateParams;
      st->hwnd = hwnd;
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
      mk_ctl(hwnd, L"STATIC", L"Fecha (día/mes/año):", 0, 12, 14, 150, 20, 0);
      st->date = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 170, 12, 120, 24, IDC_SCH_DATE);
      mk_ctl(hwnd, L"STATIC", L"Hora (hh:mm):", 0, 12, 46, 150, 20, 0);
      st->time = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 170, 44, 120, 24, IDC_SCH_TIME);
      mk_ctl(hwnd, L"BUTTON", L"Programar", BS_DEFPUSHBUTTON, 120, 84, 100, 28, IDC_SCH_OK);
      mk_ctl(hwnd, L"BUTTON", L"Cancelar", BS_PUSHBUTTON, 228, 84, 100, 28, IDC_SCH_CANCEL);
      return 0;
    }
    case WM_COMMAND: {
      int id = LOWORD(wp);
      if (id == IDC_SCH_CANCEL) {
        DestroyWindow(hwnd);
        return 0;
      }
      if (id == IDC_SCH_OK) {
        std::string d = get_text8(st->date), t = get_text8(st->time);
        int dd = 0, mm = 0, yy = 0, hh = 0, mi = 0;
        if (sscanf(d.c_str(), "%d/%d/%d", &dd, &mm, &yy) != 3) {
          MessageBoxW(hwnd, L"La fecha debe ser día/mes/año, por ejemplo 30/12/2026.", L"Programar envío",
                      MB_ICONINFORMATION);
          SetFocus(st->date);
          return 0;
        }
        if (sscanf(t.c_str(), "%d:%d", &hh, &mi) != 2) {
          MessageBoxW(hwnd, L"La hora debe ser hh:mm, por ejemplo 07:30.", L"Programar envío", MB_ICONINFORMATION);
          SetFocus(st->time);
          return 0;
        }
        struct tm tmv;
        memset(&tmv, 0, sizeof tmv);
        tmv.tm_mday = dd;
        tmv.tm_mon = mm - 1;
        tmv.tm_year = yy - 1900;
        tmv.tm_hour = hh;
        tmv.tm_min = mi;
        tmv.tm_isdst = -1;
        time_t when = mktime(&tmv);
        if (when <= time(nullptr)) {
          MessageBoxW(hwnd, L"Esa hora ya ha pasado. Elige una hora futura.", L"Programar envío", MB_ICONINFORMATION);
          SetFocus(st->time);
          return 0;
        }
        st->result = (long long)when;
        DestroyWindow(hwnd);
        return 0;
      }
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

static long long ask_schedule(HWND parent) {
  static bool reg = false;
  const wchar_t* kClass = L"SRCMailSchedule";
  if (!reg) {
    WNDCLASSEXW wc = {sizeof wc};
    wc.lpfnWndProc = schedule_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassExW(&wc);
    reg = true;
  }
  ScheduleState st;
  HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kClass, L"Programar el envío",
                              WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 360,
                              150, parent, nullptr, GetModuleHandleW(nullptr), &st);
  if (!hwnd) return 0;
  center_on_parent(hwnd, parent);
  EnableWindow(parent, FALSE);
  MSG msg;
  while (IsWindow(hwnd) && GetMessageW(&msg, nullptr, 0, 0)) {
    if (!IsDialogMessageW(hwnd, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  EnableWindow(parent, TRUE);
  SetForegroundWindow(parent);
  return st.result;
}

// ---------------------------------------------------------------- ventana de redacción
static LRESULT CALLBACK compose_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  ComposeState* st = (ComposeState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
  switch (msg) {
    case WM_CREATE: {
      CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
      st = (ComposeState*)cs->lpCreateParams;
      st->hwnd = hwnd;
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
      mk_ctl(hwnd, L"STATIC", L"Para:", 0, 8, 11, 70, 20, 0);
      st->to = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 86, 8, 400, 24, IDC_TO);
      mk_ctl(hwnd, L"STATIC", L"CC:", 0, 8, 41, 70, 20, 0);
      st->cc = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 86, 38, 400, 24, IDC_CC);
      mk_ctl(hwnd, L"STATIC", L"Asunto:", 0, 8, 71, 70, 20, 0);
      st->subject = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 86, 68, 400, 24, IDC_SUBJECT);
      st->body = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | ES_WANTRETURN, 8,
                        100, 480, 240, IDC_BODY);
      st->files_label = mk_ctl(hwnd, L"STATIC", L"Sin adjuntos", SS_PATHELLIPSIS, 8, 350, 300, 22, IDC_FILES);
      mk_ctl(hwnd, L"BUTTON", L"Adjuntar...", BS_PUSHBUTTON, 320, 346, 90, 26, IDC_ATTACH);
      mk_ctl(hwnd, L"BUTTON", L"Programar", BS_PUSHBUTTON, 416, 346, 96, 26, IDC_SCHEDULE);
      mk_ctl(hwnd, L"BUTTON", L"Enviar", BS_DEFPUSHBUTTON, 320, 382, 90, 28, IDC_SEND);
      mk_ctl(hwnd, L"BUTTON", L"Cancelar", BS_PUSHBUTTON, 416, 382, 96, 28, IDC_CANCEL);
      return 0;
    }
    case WM_SIZE:
      if (st) compose_layout(st);
      return 0;
    case WM_COMMAND: {
      int id = LOWORD(wp);
      if (!st) break;
      if (id == IDC_CANCEL) {
        DestroyWindow(hwnd);
        return 0;
      }
      if (id == IDC_ATTACH) {
        wchar_t file[MAX_PATH * 4];
        file[0] = 0;
        OPENFILENAMEW ofn;
        memset(&ofn, 0, sizeof ofn);
        ofn.lStructSize = sizeof ofn;
        ofn.hwndOwner = hwnd;
        ofn.lpstrFile = file;
        ofn.nMaxFile = MAX_PATH * 4;
        ofn.lpstrTitle = L"Adjuntar un archivo";
        ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_ALLOWMULTISELECT;
        if (GetOpenFileNameW(&ofn)) {
          // Varios archivos vienen separados por cero: carpeta, luego nombres.
          std::wstring dir = file;
          const wchar_t* p = file + dir.size() + 1;
          if (*p == 0) {
            st->files.push_back(U8(dir));
          } else {
            while (*p) {
              std::wstring name = p;
              st->files.push_back(U8(dir + L"\\" + name));
              p += name.size() + 1;
            }
          }
          compose_set_files(st);
        }
        return 0;
      }
      if (id == IDC_SEND) {
        compose_send(st, 0);
        return 0;
      }
      if (id == IDC_SCHEDULE) {
        long long when = ask_schedule(hwnd);
        if (when > 0) compose_send(st, when);
        return 0;
      }
      return 0;
    }
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY: {
      if (st) {
        for (size_t i = 0; i < g_compose.size(); ++i) {
          if (g_compose[i] == st) {
            g_compose.erase(g_compose.begin() + (long)i);
            break;
          }
        }
        if (g_sending_hwnd == hwnd) g_sending_hwnd = nullptr;
        delete st;
      }
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND open_compose(int account, const std::string& to, const std::string& subject, const std::string& body,
                         const std::string& in_reply_to, const std::string& references, bool ask_time) {
  static bool reg = false;
  const wchar_t* kClass = L"SRCMailCompose";
  if (!reg) {
    WNDCLASSEXW wc = {sizeof wc};
    wc.lpfnWndProc = compose_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);
    reg = true;
  }
  ComposeState* st = new ComposeState();
  st->account = account;
  st->in_reply_to = in_reply_to;
  st->references = references;
  HWND hwnd = CreateWindowExW(0, kClass, L"Mensaje nuevo", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT,
                              CW_USEDEFAULT, 640, 520, g_main, nullptr, GetModuleHandleW(nullptr), st);
  if (!hwnd) {
    delete st;
    return nullptr;
  }
  g_compose.push_back(st);
  SetWindowTextW(st->to, W(to).c_str());
  SetWindowTextW(st->subject, W(subject).c_str());
  SetWindowTextW(st->body, W(body).c_str());
  SetWindowTextW(hwnd, W(subject.empty() ? std::string("Mensaje nuevo") : subject).c_str());
  SetFocus(to.empty() ? st->to : st->body);
  if (ask_time) {
    long long when = ask_schedule(hwnd);
    if (when > 0) compose_send(st, when);
  }
  return hwnd;
}

// ---------------------------------------------------------------- añadir cuenta
#define IDC_AC_NAME 3301
#define IDC_AC_EMAIL 3302
#define IDC_AC_USER 3303
#define IDC_AC_PASS 3304
#define IDC_AC_IHOST 3305
#define IDC_AC_IPORT 3306
#define IDC_AC_ISSL 3307
#define IDC_AC_SHOST 3308
#define IDC_AC_SPORT 3309
#define IDC_AC_SSSL 3310
#define IDC_AC_STLS 3311
#define IDC_AC_SAVE 3312
#define IDC_AC_CANCEL 3313

struct AccountDialogState {
  HWND hwnd = nullptr;
  HWND name = nullptr, email = nullptr, user = nullptr, pass = nullptr;
  HWND ihost = nullptr, iport = nullptr, issl = nullptr;
  HWND shost = nullptr, sport = nullptr, sssl = nullptr, stls = nullptr;
  bool saved = false;
  win::AccountConfig result;
};

static void account_apply_preset(AccountDialogState* st) {
  std::string email = get_text8(st->email);
  if (email.find('@') == std::string::npos) return;
  win::AccountConfig c;
  c.name = get_text8(st->name);
  c.user = get_text8(st->user);
  preset_for_email(email, c);
  SetWindowTextW(st->ihost, W(c.imap_host).c_str());
  SetWindowTextW(st->iport, W(std::to_string(c.imap_port)).c_str());
  SendMessageW(st->issl, BM_SETCHECK, c.imap_ssl ? BST_CHECKED : BST_UNCHECKED, 0);
  SetWindowTextW(st->shost, W(c.smtp_host).c_str());
  SetWindowTextW(st->sport, W(std::to_string(c.smtp_port)).c_str());
  SendMessageW(st->sssl, BM_SETCHECK, c.smtp_ssl ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageW(st->stls, BM_SETCHECK, c.smtp_starttls ? BST_CHECKED : BST_UNCHECKED, 0);
  if (get_text8(st->user).empty()) SetWindowTextW(st->user, W(email).c_str());
  if (get_text8(st->name).empty()) SetWindowTextW(st->name, W(email).c_str());
}

static LRESULT CALLBACK account_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  AccountDialogState* st = (AccountDialogState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
  switch (msg) {
    case WM_CREATE: {
      CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
      st = (AccountDialogState*)cs->lpCreateParams;
      st->hwnd = hwnd;
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)st);
      int y = 12;
      const int lx = 12, lw = 150, fx = 168, fw = 250, fh = 24;
      mk_ctl(hwnd, L"STATIC", L"Nombre de la cuenta:", 0, lx, y + 3, lw, 20, 0);
      st->name = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, fx, y, fw, fh, IDC_AC_NAME);
      y += 32;
      mk_ctl(hwnd, L"STATIC", L"Correo:", 0, lx, y + 3, lw, 20, 0);
      st->email = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, fx, y, fw, fh, IDC_AC_EMAIL);
      y += 32;
      mk_ctl(hwnd, L"STATIC", L"Usuario:", 0, lx, y + 3, lw, 20, 0);
      st->user = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, fx, y, fw, fh, IDC_AC_USER);
      y += 32;
      mk_ctl(hwnd, L"STATIC", L"Contraseña:", 0, lx, y + 3, lw, 20, 0);
      st->pass = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_PASSWORD | ES_AUTOHSCROLL, fx, y, fw, fh, IDC_AC_PASS);
      y += 40;
      mk_ctl(hwnd, L"STATIC", L"Servidor de entrada (IMAP):", 0, lx, y + 3, lw + 40, 20, 0);
      st->ihost = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, fx, y, 170, fh, IDC_AC_IHOST);
      st->iport = mk_ctl(hwnd, L"EDIT", L"993", WS_BORDER | ES_NUMBER, fx + 176, y, 50, fh, IDC_AC_IPORT);
      st->issl = mk_ctl(hwnd, L"BUTTON", L"SSL", BS_AUTOCHECKBOX, fx + 232, y + 2, 60, 22, IDC_AC_ISSL);
      y += 32;
      mk_ctl(hwnd, L"STATIC", L"Servidor de salida (SMTP):", 0, lx, y + 3, lw + 40, 20, 0);
      st->shost = mk_ctl(hwnd, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, fx, y, 170, fh, IDC_AC_SHOST);
      st->sport = mk_ctl(hwnd, L"EDIT", L"465", WS_BORDER | ES_NUMBER, fx + 176, y, 50, fh, IDC_AC_SPORT);
      st->sssl = mk_ctl(hwnd, L"BUTTON", L"SSL", BS_AUTOCHECKBOX, fx + 232, y + 2, 60, 22, IDC_AC_SSSL);
      y += 30;
      st->stls = mk_ctl(hwnd, L"BUTTON", L"Usar STARTTLS si el servidor lo pide", BS_AUTOCHECKBOX, fx, y, 260, 22,
                        IDC_AC_STLS);
      y += 40;
      mk_ctl(hwnd, L"BUTTON", L"Guardar", BS_DEFPUSHBUTTON, 168, y, 110, 30, IDC_AC_SAVE);
      mk_ctl(hwnd, L"BUTTON", L"Cancelar", BS_PUSHBUTTON, 288, y, 110, 30, IDC_AC_CANCEL);
      return 0;
    }
    case WM_COMMAND: {
      int id = LOWORD(wp);
      if (!st) break;
      if (id == IDC_AC_EMAIL && HIWORD(wp) == EN_KILLFOCUS) {
        account_apply_preset(st);
        return 0;
      }
      if (id == IDC_AC_CANCEL) {
        DestroyWindow(hwnd);
        return 0;
      }
      if (id == IDC_AC_SAVE) {
        std::string email = src::trim(get_text8(st->email));
        std::string ihost = src::trim(get_text8(st->ihost));
        std::string shost = src::trim(get_text8(st->shost));
        if (email.find('@') == std::string::npos || ihost.empty() || shost.empty()) {
          MessageBoxW(hwnd, L"Faltan el correo o los servidores.", L"Servicios de Radio Mail", MB_ICONINFORMATION);
          return 0;
        }
        st->result.name = src::trim(get_text8(st->name));
        st->result.email = email;
        st->result.user = src::trim(get_text8(st->user));
        if (st->result.user.empty()) st->result.user = email;
        st->result.password = get_text8(st->pass);
        st->result.imap_host = ihost;
        st->result.imap_port = atoi(get_text8(st->iport).c_str());
        st->result.imap_ssl = SendMessageW(st->issl, BM_GETCHECK, 0, 0) == BST_CHECKED;
        st->result.smtp_host = shost;
        st->result.smtp_port = atoi(get_text8(st->sport).c_str());
        st->result.smtp_ssl = SendMessageW(st->sssl, BM_GETCHECK, 0, 0) == BST_CHECKED;
        st->result.smtp_starttls = SendMessageW(st->stls, BM_GETCHECK, 0, 0) == BST_CHECKED;
        if (st->result.imap_port <= 0) st->result.imap_port = st->result.imap_ssl ? 993 : 143;
        if (st->result.smtp_port <= 0) st->result.smtp_port = st->result.smtp_ssl ? 465 : 587;
        st->saved = true;
        DestroyWindow(hwnd);
        return 0;
      }
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool ask_account(win::AccountConfig& out) {
  static bool reg = false;
  const wchar_t* kClass = L"SRCMailAccount";
  if (!reg) {
    WNDCLASSEXW wc = {sizeof wc};
    wc.lpfnWndProc = account_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassExW(&wc);
    reg = true;
  }
  AccountDialogState st;
  HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kClass, L"Añadir una cuenta de correo",
                              WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 460,
                              400, g_main, nullptr, GetModuleHandleW(nullptr), &st);
  if (!hwnd) return false;
  center_on_parent(hwnd, g_main);
  EnableWindow(g_main, FALSE);
  MSG msg;
  while (IsWindow(hwnd) && GetMessageW(&msg, nullptr, 0, 0)) {
    if (!IsDialogMessageW(hwnd, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  EnableWindow(g_main, TRUE);
  SetForegroundWindow(g_main);
  if (st.saved) out = st.result;
  return st.saved;
}

// ---------------------------------------------------------------- ventana principal
static int g_unread = 0;
static int g_timer_ticks = 0;

static void update_tray_tip() {
  std::wstring tip = L"Servicios de Radio Mail";
  if (g_unread > 0) tip += L" - " + std::to_wstring(g_unread) + L" sin leer";
  else tip += L" - al día";
  win::tray_update(tip);
}

static void add_account_state(const win::AccountConfig& cfg) {
  std::unique_ptr<AccountState> a(new AccountState());
  a->cfg = cfg;
  g_acc.push_back(std::move(a));
  int idx = (int)g_acc.size() - 1;
  g_acc[(size_t)idx]->th = std::thread(worker_main, idx);
}

static void populate_tree() {
  SendMessageW(g_tree, TVM_DELETEITEM, 0, (LPARAM)TVI_ROOT);
  for (size_t i = 0; i < g_acc.size(); ++i) {
    std::string label = g_acc[i]->cfg.name.empty() ? g_acc[i]->cfg.email : g_acc[i]->cfg.name;
    label += "  (" + g_acc[i]->cfg.email + ")";
    TVINSERTSTRUCTW tv;
    memset(&tv, 0, sizeof tv);
    tv.hParent = TVI_ROOT;
    tv.hInsertAfter = TVI_LAST;
    tv.item.mask = TVIF_TEXT | TVIF_PARAM;
    std::wstring wlabel = W(label);
    tv.item.pszText = (LPWSTR)wlabel.c_str();
    tv.item.lParam = (LPARAM)(i * 1000);
    HTREEITEM acc_item = (HTREEITEM)SendMessageW(g_tree, TVM_INSERTITEMW, 0, (LPARAM)&tv);
    for (size_t f = 0; f < g_acc[i]->folders.size(); ++f) {
      std::wstring fname = W(g_acc[i]->folders[f].display);
      tv.hParent = acc_item;
      tv.item.pszText = (LPWSTR)fname.c_str();
      tv.item.lParam = (LPARAM)(i * 1000 + f + 1);
      SendMessageW(g_tree, TVM_INSERTITEMW, 0, (LPARAM)&tv);
    }
    SendMessageW(g_tree, TVM_EXPAND, TVE_EXPAND, (LPARAM)acc_item);
  }
}

static void fill_list(AccountState& a) {
  SendMessageW(g_list, WM_SETREDRAW, FALSE, 0);
  ListView_DeleteAllItems(g_list);
  for (size_t i = 0; i < a.messages.size(); ++i) {
    const MsgInfo& m = a.messages[i];
    LVITEMW it;
    memset(&it, 0, sizeof it);
    it.mask = LVIF_TEXT | LVIF_PARAM;
    it.iItem = (int)i;
    std::wstring mark = m.seen ? L" " : L"Nuevo";
    it.pszText = (LPWSTR)mark.c_str();
    it.lParam = (LPARAM)m.uid;
    int row = (int)SendMessageW(g_list, LVM_INSERTITEMW, 0, (LPARAM)&it);
    std::wstring from = W(m.from), subj = W(m.subject), date = W(m.date);
    ListView_SetItemText(g_list, row, 1, (LPWSTR)from.c_str());
    ListView_SetItemText(g_list, row, 2, (LPWSTR)subj.c_str());
    ListView_SetItemText(g_list, row, 3, (LPWSTR)date.c_str());
  }
  SendMessageW(g_list, WM_SETREDRAW, TRUE, 0);
  InvalidateRect(g_list, nullptr, TRUE);
}

static void show_message_text(const std::string& text) { set_text8(g_read, text); }

static std::string display_text(const Message& m) {
  std::string out;
  out += "De: " + m.from + "\r\n";
  out += "Para: " + m.to + "\r\n";
  if (!m.cc.empty()) out += "CC: " + m.cc + "\r\n";
  out += "Fecha: " + m.date + "\r\n";
  out += "Asunto: " + m.subject + "\r\n";
  if (!m.attachments.empty()) {
    out += "Adjuntos: ";
    for (size_t i = 0; i < m.attachments.size(); ++i) {
      if (i) out += ", ";
      char size[32];
      snprintf(size, sizeof size, " (%u KB)", (unsigned)(m.attachments[i].data.size() / 1024));
      out += m.attachments[i].filename + size;
    }
    out += "\r\n";
  }
  out += "\r\n";
  out += m.body_text;
  return out;
}

static MsgInfo* selected_message() {
  int row = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
  if (row < 0 || g_cur_account < 0) return nullptr;
  AccountState& a = *g_acc[(size_t)g_cur_account];
  if (row >= (int)a.messages.size()) return nullptr;
  return &a.messages[(size_t)row];
}

static void refresh_current_folder() {
  if (g_cur_account < 0) return;
  AccountState& a = *g_acc[(size_t)g_cur_account];
  if (a.open_folder.empty()) return;
  Job j;
  j.kind = JOB_HEADERS;
  j.folder = a.open_folder;
  say("Actualizando " + a.open_folder + " desde el servidor...");
  enqueue(g_cur_account, j);
}

static void do_reply(bool forward) {
  if (g_cur_account < 0) return;
  AccountState& a = *g_acc[(size_t)g_cur_account];
  MsgInfo* m = selected_message();
  if (!m) {
    say("Selecciona antes un mensaje");
    return;
  }
  Message parsed;
  if (!a.last_raw.empty()) parsed = parse_message(a.last_raw);
  std::string subject = m->subject;
  std::string body;
  if (forward) {
    if (subject.find("Rv:") != 0) subject = "Rv: " + subject;
    body = "\r\n\r\n---------- Mensaje reenviado ----------\r\nDe: " + m->from + "\r\nFecha: " + m->date +
           "\r\nAsunto: " + m->subject + "\r\n\r\n" + parsed.body_text;
  } else {
    if (subject.find("Re:") != 0) subject = "Re: " + subject;
    std::string quoted;
    std::string text = parsed.body_text;
    size_t pos = 0;
    while (pos < text.size()) {
      size_t nl = text.find('\n', pos);
      std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      quoted += "> " + line + "\r\n";
      if (nl == std::string::npos) break;
      pos = nl + 1;
    }
    body = "\r\n\r\nEl " + m->date + ", " + m->from + " escribió:\r\n" + quoted;
  }
  std::string to = forward ? std::string() : m->from;
  open_compose(g_cur_account, to, subject, body, parsed.message_id, parsed.message_id, false);
}

static void save_attachments() {
  if (g_cur_account < 0) return;
  AccountState& a = *g_acc[(size_t)g_cur_account];
  if (a.attachments.empty()) {
    say("Este mensaje no tiene adjuntos");
    return;
  }
  BROWSEINFOW bi;
  memset(&bi, 0, sizeof bi);
  bi.lpszTitle = L"Elige la carpeta donde guardar los adjuntos";
  bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
  if (!pidl) return;
  wchar_t dir[MAX_PATH];
  if (!SHGetPathFromIDListW(pidl, dir)) {
    CoTaskMemFree(pidl);
    return;
  }
  CoTaskMemFree(pidl);
  int saved = 0;
  for (const auto& att : a.attachments) {
    std::wstring path = std::wstring(dir) + L"\\" + W(att.filename);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) continue;
    DWORD wrote = 0;
    WriteFile(f, att.data.data(), (DWORD)att.data.size(), &wrote, nullptr);
    CloseHandle(f);
    ++saved;
  }
  char buf[96];
  snprintf(buf, sizeof buf, "Guardados %d adjuntos en la carpeta elegida", saved);
  say(buf);
}

static void focus_pane(int which) {
  if (which == 0) SetFocus(g_tree);
  else if (which == 1) SetFocus(g_list);
  else SetFocus(g_read);
}

static void cycle_pane() {
  HWND f = GetFocus();
  if (f == g_tree) focus_pane(1);
  else if (f == g_list) focus_pane(2);
  else focus_pane(0);
}

static void handle_result(Result* r) {
  if (!r) return;
  int idx = r->account;
  if (idx < 0 || idx >= (int)g_acc.size()) {
    delete r;
    return;
  }
  AccountState& a = *g_acc[(size_t)idx];
  switch (r->kind) {
    case JOB_FOLDERS:
      if (!r->ok) {
        say("No se pudo abrir " + a.cfg.email + ": " + r->error);
        break;
      }
      a.folders.clear();
      for (const auto& f : r->folders) a.folders.push_back({f.name, f.display});
      a.folders_loaded = true;
      populate_tree();
      break;
    case JOB_HEADERS:
      if (!r->ok) {
        say("No se pudo leer la carpeta: " + r->error);
        break;
      }
      a.messages.clear();
      for (const auto& h : r->heads) {
        MsgInfo m;
        m.uid = h.uid;
        m.from = h.from;
        m.subject = h.subject.empty() ? "(sin asunto)" : h.subject;
        m.date = h.date;
        m.size = h.size;
        m.seen = h.seen;
        m.message_id = h.message_id;
        a.messages.push_back(m);
      }
      a.open_folder = r->folder;
      fill_list(a);
      {
        char buf[128];
        snprintf(buf, sizeof buf, "%d mensajes en %s", (int)a.messages.size(), r->folder.c_str());
        say(buf);
      }
      break;
    case JOB_BODY:
      if (!r->ok) {
        say("No se pudo abrir el mensaje: " + r->error);
        break;
      }
      a.last_raw = r->raw;
      {
        Message m = parse_message(r->raw);
        a.attachments = m.attachments;
        show_message_text(display_text(m));
        SetFocus(g_read);
      }
      break;
    case JOB_CHECK:
      if (!r->ok) break;
      if (r->new_mail) {
        g_unread += r->new_count;
        update_tray_tip();
        char buf[160];
        snprintf(buf, sizeof buf, "%d mensajes nuevos en %s", r->new_count, a.cfg.email.c_str());
        if (g_settings.notify) {
          win::tray_balloon(L"Correo nuevo", W(buf));
        }
        say(buf);
        if (!a.open_folder.empty() && g_cur_account == idx) refresh_current_folder();
      }
      break;
    case JOB_DELETE:
      if (!r->ok) {
        say("No se pudo borrar: " + r->error);
        break;
      }
      say("Mensaje borrado");
      refresh_current_folder();
      break;
    case JOB_SEND:
      if (!r->ok) {
        say("No se pudo enviar: " + r->error);
        MessageBoxW(g_main, (L"No se pudo enviar el mensaje.\r\n\r\n" + W(r->error)).c_str(),
                    L"Servicios de Radio Mail", MB_ICONWARNING);
        break;
      }
      say("Mensaje enviado");
      if (g_sending_hwnd && IsWindow(g_sending_hwnd)) {
        DestroyWindow(g_sending_hwnd);
        g_sending_hwnd = nullptr;
      }
      break;
  }
  delete r;
}

static void check_outbox() {
  std::vector<win::ScheduledMail> items = win::load_outbox();
  if (items.empty()) return;
  time_t now = time(nullptr);
  std::vector<win::ScheduledMail> keep;
  bool changed = false;
  for (auto& m : items) {
    if (m.due > (long long)now) {
      keep.push_back(m);
      continue;
    }
    int idx = -1;
    for (size_t i = 0; i < g_acc.size(); ++i)
      if (g_acc[i]->cfg.email == m.account_email) idx = (int)i;
    if (idx < 0) {
      keep.push_back(m);
      continue;
    }
    OutgoingMessage out;
    out.from = g_acc[(size_t)idx]->cfg.name.empty()
                   ? g_acc[(size_t)idx]->cfg.email
                   : g_acc[(size_t)idx]->cfg.name + " <" + g_acc[(size_t)idx]->cfg.email + ">";
    out.to = m.to;
    out.cc = m.cc;
    out.subject = m.subject;
    out.body = m.body;
    for (const auto& f : m.files) {
      OutgoingAttachment att;
      size_t slash = f.find_last_of("\\/");
      att.filename = slash == std::string::npos ? f : f.substr(slash + 1);
      att.media_type = mime_for(f);
      if (read_file(f, att.data)) out.attachments.push_back(att);
    }
    Job j;
    j.kind = JOB_SEND;
    j.mail = std::make_shared<OutgoingMessage>(out);
    enqueue(idx, j);
    changed = true;
    say("Enviando el mensaje programado para " + m.subject);
  }
  if (changed) win::save_outbox(keep);
}

// ---------------------------------------------------------------- ventana principal
static void build_menu(HWND hwnd) {
  HMENU bar = CreateMenu();
  HMENU file = CreatePopupMenu();
  AppendMenuW(file, MF_STRING, IDM_ADD_ACCOUNT, L"Añadir cuenta...\tCtrl+A");
  AppendMenuW(file, MF_STRING, IDM_CHECK_NOW, L"Comprobar correo ahora\tF5");
  AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(file, MF_STRING, IDM_UPDATE, L"Buscar actualizaciones\tCtrl+U");
  AppendMenuW(file, MF_STRING, IDM_EXIT, L"Salir");
  AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"Archivo");
  HMENU msg = CreatePopupMenu();
  AppendMenuW(msg, MF_STRING, IDM_NEW, L"Mensaje nuevo\tCtrl+N");
  AppendMenuW(msg, MF_STRING, IDM_REPLY, L"Responder\tCtrl+R");
  AppendMenuW(msg, MF_STRING, IDM_FORWARD, L"Reenviar\tCtrl+Mayús+R");
  AppendMenuW(msg, MF_STRING, IDM_SCHEDULE, L"Programar un envío\tCtrl+Mayús+N");
  AppendMenuW(msg, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(msg, MF_STRING, IDM_DELETE, L"Eliminar el mensaje\tSupr");
  AppendMenuW(msg, MF_STRING, IDM_SAVE_ATT, L"Guardar los adjuntos...");
  AppendMenuW(bar, MF_POPUP, (UINT_PTR)msg, L"Mensaje");
  HMENU view = CreatePopupMenu();
  AppendMenuW(view, MF_STRING, IDM_PANE_TREE, L"Carpetas\tF6");
  AppendMenuW(view, MF_STRING, IDM_PANE_LIST, L"Mensajes");
  AppendMenuW(view, MF_STRING, IDM_PANE_READ, L"Lectura");
  AppendMenuW(bar, MF_POPUP, (UINT_PTR)view, L"Ver");
  HMENU help = CreatePopupMenu();
  AppendMenuW(help, MF_STRING, IDM_HELP_KEYS, L"Atajos de teclado");
  AppendMenuW(help, MF_STRING, IDM_ABOUT, L"Acerca de Servicios de Radio Mail");
  AppendMenuW(bar, MF_POPUP, (UINT_PTR)help, L"Ayuda");
  SetMenu(hwnd, bar);
}

static void layout_main(HWND hwnd) {
  RECT rc;
  GetClientRect(hwnd, &rc);
  int status_h = 24;
  if (g_status) {
    RECT sr;
    GetWindowRect(g_status, &sr);
    status_h = sr.bottom - sr.top;
  }
  int w = rc.right, h = rc.bottom - status_h;
  int tree_w = w * 28 / 100;
  if (tree_w < 180) tree_w = 180;
  int list_h = (h - 8) * 45 / 100;
  MoveWindow(g_tree, 0, 0, tree_w, h, TRUE);
  MoveWindow(g_list, tree_w + 4, 0, w - tree_w - 4, list_h, TRUE);
  MoveWindow(g_read, tree_w + 4, list_h + 4, w - tree_w - 4, h - list_h - 4, TRUE);
  if (g_status) SendMessageW(g_status, WM_SIZE, 0, 0);
}

static void on_tree_selection(HWND hwnd, LPARAM lp) {
  NMTREEVIEWW* nm = (NMTREEVIEWW*)lp;
  if (!nm->itemNew.hItem) return;
  LPARAM data = nm->itemNew.lParam;
  int acc = (int)(data / 1000);
  int f = (int)(data % 1000);
  if (acc < 0 || acc >= (int)g_acc.size()) return;
  g_cur_account = acc;
  AccountState& a = *g_acc[(size_t)acc];
  if (f == 0) {
    a.open_folder.clear();
    a.messages.clear();
    fill_list(a);
    show_message_text("");
    if (!a.folders_loaded) {
      Job j;
      j.kind = JOB_FOLDERS;
      enqueue(acc, j);
    }
    return;
  }
  if (f - 1 >= (int)a.folders.size()) return;
  a.open_folder = a.folders[(size_t)(f - 1)].name;
  a.messages.clear();
  fill_list(a);
  show_message_text("");
  Job j;
  j.kind = JOB_HEADERS;
  j.folder = a.open_folder;
  say("Abriendo " + a.open_folder + "...");
  enqueue(acc, j);
}

static void on_list_selection() {
  if (g_cur_account < 0) return;
  int row = ListView_GetNextItem(g_list, -1, LVNI_SELECTED);
  if (row < 0) return;
  AccountState& a = *g_acc[(size_t)g_cur_account];
  if (row >= (int)a.messages.size()) return;
  unsigned uid = a.messages[(size_t)row].uid;
  Job j;
  j.kind = JOB_BODY;
  j.uid = uid;
  enqueue(g_cur_account, j);
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_CREATE: {
      g_main = hwnd;
      build_menu(hwnd);
      g_tree = CreateWindowExW(WS_EX_CLIENTEDGE, WC_TREEVIEWW, L"Carpetas",
                               WS_CHILD | WS_VISIBLE | TVS_HASLINES | TVS_HASBUTTONS | TVS_LINESATROOT |
                                   TVS_SHOWSELALWAYS,
                               0, 0, 200, 300, hwnd, (HMENU)IDC_TREE, GetModuleHandleW(nullptr), nullptr);
      g_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"Mensajes",
                               WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0, 400, 200,
                               hwnd, (HMENU)IDC_LIST, GetModuleHandleW(nullptr), nullptr);
      ListView_SetExtendedListViewStyle(g_list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
      {
        LVCOLUMNW col;
        memset(&col, 0, sizeof col);
        col.mask = LVCF_TEXT | LVCF_WIDTH;
        col.pszText = (LPWSTR)L"";
        col.cx = 60;
        SendMessageW(g_list, LVM_INSERTCOLUMNW, 0, (LPARAM)&col);
        col.pszText = (LPWSTR)L"De";
        col.cx = 220;
        SendMessageW(g_list, LVM_INSERTCOLUMNW, 1, (LPARAM)&col);
        col.pszText = (LPWSTR)L"Asunto";
        col.cx = 320;
        SendMessageW(g_list, LVM_INSERTCOLUMNW, 2, (LPARAM)&col);
        col.pszText = (LPWSTR)L"Fecha";
        col.cx = 170;
        SendMessageW(g_list, LVM_INSERTCOLUMNW, 3, (LPARAM)&col);
      }
      g_read = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                               WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL,
                               0, 0, 400, 200, hwnd, (HMENU)IDC_READ, GetModuleHandleW(nullptr), nullptr);
      g_status = CreateWindowExW(0, STATUSCLASSNAMEW, L"Servicios de Radio Mail", WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                                 0, 0, 0, 0, hwnd, (HMENU)IDC_STATUS, GetModuleHandleW(nullptr), nullptr);
      win::tray_add(hwnd, L"Servicios de Radio Mail");
      update_tray_tip();
      SetTimer(hwnd, 1, 60000, nullptr);
      SetTimer(hwnd, 2, (UINT)g_settings.check_minutes * 60000, nullptr);
      return 0;
    }
    case WM_SIZE:
      layout_main(hwnd);
      return 0;
    case WM_GETMINMAXINFO: {
      MINMAXINFO* mm = (MINMAXINFO*)lp;
      mm->ptMinTrackSize.x = 640;
      mm->ptMinTrackSize.y = 400;
      return 0;
    }
    case WM_NOTIFY: {
      NMHDR* nh = (NMHDR*)lp;
      if (nh->idFrom == IDC_TREE && nh->code == TVN_SELCHANGEDW) {
        on_tree_selection(hwnd, lp);
        return 0;
      }
      if (nh->idFrom == IDC_LIST) {
        if (nh->code == LVN_ITEMCHANGED) {
          NMLISTVIEW* nv = (NMLISTVIEW*)lp;
          if ((nv->uChanged & LVIF_STATE) && (nv->uNewState & LVIS_SELECTED) && !(nv->uOldState & LVIS_SELECTED))
            on_list_selection();
          return 0;
        }
        if (nh->code == LVN_KEYDOWN) {
          NMLVKEYDOWN* k = (NMLVKEYDOWN*)lp;
          if (k->wVKey == VK_DELETE) {
            SendMessageW(hwnd, WM_COMMAND, IDM_DELETE, 0);
            return 0;
          }
        }
      }
      return 0;
    }
    case WM_COMMAND: {
      int id = LOWORD(wp);
      switch (id) {
        case IDM_ADD_ACCOUNT: {
          win::AccountConfig cfg;
          if (ask_account(cfg)) {
            add_account_state(cfg);
            win::save_accounts([&] {
              std::vector<win::AccountConfig> list;
              for (auto& a : g_acc) list.push_back(a->cfg);
              return list;
            }());
            populate_tree();
            int idx = (int)g_acc.size() - 1;
            Job j;
            j.kind = JOB_FOLDERS;
            enqueue(idx, j);
            Job k;
            k.kind = JOB_CHECK;
            enqueue(idx, k);
            say("Cuenta añadida: " + cfg.email);
          }
          return 0;
        }
        case IDM_CHECK_NOW:
          for (size_t i = 0; i < g_acc.size(); ++i) {
            Job j;
            j.kind = JOB_CHECK;
            enqueue((int)i, j);
          }
          refresh_current_folder();
          say("Comprobando el correo...");
          return 0;
        case IDM_UPDATE:
          win::updater_check_async(hwnd, true);
          say("Buscando actualizaciones...");
          return 0;
        case IDM_EXIT:
          DestroyWindow(hwnd);
          return 0;
        case IDM_NEW:
          open_compose(g_cur_account >= 0 ? g_cur_account : (g_acc.empty() ? -1 : 0), "", "", "", "", "", false);
          return 0;
        case IDM_REPLY:
          do_reply(false);
          return 0;
        case IDM_FORWARD:
          do_reply(true);
          return 0;
        case IDM_SCHEDULE:
          open_compose(g_cur_account >= 0 ? g_cur_account : (g_acc.empty() ? -1 : 0), "", "", "", "", "", true);
          return 0;
        case IDM_DELETE: {
          MsgInfo* m = selected_message();
          if (!m) {
            say("Selecciona antes un mensaje");
            return 0;
          }
          if (MessageBoxW(hwnd, L"¿Eliminar el mensaje seleccionado?", L"Servicios de Radio Mail",
                          MB_YESNO | MB_ICONQUESTION) != IDYES)
            return 0;
          Job j;
          j.kind = JOB_DELETE;
          j.uid = m->uid;
          enqueue(g_cur_account, j);
          return 0;
        }
        case IDM_SAVE_ATT:
          save_attachments();
          return 0;
        case IDM_PANE_TREE:
          focus_pane(0);
          return 0;
        case IDM_PANE_LIST:
          focus_pane(1);
          return 0;
        case IDM_PANE_READ:
          focus_pane(2);
          return 0;
        case IDM_HELP_KEYS:
          MessageBoxW(hwnd,
                      L"F5: actualizar la lista de correos del servidor\r\n"
                      L"Ctrl+N: mensaje nuevo\r\n"
                      L"Ctrl+Mayús+N: programar un envío\r\n"
                      L"Ctrl+R: responder\r\n"
                      L"Ctrl+Mayús+R: reenviar\r\n"
                      L"Supr: eliminar el mensaje\r\n"
                      L"F6: cambiar entre carpetas, mensajes y lectura\r\n"
                      L"Ctrl+A: añadir una cuenta\r\n"
                      L"Ctrl+U: buscar actualizaciones",
                      L"Atajos de teclado", MB_ICONINFORMATION);
          return 0;
        case IDM_ABOUT:
          MessageBoxW(hwnd,
                      L"Servicios de Radio Mail\r\nGestor de correo accesible, multicuenta y multiservidor.\r\n"
                      L"Servicios de Radio",
                      L"Acerca de", MB_ICONINFORMATION);
          return 0;
        case win::ID_TRAY_OPEN:
          ShowWindow(hwnd, SW_SHOW);
          ShowWindow(hwnd, SW_RESTORE);
          SetForegroundWindow(hwnd);
          return 0;
        case win::ID_TRAY_CHECK:
          SendMessageW(hwnd, WM_COMMAND, IDM_CHECK_NOW, 0);
          return 0;
        case win::ID_TRAY_NOTIFY:
          g_settings.notify = !g_settings.notify;
          win::save_settings(g_settings);
          say(g_settings.notify ? "Avisos de correo nuevo activados" : "Avisos de correo nuevo desactivados");
          return 0;
        case win::ID_TRAY_EXIT:
          DestroyWindow(hwnd);
          return 0;
      }
      return 0;
    }
    case WM_TIMER:
      if (wp == 1) check_outbox();
      else if (wp == 2) {
        for (size_t i = 0; i < g_acc.size(); ++i) {
          Job j;
          j.kind = JOB_CHECK;
          enqueue((int)i, j);
        }
      }
      return 0;
    case WM_APP_RESULT:
      handle_result((Result*)lp);
      return 0;
    case win::WM_UPD_ANNOUNCE: {
      std::string* s = (std::string*)lp;
      if (s) {
        say(*s);
        delete s;
      }
      return 0;
    }
    case win::WM_UPD_QUIT:
      DestroyWindow(hwnd);
      return 0;
    case win::WM_TRAY: {
      UINT ev = LOWORD(lp);
      if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK) {
        ShowWindow(hwnd, SW_SHOW);
        ShowWindow(hwnd, SW_RESTORE);
        SetForegroundWindow(hwnd);
      } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
        win::tray_menu(hwnd, g_settings.notify);
      }
      return 0;
    }
    case WM_CLOSE:
      if (g_settings.close_to_tray) {
        ShowWindow(hwnd, SW_HIDE);
        say("El programa sigue abierto en la bandeja del sistema");
        return 0;
      }
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY: {
      win::tray_remove();
      for (auto& a : g_acc) {
        {
          std::lock_guard<std::mutex> lk(a->mu);
          a->stop = true;
        }
        a->cv.notify_all();
        if (a->th.joinable()) a->th.join();
      }
      PostQuitMessage(0);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
  INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_TREEVIEW_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
  InitCommonControlsEx(&icc);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  HANDLE once = CreateMutexW(nullptr, FALSE, L"ServiciosDeRadioMailUnica");
  if (once && GetLastError() == ERROR_ALREADY_EXISTS) {
    HWND prev = FindWindowW(L"SRCMailMain", nullptr);
    if (prev) {
      ShowWindow(prev, SW_SHOW);
      ShowWindow(prev, SW_RESTORE);
      SetForegroundWindow(prev);
      PostMessageW(prev, WM_APP_SHOW, 0, 0);
    }
    return 0;
  }

  g_settings = win::load_settings();
  std::vector<win::AccountConfig> accounts = win::load_accounts();

  WNDCLASSEXW wc = {sizeof wc};
  wc.lpfnWndProc = main_proc;
  wc.hInstance = hInst;
  wc.lpszClassName = L"SRCMailMain";
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
  RegisterClassExW(&wc);

  HWND hwnd = CreateWindowExW(0, L"SRCMailMain", L"Servicios de Radio Mail", WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, 1000, 640, nullptr, nullptr, hInst, nullptr);
  if (!hwnd) return 1;

  for (const auto& cfg : accounts) add_account_state(cfg);
  populate_tree();
  for (size_t i = 0; i < g_acc.size(); ++i) {
    Job j;
    j.kind = JOB_FOLDERS;
    enqueue((int)i, j);
    Job k;
    k.kind = JOB_CHECK;
    enqueue((int)i, k);
  }

  ShowWindow(hwnd, g_settings.start_hidden ? SW_HIDE : (nShow == 0 ? SW_SHOW : nShow));
  UpdateWindow(hwnd);

  ACCEL accels[] = {
      {FVIRTKEY, VK_F5, IDM_CHECK_NOW},
      {FVIRTKEY | FCONTROL, 'N', IDM_NEW},
      {FVIRTKEY | FCONTROL | FSHIFT, 'N', IDM_SCHEDULE},
      {FVIRTKEY | FCONTROL, 'R', IDM_REPLY},
      {FVIRTKEY | FCONTROL | FSHIFT, 'R', IDM_FORWARD},
      {FVIRTKEY, VK_F6, IDM_PANE_LIST},
      {FVIRTKEY | FCONTROL, 'U', IDM_UPDATE},
      {FVIRTKEY | FCONTROL, 'A', IDM_ADD_ACCOUNT},
  };
  HACCEL hAccel = CreateAcceleratorTableW(accels, (int)(sizeof accels / sizeof accels[0]));

  if (g_settings.start_hidden == false) win::updater_check_async(hwnd, false);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    if (msg.message == WM_APP_SHOW) {
      ShowWindow(hwnd, SW_SHOW);
      ShowWindow(hwnd, SW_RESTORE);
      SetForegroundWindow(hwnd);
      continue;
    }
    if (!TranslateAcceleratorW(hwnd, hAccel, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }
  if (hAccel) DestroyAcceleratorTable(hAccel);
  return 0;
}
