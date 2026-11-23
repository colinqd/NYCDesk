// P1-4 前置 spike：**Schannel TLS 1.3 客户端**最小可编译 demo（MSVC /W4 /WX）。
//
// 目的（只回答"能不能用"，不是产品代码）：
//   1. 用 Windows 自带 Schannel（SSPI）在本机 loopback 上与**真实的 Go 信令服务端**
//      完成一次 TLS 1.3 握手；
//   2. 打印协商到的协议版本与密码套件（证明真的是 1.3，不是被降到 1.2）；
//   3. 在握手后的加密通道上跑一次真实的 NDJSON 往返（ping id=106 → ping_reply id=112），
//      证明 SSPI 的 EncryptMessage/DecryptMessage 与我们的行式承载可以对接；
//   4. `--force-tls12` 模式反向证明"协议黑名单真的生效"：客户端强降 1.2 时，
//      面对只允许 1.3 的服务端必须握手失败。
//
// 为什么选 Schannel 而不是 OpenSSL/mbedTLS：见 reports/p1-4-spike.md §2（本机只有
// OpenSSL 的**运行期 DLL**、没有头文件与导入库；mbedTLS 完全不存在，需要联网获取）。
//
// ⚠ 本文件**不进产品构建、不进 CI**：它故意跳过了证书链校验
// （SCH_CRED_MANUAL_CRED_VALIDATION + ISC_REQ_MANUAL_CRED_VALIDATION），因为开发证书是自签的。
// 产品代码必须做"链校验 + SPKI pin"两道（见 server/signaling/internal/secure/pin.go）。
//
// 编译（由 build_spike.sh 负责导出 INCLUDE/LIB）：
//   cl /nologo /W4 /WX /std:c++17 /EHsc /O2 /utf-8 schannel_client_tls13.cpp \
//      /link secur32.lib crypt32.lib ws2_32.lib /out:schannel_client_tls13.exe
//
// 用法：schannel_client_tls13.exe <host> <port> [--force-tls12]
// 退出码：
//   0 = 默认模式：握手 + 加密往返都成功；--force-tls12 模式：握手**按预期失败**
//   1 = 默认模式：握手或往返失败；--force-tls12 模式：握手居然成功了（服务端没强制 1.3）
//   2 = 命令行用法错误
//
// 关于 /utf-8：源文件是 UTF-8（含中文注释）。不加 /utf-8 时 cl 按系统 ACP（本机 GBK）解码，
// 会把 UTF-8 的多字节序列拆成"半个汉字 + 一个字节"，那个字节若正好是 0x5C（'\'）就会
// 把下一行吞进注释 —— 表现为报错行号与源文件行号错位。产品构建也必须带 /utf-8。

#define WIN32_LEAN_AND_MEAN
#define SECURITY_WIN32

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

// ⚠ 关键坑（本次 spike 实测）：`SCH_CREDENTIALS` / `TLS_PARAMETERS`（v5 黑名单路径）
// 在 SDK 头 `um/schannel.h` 里被 `#ifdef SCHANNEL_USE_BLACKLISTS` 整段挡住，
// 而那个开关要求 `UNICODE_STRING`/`PUNICODE_STRING` 已可见 —— 所以必须
//   1) #define SCHANNEL_USE_BLACKLISTS
//   2) 把 <winternl.h> 放在 <schannel.h> **之前**
// 否则编译器只会报"未定义标识符 SCH_CREDENTIALS"，看不出是宏开关问题，
// 于是人就会退回 SCHANNEL_CRED（白名单，表达不了"禁 1.2"），这正是网上大量示例的现状。
#define SCHANNEL_USE_BLACKLISTS
#include <winternl.h>

#include <schannel.h>
#include <security.h>
#include <sspi.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

// 协议 id：与 protocol/schema/protocol.toml 一致（PING=106 / PING_REPLY=112）。
constexpr int kMsgPing = 106;
constexpr int kMsgPingReply = 112;

