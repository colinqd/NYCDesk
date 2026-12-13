// 最小 JSON 实现（RFC 8259 子集）：只为本工程的协议报文服务，不追求通用性。
//
// 为什么自己写而不是引第三方（评审结论 D3/D4）：
//   * 离线环境不允许联网取依赖，vendored 一个 JSON 库会多一份 3000 行的维护面；
//   * 协议只需要 object / array / string / number / boolean / null 六种类型，
//     且**不需要**字段名映射、反射、流式解析；
//   * 最关键的一条：C++ 侧只允许**一份**协议实现，编解码必须由 codegen 生成，
//     于是「解析器」只要有稳定的 `Value` 树就够，越薄越好。
//
// 刻意做的收紧（安全 > 宽松）：
//   * 拒绝重复键（`{"a":1,"a":2}`）—— 否则「取第一个还是最后一个」取决于实现，
//     同一份报文在 C++/Go/Dart 上会有三种语义，这是协议层最典型的走私面；
//   * 拒绝非 UTF-8 字节序列（含超长编码 / 代理区 / >U+10FFFF），不做「修复」；
//   * 深度上限 32、对象键数上限 256、数组元素上限 4096、单字符串上限 64 KiB、
//     报文总长上限 1 MiB（与 Go 侧 `wire.DefaultMaxMessageBytes` 同值）；
//   * 数字以**原始字面量文本**保存，取值时才转换：
//       - `u64` 字段（如 `nonce`）必须逐位精确，走 double 会在 2^53 以上丢位，
//         而 `nonce` 的契约是「必须逐字节回显」；
//       - 写回时原样输出文本，所以 `1e3` 不会被悄悄改写成 `1000`；
//   * 取值接口类型不符一律返回 false，**绝不静默取 0**（未知枚举值同样拒绝，
//     见生成物 `Decode*`）。
//
// 不属于本模块的职责：字段名映射、required 校验、枚举解析、base64。
// base64 只作为工具函数放在这里（bytes 字段的 wire 形态），字段级语义在生成物里。

#ifndef NYCDESK_JSON_JSON_HPP_
#define NYCDESK_JSON_JSON_HPP_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "nycdesk/common/bytes.hpp"
#include "nycdesk/common/status.hpp"

namespace nycdesk::json {

// ---- 硬限制（与协议门禁、Go 侧常量对齐；改这里必须同步改 Go 侧并写进报告）----

// 嵌套深度上限（容器层数，顶层 object 算第 1 层）。
inline constexpr std::size_t kMaxDepth = 32;
// 单个对象的键数上限。
inline constexpr std::size_t kMaxObjectKeys = 256;
// 单个数组的元素数上限。
inline constexpr std::size_t kMaxArrayElements = 4096;
// 单个字符串解码后的字节上限。
//
// 为什么从 64 KiB 提到 128 KiB（schema_rev 21，文件互传）：bytes 字段在 JSON 上是 base64，
// 而文件块的上限是 64 KiB 原始字节 —— base64 后是 87384 个字符。按 64 KiB 卡会**静默拒收
// 一整块数据**（表现为传输在 48 KiB 处断掉，而错误只出现在解析层，离原因很远）。
// 128 KiB 覆盖最大合法 bytes 字段（64 KiB）并留 50% 余量，同时仍远小于 kMaxInputBytes(1 MiB)，
// 单字段的内存上界没有被打开。Go 侧 encoding/json 无此字符串上限，三端不会因此分裂。
inline constexpr std::size_t kMaxStringBytes = 128 * 1024;
// 报文总字节上限：与 Go `wire.DefaultMaxMessageBytes`（1 MiB）一致，
// 这样「C++ 能解但 Go 拒收」的分裂不会出现。
inline constexpr std::size_t kMaxInputBytes = 1024 * 1024;

enum class Type : std::uint8_t {
  Null = 0,
  Bool = 1,
  Number = 2,
  String = 3,
  Array = 4,
  Object = 5,
};

// 解析失败的定位信息（只用于日志/断言消息，不参与逻辑判断）。
// `reason` 指向静态字符串字面量，生命周期不受本结构限制。
struct ParseError {
  std::size_t offset{0};        // 出错字节偏移（0 基）
  std::size_t line{1};          // 行号（1 基，按 LF 计）
  std::size_t column{1};        // 列号（1 基，按字节计）
  std::string_view reason{};    // 静态说明，如 "expected ':'"
};

// 一个 JSON 值。轻量树：不做字符串拼接，也不做引用计数（报文量级 ≤ 1 MiB，
// 一次解析一次释放，省掉 shared_ptr 的原子开销）。
class Value {
 public:
  Value() noexcept = default;  // Null

