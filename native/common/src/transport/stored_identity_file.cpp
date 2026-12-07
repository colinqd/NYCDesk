// 持久身份文件的落盘纪律（见头文件）。实现只有标准库与 secure_file，没有平台分支。

#include "nycdesk/transport/stored_identity_file.hpp"

#include <filesystem>
#include <system_error>

#include "nycdesk/crypto/secure_file.hpp"

namespace nycdesk {
namespace transport {

std::string StoredIdentityPath(const std::string& base_path) {
  return base_path.empty() ? std::string() : base_path + ".pfx";
}

bool StoredIdentityFileExists(const std::string& path) {
  if (path.empty()) {
    return false;
  }
  std::error_code code;
  const bool exists = std::filesystem::exists(path, code);
  return exists && !code;
}

Status WriteStoredIdentityFile(const std::string& path, std::string_view content) {
  if (path.empty() || content.empty()) {
    return Status::InvalidArgument;
  }
  return crypto::WriteFileAtomically(path, content);
}

Status DeleteStoredIdentityFile(const std::string& base_path, std::string* error) {
  const std::string path = StoredIdentityPath(base_path);
  if (path.empty()) {
    if (error != nullptr) {
      *error = "身份路径为空";
    }
    return Status::InvalidArgument;
  }
  std::error_code code;
  (void)std::filesystem::remove(path, code);
  if (code) {
    if (error != nullptr) {
      *error = "删除身份文件失败：" + path + "（" + code.message() + "）";
    }
    return Status::IoError;
  }
  return Status::Ok;
}

}  // namespace transport
}  // namespace nycdesk
