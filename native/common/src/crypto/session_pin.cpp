// 会话 pin 取值规则（manifest 权威、pin_store 下级）。判定主体在头文件的注释里，
// 这里只实现，不重复理由。

#include "nycdesk/crypto/session_pin.hpp"

#include <cstddef>
#include <utility>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/pin_store.hpp"

namespace nycdesk {
namespace crypto {
namespace {

constexpr std::size_t kPinHexLength = 64;

bool IsHexPin(std::string_view text) {
  if (text.size() != kPinHexLength) {
    return false;
  }
  for (const char character : text) {
    const bool digit = character >= '0' && character <= '9';
    const bool lower = character >= 'a' && character <= 'f';
    const bool upper = character >= 'A' && character <= 'F';
    if (!digit && !lower && !upper) {
      return false;
    }
  }
  return true;
}

std::string ToLower(std::string_view text) {
  std::string out(text);
  for (char& character : out) {
    if (character >= 'A' && character <= 'Z') {
      character = static_cast<char>(character - 'A' + 'a');
    }
  }
  return out;
}

}  // namespace

Status ChooseSessionPin(const std::vector<std::string>& manifest_pins, const std::string& store_path,
                        SessionPinDecision* out) {
  if (out == nullptr) {
    return Status::InvalidArgument;
  }
  *out = SessionPinDecision{};

  if (!manifest_pins.empty()) {
    // 权威分支：一条都不用 store 的值来"修正"。manifest 里写错了，就该在握手时
    // 明确失败，而不是被本机残留悄悄覆盖成"能连"。冲突只作证据。
    std::vector<std::string> normalized;
    normalized.reserve(manifest_pins.size());
    for (const std::string& pin : manifest_pins) {
      if (!IsHexPin(pin)) {
        return Status::InvalidArgument;
      }
      normalized.push_back(ToLower(pin));
    }
    if (!store_path.empty()) {
      std::string stored;
      if (IsOk(Read(store_path, &stored))) {
        bool present = false;
        for (const std::string& pin : normalized) {
          present = present || (pin == stored);
        }
        out->store_conflict = !present;
      }
      // 读记录失败（不存在/损坏）在这一分支里不影响判定：权威是 manifest。
    }
    out->pins = std::move(normalized);
    out->source = SessionPinSource::kManifest;
    return Status::Ok;
  }

  if (store_path.empty()) {
    // manifest 没给、也没有记录可读：明确失败。调用方给错误文案时要能说清
    // 「manifests 里没有 session_pins，且本机没有登记过」。
    return Status::NotFound;
  }
  std::string stored;
  const Status status = Read(store_path, &stored);
  if (!IsOk(status)) {
    // 不存在与损坏都上抛：前者是"没登记"，后者是"记录被改坏了"，都不能当成"可以连"。
    return status;
  }
  out->pins = {stored};
  out->source = SessionPinSource::kStore;
  return Status::Ok;
}

Status RecordSessionPin(const std::string& store_path, std::string_view observed_hex, bool* matched,
                        bool* first_use) {
  if (matched == nullptr || first_use == nullptr || store_path.empty()) {
    return Status::InvalidArgument;
  }
  *matched = false;
  *first_use = false;

  std::string existing;
  const Status read_status = Read(store_path, &existing);
  if (IsOk(read_status)) {
    // 已有记录：只比对，绝不覆盖（"后来者改写了先前的身份"正是 TOFU 最怕的事）。
    if (!IsHexPin(observed_hex)) {
      return Status::InvalidArgument;
    }
    *matched = existing == ToLower(observed_hex);
    return Status::Ok;
  }
  if (read_status != Status::NotFound) {
    return read_status;
  }

  // 首次登记走 pin_store 的并发安全路径（跨进程 FileLock + 原子写）。
  // matched 与 created 必须分开：并发下另一个进程抢先写入相同 pin 时 matched=true
  // 但 created=false —— 把 matched 当 first_use 会把「别人写下的首次信任」误报成自己的。
  bool matched_now = false;
  bool created = false;
  const Status status = LoadOrCreate(store_path, observed_hex, &matched_now, &created);
  if (!IsOk(status)) {
    return status;
  }
  *matched = matched_now;
  *first_use = created;
  return Status::Ok;
}

}  // namespace crypto
}  // namespace nycdesk
