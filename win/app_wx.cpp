// Servicios de Radio Mail: ventana wxWidgets.
// Árbol de carpetas, lista de mensajes y lectura, en ese orden de recorrido para NVDA.
// Un solo proceso: el motor de correo (core/) trabaja en hilos dentro de esta misma aplicación.
#include <wx/wx.h>
#include <wx/listctrl.h>
#include <wx/treectrl.h>
#include <wx/splitter.h>
#include <wx/taskbar.h>
#include <wx/filedlg.h>
#include <wx/statline.h>
#include <wx/filename.h>
#include <wx/dirdlg.h>
#include <wx/textdlg.h>
#include <wx/utils.h>
#include <wx/artprov.h>
#include <wx/dcmemory.h>
#include <wx/tokenzr.h>
#include <wx/webrequest.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/uri.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <condition_variable>
#include <chrono>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../core/imap.h"
#include "../core/mime.h"
#include "../core/smtp.h"
#include "../core/util.h"
#include "anuncio.h"
#include "config.h"
#include "oauth_flow.h"
#include "transport_schannel.h"

using namespace src;

namespace {

enum JobKind { JOB_FOLDERS = 1, JOB_HEADERS, JOB_BODY, JOB_CHECK, JOB_DELETE, JOB_SEND, JOB_PROGRESS };

struct Job {
  int kind = 0;
  wxString folder;
  unsigned uid = 0;
  std::shared_ptr<OutgoingMessage> mail;
  int want = 100;  // cuantos mensajes se piden al abrir una carpeta
};

struct Result {
  int kind = 0;
  size_t account = 0;
  bool ok = false;
  int total = 0;  // mensajes que hay en la carpeta
  wxString error;
  wxString folder;
  unsigned uid = 0;
  std::vector<ImapFolder> folders;
  std::vector<ImapHeaderInfo> heads;
  std::string raw;
  bool new_mail = false;
  int new_count = 0;
};

struct AccountWorker {
  win::AccountConfig cfg;
  std::vector<ImapFolder> folders;
  bool folders_loaded = false;
  wxString open_folder;
  std::vector<ImapHeaderInfo> messages;
  std::vector<Attachment> attachments;
  std::string last_raw;
  std::unique_ptr<win::SchannelTransport> tr;
  std::unique_ptr<ImapClient> imap;
  std::thread th;
  std::mutex mu;
  std::condition_variable cv;
  std::deque<Job> jobs;
  bool stop = false;
  // Contraseña rechazada: se deja de intentar sola hasta que edite la cuenta.
  // Asi no se repiten intentos fallidos que acaban bloqueando la IP.
  bool clave_mala = false;
  int fallos_clave = 0;
  long long last_check = 0;  // cuando se comprobo por ultima vez
  std::atomic<bool> cancelar{false};  // corta la descarga en curso
  // OAuth: token de acceso en memoria y su caducidad (segundos unix).
  std::string access_token;
  long token_expires_at = 0;
};

// Pide un token de acceso para la cuenta, renovándolo si hace falta.
// Reconoce los avisos con los que los servidores rechazan la contrasena.
bool parece_clave_mala(const std::string& err) {
  std::string e = to_lower(err);
  return e.find("authenticationfailed") != std::string::npos ||
         e.find("authentication failed") != std::string::npos ||
         e.find("invalid credentials") != std::string::npos ||
         e.find("login failed") != std::string::npos ||
         e.find("invalid username or password") != std::string::npos ||
         e.find("contrase") != std::string::npos ||
         e.find("no se pudo autenticar") != std::string::npos;
}

bool ensure_access_token(AccountWorker& a, std::string& err) {
  long long ahora = (long long)::time(nullptr);
  if (!a.access_token.empty() && a.token_expires_at > ahora + 60) return true;
  if (a.cfg.refresh_token.empty()) {
    err = "La cuenta no tiene permiso de Google guardado. Edita la cuenta y pulsa «Autorizar con Google».";
    return false;
  }
  std::string token;
  long expires = 0;
  if (!win::google_refresh(a.cfg.refresh_token, token, expires, err)) return false;
  a.access_token = token;
  a.token_expires_at = (long)(ahora + (expires > 0 ? expires : 3000));
  return true;
}

wxString W2(const std::string& s) { return wxString::FromUTF8(s.c_str()); }
std::string U8(const wxString& s) { return std::string(s.utf8_str()); }

// ------------------------------------------------------------------ lista de mensajes
// Lista virtual: la ventana solo pide el texto de las filas que se ven, asi que
// con miles de mensajes no se queda colgada al cargarlos.
class MessageList : public wxListCtrl {
 public:
  explicit MessageList(wxWindow* parent)
      : wxListCtrl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                   wxLC_REPORT | wxLC_SINGLE_SEL | wxLC_VIRTUAL | wxBORDER_SIMPLE) {}

  void SetSource(const std::vector<ImapHeaderInfo>* fuente) {
    fuente_ = fuente;
    SetItemCount(fuente_ ? (long)fuente_->size() : 0);
    Refresh();
  }

 protected:
  wxString OnGetItemText(long fila, long columna) const override {
    if (!fuente_ || fila < 0 || (size_t)fila >= fuente_->size()) return wxEmptyString;
    const ImapHeaderInfo& h = (*fuente_)[(size_t)fila];
    switch (columna) {
      case 0: return h.seen ? wxT(" ") : wxT("Nuevo");
      case 1: return W2(h.from);
      case 2: return h.subject.empty() ? wxT("(sin asunto)") : W2(h.subject);
      case 3: return W2(h.date);
      default: return wxEmptyString;
    }
  }

 private:
  const std::vector<ImapHeaderInfo>* fuente_ = nullptr;
};


bool ensure_conn(AccountWorker& a, std::string& err) {
  if (a.imap) return true;
  a.tr.reset(new win::SchannelTransport());
  if (!a.tr->open(a.cfg.imap_host, a.cfg.imap_port, a.cfg.imap_ssl, err)) {
    a.tr.reset();
    return false;
  }
  a.imap.reset(new ImapClient(a.tr.get()));
  bool autenticado = false;
  if (!a.imap->start(err)) {
    a.imap.reset();
    a.tr.reset();
    return false;
  }
  if (a.cfg.oauth) {
    std::string terr;
    if (ensure_access_token(a, terr)) autenticado = a.imap->authenticate_xoauth2(a.cfg.user, a.access_token, err);
    else err = terr;
  } else {
    autenticado = a.imap->login(a.cfg.user, a.cfg.password, err);
  }
  if (!autenticado) {
    if (parece_clave_mala(err)) {
      ++a.fallos_clave;
      a.clave_mala = true;
    }
    a.imap.reset();
    a.tr.reset();
    return false;
  }
  a.clave_mala = false;
  a.fallos_clave = 0;
  a.last_check = 0;
  return true;
}

void drop_conn(AccountWorker& a) {
  a.imap.reset();
  a.tr.reset();
}

void process_job(size_t idx, AccountWorker& a, const Job& j, Result& r,
                 const std::function<void(std::shared_ptr<Result>)>& avisar) {
  std::string err;
  r.kind = j.kind;
  r.account = idx;
  switch (j.kind) {
    case JOB_FOLDERS: {
      if (!ensure_conn(a, err)) { r.error = W2(err); drop_conn(a); return; }
      if (!a.imap->list_folders(r.folders, err)) { r.error = W2(err); drop_conn(a); return; }
      r.ok = true;
      return;
    }
    case JOB_HEADERS: {
      if (!ensure_conn(a, err)) { r.error = W2(err); drop_conn(a); return; }
      int exists = 0;
      long uv = 0;
      if (!a.imap->select_folder(U8(j.folder), exists, uv, err)) { r.error = W2(err); drop_conn(a); return; }
      {
        // Aviso de cuantos hay antes de empezar, para que sepa que esta trabajando.
        std::shared_ptr<Result> aviso = std::make_shared<Result>();
        aviso->kind = JOB_PROGRESS;
        aviso->account = idx;
        aviso->ok = true;
        aviso->total = exists;
        aviso->folder = j.folder;
        avisar(aviso);
      }
      a.cancelar = false;
      a.imap->set_cancel_flag(&a.cancelar);
      auto ultimo_aviso = std::make_shared<std::chrono::steady_clock::time_point>(
          std::chrono::steady_clock::now());
      bool bajado = a.imap->fetch_recent(exists, j.want, r.heads, err, [&](int hechos, int total_pedido) {
        // Sin ser pesado: como mucho un aviso cada ocho segundos, y siempre el ultimo.
        auto ahora = std::chrono::steady_clock::now();
        if (hechos < total_pedido && ahora - *ultimo_aviso < std::chrono::seconds(8)) return;
        *ultimo_aviso = ahora;
        std::shared_ptr<Result> aviso = std::make_shared<Result>();
        aviso->kind = JOB_PROGRESS;
        aviso->account = idx;
        aviso->ok = true;
        aviso->total = total_pedido;
        aviso->new_count = hechos;
        aviso->folder = j.folder;
        avisar(aviso);
      });
      a.imap->set_cancel_flag(nullptr);
      if (!bajado) { r.error = W2(err); drop_conn(a); return; }
      // El mensaje mas nuevo, arriba: al abrir la carpeta se empieza por lo ultimo.
      std::reverse(r.heads.begin(), r.heads.end());
      r.total = exists;
      r.folder = j.folder;
      r.ok = true;
      return;
    }
    case JOB_BODY: {
      if (!ensure_conn(a, err)) { r.error = W2(err); drop_conn(a); return; }
      if (!a.imap->fetch_body(j.uid, r.raw, err)) { r.error = W2(err); drop_conn(a); return; }
      r.uid = j.uid;
      r.ok = true;
      std::string ignore;
      a.imap->store_flags(j.uid, {"\\Seen"}, true, ignore);
      return;
    }
    case JOB_CHECK: {
      if (!ensure_conn(a, err)) { r.error = W2(err); drop_conn(a); return; }
      int exists = 0;
      long uv = 0;
      if (!a.imap->select_folder("INBOX", exists, uv, err)) { r.error = W2(err); drop_conn(a); return; }
      std::vector<ImapHeaderInfo> heads;
      unsigned from = a.cfg.last_uid ? a.cfg.last_uid + 1 : 0;
      if (!a.imap->fetch_headers(from, 0, heads, err)) { r.error = W2(err); drop_conn(a); return; }
      unsigned max_uid = a.cfg.last_uid;
      int nuevos = 0;
      for (const auto& h : heads) {
        if (h.uid > max_uid) max_uid = h.uid;
        if (!a.cfg.last_uid || h.uid > a.cfg.last_uid) ++nuevos;
      }
      a.cfg.last_uid = max_uid;
      r.new_count = nuevos;
      r.new_mail = nuevos > 0;
      r.heads = heads;
      r.folder = wxT("INBOX");
      r.ok = true;
      return;
    }
    case JOB_DELETE: {
      if (!ensure_conn(a, err)) { r.error = W2(err); drop_conn(a); return; }
      if (!a.imap->store_flags(j.uid, {"\\Deleted"}, true, err)) { r.error = W2(err); drop_conn(a); return; }
      if (!a.imap->expunge(err)) { r.error = W2(err); drop_conn(a); return; }
      r.uid = j.uid;
      r.ok = true;
      return;
    }
    case JOB_SEND: {
      win::SchannelTransport tr;
      std::string e2;
      if (!tr.open(a.cfg.smtp_host, a.cfg.smtp_port, a.cfg.smtp_ssl, e2)) { r.error = W2(e2); return; }
      SmtpClient smtp(&tr);
      if (!smtp.start(e2) || !smtp.ehlo(e2, e2)) { r.error = W2(e2); return; }
      if (!a.cfg.smtp_ssl && a.cfg.smtp_starttls && smtp.supports("STARTTLS")) {
        if (!smtp.start_tls(a.cfg.smtp_host, e2)) { r.error = W2(e2); return; }
      }
      if (a.cfg.oauth) {
        std::string terr;
        if (!ensure_access_token(a, terr)) { r.error = W2(terr); return; }
        if (!smtp.auth_xoauth2(a.cfg.user, a.access_token, e2)) { r.error = W2(e2); return; }
      } else if (!smtp.auth(a.cfg.user, a.cfg.password, e2)) {
        if (parece_clave_mala(e2)) {
          ++a.fallos_clave;
          a.clave_mala = true;
        }
        r.error = W2(e2);
        return;
      }
      OutgoingMessage& m = *j.mail;
      std::vector<std::string> rcpts;
      std::string all = m.to + "," + m.cc;
      for (const auto& part : split(all, ',')) {
        std::string addr = trim(part);
        size_t lt = addr.find('<'), gt = addr.find('>', lt == std::string::npos ? 0 : lt);
        if (lt != std::string::npos && gt != std::string::npos) addr = addr.substr(lt + 1, gt - lt - 1);
        if (addr.find('@') != std::string::npos) rcpts.push_back(addr);
      }
      if (rcpts.empty()) { r.error = wxT("No hay destinatario"); return; }
      time_t now = time(nullptr);
      char idbuf[160];
      snprintf(idbuf, sizeof idbuf, "<%lld.%s@serviciosderadio.com>", (long long)now, a.cfg.email.c_str());
      std::string built = build_message(m, format_rfc2822_date((long long)now), idbuf);
      if (!smtp.send_mail(a.cfg.email, rcpts, built, e2)) { r.error = W2(e2); return; }
      std::string ignore;
      smtp.quit(ignore);
      r.ok = true;
      return;
    }
  }
}