  // ---- 构造 ----
  static Value MakeNull() { return Value(); }
  static Value MakeBool(bool value);
  // 数字一律以十进制字面量文本保存；调用方负责给出合法字面量。
  static Value MakeNumber(std::string_view lexeme);
  static Value MakeU64(std::uint64_t value);
  static Value MakeI64(std::int64_t value);
  // 浮点仅用于日志/调试（协议 v1 的 JSON 消息没有 f32 字段）；
  // 内部用 snprintf("%.17g")，依赖 C locale（本工程不调用 setlocale）。
  static Value MakeDouble(double value);
  static Value MakeString(std::string_view value);
  static Value MakeArray();
  static Value MakeObject();

  // ---- 查询 ----
  Type type() const noexcept { return type_; }
  bool IsNull() const noexcept { return type_ == Type::Null; }
  bool IsBool() const noexcept { return type_ == Type::Bool; }
  bool IsNumber() const noexcept { return type_ == Type::Number; }
  bool IsString() const noexcept { return type_ == Type::String; }
  bool IsArray() const noexcept { return type_ == Type::Array; }
  bool IsObject() const noexcept { return type_ == Type::Object; }

  // ---- 取值（类型/范围不符 → false，且不改动 *out）----
  bool AsBool(bool* out) const noexcept;
  // 整数取值：拒绝小数/指数形态（`1.0` 不是整数），拒绝负数归入 u64，拒绝溢出。
  bool AsU64(std::uint64_t* out) const noexcept;
  bool AsI64(std::int64_t* out) const noexcept;
  bool AsU8(std::uint8_t* out) const noexcept;
  bool AsU16(std::uint16_t* out) const noexcept;
  bool AsU32(std::uint32_t* out) const noexcept;
  bool AsI16(std::int16_t* out) const noexcept;
  bool AsI32(std::int32_t* out) const noexcept;
  bool AsDouble(double* out) const noexcept;
  // 返回的 view 指向本对象内部缓冲，生命周期同本对象（借用，不拷贝）。
  bool AsString(std::string_view* out) const noexcept;

  // ---- 仅供序列化器使用的原始访问（类型不符返回空 / false）----
  // 之所以单独开三个口子，是为了让 Write 不必对每种类型都做一次"取值-失败"判断：
  // 序列化的语义是"按原样输出"，不是"按语义转换"。
  bool BoolValue() const noexcept { return type_ == Type::Bool && bool_; }
  std::string_view NumberText() const noexcept {
    return type_ == Type::Number ? std::string_view(text_) : std::string_view();
  }

  // 覆盖并清空字符串内容（只对 String 生效；其它类型无操作）。
  //
  // 只为「用完即抹」的字段存在：口令是 std::string，析构只会把缓冲还给分配器，
  // 内容还留在那块内存里。调用方在报文走完之后显式抹掉它，不能指望析构。
  void WipeString() noexcept;

  // ---- 容器访问 ----
  std::size_t size() const noexcept;
  // 对象取键；非 object 或键不存在 → nullptr。
  const Value* Find(std::string_view key) const noexcept;
  // 数组下标；越界 / 非 array → false。
  bool TryAt(std::size_t index, const Value** out) const noexcept;
  // 对象按下标取 (key, value)；越界 / 非 object → false。
  bool TryEntry(std::size_t index, std::string_view* key, const Value** out) const noexcept;

  // ---- 构造（仅对 object / array 生效，类型不符则忽略）----
  // 同名键**替换**已有序位不变：生成器不会产生重复键，这里只保证幂等好用。
  void Set(std::string_view key, Value value);
  void Push(Value value);

 private:
  Type type_{Type::Null};
  bool bool_{false};
  std::string text_;  // Number 的字面量 / String 的内容
  std::vector<Value> array_;
  std::vector<std::pair<std::string, Value>> object_;
};

// 解析完整报文。成功返回 Status::Ok 并写 *out；失败返回 Status::InvalidArgument，
// 若 error 非空则填定位信息。允许前后有空白，**不允许多余尾随内容**。
Status Parse(std::string_view text, Value* out, ParseError* error = nullptr);

// 序列化。字符串按 UTF-8 原样输出（只转义必然要转义的字节），
// 键顺序 = 插入顺序（由生成器固定，保证同一输入的输出字节稳定）。
std::string Write(const Value& value);

// RFC 4648 标准字母表 + '=' 填充（Go encoding/json 对 []byte 的默认形态）。
std::string Base64Encode(ByteSpan bytes);
// 严格解码：长度必须是 4 的倍数、只接受标准字母表、填充位置合法、拒绝非零尾位；
// 失败返回 false 且不改动 *out。
bool Base64Decode(std::string_view text, std::vector<std::uint8_t>* out);

// 校验 UTF-8 合法性（拒绝超长编码、代理区、>U+10FFFF）。
bool IsValidUtf8(std::string_view text) noexcept;

}  // namespace nycdesk::json

#endif  // NYCDESK_JSON_JSON_HPP_
