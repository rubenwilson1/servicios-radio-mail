#define SECURITY_WIN32
#include "transport_schannel.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <security.h>
#include <sspi.h>
#include <schannel.h>
#include <wincrypt.h>
#include <shlobj.h>

#include <cstdio>
#include <cstring>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "crypt32.lib")

namespace win {
namespace {

void tls_log(const std::string& linea) {
  static std::string ruta;
  if (ruta.empty()) {
    char buf[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_APPDATA, nullptr, 0, buf)))
      ruta = std::string(buf) + "\\Servicios de Radio Mail\\tls.log";
    else
      ruta = "tls.log";
  }
  FILE* f = fopen(ruta.c_str(), "a");
  if (!f) return;
  SYSTEMTIME st;
  GetLocalTime(&st);
  fprintf(f, "%02d:%02d:%02d %s\n", (int)st.wHour, (int)st.wMinute, (int)st.wSecond, linea.c_str());
  fclose(f);
}

std::string win_error_text(const char* what, DWORD code) {
  char buf[64];
  snprintf(buf, sizeof buf, " (%lu)", (unsigned long)code);
  return std::string(what) + buf;
}

bool send_all(SOCKET s, const char* data, size_t len, std::string& err) {
  size_t off = 0;
  while (off < len) {
    int n = send(s, data + off, (int)(len - off), 0);
    if (n <= 0) {
      err = win_error_text("No se pudo enviar al servidor", WSAGetLastError());
      return false;
    }
    off += (size_t)n;
  }
  return true;
}

}  // namespace

SchannelTransport::SchannelTransport() {
  WSADATA wsa;
  WSAStartup(MAKEWORD(2, 2), &wsa);
}

SchannelTransport::~SchannelTransport() { close(); }

void SchannelTransport::close() {
  if (closed_) return;
  closed_ = true;
  if (have_ctx_ && ctx_) {
    DeleteSecurityContext((PCtxtHandle)ctx_);
    have_ctx_ = false;
  }
  if (cred_) {
    FreeCredentialsHandle((PCredHandle)cred_);
    delete (CredHandle*)cred_;
    cred_ = nullptr;
  }
  if (sock_ && sock_ != (void*)INVALID_SOCKET) {
    closesocket((SOCKET)sock_);
  }
  sock_ = nullptr;
  delete (CtxtHandle*)ctx_;
  ctx_ = nullptr;
}

bool SchannelTransport::connect_socket(const std::string& host, int port, std::string& err) {
  struct addrinfo hints;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  char portstr[16];
  snprintf(portstr, sizeof portstr, "%d", port);
  struct addrinfo* res = nullptr;
  if (getaddrinfo(host.c_str(), portstr, &hints, &res) != 0 || !res) {
    err = "No se encontró el servidor " + host;
    return false;
  }
  SOCKET s = INVALID_SOCKET;
  std::string last;
  for (struct addrinfo* p = res; p; p = p->ai_next) {
    s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (s == INVALID_SOCKET) continue;
    DWORD timeout = 20000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof timeout);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof timeout);
    if (connect(s, p->ai_addr, (int)p->ai_addrlen) == 0) {
      last.clear();
      break;
    }
    last = win_error_text("No se pudo conectar", WSAGetLastError());
    closesocket(s);
    s = INVALID_SOCKET;
  }
  freeaddrinfo(res);
  if (s == INVALID_SOCKET) {
    err = last.empty() ? std::string("No se pudo conectar con el servidor") : last;
    return false;
  }
  // After the handshake we switch to a longer receive timeout for normal use.
  sock_ = (void*)s;
  return true;
}

bool SchannelTransport::recv_raw(std::string& err) {
  char buf[16384];
  int n = recv((SOCKET)sock_, buf, sizeof buf, 0);
  if (n == 0) {
    err = "El servidor cerró la conexión";
    return false;
  }
  if (n < 0) {
    err = win_error_text("Error de red al leer", WSAGetLastError());
    return false;
  }
  raw_.append(buf, (size_t)n);
  return true;
}