wxString display_message(const Message& m, std::vector<std::string>* enlaces) {
  wxString out;
  out << wxT("De: ") << W2(m.from) << wxT("\n");
  out << wxT("Para: ") << W2(m.to) << wxT("\n");
  if (!m.cc.empty()) out << wxT("CC: ") << W2(m.cc) << wxT("\n");
  out << wxT("Fecha: ") << W2(m.date) << wxT("\n");
  out << wxT("Asunto: ") << W2(m.subject) << wxT("\n");
  if (!m.attachments.empty()) {
    out << wxT("Adjuntos: ");
    for (size_t i = 0; i < m.attachments.size(); ++i) {
      if (i) out << wxT(", ");
      out << W2(m.attachments[i].filename) << wxT(" (") << (int)(m.attachments[i].data.size() / 1024) << wxT(" KB)");
    }
    out << wxT("\n");
  }
  // El cuerpo: si el correo trae HTML se saca de ahi, que es donde estan las
  // direcciones de los enlaces. Las direcciones partidas se juntan.
  std::string cuerpo = m.body_text;
  if (!m.body_html.empty()) {
    std::vector<std::string> del_html;
    cuerpo = html_to_text(m.body_html, &del_html);
    if (enlaces) {
      for (const auto& e : del_html) {
        bool ya = false;
        for (const auto& x : *enlaces) ya = ya || x == e;
        if (!ya) enlaces->push_back(e);
      }
    }
  }
  cuerpo = unir_urls_partidas(cuerpo);
  if (enlaces) {
    for (const auto& e : sacar_enlaces(cuerpo)) {
      bool ya = false;
      for (const auto& x : *enlaces) ya = ya || x == e;
      if (!ya) enlaces->push_back(e);
    }
  }
  out << wxT("\n") << W2(cuerpo);
  return out;
}

const char* kVersionUrl =
    "https://serviciosderadio.com/software/updates/serviciosderadiomail/dev/version.txt";
const char* kSetupUrl =
    "https://serviciosderadio.com/software/updates/serviciosderadiomail/dev/ServiciosRadioMail_Setup_DEV.exe";
const char* kAppVersion = "0.1.21-dev";

bool read_file(const wxString& path, std::string& out) {
  FILE* f = wxFopen(path, wxT("rb"));
  if (!f) return false;
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
  fclose(f);
  return true;
}

std::string mime_for(const wxString& path) {
  wxString p = path.Lower();
  if (p.EndsWith(wxT(".pdf"))) return "application/pdf";
  if (p.EndsWith(wxT(".jpg")) || p.EndsWith(wxT(".jpeg"))) return "image/jpeg";
  if (p.EndsWith(wxT(".png"))) return "image/png";
  if (p.EndsWith(wxT(".txt"))) return "text/plain";
  if (p.EndsWith(wxT(".mp3"))) return "audio/mpeg";
  if (p.EndsWith(wxT(".wav"))) return "audio/wav";
  if (p.EndsWith(wxT(".zip"))) return "application/zip";
  if (p.EndsWith(wxT(".docx")))
    return "application/vnd.openxmlformats-officedocument.wordprocessingml.document";
  return "application/octet-stream";
}

struct FolderData : public wxTreeItemData {
  FolderData(size_t a, int f) : account(a), folder(f) {}
  size_t account;
  int folder;
};

wxIcon make_mail_icon() {
  wxBitmap bmp(16, 16, 32);
  wxMemoryDC dc(bmp);
  dc.SetBackground(wxBrush(wxColour(20, 40, 80)));
  dc.Clear();
  dc.SetPen(*wxTRANSPARENT_PEN);
  dc.SetBrush(wxBrush(wxColour(240, 170, 20)));
  dc.DrawRectangle(1, 3, 14, 10);
  dc.SetPen(wxPen(wxColour(20, 40, 80), 1));
  dc.DrawLine(1, 3, 8, 8);
  dc.DrawLine(14, 3, 8, 8);
  dc.SelectObject(wxNullBitmap);
  wxIcon icon;
  icon.CopyFromBitmap(bmp);
  return icon;
}

}  // namespace

// ------------------------------------------------------------------ identificadores
enum {
  ID_COMPROBAR = wxID_HIGHEST + 200,
  ID_ANADIR_CUENTA,
  ID_CUENTAS,
  ID_ACTUALIZAR,
  ID_SALIR,
  ID_NUEVO,
  ID_RESPONDER,
  ID_REENVIAR,
  ID_PROGRAMAR,
  ID_ELIMINAR,
  ID_GUARDAR_ADJUNTOS,
  ID_PANEL_CARPETAS,
  ID_PANEL_MENSAJES,
  ID_CARGAR_MAS,
  ID_CARGAR_TODO,
  ID_CANCELAR_DESCARGA,
  ID_DESCARGAR_TODO,
  ID_ATAJOS,
  ID_ACERCA,
  ID_TRAY_ABRIR,
  ID_TRAY_COMPROBAR,
  ID_TRAY_AVISOS,
  ID_TRAY_SALIR,
  ID_TIMER_CHECK,
  ID_TIMER_OUTBOX,
  ID_TIMER_MOSTRAR,
};

class MainFrame;

// ------------------------------------------------------------------ bandeja del sistema
class MailTray : public wxTaskBarIcon {
 public:
  explicit MailTray(MainFrame* frame) : frame_(frame) {}
  wxMenu* CreatePopupMenu() override;
  bool avisos = true;

 private:
  MainFrame* frame_;
};

// ------------------------------------------------------------------ ventana principal
class MainFrame : public wxFrame {
 public:
  MainFrame();
  ~MainFrame() override;

  void Enqueue(size_t account, Job job);
  void Say(const wxString& text);
  void Notify(const wxString& text);
  void UpdateTrayTip();
  void Compose(const wxString& to, const wxString& subject, const wxString& body, bool ask_schedule);
  void SaveAccounts();
  void AddAccountNow(const win::AccountConfig& cfg);
  void CheckAll(bool forzar = false);
  void CheckDue();
  void CheckForUpdates(bool manual);

 private:
  void BuildMenus();
  void StartWorker(size_t idx);
  void WorkerLoop(size_t idx);
  void OnResult(std::shared_ptr<Result> r);
  void PopulateTree();
  void OpenFolder(size_t idx, const wxString& folder);
  void LoadMore();
  void LoadAll();
  void ToggleDescargarTodo();
  void Mostrar();
  void OpenSelectedMessage();
  void Reply(bool forward);
  void DeleteSelected();
  void CheckOutbox();
  void ShowAccountDialog();
  void ShowAccountsDialog();
  void RemoveAccount(size_t idx);
  void UpdateAccount(size_t idx, const win::AccountConfig& cfg);
  wxString SelectedSender() const;
  wxString SelectedSubject() const;
  std::string SelectedMessageId() const;

  wxTreeCtrl* tree_ = nullptr;
  MessageList* list_ = nullptr;
  wxSplitterWindow* split_main_ = nullptr;
  MailTray* tray_ = nullptr;
  wxTimer check_timer_;
  wxTimer outbox_timer_;
  wxTimer mostrar_timer_;
  HANDLE mostrar_evento_ = nullptr;  // lo pulsa otra instancia al abrirse
  std::vector<std::unique_ptr<AccountWorker>> accounts_;
  win::Settings settings_;
  int unread_ = 0;
  int want_ = 100;  // cuantos mensajes se piden; 0 = todos los de la carpeta
  int last_total_ = 0;  // mensajes que dijo el servidor en la ultima consulta
  int cur_account_ = -1;
  bool salir_de_verdad_ = false;  // Ctrl+Alt+F4: cerrar sin quedarse en la bandeja
};

wxMenu* MailTray::CreatePopupMenu() {
  wxMenu* m = new wxMenu();
  m->Append(ID_TRAY_ABRIR, wxT("Abrir Servicios de Radio Mail"));
  m->Append(ID_TRAY_COMPROBAR, wxT("Comprobar correo ahora"));
  m->AppendCheckItem(ID_TRAY_AVISOS, wxT("Avisar de correo nuevo"));
  m->Check(ID_TRAY_AVISOS, avisos);
  m->AppendSeparator();
  m->Append(ID_TRAY_SALIR, wxT("Salir"));
  return m;
}

// ------------------------------------------------------------------ diálogo de cuenta
class AccountDialog : public wxDialog {
 public:
  explicit AccountDialog(wxWindow* parent, const win::AccountConfig* existing = nullptr);
  ~AccountDialog() override;
  win::AccountConfig result() const { return cfg_; }
  bool saved = false;

 private:
  void OnEmailChanged(wxFocusEvent&);
  void OnSave(wxCommandEvent&);
  void OnAuthorize(wxCommandEvent&);
  void OnAuthTimer(wxTimerEvent&);
  void RefreshOauthState();

  wxCheckBox* auto_ = nullptr;
  wxTextCtrl* minutos_ = nullptr;
  wxCheckBox* oauth_ = nullptr;
  wxButton* auth_btn_ = nullptr;
  wxStaticText* auth_state_ = nullptr;
  wxTimer auth_timer_{this, 4711};
  std::thread auth_thread_;
  // El hilo de autorización no toca el diálogo: escribe en estos datos
  // compartidos, así que puede seguir vivo aunque el diálogo se cierre.
  std::shared_ptr<win::GoogleAuthResult> auth_result_ = std::make_shared<win::GoogleAuthResult>();
  std::shared_ptr<std::atomic<bool>> auth_done_ = std::make_shared<std::atomic<bool>>(false);

