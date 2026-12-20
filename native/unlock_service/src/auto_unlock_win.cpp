// 自动解锁凭据的平台实现：DPAPI 机器域 + 原子落盘。
//
// 这一份必须与 ctl（写）和宿主（读）共用：格式、entropy、作用域任何一处不同，
// 表现都是「设置页说已保存、锁屏时解不开」，而两边的日志各自都正常。

// 必须在任何带进 windows.h 的项目头之前：单测目标（WIN32 下也编这份源码）没有
// 平台目标那组 target_compile_definitions，缺 NOMINMAX 时 <windows.h> 的 max 宏
// 会把下面任何 max() 调用替换掉（MSVC C4003/C2589）。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "nycdesk/unlock/auto_unlock_win.hpp"

#include "nycdesk/unlock/control.hpp"
#include "nycdesk/unlock/platform.hpp"

#include <dpapi.h>

#include <cstdio>
#include <filesystem>

namespace nycdesk {
namespace unlock {
namespace {

// 固定 entropy：DPAPI 的密文与 entropy 绑定，别的程序即使拿到同一用户的 DPAPI 材料，
// 不知道这段字节也解不开这份文件。
constexpr char kEntropy[] = "NYCDesk-auto-unlock-v1";
// 文件读取上限：密文上限 + 头部 + 余量。超过就是坏文件，不申请更大内存。
constexpr std::size_t kMaxFileBytes = kMaxAutoUnlockSecretBytes + 4096;

std::wstring WidenPath(const std::string& utf8) { return Widen(utf8); }

Status RawRead(const std::string& path, std::vector<std::uint8_t>* out, std::string* detail) {
  const std::wstring wide = WidenPath(path);
  HANDLE file = ::CreateFileW(wide.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      if (detail != nullptr) *detail = "自动解锁尚未开启（凭据文件不存在）";
      return Status::NotFound;
    }
    if (error == ERROR_ACCESS_DENIED) {
      if (detail != nullptr) *detail = "没有权限读取自动解锁凭据文件";
      return Status::AccessDenied;
    }
    if (detail != nullptr) {
      *detail = "读取自动解锁凭据文件失败（win32=" + std::to_string(error) + "）";
    }
    return Status::IoError;
  }
  LARGE_INTEGER size{};
  if (!::GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
      size.QuadPart > static_cast<LONGLONG>(kMaxFileBytes)) {
    ::CloseHandle(file);
    if (detail != nullptr) *detail = "自动解锁凭据文件尺寸非法";
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
  std::size_t read_total = 0;
  while (read_total < bytes.size()) {
    DWORD got = 0;
    const DWORD want = static_cast<DWORD>(bytes.size() - read_total);
    if (!::ReadFile(file, bytes.data() + read_total, want, &got, nullptr)) {
      ::CloseHandle(file);
      if (detail != nullptr) *detail = "读取自动解锁凭据文件失败";
      return Status::IoError;
    }
    if (got == 0) {
      break;
    }
    read_total += got;
  }
  ::CloseHandle(file);
  if (read_total != bytes.size()) {
    if (detail != nullptr) *detail = "自动解锁凭据文件被截断";
    return Status::IoError;
  }
  *out = std::move(bytes);
  return Status::Ok;
}

bool FillBlob(ByteSpan in, DATA_BLOB* blob) {
  // DWORD 的满量程比 kMaxFileBytes 大得多；显式比较而不是 numeric_limits，是为了
  // 让这一行在 /W4 /WX 下也不依赖 <limits> 的宏安全。
  constexpr std::size_t kMaxDword = 0xFFFFFFFFull;
  if (in.size > kMaxDword) {
    return false;
  }
  blob->cbData = static_cast<DWORD>(in.size);
  blob->pbData = const_cast<BYTE*>(in.data);
  return true;
}

}  // namespace

std::string DefaultAutoUnlockPath() {
  wchar_t buffer[MAX_PATH * 4] = {};
  const DWORD length = ::GetEnvironmentVariableW(L"LOCALAPPDATA", buffer,
                                                 static_cast<DWORD>(std::size(buffer)));
  std::wstring base;
  if (length > 0 && length < std::size(buffer)) {
    base.assign(buffer, length);
  } else {
    const DWORD profile = ::GetEnvironmentVariableW(L"USERPROFILE", buffer,
                                                    static_cast<DWORD>(std::size(buffer)));
    if (profile == 0 || profile >= std::size(buffer)) {
      return std::string();
    }
    base.assign(buffer, profile);
    base += L"\\AppData\\Local";
  }
  base += L"\\NYCDesk\\auto-unlock.dat";
  return Narrow(base);
}

Status LoadAutoUnlockCredential(const std::string& path, AutoUnlockCredential* out,
                                std::string* detail) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  if (path.empty()) {
    if (detail != nullptr) *detail = "找不到用户目录（%LOCALAPPDATA% 未设置）";
    return Status::NotFound;
  }
  std::vector<std::uint8_t> bytes;
  const Status read = RawRead(path, &bytes, detail);
  if (!IsOk(read)) {
    return read;
  }
  AutoUnlockCredential credential;
  const Status decoded = DecodeAutoUnlockFile(MakeSpan(bytes.data(), bytes.size()), &credential);
  if (!IsOk(decoded)) {
    if (detail != nullptr) *detail = "自动解锁凭据文件格式不正确";
    return decoded;
  }
  *out = std::move(credential);
  return Status::Ok;
}

Status SaveAutoUnlockCredential(const std::string& path, const AutoUnlockCredential& credential,
                                std::string* detail) {
  if (path.empty()) {
    if (detail != nullptr) *detail = "找不到用户目录（%LOCALAPPDATA% 未设置）";
    return Status::InvalidArgument;
  }
  std::vector<std::uint8_t> bytes;
  const Status encoded = EncodeAutoUnlockFile(credential, &bytes);
  if (!IsOk(encoded)) {
    if (detail != nullptr) *detail = "自动解锁凭据内容非法";
    return encoded;
  }
  const std::string directory = DirectoryOf(path);
  if (directory.empty()) {
    if (detail != nullptr) *detail = "自动解锁凭据路径没有目录部分";
    return Status::InvalidArgument;
  }
  // 注意：这里**不能**复用安装器的 CreateDirectoryChain —— 它会把最后一级的 DACL 换成
  // 「SYSTEM/Administrators 可写」。凭据文件在用户自己的 %LOCALAPPDATA% 下，套上那份
  // ACL 之后普通（未提权）的宿主/ctl 反而写不进去，用户看到的是「设置保存失败」。
  std::error_code made;
  std::filesystem::create_directories(std::filesystem::path(WidenPath(directory)), made);
  if (made) {
    if (detail != nullptr) {
      *detail = "创建自动解锁目录失败：" + directory + "（" + made.message() + "）";
    }
    return made.category() == std::system_category() && made.value() == ERROR_ACCESS_DENIED
               ? Status::AccessDenied
               : Status::IoError;
  }
  // 同目录临时文件 + 原子替换：写到一半被杀不会留下半个凭据文件。
  const std::string temp =
      path + ".tmp" + std::to_string(static_cast<unsigned long>(::GetCurrentProcessId()));
  const std::wstring wide_temp = WidenPath(temp);
  HANDLE file = ::CreateFileW(wide_temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    if (detail != nullptr) {
      *detail = "写入自动解锁凭据失败（win32=" +
                std::to_string(static_cast<unsigned long>(::GetLastError())) + "）";
    }
    return Status::IoError;
  }
  std::size_t written_total = 0;
  while (written_total < bytes.size()) {
    DWORD written = 0;
    const DWORD want = static_cast<DWORD>(bytes.size() - written_total);
    if (!::WriteFile(file, bytes.data() + written_total, want, &written, nullptr)) {
      ::CloseHandle(file);
      ::DeleteFileW(wide_temp.c_str());
      if (detail != nullptr) *detail = "写入自动解锁凭据失败";
      return Status::IoError;
    }
    written_total += written;
  }
  (void)::FlushFileBuffers(file);
  ::CloseHandle(file);
  const std::wstring wide_path = WidenPath(path);
  if (!::MoveFileExW(wide_temp.c_str(), wide_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD error = ::GetLastError();
    ::DeleteFileW(wide_temp.c_str());
    if (detail != nullptr) {
      *detail = "替换自动解锁凭据失败（win32=" +
                std::to_string(static_cast<unsigned long>(error)) + "）";
    }
    return error == ERROR_ACCESS_DENIED ? Status::AccessDenied : Status::IoError;
  }
  return Status::Ok;
}

Status ProtectAutoUnlockSecret(const std::string& password, std::vector<std::uint8_t>* blob,
                               std::string* detail) {
  if (blob == nullptr || password.empty()) {
    return Status::InvalidArgument;
  }
  // DPAPI 的输入是调用方的缓冲区；这里复制一份并在返回前清零，避免把口令留在
  // 可能被重分配的临时内存里。
  std::vector<std::uint8_t> plain(password.begin(), password.end());
  DATA_BLOB input{};
  if (!FillBlob(MakeSpan(plain.data(), plain.size()), &input)) {
    Zeroize(plain.data(), plain.size());
    return Status::InvalidArgument;
  }
  DATA_BLOB entropy{};
  FillBlob(MakeSpan(reinterpret_cast<const std::uint8_t*>(kEntropy), sizeof(kEntropy) - 1),
           &entropy);
  DATA_BLOB output{};
  const BOOL ok = ::CryptProtectData(&input, L"NYCDesk auto unlock", &entropy, nullptr, nullptr,
                                     CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN,
                                     &output);
  Zeroize(plain.data(), plain.size());
  if (!ok) {
    if (detail != nullptr) {
      *detail = "DPAPI 加密口令失败（win32=" +
                std::to_string(static_cast<unsigned long>(::GetLastError())) + "）";
    }
    return Status::IoError;
  }
  blob->assign(output.pbData, output.pbData + output.cbData);
  ::SecureZeroMemory(output.pbData, output.cbData);
  ::LocalFree(output.pbData);
  return Status::Ok;
}

Status UnprotectAutoUnlockSecret(ByteSpan blob, std::string* password, std::string* detail) {
  if (password == nullptr || IsEmpty(blob)) {
    return Status::InvalidArgument;
  }
  DATA_BLOB input{};
  if (!FillBlob(blob, &input)) {
    return Status::InvalidArgument;
  }
  DATA_BLOB entropy{};
  FillBlob(MakeSpan(reinterpret_cast<const std::uint8_t*>(kEntropy), sizeof(kEntropy) - 1),
           &entropy);
  DATA_BLOB output{};
  const BOOL ok = ::CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr,
                                       CRYPTPROTECT_UI_FORBIDDEN, &output);
  if (!ok) {
    if (detail != nullptr) {
      *detail = "DPAPI 解密口令失败（凭据可能来自另一台机器，或文件已损坏）";
    }
    return Status::IoError;
  }
  password->assign(reinterpret_cast<const char*>(output.pbData), output.cbData);
  ::SecureZeroMemory(output.pbData, output.cbData);
  ::LocalFree(output.pbData);
  return Status::Ok;
}

session::AutoUnlockState QueryStoredAutoUnlockState(bool service_available, std::string* detail) {
  session::AutoUnlockState state;
  const std::string path = DefaultAutoUnlockPath();
  AutoUnlockCredential credential;
  std::string reason;
  const Status loaded = LoadAutoUnlockCredential(path, &credential, &reason);
  if (IsOk(loaded)) {
    state.enabled = credential.enabled;
    // learned 与密文同源由格式层保证；这里再判一次空，避免空口令被当成可用凭据。
    state.learned = credential.learned && !credential.secret.empty();
  } else if (loaded == Status::NotFound) {
    // 从未开启：enabled=false 就是事实，不是错误。
    reason.clear();
  } else if (detail != nullptr) {
    *detail = reason;
  }
  state.available = service_available;
  return state;
}

Status LoadStoredAutoUnlockPassword(std::string* password, std::string* detail) {
  if (password == nullptr) {
    return Status::InvalidArgument;
  }
  const std::string path = DefaultAutoUnlockPath();
  AutoUnlockCredential credential;
  std::string reason;
  const Status loaded = LoadAutoUnlockCredential(path, &credential, &reason);
  if (!IsOk(loaded)) {
    if (detail != nullptr) {
      *detail = reason.empty() ? std::string("自动解锁凭据不可读") : reason;
    }
    return loaded == Status::NotFound ? Status::NotFound : loaded;
  }
  if (!credential.enabled || !credential.learned || credential.secret.empty()) {
    if (detail != nullptr) *detail = "自动解锁未开启或尚未学习口令";
    return Status::NotFound;
  }
  const Status decrypted = UnprotectAutoUnlockSecret(
      MakeSpan(credential.secret.data(), credential.secret.size()), password, detail);
  if (!IsOk(decrypted)) {
    return decrypted;
  }
  return Status::Ok;
}

std::string AutoUnlockStalePathFor(const std::string& credential_path) {
  const std::size_t slash = credential_path.find_last_of("\\/");
  if (slash == std::string::npos) {
    return std::string();
  }
  return credential_path.substr(0, slash + 1) + "auto-unlock.stale";
}

bool AutoUnlockMarkedStale(const std::string& credential_path) {
  const std::string base =
      credential_path.empty() ? DefaultAutoUnlockPath() : credential_path;
  const std::string path = AutoUnlockStalePathFor(base);
  if (path.empty()) {
    return false;
  }
  std::error_code ignored;
  return std::filesystem::exists(std::filesystem::path(Widen(path)), ignored) && !ignored;
}

void MarkAutoUnlockStale(bool stale, const std::string& credential_path) {
  const std::string base =
      credential_path.empty() ? DefaultAutoUnlockPath() : credential_path;
  const std::string path = AutoUnlockStalePathFor(base);
  if (path.empty()) {
    return;
  }
  std::error_code ignored;
  const std::filesystem::path wide(Widen(path));
  if (!stale) {
    std::filesystem::remove(wide, ignored);
    return;
  }
  if (std::filesystem::exists(wide, ignored)) {
    return;
  }
  std::filesystem::create_directories(wide.parent_path(), ignored);
  // 空文件 + OPEN_ALWAYS：存在即事实，不写内容（内容会让「谁写了什么」变成一个假的真值源）。
  HANDLE file = ::CreateFileW(wide.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    ::CloseHandle(file);
  }
}

Status ForgetStoredAutoUnlock(std::string* detail, const std::string& credential_path) {
  const std::string credential =
      credential_path.empty() ? DefaultAutoUnlockPath() : credential_path;
  if (credential.empty()) {
    if (detail != nullptr) *detail = "找不到用户目录，无法删除自动解锁凭据";
    return Status::NotFound;
  }
  if (AutoUnlockStalePathFor(credential).empty()) {
    // 没有目录成分的路径（例如空环境变量拼出来的裸文件名）：`std::filesystem::remove`
    // 会按**当前工作目录**去删。那不是用户的凭据，删掉/删错都不该由一个「清除已学密码」
    // 的按钮做出来 —— 直接失败，让调用方如实显示。
    if (detail != nullptr) *detail = "自动解锁凭据路径缺少目录成分，拒绝按相对路径删除";
    return Status::InvalidArgument;
  }
  std::error_code error;
  const bool removed =
      std::filesystem::remove(std::filesystem::path(Widen(credential)), error);
  if (error) {
    if (detail != nullptr) {
      *detail = "删除自动解锁凭据失败（win32=" + std::to_string(error.value()) + "）";
    }
    return Status::IoError;
  }
  std::error_code ignored;
  std::filesystem::remove(std::filesystem::path(Widen(AutoUnlockStalePathFor(credential))),
                          ignored);
  if (detail != nullptr) {
    *detail = removed ? "已清除已学密码（下次手动解锁成功后重新学习）"
                      : "没有已学密码可清除";
  }
  return Status::Ok;
}

Status LearnAutoUnlockPasswordToStore(const std::string& password, std::string* detail,
                                      bool* learned) {
  // 学到的永远是**刚刚成功解锁的那一次**的口令（调用方只在 Unlocked 之后调本方法）。
  // 这里再判一次闸门：关着/已学过就不写，绝不覆盖用户已经设置好的凭据。
  if (learned != nullptr) {
    *learned = false;
  }
  if (password.empty()) {
    return Status::InvalidArgument;
  }
  const std::string path = DefaultAutoUnlockPath();
  AutoUnlockCredential credential;
  std::string reason;
  const Status loaded = LoadAutoUnlockCredential(path, &credential, &reason);
  if (loaded == Status::NotFound) {
    if (detail != nullptr) *detail = "自动解锁未开启（没有凭据文件）";
    return Status::Ok;
  }
  if (!IsOk(loaded)) {
    if (detail != nullptr) {
      *detail = reason.empty() ? std::string("自动解锁凭据不可读") : reason;
    }
    return loaded;
  }
  if (!AutoUnlockLearningArmed(credential)) {
    if (detail != nullptr) *detail = "自动解锁未开启或已学习";
    return Status::Ok;
  }
  std::vector<std::uint8_t> blob;
  if (!IsOk(ProtectAutoUnlockSecret(password, &blob, detail))) {
    return Status::Internal;
  }
  if (!AutoUnlockMarkLearned(&credential, blob)) {
    return Status::Internal;
  }
  const Status saved = SaveAutoUnlockCredential(path, credential, detail);
  if (IsOk(saved)) {
    // 新凭据已落盘：上一份口令的「连续失败」不再属于任何东西，标记也随之下线。
    // 宿主那一侧的进程内计数由 OnLearned 归零（同一个事实，两边各自生效）。
    MarkAutoUnlockStale(false);
    if (learned != nullptr) {
      *learned = true;
    }
    if (detail != nullptr) {
      *detail = "已学习";
    }
  }
  return saved;
}

}  // namespace unlock
}  // namespace nycdesk
