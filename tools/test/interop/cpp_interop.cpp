// 三端协议互通的 C++ 侧（P1-2 互通用例）：把 Go 写出的 `<msgid><json>` 读进来、
// 用生成代码解码、再重新编码写出去。**不做任何业务处理**，只做「解码 + 编码」这一个变换。
//
// 为什么它是个独立小工具而不是单测用例：
//   互通检查需要「Go 写 → C++ 变 → Go 验」三步跨进程，单测进程里跑不了另一门语言的编码器。
//   把这个变换做成可执行文件，脚本就能把它当管道里的一个环节（见 tools/test/interop-codec.sh）。
//
// 失败即退出码非 0：任何一条消息解不开都算失败 —— 「C++ 认不出 Go 的编码」正是要抓的缺陷。
//
// 文件格式（与 Go 侧 cmd/protocol-interop 约定，唯一格式定义在那边注释里）：
//   [0..1] 小端 MsgID   [2..]  UTF-8 JSON 体（不含信封）

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "nycdesk/protocol_codec_gen.hpp"

namespace fs = std::filesystem;
using nycdesk::IsOk;
using nycdesk::Status;

namespace {

bool ReadFile(const fs::path& path, std::vector<unsigned char>* out) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return false;
  }
  out->assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
  return stream.good() || stream.eof();
}

bool WriteFile(const fs::path& path, const std::vector<unsigned char>& bytes) {
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  if (!stream) {
    return false;
  }
  stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return stream.good();
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "用法: cpp_interop <inDir> <outDir>\n");
    return 2;
  }
  const fs::path in_dir(argv[1]);
  const fs::path out_dir(argv[2]);
  std::error_code ec;
  fs::create_directories(out_dir, ec);
  if (ec) {
    std::fprintf(stderr, "FAIL 创建输出目录 %s 失败: %s\n", out_dir.string().c_str(), ec.message().c_str());
    return 2;
  }

  std::vector<fs::path> inputs;
  for (const fs::directory_entry& entry : fs::directory_iterator(in_dir)) {
    if (entry.path().extension() == ".bin") {
      inputs.push_back(entry.path());
    }
  }
  std::sort(inputs.begin(), inputs.end());
  if (inputs.empty()) {
    std::fprintf(stderr, "FAIL %s 里没有 .bin（Go 侧 emit 没跑？）\n", in_dir.string().c_str());
    return 2;
  }

  int processed = 0;
  int failed = 0;
  for (const fs::path& path : inputs) {
    std::vector<unsigned char> raw;
    if (!ReadFile(path, &raw)) {
      std::fprintf(stderr, "FAIL 读 %s 失败\n", path.string().c_str());
      ++failed;
      continue;
    }
    if (raw.size() < 2) {
      std::fprintf(stderr, "FAIL %s 不足 2 字节，读不出 MsgID\n", path.string().c_str());
      ++failed;
      continue;
    }
    const auto id = static_cast<nycdesk::protocol::MsgID>(static_cast<std::uint16_t>(raw[0]) |
                                                         (static_cast<std::uint16_t>(raw[1]) << 8));
    const std::string_view body(reinterpret_cast<const char*>(raw.data()) + 2, raw.size() - 2);

    nycdesk::protocol::Message message{};
    const Status status = nycdesk::protocol::DecodeMessage(id, body, &message);
    if (!IsOk(status)) {
      std::fprintf(stderr, "FAIL %-22s C++ 解不开 Go 的编码（MsgID=%u, %zu 字节）\n",
                   path.filename().string().c_str(), static_cast<unsigned>(id), body.size());
      ++failed;
      continue;
    }
    const std::string encoded = nycdesk::protocol::EncodeMessage(message);
    std::vector<unsigned char> out;
    out.reserve(2 + encoded.size());
    out.push_back(raw[0]);
    out.push_back(raw[1]);
    out.insert(out.end(), encoded.begin(), encoded.end());
    if (!WriteFile(out_dir / path.filename(), out)) {
      std::fprintf(stderr, "FAIL 写 %s 失败\n", (out_dir / path.filename()).string().c_str());
      ++failed;
      continue;
    }
    std::printf("cpp    %-22s id=%-3u %zu -> %zu bytes\n", path.stem().string().c_str(), static_cast<unsigned>(id),
                body.size(), encoded.size());
    ++processed;
  }
  if (failed != 0) {
    std::fprintf(stderr, "FAIL：%d 条消息 C++ 侧失败\n", failed);
    return 1;
  }
  std::printf("PASS：C++ 侧解码并重编码 %d 条消息\n", processed);
  return 0;
}