  wxTextCtrl* name_ = nullptr;
  wxTextCtrl* email_ = nullptr;
  wxTextCtrl* user_ = nullptr;
  wxTextCtrl* pass_ = nullptr;
  wxTextCtrl* imap_host_ = nullptr;
  wxTextCtrl* imap_port_ = nullptr;
  wxCheckBox* imap_ssl_ = nullptr;
  wxTextCtrl* smtp_host_ = nullptr;
  wxTextCtrl* smtp_port_ = nullptr;
  wxCheckBox* smtp_ssl_ = nullptr;
  wxCheckBox* smtp_tls_ = nullptr;
  win::AccountConfig cfg_;
};

AccountDialog::AccountDialog(wxWindow* parent, const win::AccountConfig* existing)
    : wxDialog(parent, wxID_ANY, existing ? wxT("Editar la cuenta de correo") : wxT("Añadir una cuenta de correo")) {
  wxBoxSizer* v = new wxBoxSizer(wxVERTICAL);
  wxFlexGridSizer* g = new wxFlexGridSizer(2, 8, 8);
  g->AddGrowableCol(1);

  auto row = [&](const wxString& label, wxTextCtrl*& ctrl, long style = 0) {
    g->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
    ctrl = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(320, -1), style);
    g->Add(ctrl, 1, wxEXPAND);
  };
  row(wxT("Nombre de la cuenta:"), name_);
  row(wxT("Correo:"), email_);
  row(wxT("Usuario:"), user_);
  row(wxT("Contraseña:"), pass_, wxTE_PASSWORD);

  g->Add(new wxStaticText(this, wxID_ANY, wxT("Servidor de entrada (IMAP):")), 0, wxALIGN_CENTER_VERTICAL);
  wxBoxSizer* imap_row = new wxBoxSizer(wxHORIZONTAL);
  imap_host_ = new wxTextCtrl(this, wxID_ANY);
  imap_port_ = new wxTextCtrl(this, wxID_ANY, wxT("993"), wxDefaultPosition, wxSize(70, -1));
  imap_ssl_ = new wxCheckBox(this, wxID_ANY, wxT("SSL"));
  imap_ssl_->SetValue(true);
  imap_row->Add(imap_host_, 1, wxEXPAND | wxRIGHT, 6);
  imap_row->Add(imap_port_, 0, wxRIGHT, 6);
  imap_row->Add(imap_ssl_, 0, wxALIGN_CENTER_VERTICAL);
  g->Add(imap_row, 1, wxEXPAND);

  g->Add(new wxStaticText(this, wxID_ANY, wxT("Servidor de salida (SMTP):")), 0, wxALIGN_CENTER_VERTICAL);
  wxBoxSizer* smtp_row = new wxBoxSizer(wxHORIZONTAL);
  smtp_host_ = new wxTextCtrl(this, wxID_ANY);
  smtp_port_ = new wxTextCtrl(this, wxID_ANY, wxT("465"), wxDefaultPosition, wxSize(70, -1));
  smtp_ssl_ = new wxCheckBox(this, wxID_ANY, wxT("SSL"));
  smtp_ssl_->SetValue(true);
  smtp_row->Add(smtp_host_, 1, wxEXPAND | wxRIGHT, 6);
  smtp_row->Add(smtp_port_, 0, wxRIGHT, 6);
  smtp_row->Add(smtp_ssl_, 0, wxALIGN_CENTER_VERTICAL);
  g->Add(smtp_row, 1, wxEXPAND);

  v->Add(g, 1, wxEXPAND | wxALL, 12);
  smtp_tls_ = new wxCheckBox(this, wxID_ANY, wxT("Usar STARTTLS si el servidor lo pide"));
  v->Add(smtp_tls_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);

  wxStaticText* ayuda = new wxStaticText(
      this, wxID_ANY,
      wxT("Si la cuenta es de Gmail, Google no acepta la contraseña normal: hay que crear una\n"
          "contraseña de aplicación en la página de seguridad de la cuenta de Google y pegarla aquí."));
  v->Add(ayuda, 0, wxLEFT | wxRIGHT, 12);
  wxButton* pass_help = new wxButton(this, wxID_ANY, wxT("Abrir la página de contraseñas de aplicación"));
  v->Add(pass_help, 0, wxLEFT | wxRIGHT | wxTOP, 12);
  pass_help->Bind(wxEVT_BUTTON, [](wxCommandEvent&) {
    wxLaunchDefaultBrowser(wxT("https://myaccount.google.com/apppasswords"));
  });

  wxBoxSizer* auto_row = new wxBoxSizer(wxHORIZONTAL);
  auto_ = new wxCheckBox(this, wxID_ANY, wxT("Comprobar el correo automáticamente cada"));
  auto_->SetValue(true);
  minutos_ = new wxTextCtrl(this, wxID_ANY, wxT("3"), wxDefaultPosition, wxSize(60, -1));
  minutos_->SetName(wxT("Minutos entre comprobaciones"));
  auto_row->Add(auto_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
  auto_row->Add(minutos_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
  auto_row->Add(new wxStaticText(this, wxID_ANY, wxT("minutos (mínimo 1)")), 0, wxALIGN_CENTER_VERTICAL);
  v->Add(auto_row, 0, wxLEFT | wxRIGHT | wxTOP, 12);

  oauth_ = new wxCheckBox(this, wxID_ANY,
                          wxT("Gmail con el inicio de sesión de Google (recomendado, sin contraseña de aplicación)"));
  v->Add(oauth_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
  auth_btn_ = new wxButton(this, wxID_ANY, wxT("Autorizar con Google ahora..."));
  v->Add(auth_btn_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
  auth_state_ = new wxStaticText(this, wxID_ANY, wxT("Sin autorizar."));
  v->Add(auth_state_, 0, wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, 12);
  v->Add(CreateStdDialogButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, 12);

  SetSizerAndFit(v);
  CentreOnParent();
  if (existing) {
    cfg_ = *existing;
    name_->SetValue(W2(cfg_.name));
    email_->SetValue(W2(cfg_.email));
    user_->SetValue(W2(cfg_.user));
    imap_host_->SetValue(W2(cfg_.imap_host));
    imap_port_->SetValue(wxString::Format(wxT("%d"), cfg_.imap_port));
    imap_ssl_->SetValue(cfg_.imap_ssl);
    smtp_host_->SetValue(W2(cfg_.smtp_host));
    smtp_port_->SetValue(wxString::Format(wxT("%d"), cfg_.smtp_port));
    smtp_ssl_->SetValue(cfg_.smtp_ssl);
    smtp_tls_->SetValue(cfg_.smtp_starttls);
    oauth_->SetValue(cfg_.oauth);
    auto_->SetValue(cfg_.auto_check);
    minutos_->SetValue(wxString::Format(wxT("%d"), cfg_.check_minutes));
  }
  email_->Bind(wxEVT_KILL_FOCUS, &AccountDialog::OnEmailChanged, this);
  Bind(wxEVT_BUTTON, &AccountDialog::OnSave, this, wxID_OK);
  auth_btn_->Bind(wxEVT_BUTTON, &AccountDialog::OnAuthorize, this);
  Bind(wxEVT_TIMER, &AccountDialog::OnAuthTimer, this, auth_timer_.GetId());
  oauth_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { RefreshOauthState(); });
  auto_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { minutos_->Enable(auto_->GetValue()); });
  RefreshOauthState();
}

void AccountDialog::RefreshOauthState() {
  bool activo = oauth_->GetValue();
  auth_btn_->Enable(activo);
  pass_->Enable(!activo);
  if (!activo) {
    auth_state_->SetLabel(wxT("Sin autorizar. Se usará la contraseña de aplicación."));
  } else if (!cfg_.refresh_token.empty()) {
    auth_state_->SetLabel(wxT("Permiso de Google guardado para esta cuenta."));
  } else {
    auth_state_->SetLabel(wxT("Falta autorizar: pulsa «Autorizar con Google ahora»."));
  }
  Layout();
  Fit();
}

void AccountDialog::OnAuthorize(wxCommandEvent&) {
  if (auth_thread_.joinable()) return;
  wxString correo = email_->GetValue().Trim().Trim(false);
  auth_btn_->Enable(false);
  auth_state_->SetLabel(wxT("Esperando al navegador. Elige la cuenta y acepta el permiso."));
  Layout();
  std::shared_ptr<win::GoogleAuthResult> resultado = std::make_shared<win::GoogleAuthResult>();
  std::shared_ptr<std::atomic<bool>> hecho = std::make_shared<std::atomic<bool>>(false);
  auth_result_ = resultado;
  auth_done_ = hecho;
  std::string sugerido = U8(correo);
  if (auth_thread_.joinable()) auth_thread_.join();
  auth_thread_ = std::thread([resultado, hecho, sugerido]() {
    *resultado = win::google_authorize(sugerido);
    *hecho = true;
  });
  auth_timer_.Start(400);
}

AccountDialog::~AccountDialog() {
  auth_timer_.Stop();
  // Si la autorización sigue en marcha, el hilo termina solo: no toca el diálogo.
  if (auth_thread_.joinable()) auth_thread_.detach();
}

void AccountDialog::OnAuthTimer(wxTimerEvent&) {
  if (!auth_done_ || !(*auth_done_)) return;
  auth_timer_.Stop();
  if (auth_thread_.joinable()) auth_thread_.join();
  const win::GoogleAuthResult& r = *auth_result_;
  if (r.ok) {
    cfg_.oauth = true;
    cfg_.refresh_token = r.refresh_token;
    oauth_->SetValue(true);
    auth_state_->SetLabel(wxT("Autorizado. El permiso queda guardado y se renueva solo."));
    wxMessageBox(wxT("La cuenta ya está autorizada."), wxT("Servicios de Radio Mail"),
                 wxOK | wxICON_INFORMATION, this);
  } else {
    wxString aviso = wxString(wxT("No se pudo autorizar la cuenta.\n\n")) + W2(r.error);
    auth_state_->SetLabel(wxString(wxT("No se pudo autorizar: ")) + W2(r.error));
    wxMessageBox(aviso, wxT("Servicios de Radio Mail"), wxOK | wxICON_WARNING, this);
  }
  auth_btn_->Enable(true);
  Layout();
  Fit();
}

void AccountDialog::OnEmailChanged(wxFocusEvent& e) {
  e.Skip();
  wxString email = email_->GetValue().Trim().Trim(false);
  if (email.Find(wxT('@')) == wxNOT_FOUND) return;
  win::AccountConfig c;
  c.name = U8(name_->GetValue());
  c.user = U8(user_->GetValue());
  preset_for_email(U8(email), c);
  imap_host_->SetValue(W2(c.imap_host));
  imap_port_->SetValue(wxString::Format(wxT("%d"), c.imap_port));
  imap_ssl_->SetValue(c.imap_ssl);
  smtp_host_->SetValue(W2(c.smtp_host));
  smtp_port_->SetValue(wxString::Format(wxT("%d"), c.smtp_port));
  smtp_ssl_->SetValue(c.smtp_ssl);
  smtp_tls_->SetValue(c.smtp_starttls);
  if (user_->GetValue().Trim().IsEmpty()) user_->SetValue(email);
  if (name_->GetValue().Trim().IsEmpty()) name_->SetValue(email);
}

void AccountDialog::OnSave(wxCommandEvent&) {
  wxString email = email_->GetValue().Trim().Trim(false);
  if (email.Find(wxT('@')) == wxNOT_FOUND || imap_host_->GetValue().Trim().IsEmpty() ||
      smtp_host_->GetValue().Trim().IsEmpty()) {
    wxMessageBox(wxT("Faltan el correo o los servidores."), wxT("Servicios de Radio Mail"),
                 wxOK | wxICON_INFORMATION, this);
    return;
  }
  if (oauth_->GetValue() && cfg_.refresh_token.empty()) {
    wxMessageBox(wxT("Marca «Gmail con el inicio de sesión de Google» pero todavía no has autorizado.\n"
                     "Pulsa «Autorizar con Google ahora» o desmarca esa casilla para usar una contraseña de aplicación."),
                 wxT("Servicios de Radio Mail"), wxOK | wxICON_INFORMATION, this);
    return;
  }
  cfg_.auto_check = auto_->GetValue();
  long minutos = 3;
  if (!minutos_->GetValue().ToLong(&minutos)) minutos = 3;
  if (minutos < 1) minutos = 1;
  if (minutos > 1440) minutos = 1440;
  cfg_.check_minutes = (int)minutos;
  cfg_.oauth = oauth_->GetValue();
  cfg_.name = U8(name_->GetValue());
  cfg_.email = U8(email);
  cfg_.user = U8(user_->GetValue().Trim().IsEmpty() ? email : user_->GetValue());
  if (!pass_->GetValue().IsEmpty()) cfg_.password = U8(pass_->GetValue());
  cfg_.imap_host = U8(imap_host_->GetValue().Trim());
  long port = 993;
  imap_port_->GetValue().ToLong(&port);
  cfg_.imap_port = (int)port;
  cfg_.imap_ssl = imap_ssl_->GetValue();
  cfg_.smtp_host = U8(smtp_host_->GetValue().Trim());
  long sport = 465;
  smtp_port_->GetValue().ToLong(&sport);
  cfg_.smtp_port = (int)sport;
  cfg_.smtp_ssl = smtp_ssl_->GetValue();
  cfg_.smtp_starttls = smtp_tls_->GetValue();
  saved = true;
  EndModal(wxID_OK);
}

// ------------------------------------------------------------------ gestor de cuentas
class AccountsDialog : public wxDialog {
 public:
  AccountsDialog(MainFrame* frame, const std::vector<std::unique_ptr<AccountWorker>>& accounts);
  int selected() const { return list_->GetSelection(); }
  enum { ADD = wxID_HIGHEST + 300, EDIT, REMOVE };
  wxListBox* list_ = nullptr;
};

AccountsDialog::AccountsDialog(MainFrame* frame, const std::vector<std::unique_ptr<AccountWorker>>& accounts)
    : wxDialog(frame, wxID_ANY, wxT("Cuentas de correo"), wxDefaultPosition, wxSize(560, 420)) {
  wxBoxSizer* v = new wxBoxSizer(wxVERTICAL);
  v->Add(new wxStaticText(this, wxID_ANY, wxT("Cuentas configuradas:")), 0, wxALL, 10);
  wxArrayString items;
  for (const auto& a : accounts) {
    wxString label = W2(a->cfg.name.empty() ? a->cfg.email : a->cfg.name);
    label << wxT("  (") << W2(a->cfg.email) << wxT(")  ") << W2(a->cfg.imap_host);
    if (a->clave_mala) label << wxT("  - contraseña rechazada");
    items.Add(label);
  }
  list_ = new wxListBox(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, items, wxLB_SINGLE);
  list_->SetName(wxT("Lista de cuentas"));
  v->Add(list_, 1, wxEXPAND | wxLEFT | wxRIGHT, 10);
  wxBoxSizer* botones = new wxBoxSizer(wxHORIZONTAL);
  botones->Add(new wxButton(this, ADD, wxT("Añadir...")), 0, wxRIGHT, 8);
  botones->Add(new wxButton(this, EDIT, wxT("Editar...")), 0, wxRIGHT, 8);
  botones->Add(new wxButton(this, REMOVE, wxT("Eliminar")), 0, wxRIGHT, 8);
  botones->AddStretchSpacer();
  botones->Add(new wxButton(this, wxID_CANCEL, wxT("Cerrar")), 0);
  v->Add(botones, 0, wxEXPAND | wxALL, 10);
  SetSizer(v);
  CentreOnParent();
  if (!items.IsEmpty()) list_->SetSelection(0);
  // Los botones tienen identificadores propios: wxDialog no los cierra solo,
  // hay que terminar el diálogo a mano o el botón no hace nada.
  Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(ADD); }, ADD);
  Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(EDIT); }, EDIT);
  Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(REMOVE); }, REMOVE);
  // Entrar sobre una cuenta (doble clic o Intro) abre directamente la edición.
  list_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { EndModal(EDIT); });
}