// 计算"除 TLS 1.3 之外全部禁用"的协议掩码。
//
// 用**黑名单**（grbitDisabledProtocols）而不是白名单：TLS_PARAMETERS 只提供黑名单，
// 这是文档给 TLS 1.3 的现代路径（SCHANNEL_CRED.grbitEnabledProtocols 是旧路径）。
// 对产品代码的含义：新增协议不会再被"白名单没列到"意外放行。
DWORD disabled_protocols_mask() {
  return static_cast<DWORD>(SP_PROT_PCT1 | SP_PROT_SSL2 | SP_PROT_SSL3 | SP_PROT_TLS1_0 | SP_PROT_TLS1_1 |
                            SP_PROT_TLS1_2 | SP_PROT_DTLS1_0 | SP_PROT_DTLS1_2);
}

// ndjson 所需的最小连接状态。
struct TlsConn {
  SOCKET sock = INVALID_SOCKET;
  CredHandle cred{};
  CtxtHandle ctx{};
  bool have_cred = false;
  bool context_started = false;
  SecPkgContext_StreamSizes sizes{};
  std::vector<char> pending;  // 已从 socket 读到、尚未被 SSPI 消费的字节
};

std::string status_text(SECURITY_STATUS status) {
  char buffer[32] = {};
  std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(status));
  return std::string(buffer);
}

// ASCII 主机名/端口 → 宽字符。demo 只用 127.0.0.1，CP_ACP 足够。
std::wstring widen(const char* ascii) {
  wchar_t buffer[128] = {};
  const int written = MultiByteToWideChar(CP_ACP, 0, ascii, -1, buffer, 127);
  if (written <= 0) {
    return std::wstring();
  }
  return std::wstring(buffer);
}

std::string narrow(const wchar_t* wide) {
  if (wide == nullptr) {
    return std::string();
  }
  char buffer[256] = {};
  const int written = WideCharToMultiByte(CP_UTF8, 0, wide, -1, buffer, 255, nullptr, nullptr);
  if (written <= 0) {
    return std::string();
  }
  return std::string(buffer);
}

bool tcp_connect(TlsConn& conn, const char* host, const char* port) {
  addrinfoW hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;

  const std::wstring wide_host = widen(host);
  const std::wstring wide_port = widen(port);
  if (wide_host.empty() || wide_port.empty()) {
    std::fprintf(stderr, "spike: 地址转换失败\n");
    return false;
  }

  PADDRINFOW result = nullptr;
  if (GetAddrInfoW(wide_host.c_str(), wide_port.c_str(), &hints, &result) != 0) {
    std::fprintf(stderr, "spike: GetAddrInfoW 失败\n");
    return false;
  }
  bool connected = false;
  for (PADDRINFOW cursor = result; cursor != nullptr && !connected; cursor = cursor->ai_next) {
    const SOCKET candidate = socket(cursor->ai_family, cursor->ai_socktype, cursor->ai_protocol);
    if (candidate == INVALID_SOCKET) {
      continue;
    }
    if (connect(candidate, cursor->ai_addr, static_cast<int>(cursor->ai_addrlen)) == 0) {
      conn.sock = candidate;
      connected = true;
    } else {
      closesocket(candidate);
    }
  }
  FreeAddrInfoW(result);
  return connected;
}