bool SchannelTransport::verify_certificate(const std::string& host, std::string& err) {
  PCCERT_CONTEXT cert = nullptr;
  if (QueryContextAttributes((PCtxtHandle)ctx_, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &cert) != SEC_E_OK || !cert) {
    err = "El servidor no presentó un certificado válido";
    return false;
  }
  bool ok = false;
  CERT_CHAIN_PARA chain_para;
  memset(&chain_para, 0, sizeof chain_para);
  chain_para.cbSize = sizeof chain_para;
  PCCERT_CHAIN_CONTEXT chain = nullptr;
  if (CertGetCertificateChain(nullptr, cert, nullptr, cert->hCertStore, &chain_para, 0, nullptr, &chain)) {
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA extra;
    memset(&extra, 0, sizeof extra);
    extra.cbSize = sizeof extra;
    extra.dwAuthType = AUTHTYPE_SERVER;
    char host_utf8[256];
    snprintf(host_utf8, sizeof host_utf8, "%s", host.c_str());
    wchar_t whost[256];
    MultiByteToWideChar(CP_UTF8, 0, host_utf8, -1, whost, 256);
    extra.pwszServerName = whost;
    CERT_CHAIN_POLICY_PARA policy;
    memset(&policy, 0, sizeof policy);
    policy.cbSize = sizeof policy;
    policy.pvExtraPolicyPara = &extra;
    CERT_CHAIN_POLICY_STATUS status;
    memset(&status, 0, sizeof status);
    status.cbSize = sizeof status;
    if (CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status)) {
      ok = (status.dwError == 0);
      if (!ok) {
        char buf[96];
        snprintf(buf, sizeof buf, "El certificado del servidor no es válido (%lu)", (unsigned long)status.dwError);
        err = buf;
      }
    } else {
      err = "No se pudo comprobar el certificado del servidor";
    }
    CertFreeCertificateChain(chain);
  } else {
    err = "No se pudo comprobar el certificado del servidor";
  }
  CertFreeCertificateContext(cert);
  return ok;
}