// ------------------------------------------------------------------ redacción
class ComposeDialog : public wxDialog {
 public:
  ComposeDialog(MainFrame* parent, size_t account, const wxString& to, const wxString& subject,
                const wxString& body);
  bool scheduled = false;
  long long schedule_at = 0;

  wxString To() const { return to_->GetValue(); }
  wxString Cc() const { return cc_->GetValue(); }
  wxString Subject() const { return subject_->GetValue(); }
  wxString Body() const { return body_->GetValue(); }
  const std::vector<wxString>& Files() const { return files_; }

 private:
  void OnAttach(wxCommandEvent&);
  void OnSend(wxCommandEvent&);
  void OnSchedule(wxCommandEvent&);

  wxTextCtrl* to_ = nullptr;
  wxTextCtrl* cc_ = nullptr;
  wxTextCtrl* subject_ = nullptr;
  wxTextCtrl* body_ = nullptr;
  wxStaticText* files_label_ = nullptr;
  std::vector<wxString> files_;
};

ComposeDialog::ComposeDialog(MainFrame* parent, size_t account, const wxString& to, const wxString& subject,
                             const wxString& body)
    : wxDialog(parent, wxID_ANY, subject.IsEmpty() ? wxT("Mensaje nuevo") : subject,
               wxDefaultPosition, wxSize(680, 540)) {
  wxBoxSizer* v = new wxBoxSizer(wxVERTICAL);
  wxFlexGridSizer* g = new wxFlexGridSizer(2, 6, 6);
  g->AddGrowableCol(1);
  g->Add(new wxStaticText(this, wxID_ANY, wxT("Para:")), 0, wxALIGN_CENTER_VERTICAL);
  to_ = new wxTextCtrl(this, wxID_ANY, to);
  g->Add(to_, 1, wxEXPAND);
  g->Add(new wxStaticText(this, wxID_ANY, wxT("CC:")), 0, wxALIGN_CENTER_VERTICAL);
  cc_ = new wxTextCtrl(this, wxID_ANY);
  g->Add(cc_, 1, wxEXPAND);
  g->Add(new wxStaticText(this, wxID_ANY, wxT("Asunto:")), 0, wxALIGN_CENTER_VERTICAL);
  subject_ = new wxTextCtrl(this, wxID_ANY, subject);
  g->Add(subject_, 1, wxEXPAND);
  v->Add(g, 0, wxEXPAND | wxALL, 10);

  body_ = new wxTextCtrl(this, wxID_ANY, body, wxDefaultPosition, wxDefaultSize,
                         wxTE_MULTILINE | wxTE_RICH2);
  v->Add(body_, 1, wxEXPAND | wxLEFT | wxRIGHT, 10);

  wxBoxSizer* bottom = new wxBoxSizer(wxHORIZONTAL);
  files_label_ = new wxStaticText(this, wxID_ANY, wxT("Sin adjuntos"));
  bottom->Add(files_label_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
  wxButton* attach = new wxButton(this, wxID_ANY, wxT("Adjuntar..."));
  wxButton* send = new wxButton(this, wxID_ANY, wxT("Enviar"));
  wxButton* prog = new wxButton(this, wxID_ANY, wxT("Programar envío"));
  wxButton* cancel = new wxButton(this, wxID_CANCEL, wxT("Cancelar"));
  bottom->Add(attach, 0, wxRIGHT, 6);
  bottom->Add(prog, 0, wxRIGHT, 6);
  bottom->Add(send, 0, wxRIGHT, 6);
  bottom->Add(cancel, 0);
  v->Add(bottom, 0, wxEXPAND | wxALL, 10);

  SetSizer(v);
  CentreOnParent();
  attach->Bind(wxEVT_BUTTON, &ComposeDialog::OnAttach, this);
  send->Bind(wxEVT_BUTTON, &ComposeDialog::OnSend, this);
  prog->Bind(wxEVT_BUTTON, &ComposeDialog::OnSchedule, this);
  (void)account;
  to_->SetFocus();
  if (!to.IsEmpty()) body_->SetFocus();
}

void ComposeDialog::OnAttach(wxCommandEvent&) {
  wxFileDialog dlg(this, wxT("Adjuntar un archivo"), wxEmptyString, wxEmptyString, wxT("*.*"),
                   wxFD_OPEN | wxFD_FILE_MUST_EXIST | wxFD_MULTIPLE);
  if (dlg.ShowModal() != wxID_OK) return;
  wxArrayString paths;
  dlg.GetPaths(paths);
  wxString label;
  for (size_t i = 0; i < paths.GetCount(); ++i) {
    files_.push_back(paths[i]);
    if (!label.IsEmpty()) label << wxT(", ");
    label << wxFileName(paths[i]).GetFullName();
  }
  if (!files_.empty()) files_label_->SetLabel(label);
}

void ComposeDialog::OnSend(wxCommandEvent&) {
  if (to_->GetValue().Trim().IsEmpty()) {
    wxMessageBox(wxT("Falta el destinatario."), wxT("Servicios de Radio Mail"), wxOK | wxICON_INFORMATION, this);
    to_->SetFocus();
    return;
  }
  scheduled = false;
  EndModal(wxID_OK);
}

void ComposeDialog::OnSchedule(wxCommandEvent&) {
  if (to_->GetValue().Trim().IsEmpty()) {
    wxMessageBox(wxT("Falta el destinatario."), wxT("Servicios de Radio Mail"), wxOK | wxICON_INFORMATION, this);
    to_->SetFocus();
    return;
  }
  wxString date = wxGetTextFromUser(wxT("¿Qué día lo envío? (día/mes/año, por ejemplo 30/12/2026)"),
                                    wxT("Programar el envío"), wxEmptyString, this);
  if (date.IsEmpty()) return;
  wxString hora_texto = wxGetTextFromUser(wxT("¿A qué hora? (hh:mm, por ejemplo 07:30)"),
                                          wxT("Programar el envío"), wxEmptyString, this);
  if (hora_texto.IsEmpty()) return;
  long dd = 0, mm = 0, yy = 0, hh = 0, mi = 0;
  if (date.Find(wxT('/')) == wxNOT_FOUND || wxSscanf(date, wxT("%ld/%ld/%ld"), &dd, &mm, &yy) != 3) {
    wxMessageBox(wxT("La fecha debe ser día/mes/año."), wxT("Programar el envío"), wxOK | wxICON_INFORMATION, this);
    return;
  }
  if (wxSscanf(hora_texto, wxT("%ld:%ld"), &hh, &mi) != 2) {
    wxMessageBox(wxT("La hora debe ser hh:mm."), wxT("Programar el envío"), wxOK | wxICON_INFORMATION, this);
    return;
  }
  wxDateTime when((wxDateTime::wxDateTime_t)dd, (wxDateTime::Month)(mm - 1), (int)yy, (int)hh, (int)mi);
  if (!when.IsValid() || when.GetTicks() <= ::time(nullptr)) {
    wxMessageBox(wxT("Esa fecha u hora no vale o ya ha pasado."), wxT("Programar el envío"),
                 wxOK | wxICON_INFORMATION, this);
    return;
  }
  schedule_at = (long long)when.GetTicks();
  scheduled = true;
  EndModal(wxID_OK);
}

// ------------------------------------------------------------------ aplicación
class MailApp : public wxApp {
 public:
  bool OnInit() override;
};

wxIMPLEMENT_APP(MailApp);

bool MailApp::OnInit() {
  if (!wxApp::OnInit()) return false;
  SetAppName(wxT("Servicios de Radio Mail"));
  // Un solo proceso: si ya hay una instancia abierta, esta se cierra sin hacer nada.
  // El nombre lo usa también el instalador para saber que la app está en marcha.
  HANDLE instancia = CreateMutexW(nullptr, TRUE, L"ServiciosRadioMailMutex");
  if (instancia != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
    // Ya hay una abierta: se le dice que se muestre (aunque esté en la bandeja)
    // y esta se cierra sin hacer nada más.
    HANDLE aviso = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"ServiciosRadioMailMostrar");
    if (aviso) {
      SetEvent(aviso);
      CloseHandle(aviso);
    }
    CloseHandle(instancia);
    return false;
  }
  MainFrame* frame = new MainFrame();
  frame->Show(true);
  return true;
}