// 获取客户端的 Schannel 凭据。
//
// 两条路径都试，并把"用了哪条"打印出来 —— 这是本次 spike 要给 P1-4 的信息之一：
// 新版 SCH_CREDENTIALS(v5) 是文档推荐路径（唯一能表达"黑名单 + 密码套件禁用"的结构），
// 旧 SCHANNEL_CRED(v4) 只能表达白名单 grbitEnabledProtocols。
bool acquire_credentials(TlsConn& conn, bool force_tls12, const char** which_path) {
  const DWORD flags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_SERVERNAME_CHECK;
  TimeStamp expiry{};

  if (!force_tls12) {
    SCH_CREDENTIALS modern{};
    TLS_PARAMETERS tls_parameters{};
    modern.dwVersion = SCH_CREDENTIALS_VERSION;
    modern.dwFlags = flags;
    tls_parameters.grbitDisabledProtocols = disabled_protocols_mask();
    modern.cTlsParameters = 1;
    modern.pTlsParameters = &tls_parameters;

    const SECURITY_STATUS status =
        AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr, &modern,
                                  nullptr, nullptr, &conn.cred, &expiry);
    if (status == SEC_E_OK) {
      conn.have_cred = true;
      *which_path = "SCH_CREDENTIALS(v5)+grbitDisabledProtocols";
      return true;
    }
    std::fprintf(stderr, "spike: SCH_CREDENTIALS 失败 %s，回落 SCHANNEL_CRED\n", status_text(status).c_str());
  }

  SCHANNEL_CRED legacy{};
  legacy.dwVersion = SCHANNEL_CRED_VERSION;
  legacy.grbitEnabledProtocols = force_tls12 ? SP_PROT_TLS1_2_CLIENT : SP_PROT_TLS1_3_CLIENT;
  legacy.dwFlags = flags;
  const SECURITY_STATUS status =
      AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr, &legacy,
                                nullptr, nullptr, &conn.cred, &expiry);
  if (status != SEC_E_OK) {
    std::fprintf(stderr, "spike: AcquireCredentialsHandle 失败 %s\n", status_text(status).c_str());
    return false;
  }
  conn.have_cred = true;
  *which_path = force_tls12 ? "SCHANNEL_CRED(grbitEnabledProtocols=TLS1_2_CLIENT)"
                            : "SCHANNEL_CRED(grbitEnabledProtocols=TLS1_3_CLIENT)";
  return true;
}

bool send_all(SOCKET sock, const char* data, size_t size) {
  size_t sent = 0;
  while (sent < size) {
    const int chunk = send(sock, data + sent, static_cast<int>(size - sent), 0);
    if (chunk <= 0) {
      return false;
    }
    sent += static_cast<size_t>(chunk);
  }
  return true;
}

// 从 socket 再读一些字节追加到 pending。
bool read_more(TlsConn& conn) {
  char buffer[16384] = {};
  const int got = recv(conn.sock, buffer, static_cast<int>(sizeof(buffer)), 0);
  if (got <= 0) {
    return false;
  }
  conn.pending.insert(conn.pending.end(), buffer, buffer + got);
  return true;
}