bool SchannelTransport::handshake(const std::string& host, std::string& err) {
  SCHANNEL_CRED cred_data;
  memset(&cred_data, 0, sizeof cred_data);
  cred_data.dwVersion = SCHANNEL_CRED_VERSION;
  // Solo TLS 1.2: la via clasica de SChannel (InitializeSecurityContext +
  // EncryptMessage) no sabe cifrar cuando el servidor negocia TLS 1.3 y falla
  // con SEC_E_ENCRYPT_FAILURE (0x80090329), que es lo que pasaba con Gmail.
  // Gmail, Outlook y demas servidores actuales hablan TLS 1.2 sin problema.
  cred_data.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
  cred_data.dwFlags = SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
  CredHandle* cred = new CredHandle();
  TimeStamp expiry;
  SECURITY_STATUS ss = AcquireCredentialsHandleW(nullptr, (SEC_WCHAR*)UNISP_NAME_W, SECPKG_CRED_OUTBOUND,
                                                 nullptr, &cred_data, nullptr, nullptr, cred, &expiry);
  tls_log("---- conexion a " + host + " ----");
  {
    char l[160];
    snprintf(l, sizeof l, "AcquireCredentialsHandle: 0x%lx, protocolos pedidos 0x%lx",
             (unsigned long)ss, (unsigned long)cred_data.grbitEnabledProtocols);
    tls_log(l);
  }
  if (ss != SEC_E_OK) {
    delete cred;
    err = win_error_text("No se pudo preparar el cifrado", (DWORD)ss);
    return false;
  }
  cred_ = cred;

  CtxtHandle* ctx = new CtxtHandle();
  DWORD req = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
              ISC_REQ_STREAM | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_EXTENDED_ERROR;
  DWORD flags = 0;
  bool first = true;
  for (int rounds = 0; rounds < 32; ++rounds) {
    SecBuffer inbufs[2];
    SecBufferDesc indesc;
    if (!raw_.empty()) {
      inbufs[0].BufferType = SECBUFFER_TOKEN;
      inbufs[0].pvBuffer = &raw_[0];
      inbufs[0].cbBuffer = (unsigned long)raw_.size();
      inbufs[1].BufferType = SECBUFFER_EMPTY;
      inbufs[1].pvBuffer = nullptr;
      inbufs[1].cbBuffer = 0;
      indesc.ulVersion = SECBUFFER_VERSION;
      indesc.cBuffers = 2;
      indesc.pBuffers = inbufs;
    } else {
      inbufs[0].BufferType = SECBUFFER_EMPTY;
      inbufs[0].pvBuffer = nullptr;
      inbufs[0].cbBuffer = 0;
      indesc.ulVersion = SECBUFFER_VERSION;
      indesc.cBuffers = 1;
      indesc.pBuffers = inbufs;
    }
    SecBuffer outbuf;
    outbuf.BufferType = SECBUFFER_TOKEN;
    outbuf.pvBuffer = nullptr;
    outbuf.cbBuffer = 0;
    SecBufferDesc outdesc;
    outdesc.ulVersion = SECBUFFER_VERSION;
    outdesc.cBuffers = 1;
    outdesc.pBuffers = &outbuf;

    // Primera llamada: no hay contexto de entrada y se crea uno nuevo.
    // Siguientes: se continua el contexto existente y NO se pide uno nuevo
    // (si se pide, Windows devuelve SEC_E_INVALID_TOKEN y el saludo se rompe).
    ss = InitializeSecurityContextA(cred, first ? nullptr : ctx, (SEC_CHAR*)host.c_str(), req, 0, 0,
                                    raw_.empty() ? nullptr : &indesc, 0, first ? ctx : nullptr, &outdesc,
                                    &flags, &expiry);
    {
      char l[160];
      snprintf(l, sizeof l, "InitializeSecurityContext ronda %d: entrada %lu, salida %lu, resultado 0x%lx",
               rounds, (unsigned long)raw_.size(), (unsigned long)outbuf.cbBuffer, (unsigned long)ss);
      tls_log(l);
    }
    first = false;
    if (ss == SEC_I_CONTINUE_NEEDED || ss == SEC_E_OK || ss == SEC_I_INCOMPLETE_CREDENTIALS) {
      if (outbuf.pvBuffer && outbuf.cbBuffer) {
        bool sent = send_all((SOCKET)sock_, (const char*)outbuf.pvBuffer, outbuf.cbBuffer, err);
        FreeContextBuffer(outbuf.pvBuffer);
        if (!sent) return false;
      }
      if (ss == SEC_E_OK) {
        have_ctx_ = true;
        ctx_ = ctx;
        tls_ = true;
        // Lo que el servidor haya mandado junto al ultimo mensaje del saludo
        // (por ejemplo el saludo de IMAP) se queda para leerlo despues.
        if (!raw_.empty() && indesc.cBuffers == 2 && inbufs[1].BufferType == SECBUFFER_EXTRA)
          raw_.erase(0, raw_.size() - inbufs[1].cbBuffer);
        else
          raw_.clear();
        // Se apunta lo negociado: si algo falla despues, el aviso lo dice.
        SecPkgContext_ConnectionInfo info;
        memset(&info, 0, sizeof info);
        if (QueryContextAttributesA(ctx, SECPKG_ATTR_CONNECTION_INFO, &info) == SEC_E_OK) {
          char buf[96];
          const char* nombre = "protocolo ?";
          if (info.dwProtocol == SP_PROT_TLS1_2) nombre = "TLS 1.2";
#ifdef SP_PROT_TLS1_3
          else if (info.dwProtocol == SP_PROT_TLS1_3) nombre = "TLS 1.3";
#endif
          else if (info.dwProtocol == SP_PROT_TLS1_1) nombre = "TLS 1.1";
          else if (info.dwProtocol == SP_PROT_TLS1) nombre = "TLS 1.0";
          snprintf(buf, sizeof buf, "%s (0x%lx), cifrado 0x%lx de %lu bits", nombre,
                   (unsigned long)info.dwProtocol, (unsigned long)info.aiCipher,
                   (unsigned long)info.dwCipherStrength);
          tls_info_ = buf;
          tls_log(std::string("negociado: ") + buf);
        }
        SecPkgContext_StreamSizes medidas;
        memset(&medidas, 0, sizeof medidas);
        if (QueryContextAttributesA(ctx, SECPKG_ATTR_STREAM_SIZES, &medidas) == SEC_E_OK) {
          sz_header_ = medidas.cbHeader;
          sz_trailer_ = medidas.cbTrailer;
          if (medidas.cbMaximumMessage > 0) sz_max_ = medidas.cbMaximumMessage;
          have_sizes_ = true;
          char l[160];
          snprintf(l, sizeof l, "tamanos: cabecera %lu, cola %lu, maximo %lu",
                   sz_header_, sz_trailer_, sz_max_);
          tls_log(l);
        }
        return verify_certificate(host, err);
      }
      if (ss == SEC_I_INCOMPLETE_CREDENTIALS) {
        err = "El servidor exige un certificado de cliente";
        return false;
      }
      // Keep any extra bytes the security package did not consume.
      if (!raw_.empty() && indesc.cBuffers == 2 && inbufs[1].BufferType == SECBUFFER_EXTRA)
        raw_.erase(0, raw_.size() - inbufs[1].cbBuffer);
      else
        raw_.clear();
      if (!recv_raw(err)) return false;
      continue;
    }
    if (ss == SEC_E_INCOMPLETE_MESSAGE) {
      if (!recv_raw(err)) return false;
      continue;
    }
    err = win_error_text("No se pudo establecer la conexión segura", (DWORD)ss);
    return false;
  }
  err = "La conexión segura no terminó";
  return false;
}