// ------------------------------------------------------------------ ventana de mensaje
// Cada mensaje se abre en su propia ventana, solo cuando él lo pide (Intro o
// doble clic en la lista). No hay panel de vista previa.
class MessageWindow : public wxFrame {
 public:
  MessageWindow(wxWindow* parent, const wxString& subject, const wxString& text,
                const std::vector<std::string>& enlaces)
      : wxFrame(parent, wxID_ANY, subject, wxDefaultPosition, wxSize(820, 620)) {
    texto_ = new wxTextCtrl(this, wxID_ANY, text, wxDefaultPosition, wxDefaultSize,
                            wxTE_MULTILINE | wxTE_READONLY | wxBORDER_SIMPLE);
    texto_->SetName(wxT("Mensaje"));
    wxBoxSizer* v = new wxBoxSizer(wxVERTICAL);
    v->Add(texto_, 1, wxEXPAND);
    if (!enlaces.empty()) {
      wxStaticText* etiqueta = new wxStaticText(
          this, wxID_ANY,
          wxString::Format(wxT("Enlaces del mensaje (%d). Elige con las flechas y pulsa Intro para abrirlo."),
                           (int)enlaces.size()));
      enlaces_ = new wxListBox(this, wxID_ANY, wxDefaultPosition, wxSize(-1, 120));
      enlaces_->SetName(wxT("Enlaces del mensaje"));
      for (const auto& e : enlaces) enlaces_->Append(wxString::FromUTF8(e));
      v->Add(etiqueta, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 6);
      v->Add(enlaces_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 6);
      enlaces_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { AbrirEnlace(); });
      enlaces_->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
        int k = e.GetKeyCode();
        if (k == WXK_RETURN || k == WXK_NUMPAD_ENTER) {
          AbrirEnlace();
          return;
        }
        if (k == 'C' && e.ControlDown()) {
          CopiarEnlace();
          return;
        }
        e.Skip();
      });
      // Tab pasa del texto a los enlaces, y Mayús+Tab vuelve.
      texto_->Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
        if (e.GetKeyCode() == WXK_TAB && !e.ShiftDown()) {
          enlaces_->SetFocus();
          return;
        }
        e.Skip();
      });
      enlaces_->Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
        if (e.GetKeyCode() == WXK_TAB && e.ShiftDown()) {
          texto_->SetFocus();
          return;
        }
        e.Skip();
      });
    }
    SetSizer(v);
    CreateStatusBar();
    SetStatusText(enlaces.empty() ? wxT("Esc o Alt+F4 para cerrar esta ventana")
                                  : wxT("Esc cierra. Tab va a los enlaces; Intro abre el elegido."));
    texto_->SetFocus();
    texto_->SetInsertionPoint(0);
    // Esc cierra solo esta ventana; Alt+F4 la cierra sin tocar la app.
    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
      if (e.GetKeyCode() == WXK_ESCAPE) {
        Close(true);
        return;
      }
      e.Skip();
    });
  }

 private:
  void AbrirEnlace() {
    if (!enlaces_) return;
    int sel = enlaces_->GetSelection();
    if (sel == wxNOT_FOUND) return;
    wxString url = enlaces_->GetString((unsigned)sel);
    if (url.empty()) return;
    if (!wxLaunchDefaultBrowser(url)) SetStatusText(wxT("No se pudo abrir el navegador"));
    else SetStatusText(wxT("Abriendo: ") + url);
  }

  void CopiarEnlace() {
    if (!enlaces_) return;
    int sel = enlaces_->GetSelection();
    if (sel == wxNOT_FOUND) return;
    wxString url = enlaces_->GetString((unsigned)sel);
    if (wxTheClipboard->Open()) {
      wxTheClipboard->SetData(new wxTextDataObject(url));
      wxTheClipboard->Close();
      SetStatusText(wxT("Enlace copiado: ") + url);
    }
  }

  wxTextCtrl* texto_ = nullptr;
  wxListBox* enlaces_ = nullptr;
};

// ------------------------------------------------------------------ MainFrame
MainFrame::MainFrame()
    : wxFrame(nullptr, wxID_ANY, wxT("Servicios de Radio Mail"), wxDefaultPosition, wxSize(1000, 660)),
      check_timer_(this, ID_TIMER_CHECK),
      outbox_timer_(this, ID_TIMER_OUTBOX),
      mostrar_timer_(this, ID_TIMER_MOSTRAR) {
  settings_ = win::load_settings();
  BuildMenus();
  CreateStatusBar();

  split_main_ = new wxSplitterWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_LIVE_UPDATE);
  tree_ = new wxTreeCtrl(split_main_, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                         wxTR_HAS_BUTTONS | wxTR_LINES_AT_ROOT | wxTR_SINGLE | wxBORDER_SIMPLE);
  tree_->SetName(wxT("Carpetas"));
  list_ = new MessageList(split_main_);
  list_->SetName(wxT("Mensajes"));
  list_->AppendColumn(wxT("Nuevo"), wxLIST_FORMAT_LEFT, 60);
  list_->AppendColumn(wxT("De"), wxLIST_FORMAT_LEFT, 220);
  list_->AppendColumn(wxT("Asunto"), wxLIST_FORMAT_LEFT, 320);
  list_->AppendColumn(wxT("Fecha"), wxLIST_FORMAT_LEFT, 170);
  split_main_->SplitVertically(tree_, list_, 260);
  split_main_->SetMinimumPaneSize(140);

  wxBoxSizer* s = new wxBoxSizer(wxVERTICAL);
  s->Add(split_main_, 1, wxEXPAND);
  SetSizer(s);

  tray_ = new MailTray(this);
  tray_->avisos = settings_.notify;
  tray_->SetIcon(make_mail_icon(), wxT("Servicios de Radio Mail"));
  UpdateTrayTip();

  tree_->Bind(wxEVT_TREE_SEL_CHANGED, [this](wxTreeEvent& e) {
    wxTreeItemId id = e.GetItem();
    if (!id.IsOk()) return;
    FolderData* data = dynamic_cast<FolderData*>(tree_->GetItemData(id));
    if (!data) return;  // cuenta o raíz
    size_t acc = data->account;
    int folder = data->folder;
    if (acc >= accounts_.size()) return;
    cur_account_ = (int)acc;
    if (folder >= 0 && folder < (int)accounts_[acc]->folders.size())
      OpenFolder(acc, W2(accounts_[acc]->folders[(size_t)folder].name));
    else if (!accounts_[acc]->folders_loaded)
      Enqueue(acc, Job{JOB_FOLDERS, wxEmptyString, 0, nullptr});
  });

  list_->Bind(wxEVT_LIST_ITEM_ACTIVATED, [this](wxListEvent&) { OpenSelectedMessage(); });
  list_->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
    if (e.GetKeyCode() == WXK_DELETE) {
      DeleteSelected();
      return;
    }
    e.Skip();
  });

  Bind(wxEVT_TIMER, [this](wxTimerEvent&) { CheckDue(); }, check_timer_.GetId());
  Bind(wxEVT_TIMER, [this](wxTimerEvent&) { CheckOutbox(); }, outbox_timer_.GetId());
  check_timer_.Start(60000);  // cada minuto se mira que cuentas tocan
  outbox_timer_.Start(60000);
  // Si se abre el programa otra vez estando en la bandeja, esta instancia se
  // entera por este evento y se vuelve a mostrar.
  mostrar_evento_ = CreateEventW(nullptr, FALSE, FALSE, L"ServiciosRadioMailMostrar");
  mostrar_timer_.Start(700);
  Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
    if (mostrar_evento_ && WaitForSingleObject(mostrar_evento_, 0) == WAIT_OBJECT_0) Mostrar();
  }, mostrar_timer_.GetId());

  // Ctrl+Alt+F4 llega por el atajo y también por aquí: cualquiera de las dos
  // vías marca salir_de_verdad_ para que el cierre no acabe en la bandeja.
  Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
    if (e.GetKeyCode() == WXK_F4 && e.ControlDown() && e.AltDown()) {
      salir_de_verdad_ = true;
      e.Skip();
      return;
    }
    e.Skip();
  });
  Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& e) {
    if (salir_de_verdad_ || (wxGetKeyState(WXK_CONTROL) && wxGetKeyState(WXK_ALT))) {
      e.Skip();
      return;
    }
    Hide();
    e.Veto();
    Say(wxT("El programa sigue abierto en la bandeja del sistema. Para volver, doble clic en el "
            "icono de la bandeja o abre otra vez el programa"));
  });

  Bind(wxEVT_MENU, [this](wxCommandEvent&) { Mostrar(); }, ID_TRAY_ABRIR);
  // Doble clic en el icono de la bandeja: lo mismo que Abrir.
  tray_->Bind(wxEVT_TASKBAR_LEFT_DCLICK, [this](wxTaskBarIconEvent&) { Mostrar(); });
  tray_->Bind(wxEVT_TASKBAR_LEFT_UP, [this](wxTaskBarIconEvent&) { Mostrar(); });
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { CheckAll(); }, ID_TRAY_COMPROBAR);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) {
    tray_->avisos = !tray_->avisos;
    settings_.notify = tray_->avisos;
    win::save_settings(settings_);
    Say(tray_->avisos ? wxT("Avisos de correo nuevo activados") : wxT("Avisos de correo nuevo desactivados"));
  }, ID_TRAY_AVISOS);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { Destroy(); }, ID_TRAY_SALIR);

  std::vector<win::AccountConfig> loaded = win::load_accounts();
  for (const auto& cfg : loaded) AddAccountNow(cfg);
  PopulateTree();
  for (size_t i = 0; i < accounts_.size(); ++i) {
    Enqueue(i, Job{JOB_FOLDERS, wxEmptyString, 0, nullptr});
    Enqueue(i, Job{JOB_CHECK, wxEmptyString, 0, nullptr});
  }
  if (accounts_.empty()) Say(wxT("Añade una cuenta con Control A para empezar"));
  // Comprobación silenciosa de actualizaciones al arrancar (una vez).
  CallAfter([this] { CheckForUpdates(false); });
}