// 完成握手。成功时 conn.ctx 可用。
//
// pending 的处理：SSPI 的输入 SECBUFFER_TOKEN 在**成功消费**后会把 cbBuffer 置 0；
// 只有 SEC_E_INCOMPLETE_MESSAGE 时字节才算"还没读到完整记录、原样保留"。
// 所以这里的规则是"只有 INCOMPLETE 才保留 pending"，其余一律清空 —— 简化但正确，
// 因为 TLS 1.3 的握手飞行是整记录投递，半个记录只会出现在 INCOMPLETE 分支。
bool handshake(TlsConn& conn, const wchar_t* target_name) {
  const DWORD request_flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                              ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM |
                              ISC_REQ_MANUAL_CRED_VALIDATION;

  bool first_call = true;
  for (int iteration = 0; iteration < 64; ++iteration) {
    SecBuffer in_buffer{};
    in_buffer.BufferType = SECBUFFER_TOKEN;
    if (!conn.pending.empty()) {
      in_buffer.pvBuffer = conn.pending.data();
      in_buffer.cbBuffer = static_cast<unsigned long>(conn.pending.size());
    }
    SecBufferDesc in_desc{SECBUFFER_VERSION, 1, &in_buffer};

    SecBuffer out_buffer{};
    out_buffer.BufferType = SECBUFFER_TOKEN;
    SecBufferDesc out_desc{SECBUFFER_VERSION, 1, &out_buffer};

    DWORD out_flags = 0;
    TimeStamp expiry{};
    const SECURITY_STATUS status = InitializeSecurityContextW(
        &conn.cred, first_call ? nullptr : &conn.ctx, const_cast<LPWSTR>(target_name), request_flags, 0,
        SECURITY_NATIVE_DREP, first_call ? nullptr : &in_desc, 0, first_call ? &conn.ctx : nullptr, &out_desc,
        &out_flags, &expiry);
    conn.context_started = true;
    first_call = false;

    if (out_buffer.pvBuffer != nullptr) {
      const bool sent = send_all(conn.sock, static_cast<const char*>(out_buffer.pvBuffer), out_buffer.cbBuffer);
      FreeContextBuffer(out_buffer.pvBuffer);
      if (!sent) {
        std::fprintf(stderr, "spike: 发送握手令牌失败\n");
        return false;
      }
    }

    if (status == SEC_E_OK) {
      conn.pending.clear();
      return true;
    }
    if (status == SEC_E_INCOMPLETE_MESSAGE) {
      // 字节不够，pending 原样保留，下面继续读。
    } else if (status == SEC_I_CONTINUE_NEEDED) {
      conn.pending.clear();
    } else {
      std::fprintf(stderr, "spike: InitializeSecurityContext 失败 %s\n", status_text(status).c_str());
      return false;
    }

    if (conn.pending.size() > (1u << 20)) {
      std::fprintf(stderr, "spike: 握手数据超过 1MiB，放弃\n");
      return false;
    }
    if (!read_more(conn)) {
      std::fprintf(stderr, "spike: 握手期间对端关闭连接\n");
      return false;
    }
  }
  std::fprintf(stderr, "spike: 握手迭代超过上限\n");
  return false;
}

// 加密并发送一条应用层消息。
bool send_record(TlsConn& conn, const std::string& payload) {
  const size_t header = conn.sizes.cbHeader;
  const size_t trailer = conn.sizes.cbTrailer;
  if (payload.size() > conn.sizes.cbMaximumMessage) {
    std::fprintf(stderr, "spike: 消息超过 cbMaximumMessage\n");
    return false;
  }
  std::vector<char> buffer(header + payload.size() + trailer, 0);
  std::memcpy(buffer.data() + header, payload.data(), payload.size());

  SecBuffer buffers[4]{};
  buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
  buffers[0].pvBuffer = buffer.data();
  buffers[0].cbBuffer = static_cast<unsigned long>(header);
  buffers[1].BufferType = SECBUFFER_DATA;
  buffers[1].pvBuffer = buffer.data() + header;
  buffers[1].cbBuffer = static_cast<unsigned long>(payload.size());
  buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
  buffers[2].pvBuffer = buffer.data() + header + payload.size();
  buffers[2].cbBuffer = static_cast<unsigned long>(trailer);
  buffers[3].BufferType = SECBUFFER_EMPTY;
  SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};

  const SECURITY_STATUS status = EncryptMessage(&conn.ctx, 0, &desc, 0);
  if (status != SEC_E_OK) {
    std::fprintf(stderr, "spike: EncryptMessage 失败 %s\n", status_text(status).c_str());
    return false;
  }
  const size_t total =
      static_cast<size_t>(buffers[0].cbBuffer) + static_cast<size_t>(buffers[1].cbBuffer) + buffers[2].cbBuffer;
  return send_all(conn.sock, buffer.data(), total);
}