bool SchannelTransport::open(const std::string& host, int port, bool implicit_tls, std::string& err) {
  if (!connect_socket(host, port, err)) return false;
  if (implicit_tls) return handshake(host, err);
  return true;
}

bool SchannelTransport::start_tls(const std::string& host, std::string& err) {
  if (tls_) return true;
  raw_.clear();
  return handshake(host, err);
}

bool SchannelTransport::write_all(const std::string& data, std::string& err) {
  if (!tls_) return send_all((SOCKET)sock_, data.data(), data.size(), err);
  size_t off = 0;
  while (off < data.size()) {
    size_t chunk = data.size() - off;
    if (have_sizes_ && chunk > (size_t)sz_max_) chunk = (size_t)sz_max_;
    if (chunk > 16384) chunk = 16384;
    // SChannel cifra en un unico bloque contiguo: cabecera + texto + cola.
    // Se reserva el hueco de la cabecera y de la cola y se copia el texto en
    // medio; los tres SecBuffer apuntan dentro de ese mismo bloque.
    std::vector<char> bloque((size_t)sz_header_ + chunk + (size_t)sz_trailer_, 0);
    if (chunk) memcpy(&bloque[(size_t)sz_header_], data.data() + off, chunk);
    SecBuffer bufs[4];
    bufs[0].BufferType = SECBUFFER_STREAM_HEADER;
    bufs[0].pvBuffer = &bloque[0];
    bufs[0].cbBuffer = sz_header_;
    bufs[1].BufferType = SECBUFFER_DATA;
    bufs[1].pvBuffer = &bloque[(size_t)sz_header_];
    bufs[1].cbBuffer = (unsigned long)chunk;
    bufs[2].BufferType = SECBUFFER_STREAM_TRAILER;
    bufs[2].pvBuffer = &bloque[(size_t)sz_header_ + chunk];
    bufs[2].cbBuffer = sz_trailer_;
    bufs[3].BufferType = SECBUFFER_EMPTY;
    bufs[3].pvBuffer = nullptr;
    bufs[3].cbBuffer = 0;
    SecBufferDesc desc;
    desc.ulVersion = SECBUFFER_VERSION;
    desc.cBuffers = 4;
    desc.pBuffers = bufs;
    SECURITY_STATUS ss = EncryptMessage((PCtxtHandle)ctx_, 0, &desc, 0);
    if (ss != SEC_E_OK) {
      err = win_error_text("No se pudo cifrar el envío", (DWORD)ss);
      if (!tls_info_.empty()) err += " [" + tls_info_ + "]";
      char l[200];
      snprintf(l, sizeof l, "EncryptMessage fallo 0x%lx con %lu bytes (bloque %lu, cabecera %lu, cola %lu). %s",
               (unsigned long)ss, (unsigned long)data.size(), (unsigned long)chunk, sz_header_,
               sz_trailer_, tls_info_.c_str());
      tls_log(l);
      return false;
    }
    std::string salida;
    for (int i = 0; i < 3; ++i) {
      if (bufs[i].cbBuffer && bufs[i].pvBuffer)
        salida.append((const char*)bufs[i].pvBuffer, bufs[i].cbBuffer);
    }
    if (!salida.empty() && !send_all((SOCKET)sock_, salida.data(), salida.size(), err)) return false;
    off += chunk;
  }
  return true;
}