MainFrame::~MainFrame() {
  mostrar_timer_.Stop();
  if (mostrar_evento_) {
    CloseHandle(mostrar_evento_);
    mostrar_evento_ = nullptr;
  }
  for (auto& a : accounts_) {
    {
      std::lock_guard<std::mutex> lk(a->mu);
      a->stop = true;
    }
    a->cv.notify_all();
    if (a->th.joinable()) a->th.join();
  }
  if (tray_) {
    tray_->RemoveIcon();
    delete tray_;
  }
}

void MainFrame::BuildMenus() {
  wxMenuBar* bar = new wxMenuBar();

  wxMenu* archivo = new wxMenu();
  archivo->Append(ID_CUENTAS, wxT("Cuentas..."));
  archivo->Append(ID_COMPROBAR, wxT("Comprobar correo ahora\tF5"));
  archivo->AppendSeparator();
  archivo->Append(ID_SALIR, wxT("Salir del todo\tCtrl+Alt+F4"));
  bar->Append(archivo, wxT("&Archivo"));

  wxMenu* edicion = new wxMenu();
  edicion->Append(wxID_COPY, wxT("Copiar\tCtrl+C"));
  edicion->Append(wxID_SELECTALL, wxT("Seleccionar todo\tCtrl+E"));
  edicion->Append(ID_GUARDAR_ADJUNTOS, wxT("Guardar los adjuntos..."));
  bar->Append(edicion, wxT("&Edición"));

  wxMenu* ver = new wxMenu();
  ver->Append(ID_PANEL_CARPETAS, wxT("Ir a las carpetas\tF6"));
  ver->Append(ID_PANEL_MENSAJES, wxT("Ir a los mensajes"));
  ver->AppendSeparator();
  ver->Append(ID_CARGAR_MAS, wxT("Cargar mensajes anteriores\tCtrl+M"));
  ver->Append(ID_CARGAR_TODO, wxT("Cargar todos los mensajes de la carpeta\tCtrl+F5"));
  ver->Append(ID_CANCELAR_DESCARGA, wxT("Cancelar la descarga de mensajes"));
  ver->AppendSeparator();
  ver->AppendCheckItem(ID_DESCARGAR_TODO,
                       wxT("Descargar todos los mensajes al abrir una carpeta"));
  ver->Check(ID_DESCARGAR_TODO, settings_.descargar_todo);
  bar->Append(ver, wxT("&Ver"));

  wxMenu* mensajes = new wxMenu();
  mensajes->Append(ID_NUEVO, wxT("Mensaje nuevo\tCtrl+N"));
  mensajes->Append(ID_RESPONDER, wxT("Responder\tCtrl+R"));
  mensajes->Append(ID_REENVIAR, wxT("Reenviar\tCtrl+Mayús+R"));
  mensajes->Append(ID_PROGRAMAR, wxT("Programar un envío\tCtrl+Mayús+N"));
  mensajes->AppendSeparator();
  mensajes->Append(ID_ELIMINAR, wxT("Eliminar el mensaje\tSupr"));
  bar->Append(mensajes, wxT("&Mensajes"));

  wxMenu* herramientas = new wxMenu();
  herramientas->Append(ID_COMPROBAR, wxT("Comprobar correo ahora\tF5"));
  bar->Append(herramientas, wxT("&Herramientas"));

  wxMenu* ayuda = new wxMenu();
  ayuda->Append(ID_ACTUALIZAR, wxT("Buscar actualizaciones\tCtrl+U"));
  ayuda->AppendSeparator();
  ayuda->Append(ID_ATAJOS, wxT("Atajos de teclado"));
  ayuda->Append(ID_ACERCA, wxT("Acerca de Servicios de Radio Mail"));
  bar->Append(ayuda, wxT("A&yuda"));

  SetMenuBar(bar);

  Bind(wxEVT_MENU, [this](wxCommandEvent&) { ShowAccountDialog(); }, ID_ANADIR_CUENTA);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { ShowAccountsDialog(); }, ID_CUENTAS);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { CheckAll(true); }, ID_COMPROBAR);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { Destroy(); }, ID_SALIR);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { CheckForUpdates(true); }, ID_ACTUALIZAR);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { Compose(wxEmptyString, wxEmptyString, wxEmptyString, false); },
       ID_NUEVO);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { Reply(false); }, ID_RESPONDER);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { Reply(true); }, ID_REENVIAR);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { Compose(wxEmptyString, wxEmptyString, wxEmptyString, true); },
       ID_PROGRAMAR);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { DeleteSelected(); }, ID_ELIMINAR);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) {
    if (cur_account_ < 0) return;
    AccountWorker& a = *accounts_[(size_t)cur_account_];
    if (a.attachments.empty()) {
      Say(wxT("Este mensaje no tiene adjuntos"));
      return;
    }
    wxDirDialog dlg(this, wxT("Elige la carpeta donde guardar los adjuntos"));
    if (dlg.ShowModal() != wxID_OK) return;
    int saved = 0;
    for (const auto& att : a.attachments) {
      wxString path = dlg.GetPath() + wxFileName::GetPathSeparator() + W2(att.filename);
      FILE* f = wxFopen(path, wxT("wb"));
      if (!f) continue;
      fwrite(att.data.data(), 1, att.data.size(), f);
      fclose(f);
      ++saved;
    }
    Say(wxString::Format(wxT("Guardados %d adjuntos"), saved));
  }, ID_GUARDAR_ADJUNTOS);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { tree_->SetFocus(); }, ID_PANEL_CARPETAS);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { list_->SetFocus(); }, ID_PANEL_MENSAJES);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { LoadMore(); }, ID_CARGAR_MAS);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { LoadAll(); }, ID_CARGAR_TODO);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) { ToggleDescargarTodo(); }, ID_DESCARGAR_TODO);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) {
    if (cur_account_ < 0) return;
    accounts_[(size_t)cur_account_]->cancelar = true;
    Say(wxT("Cancelando la descarga..."));
  }, ID_CANCELAR_DESCARGA);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) {
    wxMessageBox(
        wxT("F5: actualizar la lista de correos del servidor\n"
            "Ctrl+M: cargar los mensajes anteriores de la carpeta\n"
            "Ctrl+F5: cargar todos los mensajes de la carpeta\n"
            "Ctrl+N: mensaje nuevo\n"
            "Ctrl+Mayús+N: programar un envío\n"
            "Ctrl+R: responder\n"
            "Ctrl+Mayús+R: reenviar\n"
            "Intro: abrir el mensaje en una ventana nueva\n"
            "En el mensaje: Tab va a los enlaces, Intro abre el elegido y Ctrl+C lo copia\n"
            "Supr: eliminar el mensaje\n"
            "F6: ir a las carpetas\n"
            "Ctrl+U o Ctrl+Alt+U: buscar actualizaciones\n"
            "Alt+F4: cerrar a la bandeja del sistema\n"
            "Ctrl+Alt+F4: cerrar del todo (desde cualquier ventana)"),
        wxT("Atajos de teclado"), wxOK | wxICON_INFORMATION, this);
  }, ID_ATAJOS);
  Bind(wxEVT_MENU, [this](wxCommandEvent&) {
    wxString texto = wxT("Servicios de Radio Mail\nVersión ");
    texto += W2(kAppVersion);
    texto += wxT("\nGestor de correo accesible, multicuenta y multiservidor.\nServicios de Radio");
    wxMessageBox(texto, wxT("Acerca de"), wxOK | wxICON_INFORMATION, this);
  }, ID_ACERCA);

  wxAcceleratorEntry entries[11];
  entries[0].Set(wxACCEL_NORMAL, WXK_F5, ID_COMPROBAR);
  entries[1].Set(wxACCEL_CTRL, 'N', ID_NUEVO);
  entries[2].Set(wxACCEL_CTRL | wxACCEL_SHIFT, 'N', ID_PROGRAMAR);
  entries[3].Set(wxACCEL_CTRL, 'R', ID_RESPONDER);
  entries[4].Set(wxACCEL_CTRL | wxACCEL_SHIFT, 'R', ID_REENVIAR);
  entries[5].Set(wxACCEL_NORMAL, WXK_F6, ID_PANEL_CARPETAS);
  entries[6].Set(wxACCEL_CTRL, 'U', ID_ACTUALIZAR);
  entries[7].Set(wxACCEL_CTRL | wxACCEL_ALT, 'U', ID_ACTUALIZAR);
  // Ctrl+Alt+F4 cierra de verdad, sin pasar por la bandeja.
  entries[8].Set(wxACCEL_CTRL | wxACCEL_ALT, WXK_F4, ID_SALIR);
  entries[9].Set(wxACCEL_CTRL, 'M', ID_CARGAR_MAS);
  entries[10].Set(wxACCEL_CTRL, WXK_F5, ID_CARGAR_TODO);
  wxAcceleratorTable accel(11, entries);
  SetAcceleratorTable(accel);
}

void MainFrame::Say(const wxString& text) {
  if (GetStatusBar()) SetStatusText(text);
  Notify(text);
}

void MainFrame::Notify(const wxString& text) {
  // Nada de globos, avisos de Windows ni sonidos: se lo decimos al lector de
  // pantalla, que es quien tiene que oirlo.
  win::anunciar((HWND)GetHWND(), text.ToStdWstring());
}

void MainFrame::UpdateTrayTip() {
  if (!tray_) return;
  wxString tip = wxT("Servicios de Radio Mail");
  if (unread_ > 0) tip << wxT(" - ") << unread_ << wxT(" sin leer");
  else tip << wxT(" - al día");
  tray_->SetIcon(make_mail_icon(), tip);
}

void MainFrame::AddAccountNow(const win::AccountConfig& cfg) {
  std::unique_ptr<AccountWorker> a(new AccountWorker());
  a->cfg = cfg;
  accounts_.push_back(std::move(a));
  StartWorker(accounts_.size() - 1);
}

void MainFrame::StartWorker(size_t idx) {
  accounts_[idx]->th = std::thread([this, idx] { WorkerLoop(idx); });
}

void MainFrame::WorkerLoop(size_t idx) {
  AccountWorker& a = *accounts_[idx];
  for (;;) {
    Job j;
    {
      std::unique_lock<std::mutex> lk(a.mu);
      a.cv.wait(lk, [&] { return a.stop || !a.jobs.empty(); });
      if (a.stop && a.jobs.empty()) return;
      j = a.jobs.front();
      a.jobs.pop_front();
    }
    std::shared_ptr<Result> r = std::make_shared<Result>();
    process_job(idx, a, j, *r, [this](std::shared_ptr<Result> aviso) {
      CallAfter([this, aviso] { OnResult(aviso); });
    });
    CallAfter([this, r] { OnResult(r); });
  }
}

void MainFrame::Enqueue(size_t account, Job job) {
  if (account >= accounts_.size()) return;
  AccountWorker& a = *accounts_[account];
  {
    std::lock_guard<std::mutex> lk(a.mu);
    a.jobs.push_back(std::move(job));
  }
  a.cv.notify_one();
}