// 解密 pending 里的一条记录；返回是否解出一条完整应用消息。
bool recv_record(TlsConn& conn, std::string& out, bool& peer_closed) {
  peer_closed = false;
  for (int iteration = 0; iteration < 64; ++iteration) {
    if (!conn.pending.empty()) {
      SecBuffer buffers[4]{};
      buffers[0].BufferType = SECBUFFER_DATA;
      buffers[0].pvBuffer = conn.pending.data();
      buffers[0].cbBuffer = static_cast<unsigned long>(conn.pending.size());
      buffers[1].BufferType = SECBUFFER_EMPTY;
      buffers[2].BufferType = SECBUFFER_EMPTY;
      buffers[3].BufferType = SECBUFFER_EMPTY;
      SecBufferDesc desc{SECBUFFER_VERSION, 4, buffers};

      const SECURITY_STATUS status = DecryptMessage(&conn.ctx, &desc, 0, nullptr);
      if (status == SEC_E_OK || status == SEC_I_RENEGOTIATE) {
        // 明文块不一定在 0 号位：按 BufferType 找 SECBUFFER_DATA。
        out.clear();
        std::vector<char> extra;
        for (int index = 0; index < 4; ++index) {
          if (buffers[index].BufferType == SECBUFFER_DATA && buffers[index].pvBuffer != nullptr) {
            const char* begin = static_cast<const char*>(buffers[index].pvBuffer);
            out.assign(begin, begin + buffers[index].cbBuffer);
          } else if (buffers[index].BufferType == SECBUFFER_EXTRA && buffers[index].pvBuffer != nullptr) {
            // SECBUFFER_EXTRA 里是下一条记录的开头，必须保留。
            const char* begin = static_cast<const char*>(buffers[index].pvBuffer);
            extra.assign(begin, begin + buffers[index].cbBuffer);
          }
        }
        conn.pending.swap(extra);
        return !out.empty();
      }
      if (status == SEC_I_CONTEXT_EXPIRED) {
        peer_closed = true;
        return false;
      }
      if (status != SEC_E_INCOMPLETE_MESSAGE) {
        std::fprintf(stderr, "spike: DecryptMessage 失败 %s\n", status_text(status).c_str());
        return false;
      }
    }
    if (!read_more(conn)) {
      peer_closed = true;
      return false;
    }
  }
  return false;
}

std::string protocol_name(DWORD protocol) {
  switch (protocol) {
    case SP_PROT_TLS1_3_CLIENT:
    case SP_PROT_TLS1_3_SERVER:
      return "TLS 1.3";
    case SP_PROT_TLS1_2_CLIENT:
    case SP_PROT_TLS1_2_SERVER:
      return "TLS 1.2";
    case SP_PROT_TLS1_1_CLIENT:
    case SP_PROT_TLS1_1_SERVER:
      return "TLS 1.1";
    case SP_PROT_TLS1_0_CLIENT:
    case SP_PROT_TLS1_0_SERVER:
      return "TLS 1.0";
    default:
      return "unknown";
  }
}

