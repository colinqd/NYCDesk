#include "nycdesk/unlock/lock_share_reader_win.hpp"

#include <windows.h>

#include <cstring>

#include "nycdesk/unlock/lock_share.hpp"

namespace nycdesk {
namespace unlock {
namespace {

// 共享段头在偏移 0（`ComputeLockShareLayout` 的 header_offset 恒为 0），帧区在
// `frames_offset` 之后按 `buffer_index * frame_bytes` 取。
const LockShareHeader* HeaderOf(const void* base) {
  return static_cast<const LockShareHeader*>(base);
}

}  // namespace

LockShareFrameReader::~LockShareFrameReader() { Close(); }

bool LockShareFrameReader::Open(const std::string& token, std::string* detail) {
  Close();
  if (!IsValidLockShareToken(token)) {
    if (detail != nullptr) {
      *detail = "共享令牌非法（空或不是 16 个小写十六进制）";
    }
    return false;
  }
  const std::string name = LockShareObjectName(token, "mem");
  if (name.empty()) {
    if (detail != nullptr) {
      *detail = "共享对象名拼不出来";
    }
    return false;
  }
  const std::wstring wide(name.begin(), name.end());
  HANDLE mapping = ::OpenFileMappingW(FILE_MAP_READ, FALSE, wide.c_str());
  if (mapping == nullptr) {
    if (detail != nullptr) {
      *detail = "OpenFileMapping 失败 err=" + std::to_string(::GetLastError());
    }
    return false;
  }
  void* base = ::MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
  if (base == nullptr) {
    if (detail != nullptr) {
      *detail = "MapViewOfFile 失败 err=" + std::to_string(::GetLastError());
    }
    ::CloseHandle(mapping);
    return false;
  }
  const LockShareHeader* header = HeaderOf(base);
  if (header->magic != kLockShareMagic || header->version != kLockShareVersion) {
    if (detail != nullptr) {
      *detail = "共享段头不匹配（magic/version）";
    }
    ::UnmapViewOfFile(base);
    ::CloseHandle(mapping);
    return false;
  }
  if (header->width == 0 || header->height == 0 || header->stride != header->width * 4 ||
      header->buffer_count == 0 || header->buffer_count > kLockFrameBuffers ||
      header->latest_index >= header->buffer_count) {
    if (detail != nullptr) {
      *detail = "共享段头里的尺寸/缓冲数越界";
    }
    ::UnmapViewOfFile(base);
    ::CloseHandle(mapping);
    return false;
  }
  mapping_ = mapping;
  base_ = base;
  return true;
}

void LockShareFrameReader::Close() {
  if (base_ != nullptr) {
    ::UnmapViewOfFile(base_);
    base_ = nullptr;
  }
  if (mapping_ != nullptr) {
    ::CloseHandle(mapping_);
    mapping_ = nullptr;
  }
}

bool LockShareFrameReader::ReadLatest(std::vector<std::uint32_t>* pixels, std::uint32_t* width,
                                      std::uint32_t* height, std::uint64_t* frame_seq,
                                      std::string* detail) {
  if (base_ == nullptr) {
    if (detail != nullptr) {
      *detail = "共享段未打开";
    }
    return false;
  }
  if (pixels == nullptr || width == nullptr || height == nullptr) {
    if (detail != nullptr) {
      *detail = "输出参数为空";
    }
    return false;
  }
  const LockShareHeader* header = HeaderOf(base_);
  const std::uint64_t seq = header->frame_seq;
  if (seq == 0) {
    if (detail != nullptr) {
      *detail = "共享助手还没写出第一帧";
    }
    return false;
  }
  // 先读序号再读像素，读完再读一次序号：两次不同说明这一帧正在被覆盖，这一拍放弃。
  const std::uint32_t index = header->latest_index;
  const std::uint32_t frame_w = header->width;
  const std::uint32_t frame_h = header->height;
  const std::size_t frame_bytes = static_cast<std::size_t>(header->stride) * frame_h;
  LockShareLayout layout{};
  if (!IsOk(ComputeLockShareLayout(kLockCaptureMaxWidth, kLockCaptureMaxHeight, &layout))) {
    if (detail != nullptr) {
      *detail = "共享段布局算不出来";
    }
    return false;
  }
  if (layout.frames_offset + frame_bytes * header->buffer_count > layout.total_bytes) {
    if (detail != nullptr) {
      *detail = "共享段帧区越界";
    }
    return false;
  }
  const auto* frames = static_cast<const std::uint8_t*>(base_) + layout.frames_offset;
  const std::uint8_t* source = frames + frame_bytes * index;
  pixels->resize(static_cast<std::size_t>(frame_w) * frame_h);
  std::memcpy(pixels->data(), source, static_cast<std::size_t>(frame_w) * frame_h * 4);
  ::MemoryBarrier();
  if (header->frame_seq != seq) {
    if (detail != nullptr) {
      *detail = "读的过程中帧被覆盖（撕裂）";
    }
    return false;
  }
  *width = frame_w;
  *height = frame_h;
  if (frame_seq != nullptr) {
    *frame_seq = seq;
  }
  return true;
}

}  // namespace unlock
}  // namespace nycdesk