void MainFrame::CheckForUpdates(bool manual) {
  wxWebRequest req = wxWebSession::GetDefault().CreateRequest(this, wxString::FromUTF8(kVersionUrl));
  if (!req.IsOk()) {
    if (manual) wxMessageBox(wxT("No se pudo buscar actualizaciones; inténtalo más tarde."),
                             wxT("Servicios de Radio Mail"), wxOK | wxICON_INFORMATION, this);
    return;
  }
  req.SetStorage(wxWebRequest::Storage_Memory);
  Bind(wxEVT_WEBREQUEST_STATE, [this, manual](wxWebRequestEvent& evt) {
    if (evt.GetState() == wxWebRequest::State_Completed) {
      wxString remote = evt.GetResponse().AsString().Trim().Trim(false);
      if (remote == wxString::FromUTF8(kAppVersion)) {
        if (manual) wxMessageBox(wxT("El programa ya está actualizado."), wxT("Servicios de Radio Mail"),
                                 wxOK | wxICON_INFORMATION, this);
        return;
      }
      Say(wxT("Hay una nueva versión disponible"));
      if (wxMessageBox(wxT("Hay una nueva versión de Servicios de Radio Mail. ¿La descargo?"),
                       wxT("Actualización"), wxYES_NO | wxICON_QUESTION, this) == wxYES) {
        wxLaunchDefaultBrowser(wxString::FromUTF8(kSetupUrl));
        Say(wxT("Descarga abierta en el navegador"));
      }
    } else if (evt.GetState() == wxWebRequest::State_Failed) {
      if (manual) wxMessageBox(wxT("No se pudo buscar actualizaciones; inténtalo más tarde."),
                               wxT("Servicios de Radio Mail"), wxOK | wxICON_INFORMATION, this);
    }
  }, req.GetId());
  req.Start();
  if (manual) Say(wxT("Buscando actualizaciones..."));
}

// Comprueba solo las cuentas a las que les toca: ni las que tienen la
// comprobacion apagada ni las que rechazaron la contrasena.
void MainFrame::CheckDue() {
  long long ahora = (long long)::time(nullptr);
  for (size_t i = 0; i < accounts_.size(); ++i) {
    AccountWorker& a = *accounts_[i];
    if (a.clave_mala || !a.cfg.auto_check || a.cfg.check_minutes < 1) continue;
    if (a.last_check != 0 && ahora - a.last_check < (long long)a.cfg.check_minutes * 60) continue;
    a.last_check = ahora;
    Enqueue(i, Job{JOB_CHECK, wxEmptyString, 0, nullptr});
  }
}

void MainFrame::CheckAll(bool forzar) {
  int paradas = 0;
  for (size_t i = 0; i < accounts_.size(); ++i) {
    if (accounts_[i]->clave_mala && !forzar) {
      ++paradas;
      continue;
    }
    Enqueue(i, Job{JOB_CHECK, wxEmptyString, 0, nullptr});
  }
  if (paradas > 0)
    Say(wxString::Format(wxT("Comprobación parada en %d cuenta(s) con la contraseña rechazada. "
                             "Edita la cuenta para corregirla."), paradas));
  Say(wxT("Comprobando el correo..."));
}

void MainFrame::PopulateTree() {
  tree_->DeleteAllItems();
  wxTreeItemId root = tree_->AddRoot(wxT("Cuentas"));
  for (size_t i = 0; i < accounts_.size(); ++i) {
    AccountWorker& a = *accounts_[i];
    wxString label = W2(a.cfg.name.empty() ? a.cfg.email : a.cfg.name);
    label << wxT("  (") << W2(a.cfg.email) << wxT(")");
    if (a.clave_mala) label << wxT("  - contraseña rechazada");
    wxTreeItemId acc = tree_->AppendItem(root, label);
    for (size_t f = 0; f < a.folders.size(); ++f) {
      wxTreeItemId item = tree_->AppendItem(acc, W2(a.folders[f].display));
      tree_->SetItemData(item, new FolderData(i, (int)f));
    }
    tree_->Expand(acc);
  }
}

void MainFrame::OpenFolder(size_t idx, const wxString& folder) {
  accounts_[idx]->open_folder = folder;
  accounts_[idx]->messages.clear();
  list_->SetSource(nullptr);
  // Por defecto se bajan todos los mensajes de la carpeta, sin tener que pulsar
  // Ctrl+F5. Se puede cambiar en Ver.
  want_ = settings_.descargar_todo ? 0 : 100;
  {
    // Si va cambiando de carpeta con las flechas, no se acumulan descargas:
    // solo cuenta la ultima carpeta elegida.
    AccountWorker& a = *accounts_[idx];
    std::lock_guard<std::mutex> lk(a.mu);
    a.jobs.erase(std::remove_if(a.jobs.begin(), a.jobs.end(),
                                [](const Job& j) { return j.kind == JOB_HEADERS; }),
                 a.jobs.end());
    a.cancelar = true;
  }
  Job trabajo;
  trabajo.kind = JOB_HEADERS;
  trabajo.folder = folder;
  trabajo.want = want_;
  Enqueue(idx, trabajo);
  Say(wxString::Format(wxT("Abriendo %s..."), folder.c_str()));
}

// Volver a la ventana esté como esté: minimizada, oculta en la bandeja o
// detras de otras ventanas.
void MainFrame::Mostrar() {
  if (IsIconized()) Iconize(false);
  if (!IsShown()) Show(true);
  Raise();
  if (tree_) tree_->SetFocus();
  SetStatusText(wxT("Aquí está Servicios de Radio Mail"));
}

void MainFrame::ToggleDescargarTodo() {
  settings_.descargar_todo = !settings_.descargar_todo;
  win::save_settings(settings_);
  if (wxMenuBar* bar = GetMenuBar()) {
    if (wxMenu* ver = bar->GetMenu(2)) ver->Check(ID_DESCARGAR_TODO, settings_.descargar_todo);
  }
  if (settings_.descargar_todo)
    Say(wxT("Al abrir una carpeta se bajarán todos los mensajes"));
  else
    Say(wxT("Al abrir una carpeta se bajarán solo los cien últimos. Ctrl+F5 carga todos"));
}

void MainFrame::LoadMore() {
  if (cur_account_ < 0) return;
  AccountWorker& a = *accounts_[(size_t)cur_account_];
  if (a.open_folder.IsEmpty()) {
    Say(wxT("Abre antes una carpeta"));
    return;
  }
  if (want_ <= 0) {
    Say(wxT("Ya están todos los mensajes de la carpeta"));
    return;
  }
  want_ += 300;
  Job trabajo;
  trabajo.kind = JOB_HEADERS;
  trabajo.folder = a.open_folder;
  trabajo.want = want_;
  Enqueue((size_t)cur_account_, trabajo);
  Say(wxString::Format(wxT("Cargando hasta %d mensajes..."), want_));
}

void MainFrame::LoadAll() {
  if (cur_account_ < 0) return;
  AccountWorker& a = *accounts_[(size_t)cur_account_];
  if (a.open_folder.IsEmpty()) {
    Say(wxT("Abre antes una carpeta"));
    return;
  }
  want_ = 0;  // todos
  Job trabajo;
  trabajo.kind = JOB_HEADERS;
  trabajo.folder = a.open_folder;
  trabajo.want = want_;
  Enqueue((size_t)cur_account_, trabajo);
  Say(wxT("Cargando todos los mensajes de la carpeta. Con muchos correos puede tardar."));
}

void MainFrame::OpenSelectedMessage() {
  long row = list_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
  if (row < 0 || cur_account_ < 0) return;
  AccountWorker& a = *accounts_[(size_t)cur_account_];
  if ((size_t)row >= a.messages.size()) return;
  Enqueue((size_t)cur_account_, Job{JOB_BODY, wxEmptyString, a.messages[(size_t)row].uid, nullptr});
}

wxString MainFrame::SelectedSender() const {
  long row = list_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
  if (row < 0 || cur_account_ < 0) return wxEmptyString;
  AccountWorker& a = *accounts_[(size_t)cur_account_];
  if ((size_t)row >= a.messages.size()) return wxEmptyString;
  return W2(a.messages[(size_t)row].from);
}

wxString MainFrame::SelectedSubject() const {
  long row = list_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
  if (row < 0 || cur_account_ < 0) return wxEmptyString;
  AccountWorker& a = *accounts_[(size_t)cur_account_];
  if ((size_t)row >= a.messages.size()) return wxEmptyString;
  return W2(a.messages[(size_t)row].subject);
}

std::string MainFrame::SelectedMessageId() const {
  long row = list_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
  if (row < 0 || cur_account_ < 0) return std::string();
  AccountWorker& a = *accounts_[(size_t)cur_account_];
  if ((size_t)row >= a.messages.size()) return std::string();
  return a.messages[(size_t)row].message_id;
}

void MainFrame::Reply(bool forward) {
  if (cur_account_ < 0) return;
  wxString subject = SelectedSubject();
  if (subject.IsEmpty()) {
    Say(wxT("Selecciona antes un mensaje"));
    return;
  }
  AccountWorker& a = *accounts_[(size_t)cur_account_];
  Message parsed;
  if (!a.last_raw.empty()) parsed = parse_message(a.last_raw);
  wxString body;
  if (forward) {
    if (!subject.StartsWith(wxT("Rv:"))) subject = wxT("Rv: ") + subject;
    body << wxT("\n\n---------- Mensaje reenviado ----------\n") << wxT("De: ") << W2(parsed.from) << wxT("\n")
         << wxT("Fecha: ") << W2(parsed.date) << wxT("\n") << wxT("Asunto: ") << W2(parsed.subject) << wxT("\n\n")
         << W2(parsed.body_text);
    Compose(wxEmptyString, subject, body, false);
  } else {
    if (!subject.StartsWith(wxT("Re:"))) subject = wxT("Re: ") + subject;
    wxString quoted;
    wxString text = W2(parsed.body_text);
    wxArrayString lines = wxSplit(text, '\n');
    for (size_t i = 0; i < lines.GetCount(); ++i) quoted << wxT("> ") << lines[i] << wxT("\n");
    body << wxT("\n\nEl ") << W2(parsed.date) << wxT(", ") << W2(parsed.from) << wxT(" escribió:\n") << quoted;
    Compose(SelectedSender(), subject, body, false);
  }
}

void MainFrame::DeleteSelected() {
  long row = list_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
  if (row < 0 || cur_account_ < 0) {
    Say(wxT("Selecciona antes un mensaje"));
    return;
  }
  AccountWorker& a = *accounts_[(size_t)cur_account_];
  if ((size_t)row >= a.messages.size()) return;
  if (wxMessageBox(wxT("¿Eliminar el mensaje seleccionado?"), wxT("Servicios de Radio Mail"),
                   wxYES_NO | wxICON_QUESTION, this) != wxYES)
    return;
  Enqueue((size_t)cur_account_, Job{JOB_DELETE, wxEmptyString, a.messages[(size_t)row].uid, nullptr});
}

