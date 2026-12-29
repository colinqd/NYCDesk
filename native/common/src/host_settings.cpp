// 被控端本地设置文件的读写（目前只有自设配对码）。设计与安全边界见头文件。

#include "nycdesk/host_settings.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "nycdesk/common/pair_code.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/secure_file.hpp"
#include "nycdesk/json/json.hpp"

namespace nycdesk {
namespace host {
namespace {

// 设置文件格式版本。
//
// 为什么现在就要一个版本字段：这张文件会被用户手工看过、也可能被未来的设置界面重写。
// 没有版本号时，"读到不认识的键"与"读到未来的格式"无法区分，只能二选一地乐观或悲观。
constexpr std::uint64_t kSettingsVersion = 1;

}  // namespace

bool ValidPresetPairCode(std::string_view code) {
  return !NormalizePairCode(code).empty();
}

HostSettingsResult LoadHostSettings(const std::string& path) {
  HostSettingsResult result;
  if (path.empty()) {
    // 路径由平台层给（`platform::DefaultHostSettingsPath()`）；空串 = 这台机器上拿不到
    // 私有目录。报"读不出来"而不是"没设过"：后者会让宿主安静地走随机码，
    // 而用户会以为自己的自设码还在生效。
    result.status = HostSettingsLoad::kUnreadable;
    result.error = "没有可用的设置文件路径（%LOCALAPPDATA% / XDG_CONFIG_HOME / HOME 都不可用）";
    return result;
  }

  std::string text;
  const Status read = crypto::ReadWholeFile(path, &text);
  if (read == Status::NotFound) {
    return result;  // kMissing：没设过自设码，老行为
  }
  if (!IsOk(read)) {
    result.status = HostSettingsLoad::kUnreadable;
    result.error = std::string("读取设置文件失败（") + StatusName(read) + "）";
    return result;
  }

  json::Value document;
  json::ParseError parse_error;
  if (!IsOk(json::Parse(text, &document, &parse_error)) || !document.IsObject()) {
    result.status = HostSettingsLoad::kUnreadable;
    result.error = "设置文件不是合法 JSON 对象";
    return result;
  }

  if (const json::Value* version = document.Find("version"); version != nullptr) {
    std::uint64_t value = 0;
    if (!version->AsU64(&value) || value != kSettingsVersion) {
      result.status = HostSettingsLoad::kUnreadable;
      result.error = "设置文件版本不认识（本版本只认 " + std::to_string(kSettingsVersion) + "）";
      return result;
    }
  }

  bool has_any_field = false;
  const json::Value* code = document.Find("pair_code");
  if (code != nullptr) {
    std::string_view code_text;
    if (!code->AsString(&code_text)) {
      result.status = HostSettingsLoad::kUnreadable;
      result.error = "设置文件里的 pair_code 不是字符串";
      return result;
    }
    // 读进来就换成规范形式：文件是用户手写的（也可能被别的版本写过），保存一份
    // "ABCD-1234" 与保存一份 "ABCD1234" 必须是同一件事，否则下一次比较要再规范化一次，
    // 而漏掉的某一处就是"设上了、连不上"。
    const PairCodeCheck check = ParsePairCode(code_text);
    if (!check.ok()) {
      result.status = HostSettingsLoad::kUnreadable;
      // 带上具体原因（哪一位/哪个字符）：文件是用户手写的，只说"不是合法码"没法修。
      result.error = "设置文件里的 pair_code 不合法：" + check.error;
      return result;
    }
    result.settings.pair_code.assign(check.normalized);
    has_any_field = true;
  }

  // 自定义隐私画面（schema_rev 38）：两项都是可选字符串，缺省 = 未配置。
  // 类型不符按「文件不可用」报，不静默忽略 —— 用户以为自定义画面生效了，实际还是默认纯黑画面。
  const json::Value* privacy_text = document.Find("privacy_text");
  if (privacy_text != nullptr) {
    std::string_view value_text;
    if (!privacy_text->AsString(&value_text)) {
      result.status = HostSettingsLoad::kUnreadable;
      result.error = "设置文件里的 privacy_text 不是字符串";
      return result;
    }
    result.settings.privacy_text.assign(value_text);
    has_any_field = true;
  }
  const json::Value* privacy_image = document.Find("privacy_image");
  if (privacy_image != nullptr) {
    std::string_view value_text;
    if (!privacy_image->AsString(&value_text)) {
      result.status = HostSettingsLoad::kUnreadable;
      result.error = "设置文件里的 privacy_image 不是字符串";
      return result;
    }
    result.settings.privacy_image.assign(value_text);
    has_any_field = true;
  }

  // 文件在但一个字段都没有：等价于"没设过"。这不是损坏，也不该告警。
  if (!has_any_field) {
    return result;
  }
  result.status = HostSettingsLoad::kLoaded;
  return result;
}

Status SaveHostSettings(const std::string& path, const HostSettings& settings) {
  if (path.empty()) {
    return Status::InvalidArgument;
  }
  // 空码不是"保存了一个空设置"，而是"没有自设码"；那种状态用 ClearHostSettings 表达。
  // 允许写空会让"文件在但没有码"与"用户清掉了码"变成两种难以区分的状态。
  // 但自定义隐私画面（schema_rev 38）可以单独存在：只有三项全空才拒绝。
  //
  // 落盘一律用规范形式：调用方给的是 CLI 原样（可能带连字符/小写），文件里只存一份口径，
  // 下一次 LoadHostSettings 读到的就与上 wire 的值逐字节相同。
  const std::string code = NormalizePairCode(settings.pair_code);
  if (code.empty() && settings.privacy_text.empty() && settings.privacy_image.empty()) {
    return Status::InvalidArgument;
  }

  std::error_code error;
  const std::filesystem::path file(path);
  if (file.has_parent_path()) {
    std::filesystem::create_directories(file.parent_path(), error);
    if (error) {
      return Status::IoError;
    }
  }

  json::Value document = json::Value::MakeObject();
  document.Set("version", json::Value::MakeU64(kSettingsVersion));
  if (!code.empty()) {
    document.Set("pair_code", json::Value::MakeString(code));
  }
  if (!settings.privacy_text.empty()) {
    document.Set("privacy_text", json::Value::MakeString(settings.privacy_text));
  }
  if (!settings.privacy_image.empty()) {
    document.Set("privacy_image", json::Value::MakeString(settings.privacy_image));
  }
  const std::string text = json::Write(document) + "\n";
  return crypto::WriteFileAtomically(path, text);
}

Status ClearHostSettings(const std::string& path) {
  if (path.empty()) {
    return Status::InvalidArgument;
  }
  // 只清自设配对码，不顺手删掉自定义隐私画面（schema_rev 38）：用户重置配对码时
  // 不该把本地配好的遮罩文本/图片一起弄丢。文件里没有隐私画面时才整张删掉。
  const HostSettingsResult loaded = LoadHostSettings(path);
  if (loaded.status == HostSettingsLoad::kLoaded &&
      (!loaded.settings.privacy_text.empty() || !loaded.settings.privacy_image.empty())) {
    HostSettings kept;
    kept.privacy_text = loaded.settings.privacy_text;
    kept.privacy_image = loaded.settings.privacy_image;
    return SaveHostSettings(path, kept);
  }
  std::error_code error;
  std::filesystem::remove(path, error);
  if (error) {
    return Status::IoError;
  }
  return Status::Ok;
}

}  // namespace host
}  // namespace nycdesk
