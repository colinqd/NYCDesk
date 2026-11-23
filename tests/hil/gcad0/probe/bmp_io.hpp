#pragma once

// 探针共用 BMP 读写与整文件 I/O（header-only，只给 tests/hil/gcad0/probe 下的探针用，
// 不进产品库）。
//
// BMP 的解析/编码统一走产品库的 nycdesk/media/bmp.hpp：探针和会话端必须同口径，
// 否则「探针读得进、会话端读不进」会变成假故障。这里只保留宽字符路径转换与
// CreateFileW 的整文件 I/O（MSVC 把 fopen 标成 C4996，/WX 下直接失败）。

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "nycdesk/common/status.hpp"
#include "nycdesk/media/bmp.hpp"

// UTF-8 -> UTF-16（失败返回 false）。
inline bool BmpUtf8ToWide(const char* path, std::wstring* out) {
  if (path == nullptr || out == nullptr) {
    return false;
  }
  const int needed = ::MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
  if (needed <= 1) {
    return false;
  }
  out->assign(static_cast<std::size_t>(needed), L'\0');
  return ::MultiByteToWideChar(CP_UTF8, 0, path, -1, out->data(), needed) > 0;
}

// UTF-16 -> UTF-8（产品库的 bmp.hpp 用窄路径；探针命令行是宽字符）。
inline bool BmpWideToUtf8(const wchar_t* text, std::string* out) {
  if (text == nullptr || out == nullptr) {
    return false;
  }
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) {
    return false;
  }
  out->assign(static_cast<std::size_t>(needed), '\0');
  const int written = ::WideCharToMultiByte(CP_UTF8, 0, text, -1, out->data(), needed, nullptr, nullptr);
  if (written <= 0) {
    return false;
  }
  out->resize(static_cast<std::size_t>(written - 1));  // 去掉结尾 '\0'
  return true;
}

// 写 32bpp BI_RGB BMP。bgra 必须是 width*height*4 字节、每像素 B,G,R,A。
inline bool BmpWriteBgra32(const wchar_t* path, const std::uint8_t* bgra, std::size_t size, int width,
                           int height) {
  if (path == nullptr || bgra == nullptr || width <= 0 || height <= 0) {
    return false;
  }
  const std::size_t needed =
      static_cast<std::size_t>(width) * 4u * static_cast<std::size_t>(height);
  if (size < needed) {
    return false;
  }
  std::string utf8;
  if (!BmpWideToUtf8(path, &utf8)) {
    return false;
  }
  const std::vector<std::uint8_t> buffer(bgra, bgra + needed);
  return nycdesk::IsOk(nycdesk::media::WriteBmpBgra32(utf8, buffer, width, height));
}

// ---------------------------------------------------------------------------
// 整文件读写（CreateFileW：避免 CRT 的 fopen C4996 在 /WX 下直接失败）
// ---------------------------------------------------------------------------
inline bool ProbeReadWholeFile(const std::wstring& path, std::vector<std::uint8_t>* data) {
  HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  LARGE_INTEGER size{};
  bool ok = ::GetFileSizeEx(handle, &size) != FALSE && size.QuadPart > 0 &&
            size.QuadPart <= static_cast<LONGLONG>(256) * 1024 * 1024;
  if (ok) {
    data->resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    ok = ::ReadFile(handle, data->data(), static_cast<DWORD>(data->size()), &read, nullptr) != FALSE &&
         read == static_cast<DWORD>(data->size());
  }
  ::CloseHandle(handle);
  return ok;
}

inline bool ProbeWriteWholeFile(const std::wstring& path, const std::uint8_t* data, std::size_t size) {
  HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  std::size_t written_total = 0;
  bool ok = true;
  while (written_total < size) {
    const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - written_total, 1u << 20));
    DWORD written = 0;
    if (::WriteFile(handle, data + written_total, chunk, &written, nullptr) == FALSE || written == 0) {
      ok = false;
      break;
    }
    written_total += written;
  }
  ::CloseHandle(handle);
  return ok && written_total == size;
}

// ---------------------------------------------------------------------------
// BMP 读取（32bpp 或 24bpp、BI_RGB，top-down / bottom-up 都接受）
// ---------------------------------------------------------------------------
struct BmpImage {
  int width{0};
  int height{0};
  std::vector<std::uint8_t> bgra;  // top-down，width*height*4
};

inline bool BmpReadBgra32(const std::wstring& path, BmpImage* out) {
  if (out == nullptr) {
    return false;
  }
  std::string utf8;
  if (!BmpWideToUtf8(path.c_str(), &utf8)) {
    return false;
  }
  return nycdesk::IsOk(nycdesk::media::ReadBmpBgra32(utf8, &out->bgra, &out->width, &out->height));
}