void MainFrame::Compose(const wxString& to, const wxString& subject, const wxString& body, bool ask_schedule) {
  if (accounts_.empty()) {
    wxMessageBox(wxT("Primero añade una cuenta con Control A."), wxT("Servicios de Radio Mail"),
                 wxOK | wxICON_INFORMATION, this);
    return;
  }
  size_t acc = cur_account_ >= 0 ? (size_t)cur_account_ : 0;
  ComposeDialog dlg(this, acc, to, subject, body);
  if (dlg.ShowModal() != wxID_OK) return;

  OutgoingMessage m;
  AccountWorker& a = *accounts_[acc];
  m.from = a.cfg.name.empty() ? a.cfg.email : a.cfg.name + " <" + a.cfg.email + ">";
  m.to = U8(dlg.To());
  m.cc = U8(dlg.Cc());
  m.subject = U8(dlg.Subject());
  m.body = U8(dlg.Body());
  const std::string previous_id = SelectedMessageId();
  m.in_reply_to = previous_id;
  m.references = previous_id;
  for (const auto& f : dlg.Files()) {
    OutgoingAttachment att;
    att.filename = U8(wxFileName(f).GetFullName());
    att.media_type = mime_for(f);
    if (!read_file(f, att.data)) {
      wxMessageBox(wxT("No se pudo leer el adjunto ") + f, wxT("Servicios de Radio Mail"),
                   wxOK | wxICON_WARNING, this);
      return;
    }
    m.attachments.push_back(att);
  }

  if (dlg.scheduled && dlg.schedule_at > 0) {
    win::ScheduledMail s;
    s.account_email = a.cfg.email;
    s.to = m.to;
    s.cc = m.cc;
    s.subject = m.subject;
    s.body = m.body;
    for (const auto& f : dlg.Files()) s.files.push_back(U8(f));
    s.due = dlg.schedule_at;
    std::vector<win::ScheduledMail> items = win::load_outbox();
    items.push_back(s);
    win::save_outbox(items);
    wxDateTime when((time_t)dlg.schedule_at);
    Say(wxT("Envío programado para el ") + when.Format(wxT("%d/%m/%Y a las %H:%M")));
    return;
  }

  Job j;
  j.kind = JOB_SEND;
  j.mail = std::make_shared<OutgoingMessage>(m);
  Say(wxT("Enviando el mensaje..."));
  Enqueue(acc, j);
}

void MainFrame::CheckOutbox() {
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
    size_t idx = accounts_.size();
    for (size_t i = 0; i < accounts_.size(); ++i)
      if (accounts_[i]->cfg.email == m.account_email) idx = i;
    if (idx == accounts_.size()) {
      keep.push_back(m);
      continue;
    }
    OutgoingMessage out;
    AccountWorker& a = *accounts_[idx];
    out.from = a.cfg.name.empty() ? a.cfg.email : a.cfg.name + " <" + a.cfg.email + ">";
    out.to = m.to;
    out.cc = m.cc;
    out.subject = m.subject;
    out.body = m.body;
    for (const auto& f : m.files) {
      OutgoingAttachment att;
      wxFileName fn(W2(f));
      att.filename = U8(fn.GetFullName());
      att.media_type = mime_for(W2(f));
      if (read_file(W2(f), att.data)) out.attachments.push_back(att);
    }
    Job j;
    j.kind = JOB_SEND;
    j.mail = std::make_shared<OutgoingMessage>(out);
    Enqueue(idx, j);
    changed = true;
    Say(wxT("Enviando el mensaje programado"));
  }
  if (changed) win::save_outbox(keep);
}

void MainFrame::ShowAccountDialog() {
  AccountDialog dlg(this);
  if (dlg.ShowModal() != wxID_OK || !dlg.saved) return;
  win::AccountConfig cfg = dlg.result();
  AddAccountNow(cfg);
  SaveAccounts();
  PopulateTree();
  Enqueue(accounts_.size() - 1, Job{JOB_FOLDERS, wxEmptyString, 0, nullptr});
  Enqueue(accounts_.size() - 1, Job{JOB_CHECK, wxEmptyString, 0, nullptr});
  Say(wxT("Cuenta añadida: ") + W2(cfg.email));
}

void MainFrame::RemoveAccount(size_t idx) {
  if (idx >= accounts_.size()) return;
  {
    std::lock_guard<std::mutex> lk(accounts_[idx]->mu);
    accounts_[idx]->stop = true;
  }
  accounts_[idx]->cv.notify_all();
  if (accounts_[idx]->th.joinable()) accounts_[idx]->th.join();
  accounts_.erase(accounts_.begin() + (long)idx);
  if (cur_account_ >= (int)accounts_.size()) cur_account_ = (int)accounts_.size() - 1;
  SaveAccounts();
  PopulateTree();
  list_->SetSource(nullptr);
  Say(wxT("Cuenta eliminada"));
}

void MainFrame::UpdateAccount(size_t idx, const win::AccountConfig& cfg) {
  if (idx >= accounts_.size()) return;
  AccountWorker& a = *accounts_[idx];
  // Se cierra la conexión abierta para que la próxima vez entre con los datos nuevos.
  drop_conn(a);
  a.access_token.clear();
  a.token_expires_at = 0;
  a.clave_mala = false;
  a.fallos_clave = 0;
  a.last_check = 0;
  a.cfg = cfg;
  a.folders.clear();
  a.folders_loaded = false;
  a.open_folder.Clear();
  a.messages.clear();
  SaveAccounts();
  PopulateTree();
  list_->SetSource(nullptr);
  Enqueue(idx, Job{JOB_FOLDERS, wxEmptyString, 0, nullptr});
  Enqueue(idx, Job{JOB_CHECK, wxEmptyString, 0, nullptr});
  Say(wxT("Cuenta actualizada: ") + W2(cfg.email));
}

void MainFrame::ShowAccountsDialog() {
  for (;;) {
    AccountsDialog dlg(this, accounts_);
    int r = dlg.ShowModal();
    if (r == wxID_CANCEL || r == wxID_CLOSE) return;
    int sel = dlg.selected();
    if (r == AccountsDialog::ADD) {
      ShowAccountDialog();
      continue;
    }
    if (sel < 0 || sel >= (int)accounts_.size()) {
      wxMessageBox(wxT("Selecciona antes una cuenta."), wxT("Cuentas"), wxOK | wxICON_INFORMATION, this);
      continue;
    }
    if (r == AccountsDialog::EDIT) {
      AccountDialog ed(this, &accounts_[(size_t)sel]->cfg);
      if (ed.ShowModal() == wxID_OK && ed.saved) UpdateAccount((size_t)sel, ed.result());
      continue;
    }
    if (r == AccountsDialog::REMOVE) {
      wxString email = W2(accounts_[(size_t)sel]->cfg.email);
      if (wxMessageBox(wxT("¿Eliminar la cuenta ") + email + wxT("? Los mensajes siguen en el servidor."),
                       wxT("Eliminar cuenta"), wxYES_NO | wxICON_QUESTION, this) != wxYES)
        continue;
      RemoveAccount((size_t)sel);
      continue;
    }
    return;
  }
}

void MainFrame::SaveAccounts() {
  std::vector<win::AccountConfig> list;
  for (auto& a : accounts_) list.push_back(a->cfg);
  win::save_accounts(list);
}

void MainFrame::OnResult(std::shared_ptr<Result> r) {
  if (r->account >= accounts_.size()) return;
  AccountWorker& a = *accounts_[r->account];
  switch (r->kind) {
    case JOB_FOLDERS:
      if (!r->ok) {
        if (a.clave_mala)
          Say(W2(a.cfg.email) + wxT(": el servidor no acepta la contraseña. He parado la "
                                    "comprobación automática de esta cuenta para no bloquear la "
                                    "dirección. Edita la cuenta y corrige la contraseña."));
        else
          Say(wxT("No se pudo abrir ") + W2(a.cfg.email) + wxT(": ") + r->error);
        break;
      }
      a.folders = r->folders;
      a.folders_loaded = true;
      PopulateTree();
      break;
    case JOB_PROGRESS:
      if (r->folder != a.open_folder) break;  // ya se ha cambiado de carpeta
      if (r->new_count > 0)
        Say(wxString::Format(wxT("Descargando %s: %d de %d"), r->folder.c_str(), r->new_count, r->total));
      else
        Say(wxString::Format(wxT("Descargando %d mensajes de %s. Ver, Cancelar la descarga, para parar."),
                             r->total, r->folder.c_str()));
      break;
    case JOB_HEADERS:
      if (!r->ok) {
        if (r->error.Find(wxT("cancelada")) != wxNOT_FOUND)
          Say(wxT("Descarga cancelada"));
        else
          Say(wxT("No se pudo leer la carpeta: ") + r->error);
        break;
      }
      if (r->folder != a.open_folder) break;  // respuesta de una carpeta que ya no se ve
      a.messages = r->heads;
      a.open_folder = r->folder;
      list_->SetSource(&a.messages);
      last_total_ = r->total;
      if (r->total > (int)a.messages.size())
        Say(wxString::Format(wxT("%d de %d mensajes en %s. Ctrl+M carga los anteriores."),
                             (int)a.messages.size(), r->total, r->folder.c_str()));
      else
        Say(wxString::Format(wxT("%d mensajes en %s (todos)"), (int)a.messages.size(), r->folder.c_str()));
      break;
    case JOB_BODY:
      if (!r->ok) {
        Say(wxT("No se pudo abrir el mensaje: ") + r->error);
        break;
      }
      a.last_raw = r->raw;
      {
        Message m = parse_message(r->raw);
        a.attachments = m.attachments;
        wxString asunto = m.subject.empty() ? wxString(wxT("(sin asunto)")) : W2(m.subject);
        std::vector<std::string> enlaces;
        wxString cuerpo = display_message(m, &enlaces);
        MessageWindow* ventana = new MessageWindow(this, asunto, cuerpo, enlaces);
        ventana->Show();
      }
      break;
    case JOB_CHECK:
      if (!r->ok) {
        if (a.clave_mala)
          Say(W2(a.cfg.email) + wxT(": el servidor no acepta la contraseña. Comprobación "
                                    "automática parada hasta que edites la cuenta."));
        break;
      }
      if (r->new_mail) {
        unread_ += r->new_count;
        UpdateTrayTip();
        SaveAccounts();
        Say(wxString::Format(wxT("%d mensajes nuevos en %s"), r->new_count, W2(a.cfg.email).c_str()));
        if (!a.open_folder.IsEmpty() && (int)r->account == cur_account_ &&
            a.open_folder == r->folder && !r->heads.empty()) {
          // Se ponen arriba los nuevos y no se vuelve a bajar la carpeta entera.
          std::vector<ImapHeaderInfo> nuevos = r->heads;
          std::sort(nuevos.begin(), nuevos.end(),
                    [](const ImapHeaderInfo& x, const ImapHeaderInfo& y) { return x.uid > y.uid; });
          a.messages.insert(a.messages.begin(), nuevos.begin(), nuevos.end());
          list_->SetSource(&a.messages);
        } else if (!a.open_folder.IsEmpty() && (int)r->account == cur_account_) {
          OpenFolder(r->account, a.open_folder);
        }
      }
      break;
    case JOB_DELETE:
      if (!r->ok) {
        Say(wxT("No se pudo borrar: ") + r->error);
        break;
      }
      Say(wxT("Mensaje borrado"));
      if ((int)r->account == cur_account_) {
        for (auto it = a.messages.begin(); it != a.messages.end(); ++it) {
          if (it->uid == r->uid) {
            a.messages.erase(it);
            break;
          }
        }
        list_->SetSource(&a.messages);
      }
      break;
    case JOB_SEND:
      if (!r->ok) {
        wxMessageBox(wxT("No se pudo enviar el mensaje.\n\n") + r->error, wxT("Servicios de Radio Mail"),
                     wxOK | wxICON_WARNING, this);
        Say(wxT("No se pudo enviar: ") + r->error);
        break;
      }
      Say(wxT("Mensaje enviado"));
      break;
  }
}
