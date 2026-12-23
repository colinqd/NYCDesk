// MF 错误码映射与 DIB 头约定（win_media 平台层，MSVC ctest 用例，NYCD-351 N-17）。
//
// 为什么这条必须存在：MF 的错误码合流到公共 8 个状态（FromHr），映射错的表现是
// 「编码器不支持」被报成「内部错误」或「忙」—— 上层据此决定重试还是换编码器，
// 判错方向会让用户去重装而不是换档。TopDownBgraInfo 的负高度是「行 0 是屏幕最上面」
// 的全部约定，写漏一处得到的是上下颠倒的画面。
//
// 反向验证：把 FromHr 的 MF_E_NOTACCEPTING 分支删掉（落到 Internal）或把 biHeight 改正，
// 下面断言变红。

#include "dib_bgra.hpp"
#include "mf_common.hpp"

#include <cstdint>
#include <cstdio>

#include "check.hpp"

using nycdesk::Status;
using nycdesk::media::TopDownBgraInfo;
using nycdesk::media::mf_detail::FromHr;
using nycdesk::test_support::Check;

int main() {
  // 成功码（S_OK / 任意非负 HRESULT）→ Ok。
  Check(FromHr(S_OK) == Status::Ok, "S_OK 应映射为 Ok");
  Check(FromHr(1) == Status::Ok, "非负 HRESULT 应映射为 Ok");

  // 参数/句柄类 → InvalidArgument。
  Check(FromHr(E_INVALIDARG) == Status::InvalidArgument, "E_INVALIDARG → InvalidArgument");
  Check(FromHr(E_POINTER) == Status::InvalidArgument, "E_POINTER → InvalidArgument");
  Check(FromHr(E_HANDLE) == Status::InvalidArgument, "E_HANDLE → InvalidArgument");
  Check(FromHr(MF_E_INVALIDSTREAMNUMBER) == Status::InvalidArgument,
        "MF_E_INVALIDSTREAMNUMBER → InvalidArgument");

  // 格式/编解码器不支持 → NotSupported（上层据此换档，不是重试）。
  Check(FromHr(MF_E_INVALIDMEDIATYPE) == Status::NotSupported,
        "MF_E_INVALIDMEDIATYPE → NotSupported");
  Check(FromHr(MF_E_UNSUPPORTED_BYTESTREAM_TYPE) == Status::NotSupported,
        "MF_E_UNSUPPORTED_BYTESTREAM_TYPE → NotSupported");
  Check(FromHr(MF_E_TOPO_CODEC_NOT_FOUND) == Status::NotSupported,
        "MF_E_TOPO_CODEC_NOT_FOUND → NotSupported");
  Check(FromHr(MF_E_NO_MORE_TYPES) == Status::NotSupported, "MF_E_NO_MORE_TYPES → NotSupported");
  Check(FromHr(E_NOTIMPL) == Status::NotSupported, "E_NOTIMPL → NotSupported");
  Check(FromHr(E_NOINTERFACE) == Status::NotSupported, "E_NOINTERFACE → NotSupported");

  // 找不到 → NotFound；队列满 → Busy（等一会再喂，不是失败）。
  Check(FromHr(MF_E_ATTRIBUTENOTFOUND) == Status::NotFound, "MF_E_ATTRIBUTENOTFOUND → NotFound");
  Check(FromHr(MF_E_NOT_FOUND) == Status::NotFound, "MF_E_NOT_FOUND → NotFound");
  Check(FromHr(MF_E_NOTACCEPTING) == Status::Busy, "MF_E_NOTACCEPTING → Busy");

  // 其余失败码 → Internal（含 E_FAIL 与未知码）。
  Check(FromHr(E_FAIL) == Status::Internal, "E_FAIL → Internal");
  Check(FromHr(static_cast<long>(0x8007000EL)) == Status::Internal, "E_OUTOFMEMORY → Internal");

  // DIB 头：32bpp top-down（负高度），否则 GDI 捕获出来是上下颠倒的。
  const BITMAPINFO info = TopDownBgraInfo(1920, 1080);
  Check(info.bmiHeader.biSize == sizeof(BITMAPINFOHEADER), "biSize 应为 BITMAPINFOHEADER");
  Check(info.bmiHeader.biWidth == 1920, "biWidth 应原样");
  Check(info.bmiHeader.biHeight == -1080, "biHeight 必须为负（top-down）");
  Check(info.bmiHeader.biPlanes == 1, "biPlanes 应为 1");
  Check(info.bmiHeader.biBitCount == 32, "biBitCount 应为 32");
  Check(info.bmiHeader.biCompression == BI_RGB, "biCompression 应为 BI_RGB");

  return nycdesk::test_support::Finish("mf_common");
}