void print_connection_info(TlsConn& conn) {
  SecPkgContext_ConnectionInfo info{};
  if (QueryContextAttributesW(&conn.ctx, SECPKG_ATTR_CONNECTION_INFO, &info) == SEC_E_OK) {
    std::printf("negotiated_protocol=%s (0x%08lX)\n", protocol_name(info.dwProtocol).c_str(),
                static_cast<unsigned long>(info.dwProtocol));
    std::printf("key_exchange_strength=%lu bits\n", static_cast<unsigned long>(info.dwExchStrength));
  } else {
    std::fprintf(stderr, "spike: QueryContextAttributes(CONNECTION_INFO) 失败\n");
  }

  // 密码套件名只有 CIPHER_INFO(0x64) 给得出来；CONNECTION_INFO 只有 ALG_ID。
  SecPkgContext_CipherInfo cipher{};
  cipher.dwVersion = SECPKGCONTEXT_CIPHERINFO_V1;
  if (QueryContextAttributesW(&conn.ctx, SECPKG_ATTR_CIPHER_INFO, &cipher) == SEC_E_OK) {
    std::printf("cipher_suite=%s\n", narrow(cipher.szCipherSuite).c_str());
    std::printf("cipher=%s hash=%s exchange=%s\n", narrow(cipher.szCipher).c_str(), narrow(cipher.szHash).c_str(),
                narrow(cipher.szExchange).c_str());
    std::printf("cipher_key_bits=%lu\n", static_cast<unsigned long>(cipher.dwCipherLen) * 8u);
  } else {
    std::fprintf(stderr, "spike: QueryContextAttributes(CIPHER_INFO) 失败（旧系统上正常）\n");
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "用法: %s <host> <port> [--force-tls12]\n", argv[0]);
    return 2;
  }
  const char* host = argv[1];
  const char* port = argv[2];
  bool force_tls12 = false;
  for (int index = 3; index < argc; ++index) {
    if (std::strcmp(argv[index], "--force-tls12") == 0) {
      force_tls12 = true;
    } else {
      std::fprintf(stderr, "spike: 未知参数 %s\n", argv[index]);
      return 2;
    }
  }

  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::fprintf(stderr, "spike: WSAStartup 失败\n");
    return 1;
  }

  TlsConn conn;
  int exit_code = 1;
  bool handshake_ok = false;
  do {
    if (!tcp_connect(conn, host, port)) {
      std::fprintf(stderr, "spike: 连接 %s:%s 失败\n", host, port);
      break;
    }
    std::printf("tcp_connected=%s:%s\n", host, port);

    const std::wstring target_name = widen(host);
    const char* credential_path = "unknown";
    if (!acquire_credentials(conn, force_tls12, &credential_path)) {
      break;
    }
    std::printf("credentials=%s\n", credential_path);

    handshake_ok = handshake(conn, target_name.c_str());
    if (!handshake_ok) {
      if (force_tls12) {
        std::printf("spike_result=EXPECTED_FAILURE（服务端拒绝了 TLS 1.2）\n");
        exit_code = 0;
      }
      break;
    }
    if (force_tls12) {
      std::fprintf(stderr, "spike: 服务端竟然接受了 TLS 1.2 —— 强制 1.3 没生效\n");
      break;
    }

    print_connection_info(conn);
    if (QueryContextAttributesW(&conn.ctx, SECPKG_ATTR_STREAM_SIZES, &conn.sizes) != SEC_E_OK) {
      std::fprintf(stderr, "spike: QueryContextAttributes(STREAM_SIZES) 失败\n");
      break;
    }

    // 真实的 NDJSON 往返：ping(id=106) → ping_reply(id=112)。
    char request[160] = {};
    std::snprintf(request, sizeof(request), "{\"id\":%d,\"body\":{\"nonce\":4242,\"sent_at_ms\":1}}\n", kMsgPing);
    if (!send_record(conn, std::string(request))) {
      break;
    }
    std::printf("sent_encrypted_plaintext_bytes=%zu\n", std::strlen(request));

    std::string reply;
    bool peer_closed = false;
    if (!recv_record(conn, reply, peer_closed)) {
      std::fprintf(stderr, "spike: 没有解出应用层消息（peer_closed=%d）\n", peer_closed ? 1 : 0);
      break;
    }
    while (!reply.empty() && (reply.back() == '\n' || reply.back() == '\r')) {
      reply.pop_back();
    }
    std::printf("decrypted_reply=%s\n", reply.c_str());

    char expect[32] = {};
    std::snprintf(expect, sizeof(expect), "\"id\":%d", kMsgPingReply);
    if (reply.find(expect) == std::string::npos) {
      std::fprintf(stderr, "spike: 回包不是 ping_reply（期望含 %s）\n", expect);
      break;
    }
    std::printf("spike_result=PASS\n");
    exit_code = 0;
  } while (false);

  if (conn.context_started) {
    DeleteSecurityContext(&conn.ctx);
  }
  if (conn.have_cred) {
    FreeCredentialsHandle(&conn.cred);
  }
  if (conn.sock != INVALID_SOCKET) {
    closesocket(conn.sock);
  }
  WSACleanup();
  return exit_code;
}