bool SchannelTransport::decrypt_once(std::string& err) {
  for (;;) {
    if (raw_.empty()) {
      if (!recv_raw(err)) return false;
    }
    SecBuffer bufs[4];
    bufs[0].BufferType = SECBUFFER_DATA;
    bufs[0].pvBuffer = &raw_[0];
    bufs[0].cbBuffer = (unsigned long)raw_.size();
    bufs[1].BufferType = SECBUFFER_EMPTY;
    bufs[1].pvBuffer = nullptr;
    bufs[1].cbBuffer = 0;
    bufs[2] = bufs[1];
    bufs[3] = bufs[1];
    SecBufferDesc desc;
    desc.ulVersion = SECBUFFER_VERSION;
    desc.cBuffers = 4;
    desc.pBuffers = bufs;
    SECURITY_STATUS ss = DecryptMessage((PCtxtHandle)ctx_, &desc, 0, nullptr);
    if (ss == SEC_E_INCOMPLETE_MESSAGE) {
      if (!recv_raw(err)) return false;
      continue;
    }
    if (ss == SEC_I_CONTEXT_EXPIRED) {
      err = "El servidor cerró la conexión segura";
      return false;
    }
    if (ss != SEC_E_OK && ss != SEC_I_RENEGOTIATE) {
      err = win_error_text("Error al descifrar", (DWORD)ss);
      if (!tls_info_.empty()) err += " [" + tls_info_ + "]";
      return false;
    }
    unsigned long extra = 0;
    for (int i = 0; i < 4; ++i) {
      if (bufs[i].BufferType == SECBUFFER_DATA && bufs[i].cbBuffer)
        plain_.append((const char*)bufs[i].pvBuffer, bufs[i].cbBuffer);
      else if (bufs[i].BufferType == SECBUFFER_EXTRA)
        extra = bufs[i].cbBuffer;
    }
    if (extra && extra <= raw_.size()) raw_.erase(0, raw_.size() - extra);
    else raw_.clear();
    if (!plain_.empty()) return true;
    // Nothing usable yet: read again.
  }
}

int SchannelTransport::read_some(char* buf, int n, std::string& err) {
  if (closed_) {
    err = "La conexión está cerrada";
    return -1;
  }
  if (!tls_) {
    int r = recv((SOCKET)sock_, buf, n, 0);
    if (r == 0) return 0;
    if (r < 0) {
      err = win_error_text("Error de red al leer", WSAGetLastError());
      return -1;
    }
    return r;
  }
  while (plain_.empty()) {
    if (!decrypt_once(err)) return -1;
  }
  int take = (int)plain_.size() < n ? (int)plain_.size() : n;
  memcpy(buf, plain_.data(), (size_t)take);
  plain_.erase(0, (size_t)take);
  return take;
}

}  // namespace win
