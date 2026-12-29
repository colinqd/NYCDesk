#!/usr/bin/env python3
"""NYCDesk 协议模型：加载三份 TOML 事实源、校验、排序，并提供三语言命名映射。

设计约束（对应 DOC/plan/P0-implementation-tasks.md §1 A3）：
  * 纯 stdlib（Python 3.13 `tomllib`），无第三方依赖、无网络访问；
  * `load()` 遇到结构错误抛 SchemaError（含文件 + 键路径），便于定位到 TOML 具体行语义；
  * `validate()` **不 fail-fast**，一次返回全部问题；
  * 所有排序显式固定（消息按 id、字段按名、枚举保留声明顺序），保证生成物字节级稳定。

命名规则（三语言统一，避免各端各写一套）：
  * 消息类型名：session.<name> -> PascalCase(name)；signaling.<name> -> "Signaling" + PascalCase(name)
    （两个命名空间共享同一 MsgID 空间，必须靠前缀区分 `error`）；
  * 消息常量名：Go "Msg" + 类型名（MsgHello / MsgSignalingError），C++ 取类型名（MsgID::Hello / MsgID::SignalingError）；
  * Dart 类名若与 dart:core 冲突（如 Error）则加 "Protocol" 前缀（doc 已点名的风险项）。
"""

from __future__ import annotations

import re
import tomllib
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterable

PROTOCOL_REL = Path("protocol/schema/protocol.toml")
ERRORS_REL = Path("protocol/schema/errors.toml")
PROFILES_REL = Path("protocol/profiles.toml")

SCALAR_TYPES = frozenset({"u8", "u16", "u32", "u64", "i16", "i32", "f32", "bool", "string", "bytes"})
FIXED_WIDTH_TYPES = frozenset({"u8", "u16", "u32", "u64", "i16", "i32", "f32"})
BYTE_WIDTH = {"u8": 1, "u16": 2, "u32": 4, "u64": 8, "i16": 2, "i32": 4, "f32": 4}

# 会话消息 id 1..67：原 11 条 + session.text(12) 文本注入通道 + session.input_stats(13) 注入统计。
# 增量的理由：
#   * text：扫描码只能表达物理键，无法产生中文等非 ASCII 字符；输入法必须走
#     KEYEVENTF_UNICODE，故需要一个承载「已上屏文本」的独立消息；
#   * input_stats：host 的注入统计此前只能从 stdout 日志看到，用户遇到 UIPI 拦截
#     （SendInput 被系统静默丢弃）时 UI 上毫无线索。推给主控端才能给出「被拦了」
#     这种可诊断的提示，而不是让用户以为「点了没反应」。
#   * input_ack（schema_rev 7）：主控端要显示输入延迟就必须有往返载体。input_stats 是
#     节流快照（1s/20 条），只能给 1s 粒度；ack 是事件，每 N 条回一次，够 20ms 量级。
#     回显的是**主控端自己的 seq**，延迟由主控端用自己的发送时刻做差，避开两端时钟不同源。
#   * 会话控制族（schema_rev 12）：lock_screen(15) / lock_screen_ack(16) /
#     privacy_screen(17) / privacy_screen_ack(18)。为什么是四条而不是两条：请求与结果
#     各自的字段集完全不同（请求只有 action+seq(+enabled)，结果要带 ok/失败码/降级位），
#     合成一条会让「这条是请求还是结果」变成靠字段猜，正是 protocol_dispatch.hpp 文件头
#     记录过的那类判别漂移。为什么会话消息总数必须跟着改：validate() 用这里的计数拦
#     「加了消息却忘了同步计数」，它本身就是这次改动的检查点。
#   * 远程解锁（schema_rev 14）：unlock(20) / unlock_ack(21)。请求带口令、结果带
#     ok+错误码；与 lock/privacy 同族但语义相反（那两条是「本机动作」，这条要执行端）。
#     口令是整条协议里唯一的秘密字段，字段注释里写死了三条约束（不落盘/不进日志/用完清零）。
#   * 拥塞自适应（schema_rev 18）：video_feedback(25)。为什么是**新消息**而不是给 stats
#     加字段：stats 是状态快照（被控端→主控端「我现在怎样」），它是测量（主控端→被控端
#     「我实际收到多少」）。方向、频率、语义都不同，塞进一条会让「谁在说」不可判。
#   * 文件互传（schema_rev 21）：file_offer(26) / file_accept(27) / file_reject(28) /
#     file_chunk(29) / file_done(30) / file_cancel(31)。为什么是六条而不是一条通用
#     "file" 消息：六个动作的必填字段完全不同（offer 要 size+sha、chunk 要 offset+data+crc、
#     accept 要窗口），合成一条会让「这条到底是请求还是数据」靠字段是否存在来猜 —— 正是
#     protocol_dispatch.hpp 文件头记录过的那种判别漂移。
#   * 摄像头（schema_rev 22，NYCD-75）：camera_list(32) / camera_start(33) /
#     camera_stop(34) / camera_state(35)。
#   * 麦克风（schema_rev 24，NYCD-154）：audio_list(38) / audio_start(39) /
#     audio_stop(40) / audio_state(41)。与摄像头族同构但同意开关独立（--allow-audio）。
#   * 可视区（schema_rev 22）：viewport(36) / viewport_ack(37)。为什么是两条而不是
#     给 config 加字段：config 表达「整帧最多输出多宽」，对「裁哪一块」没有位置可填；
#     而 ack 必须回报**被控端实际采用的**矩形（它可能因为带宽或几何拒绝了这次裁剪），
#     主控端据此才能决定「零缩放直出」还是「照旧缩放显示」。
#   * 光标通道（schema_rev 26，NYCD-201）：cursor(42) / cursor_shape(43) /
#     cursor_shape_request(44)。
#   * 光标运行期回退（schema_rev 27，COL-228）：cursor_fallback(45)。
#   * 被控端外放静音（schema_rev 29，COL-255）：host_audio(46) / host_audio_state(47)。
#     为什么是两条而不是一条 action=mute/unmute/state：本协议对「有应答的请求」一律要求
#     自己的回包（QA F1），而 state 的判别键 muted 与请求的 action 在线上各自唯一。
#   * 文件管理器（schema_rev 30，NYCD-234）：file_list(48) / file_get(49)。两条都不带
#     transfer_id：字节仍然只走 rev 21 的 six，48/49 只回答"有什么"与"我要哪一个"。
#   * 文件管理器的写操作（schema_rev 31，NYCD-264）：file_mkdir(50) / file_delete(51) /
#     file_move(52) / file_rename(53) / file_stat(54) / file_copy_start(55) /
#     file_copy_progress(56) / file_copy_done(57)。命名空间操作在宿主执行，不下载再上传。
#   * 锁屏画面共享的状态（schema_rev 32）：lock_share_state(58)。只有一条、没有请求：
#     起共享是**被控端的锁屏事件**触发的，主控端从没发过请求，也就不存在配对的 ack。
#     它补的是「共享起不来时主控端只能看见黑屏」：四种原因对应四种完全不同的下一步。
#   * 独立文件通道（schema_rev 33，NYCD-328）：file_channel(59) / file_channel_hello(60) /
#     file_channel_ready(61) / file_resume(62) / file_task_status(63) / file_task_control(64)。
#     文件字节离开会话通道走独立连接；令牌一次性、续传按任务 ID。
#   * 剪贴板延迟渲染（schema_rev 34，NYCD-328 阶段二）：clipboard(65) / clipboard_get(66) /
#     clipboard_data(67)。只推格式，内容在真正粘贴时才拉。
#   * schema_rev 35（NYCD-355 S-01/S-08）：required / allow_empty 分层 + file_move.mode 收口，
#     不新增消息。
# 合并顺序（2026-12-01）：摄像头先合入占 32..35，本族的 32/33 随之平移到 36/37 ——
# 会话 id 必须从 1 连续（validate 硬约束），所以"谁先合谁占号"是唯一可行的规则。
# schema_rev 36（NYCD-433 任务 B）起 68 条：画面开关 video_enable(68)。
# schema_rev 37（NYCD-446）：不新增消息，只给 camera_state 加可选 occluded；条数不变。
# schema_rev 38（NYCD-463）：不新增消息，只给 privacy_screen 加可选 block_input / monitors、
# 给 privacy_screen_ack 加可选 input_blocked；条数不变。
SESSION_COUNT = 68
# 信令消息 id 101..114：8 条请求/推送（register/lookup/connect/candidate/relay/ping/error
# + punch_offer）+ 5 条应答（register_reply/lookup_reply/connect_reply/candidate_reply/
# ping_reply）+ 1 条回执（punch_reply）。
# 数量只在这里声明一次：validate() 用它拦截「漏加 / 多加了消息但没改计数」的漂移。
# schema_rev 23 起 14 条：UDP 打洞撮合（NYCD-147）追加 punch_offer(113) / punch_reply(114)。
# 公网映射走标准 STUN（RFC 5389），不占本协议的 id。
# schema_rev 28（COL-248）起 15 条：服务器主动推送的 peer_state(115)。
# 为什么它必须进信令而不是让两端各自计时：「对端到了没有」是服务器本来就看得见的事实，
# 两端各猜一个秒数才会出现「宿主等 7 秒、主控端 8 秒才到」这种把能成的路径判死的失败。
SIGNALING_COUNT = 15
MESSAGE_COUNT = SESSION_COUNT + SIGNALING_COUNT
# schema_rev 16 起 26 条：中继授权在客户端侧的三种失败（RELAY_GRANT_EXPIRED 24 /
# RELAY_UNAVAILABLE 25 / RELAY_REJECTED 26）。它们不是信令服务端发出的错误，而是
# **客户端**在中继前导阶段自己判定的结果 —— 但错误码表是三端共用的唯一事实源，
# 客户端要报一个码就必须在这里登记，否则 App 只能自己编字符串。
# schema_rev 17 起 27 条：PAIR_CODE_TAKEN（register 的拒绝原因，被控端据此换码而不是静默降级）。
# schema_rev 18 起 28 条：PAIR_CODE_REQUIRED（服务端不再替被控端生成随机码时，无码注册的拒绝原因）。
# schema_rev 29 起 36 条：HOST_AUDIO_UNSUPPORTED / HOST_AUDIO_FAILED（被控端外放静音的
# 两种失败；一个重试无用、一个可重试，混用会把"不支持"的设备拖进重试循环）。
# schema_rev 30 起 41 条：FILE_DENIED / FILE_NOT_FOUND / FILE_ACCESS_DENIED /
# FILE_IS_DIRECTORY / FILE_BUSY / FILE_NOT_DIRECTORY（文件管理器的六种失败；只有 FILE_BUSY
# 可重试 —— 把"越界/无权限"混进可重试分支，就会让一次越界尝试被退避重连洗成"请重试"）。
# schema_rev 31 起 46 条：FILE_EXISTS / FILE_RECURSIVE_REQUIRED / FILE_DISK_FULL /
# FILE_IO_ERROR（写操作的四种失败；递归确认与磁盘满都不是链路故障，重试无用）。
# schema_rev 33 起 50 条：FILE_CHANNEL_TOKEN_INVALID / FILE_CHANNEL_TOKEN_EXPIRED /
# FILE_CHANNEL_BUSY / FILE_CHANNEL_VERSION_UNSUPPORTED（独立文件通道的四种失败）。
# schema_rev 34 起 53 条：CLIPBOARD_UNAVAILABLE / CLIPBOARD_STALE / CLIPBOARD_TOO_LARGE
# （剪贴板延迟渲染的三种失败）。
ERROR_COUNT = 53
NEW_ERROR_NAMES = (
    "VERSION_UNSUPPORTED",
    "PAIR_CODE_INVALID",
    "PAIR_CODE_EXPIRED",
    "RATE_LIMITED",
    "ROLE_CONFLICT",
    "GRANT_DENIED",
    "CAPABILITY_UNSUPPORTED",
    "LEASE_EXPIRED",
    "IDENTITY_CHANGED",
    "RELAY_GRANT_EXPIRED",
    "RELAY_UNAVAILABLE",
    "RELAY_REJECTED",
    "PAIR_CODE_TAKEN",
    "PAIR_CODE_REQUIRED",
)

GENERATED_HEADER = "Code generated by protocol/codegen; DO NOT EDIT."

# profile 参数表的 11 个字段及固定类型（顺序即生成物字段顺序；TOML 少写/多写都会判错）。
PROFILE_FIELD_SPECS: tuple[tuple[str, str], ...] = (
    ("max_width", "u16"),
    ("max_height", "u16"),
    ("fps", "u16"),
    ("bitrate_kbps", "u32"),
    ("codec_pref", "list<string>"),
    ("chroma", "enum:Chroma"),
    ("input_mode", "enum:InputMode"),
    ("capture_default", "string"),
    ("use_udp", "bool"),
    ("keyframe_interval", "u16"),
    ("req_keyframe_on_gap", "bool"),
)
PROFILE_NAMES = ("office", "cad")

_IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_ACRONYMS = {
    "id": "ID",
    "ids": "IDs",
    "url": "URL",
    "uri": "URI",
    "dpi": "DPI",
    "udp": "UDP",
    "tcp": "TCP",
    "fps": "FPS",
    "rtt": "RTT",
    "tls": "TLS",
    "pake": "PAKE",
    "json": "JSON",
    "ipc": "IPC",
    "ssim": "SSIM",
}

# Dart 生成类名黑名单：与 dart:core（及常用隐式导入）冲突的名字必须加前缀。
_DART_RESERVED = frozenset(
    {
        "Error",
        "Exception",
        "String",
        "Object",
        "Function",
        "List",
        "Map",
        "Set",
        "Future",
        "Stream",
        "Duration",
        "DateTime",
        "Iterable",
        "Iterator",
        "Record",
        "Symbol",
        "Type",
        "Enum",
        "Null",
        "Never",
        "Uri",
        "BigInt",
        "ByteData",
    }
)


class SchemaError(Exception):
    """schema 结构错误，携带文件与键路径。"""

    def __init__(self, path: Path | str, key: str, message: str) -> None:
        self.path = str(path)
        self.key = key
        self.message = message
        super().__init__(f"{self.path}:{key}: {message}")


@dataclass(frozen=True)


class Field:
    """消息 / 结构体字段。`offset` 仅媒体包头有值。

    `required` 表示键必须存在；`allow_empty` 只允许用在 required 的 list 字段上，
    表示空表也是合法值（`required_fields()` 不要求它非空）。
    """

    name: str
    type: str
    offset: int | None
    required: bool
    doc: str = ""
    allow_empty: bool = False
    # secret = true：秘密字段（当前只有 session.unlock.password）。只允许标注消息里的
    # string 字段；C++ 生成器据此在编解码返回前从 json::Value 擦掉副本（见 emit_cpp）。
    secret: bool = False


@dataclass(frozen=True)


class Struct:
    """`[struct.<Name>]` 定义的公共结构体（Candidate / DeviceInfo）。"""

    name: str
    fields: tuple[Field, ...]
    doc: str = ""


@dataclass(frozen=True)


class Message:
    """一条协议消息。`ns` 为 session / signaling，`media` 包头也用本结构承载。"""

    ns: str
    name: str
    id: int
    direction: str
    encoding: str
    fields: tuple[Field, ...]
    doc: str = ""

    @property
    def type_name(self) -> str:
        """三语言共用的类型名（signaling 加前缀避免与 session 撞名）。"""
        base = camel(self.name)
        return f"Signaling{base}" if self.ns == "signaling" else base

    @property
    def const_name(self) -> str:
        """Go 常量名：MsgHello / MsgSignalingError。"""
        return f"Msg{self.type_name}"

    @property
    def dart_type_name(self) -> str:
        """Dart 类名：避开 dart:core 保留名（Error -> ProtocolError）。"""
        name = self.type_name
        return f"Protocol{name}" if name in _DART_RESERVED else name


@dataclass(frozen=True)


class ErrorDef:
    """错误码定义。`added=True` 表示相对开发文档错误码表是新增项。"""

    name: str
    id: int
    retryable: bool
    added: bool
    doc: str = ""


@dataclass(frozen=True)


class ProfileDef:
    """一套 profile 参数（office / cad），values 已按 PROFILE_FIELD_SPECS 顺序排列。"""

    name: str
    values: tuple[tuple[str, Any], ...]


@dataclass(frozen=True)


class Schema:
    """协议全量模型。三语言生成器只读本对象。"""

    meta: dict[str, Any]
    constants: dict[str, Any]
    messages: tuple[Message, ...]
    enums: dict[str, tuple[str, ...]]
    media: Message
    errors: tuple[ErrorDef, ...]
    profiles: dict[str, ProfileDef]
    structs: dict[str, Struct]
    # 相对冻结签名的**唯一**附加字段：媒体包头 `[media.header].size` 的声明值。
    # 原因：`Message` 是消息通用载体（无 size 语义），而包头大小需要参与校验与三语言常量生成。
    media_size: int = 0

    def by_ns(self, ns: str) -> tuple[Message, ...]:
        """按命名空间取消息（已按 id 升序）。"""
        return tuple(m for m in self.messages if m.ns == ns)


# ---------------------------------------------------------------------------
# 命名工具（三语言生成器共用，禁止各自另搞一套）
# ---------------------------------------------------------------------------


def camel(text: str) -> str:
    """snake_case / kebab-case -> PascalCase，常见缩写大写（frame_id -> FrameID）。"""
    parts = [p for p in re.split(r"[^0-9A-Za-z]+", text) if p]
    if not parts:
        return ""
    out: list[str] = []
    for part in parts:
        lower = part.lower()
        if lower in _ACRONYMS:
            out.append(_ACRONYMS[lower])
        elif part.isupper() and len(part) > 1:
            # AUTH_FAILED -> AuthFailed（全大写下划线名不能拍平成 AUTHFAILED）
            out.append(part[:1].upper() + part[1:].lower())
        else:
            out.append(part[:1].upper() + part[1:])
    return "".join(out)


# ---------------------------------------------------------------------------
# 三语言类型映射（唯一实现：四个 emit_*.py 都从这里取，禁止各写一份）
# ---------------------------------------------------------------------------

GO_SCALARS = {
    "u8": "uint8",
    "u16": "uint16",
    "u32": "uint32",
    "u64": "uint64",
    "i16": "int16",
    "i32": "int32",
    "f32": "float32",
    "bool": "bool",
    "string": "string",
    "bytes": "[]byte",
}

CPP_SCALARS = {
    "u8": "std::uint8_t",
    "u16": "std::uint16_t",
    "u32": "std::uint32_t",
    "u64": "std::uint64_t",
    "i16": "std::int16_t",
    "i32": "std::int32_t",
    "f32": "float",
    "bool": "bool",
    "string": "std::string",
    "bytes": "std::vector<std::uint8_t>",
}

DART_SCALARS = {
    "u8": "int",
    "u16": "int",
    "u32": "int",
    "u64": "int",
    "i16": "int",
    "i32": "int",
    "f32": "double",
    "bool": "bool",
    "string": "String",
    # bytes 用 List<int>：只有 const 默认值才能在 const 构造里用（Uint8List(0) 不是常量）
    "bytes": "List<int>",
}

_LIST_WRAPPERS = {
    "go": ("[]", ""),
    "cpp": ("std::vector<", ">"),
    "dart": ("List<", ">"),
}


def _map_type(type_text: str, table: dict[str, str], language: str) -> str:
    """按语言映射类型；list<T> 递归。"""
    kind, arg = parse_type(type_text)
    if kind == "scalar":
        return table[arg]
    if kind in ("enum", "struct"):
        return arg
    if kind == "list":
        prefix, suffix = _LIST_WRAPPERS[language]
        return f"{prefix}{_map_type(arg, table, language)}{suffix}"
    raise SchemaError("<type>", type_text, f"{language} 不支持的类型种类 {kind}")


def go_type(type_text: str) -> str:
    """schema 类型 -> Go 类型。"""
    return _map_type(type_text, GO_SCALARS, "go")


def cpp_type(type_text: str) -> str:
    """schema 类型 -> C++ 类型。"""
    return _map_type(type_text, CPP_SCALARS, "cpp")


def dart_type(type_text: str) -> str:
    """schema 类型 -> Dart 类型。"""
    return _map_type(type_text, DART_SCALARS, "dart")


def banner_lines(schema: "Schema", source: str) -> list[str]:
    """生成物文件头的三行固定注释（各语言同构，故只写一份）。"""
    meta = schema.meta
    return [
        f"// {GENERATED_HEADER}",
        f"// source: {source} schema_rev={meta.get('schema_rev', '?')} generator_version={meta.get('generator_version', '?')}",
        "// regenerate: python protocol/codegen/gen.py",
        "",
    ]


def message_span(schema: "Schema", ns: str) -> str:
    """某命名空间的 id 区间文本（"1..10" / "101..112"）。

    生成物注释里的「101..107」这类数字必须由 schema 推出：写死过一次，
    加完 reply 消息就变成了假注释（QA F1 的连带发现）。
    """
    ids = sorted(message.id for message in schema.messages if message.ns == ns)
    if not ids:
        return "空"
    return f"{ids[0]}..{ids[-1]}"


def message_count_text(schema: "Schema") -> str:
    """生成物注释里的消息数量说明（唯一来源，如 "11 会话 + 12 信令"）。"""
    return f"{len(schema.by_ns('session'))} 会话 + {len(schema.by_ns('signaling'))} 信令"


def required_fields(message: "Message") -> list[tuple["Field", str, str]]:
    """返回必须校验**非空**的字段清单 (field, kind, arg)——三语言共用同一判据。

    判据：required=true、allow_empty=false 且类型是 string / bytes / list / enum / struct
    （标量 0/false 是合法值）。required 但 allow_empty=true 的 list 只要求键存在
    （C++ 解码器负责），不要求非空；空表样例由 wire 夹具的 empty_valid 覆盖。
    struct 的「非空」由结构体自己的 Validate() 判定（其必填字段缺失/为空即失败），
    这样 Go/Dart 的值类型结构体也能在 Validate() 里拒绝缺键（S-13）。
    """
    planned: list[tuple[Field, str, str]] = []
    for field in message.fields:
        if not field.required or field.allow_empty:
            continue
        kind, arg = parse_type(field.type)
        if kind in ("enum", "struct") or (kind == "scalar" and arg in ("string", "bytes")) or kind == "list":
            planned.append((field, kind, arg))
    return planned


def omits_when_empty(field: "Field") -> bool:
    """「可选且为空时不出键」的唯一判据（Go 与 C++ 生成器共用；Dart 见下方说明）。

    只覆盖**可选**的 string / bytes：
      * 标量 0 / false 有业务含义（`input.x = 0` 是合法坐标、`down = false` 是抬起），
        省略会让「缺键」与「零值」不可区分，所以**不得**省略；
      * 枚举一律输出（首值也是合法取值）；
      * list 目前**不省略**：历史上的 `OMIT_EMPTY_KINDS` 里写的 `("list", "")` 永远不会命中
        （`parse_type("list<string>")` 返回的是 `("list", "string")`），所以「可选空列表不序列化」
        这条从未生效。改成真正省略会改变 Go 侧的 wire 输出（服务器已上线），
        与 P1-11 的 `retry_after_ms` 裁决一起做，这里只保留现状并把这个事实写在代码里。

    三语言一致性：**省略与不省略都是合法 JSON**（缺键 == 默认值），所以 Go/C++ 省略、
    Dart 全量输出不构成 wire 分歧；前提是每个解码器都必须容忍缺键（生成物已保证）。
    """
    if field.required:
        return False
    kind, arg = parse_type(field.type)
    return kind == "scalar" and arg in ("string", "bytes")


def dart_ident(text: str) -> str:
    """snake_case / PascalCase -> Dart lowerCamelCase（末尾缩写只首字母大写：TCP -> Tcp）。"""
    upper = camel(text)
    parts = re.findall(r"[A-Z]+(?![a-z])|[A-Z][a-z0-9]*|[0-9]+", upper)
    out: list[str] = []
    for index, part in enumerate(parts):
        lowered = part.lower()
        if index == 0:
            out.append(lowered)
        else:
            out.append(lowered[:1].upper() + lowered[1:])
    return "".join(out)


def parse_type(type_text: str) -> tuple[str, str]:
    """解析类型表达式，返回 (kind, arg)。

    kind ∈ scalar / enum / list / (list 的 arg 再递归解析) struct。
    """
    text = type_text.strip()
    if text in SCALAR_TYPES:
        return ("scalar", text)
    if text.startswith("enum:") and len(text) > len("enum:"):
        return ("enum", text[len("enum:") :])
    if text.startswith("list<") and text.endswith(">"):
        inner = text[len("list<") : -1]
        return ("list", inner)
    if _IDENT_RE.match(text):
        return ("struct", text)
    raise SchemaError("<type>", type_text, "无法识别的类型表达式")


# ---------------------------------------------------------------------------
# 加载
# ---------------------------------------------------------------------------


def _read_toml(path: Path) -> dict[str, Any]:
    try:
        with path.open("rb") as handle:
            data = tomllib.load(handle)
    except FileNotFoundError as exc:
        raise SchemaError(path, "", "文件不存在") from exc
    except tomllib.TOMLDecodeError as exc:  # pragma: no cover - 只在 TOML 语法坏时触发
        raise SchemaError(path, "", f"TOML 语法错误：{exc}") from exc
    if not isinstance(data, dict):  # pragma: no cover - tomllib 保证 dict
        raise SchemaError(path, "", "顶层必须是 table")
    return data


def _table(parent: dict[str, Any], key: str, path: Path, keypath: str) -> dict[str, Any]:
    if key not in parent:
        raise SchemaError(path, keypath, "缺少必需的 table")
    value = parent[key]
    if not isinstance(value, dict):
        raise SchemaError(path, keypath, f"期望 table，实际 {type(value).__name__}")
    return value


def _as_int(value: Any, path: Path, keypath: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise SchemaError(path, keypath, f"期望整数，实际 {value!r}")
    return value


def _as_str(value: Any, path: Path, keypath: str) -> str:
    if not isinstance(value, str) or not value:
        raise SchemaError(path, keypath, f"期望非空字符串，实际 {value!r}")
    return value


def _as_bool(value: Any, path: Path, keypath: str) -> bool:
    if not isinstance(value, bool):
        raise SchemaError(path, keypath, f"期望布尔值，实际 {value!r}")
    return value


def _as_str_list(value: Any, path: Path, keypath: str) -> tuple[str, ...]:
    if isinstance(value, str) or not isinstance(value, Iterable):
        raise SchemaError(path, keypath, f"期望字符串数组，实际 {value!r}")
    items = tuple(value)
    if not items:
        raise SchemaError(path, keypath, "数组不得为空")
    for item in items:
        if not isinstance(item, str) or not item:
            raise SchemaError(path, keypath, f"数组元素必须是非空字符串，实际 {item!r}")
    return items


def _parse_fields(
    raw: dict[str, Any],
    path: Path,
    keypath: str,
    *,
    offsets_required: bool,
    secret_allowed: bool = False,
) -> tuple[Field, ...]:
    if not isinstance(raw, dict) or not raw:
        raise SchemaError(path, keypath, "字段表不得为空")
    fields: list[Field] = []
    for name in raw:
        if not _IDENT_RE.match(name):
            raise SchemaError(path, f"{keypath}.{name}", "字段名必须是合法标识符")
        entry = raw[name]
        if not isinstance(entry, dict):
            raise SchemaError(path, f"{keypath}.{name}", "字段定义必须是内联表")
        field_path = f"{keypath}.{name}"
        type_text = _as_str(entry.get("type"), path, f"{field_path}.type")
        required = _as_bool(entry["required"], path, f"{field_path}.required") if "required" in entry else False
        allow_empty = (
            _as_bool(entry["allow_empty"], path, f"{field_path}.allow_empty")
            if "allow_empty" in entry
            else False
        )
        secret = _as_bool(entry["secret"], path, f"{field_path}.secret") if "secret" in entry else False
        if secret:
            # 擦除守卫只认 json::Value 里的 string 字段；结构体/媒体包头不是秘密承载点，
            # 悄悄忽略标注会让「以为擦掉了其实没擦」，所以直接判 schema 错误。
            if not secret_allowed:
                raise SchemaError(path, f"{field_path}.secret", "secret 只允许标注消息字段（结构体/媒体包头不支持）")
            if parse_type(type_text) != ("scalar", "string"):
                raise SchemaError(path, f"{field_path}.secret", "secret 只允许标注 string 字段")
        doc = entry["doc"] if isinstance(entry.get("doc"), str) else ""
        offset: int | None = None
        if "offset" in entry:
            offset = _as_int(entry["offset"], path, f"{field_path}.offset")
            if offset < 0:
                raise SchemaError(path, f"{field_path}.offset", "offset 不得为负")
        elif offsets_required:
            raise SchemaError(path, field_path, "媒体包头字段必须声明 offset")
        fields.append(
            Field(
                name=name,
                type=type_text,
                offset=offset,
                required=required,
                doc=doc,
                allow_empty=allow_empty,
                secret=secret,
            )
        )
    return tuple(fields)


def load(repo_root: Path | str) -> Schema:
    """加载三份 TOML 并返回 Schema。结构错误抛 SchemaError（含文件 + 键路径）。"""
    root = Path(repo_root)
    protocol_path = root / PROTOCOL_REL
    errors_path = root / ERRORS_REL
    profiles_path = root / PROFILES_REL

    protocol_doc = _read_toml(protocol_path)
    errors_doc = _read_toml(errors_path)
    profiles_doc = _read_toml(profiles_path)

    meta = dict(_table(protocol_doc, "meta", protocol_path, "meta"))
    constants = dict(_table(protocol_doc, "constants", protocol_path, "constants"))

    # 三份事实源必须声明同一 schema_rev / generator_version，否则三端生成物会静默错版本。
    for other_path, other_doc in ((errors_path, errors_doc), (profiles_path, profiles_doc)):
        other_meta = _table(other_doc, "meta", other_path, "meta")
        for key in ("schema_rev", "generator_version"):
            if str(other_meta.get(key)) != str(meta.get(key)):
                raise SchemaError(
                    other_path,
                    f"meta.{key}",
                    f"{other_meta.get(key)!r} 与 {PROTOCOL_REL.as_posix()}:meta.{key}={meta.get(key)!r} 不一致",
                )

    enums_raw = _table(protocol_doc, "enums", protocol_path, "enums")
    enums: dict[str, tuple[str, ...]] = {}
    for name in enums_raw:
        if not _IDENT_RE.match(name):
            raise SchemaError(protocol_path, f"enums.{name}", "枚举名必须是合法标识符")
        enums[name] = _as_str_list(enums_raw[name], protocol_path, f"enums.{name}")

    structs: dict[str, Struct] = {}
    structs_raw = protocol_doc.get("struct", {})
    if not isinstance(structs_raw, dict):
        raise SchemaError(protocol_path, "struct", "期望 table")
    for name in structs_raw:
        if not _IDENT_RE.match(name):
            raise SchemaError(protocol_path, f"struct.{name}", "结构体名必须是合法标识符")
        entry = structs_raw[name]
        if not isinstance(entry, dict):
            raise SchemaError(protocol_path, f"struct.{name}", "期望 table")
        doc = entry["doc"] if isinstance(entry.get("doc"), str) else ""
        fields = _parse_fields(
            _table(entry, "fields", protocol_path, f"struct.{name}.fields"),
            protocol_path,
            f"struct.{name}.fields",
            offsets_required=False,
        )
        structs[name] = Struct(name=name, fields=fields, doc=doc)

    messages: list[Message] = []
    for ns in ("session", "signaling"):
        ns_raw = _table(protocol_doc, ns, protocol_path, ns)
        for name in ns_raw:
            if not _IDENT_RE.match(name):
                raise SchemaError(protocol_path, f"{ns}.{name}", "消息名必须是合法标识符")
            entry = ns_raw[name]
            if not isinstance(entry, dict):
                raise SchemaError(protocol_path, f"{ns}.{name}", "期望 table")
            keypath = f"{ns}.{name}"
            msg_id = _as_int(entry.get("id"), protocol_path, f"{keypath}.id")
            direction = _as_str(entry.get("direction"), protocol_path, f"{keypath}.direction")
            encoding = _as_str(entry.get("encoding", "json"), protocol_path, f"{keypath}.encoding")
            doc = entry["doc"] if isinstance(entry.get("doc"), str) else ""
            fields = _parse_fields(
                _table(entry, "fields", protocol_path, f"{keypath}.fields"),
                protocol_path,
                f"{keypath}.fields",
                offsets_required=False,
                secret_allowed=True,
            )
            messages.append(
                Message(
                    ns=ns,
                    name=name,
                    id=msg_id,
                    direction=direction,
                    encoding=encoding,
                    fields=fields,
                    doc=doc,
                )
            )
    messages.sort(key=lambda m: (m.id, m.ns, m.name))

    media_raw = _table(protocol_doc, "media", protocol_path, "media")
    header_raw = _table(media_raw, "header", protocol_path, "media.header")
    media_size = _as_int(header_raw.get("size"), protocol_path, "media.header.size")
    media_doc = header_raw["doc"] if isinstance(header_raw.get("doc"), str) else ""
    media_fields = _parse_fields(
        _table(header_raw, "fields", protocol_path, "media.header.fields"),
        protocol_path,
        "media.header.fields",
        offsets_required=True,
    )
    media = Message(
        ns="media",
        name="header",
        id=0,
        direction="both",
        encoding="binary",
        fields=media_fields,
        doc=media_doc or f"媒体包头（{media_size} 字节，小端序）",
    )

    errors_raw = _table(errors_doc, "error", errors_path, "error")
    errors: list[ErrorDef] = []
    for name in errors_raw:
        if not _IDENT_RE.match(name):
            raise SchemaError(errors_path, f"error.{name}", "错误码名必须是合法标识符")
        entry = errors_raw[name]
        if not isinstance(entry, dict):
            raise SchemaError(errors_path, f"error.{name}", "期望 table")
        keypath = f"error.{name}"
        errors.append(
            ErrorDef(
                name=name,
                id=_as_int(entry.get("id"), errors_path, f"{keypath}.id"),
                retryable=_as_bool(entry.get("retryable"), errors_path, f"{keypath}.retryable"),
                added=_as_bool(entry.get("added"), errors_path, f"{keypath}.added") if "added" in entry else False,
                doc=entry["doc"] if isinstance(entry.get("doc"), str) else "",
            )
        )
    errors.sort(key=lambda e: (e.id, e.name))

    profiles_raw = _table(profiles_doc, "profile", profiles_path, "profile")
    profiles: dict[str, ProfileDef] = {}
    for name in profiles_raw:
        entry = profiles_raw[name]
        if not isinstance(entry, dict):
            raise SchemaError(profiles_path, f"profile.{name}", "期望 table")
        values: list[tuple[str, Any]] = []
        for field_name, _field_type in PROFILE_FIELD_SPECS:
            keypath = f"profile.{name}.{field_name}"
            if field_name not in entry:
                raise SchemaError(profiles_path, keypath, "缺少 profile 必填字段")
            values.append((field_name, entry[field_name]))
        profiles[name] = ProfileDef(name=name, values=tuple(values))

    return Schema(
        meta=meta,
        constants=constants,
        messages=tuple(messages),
        enums=enums,
        media=media,
        errors=tuple(errors),
        profiles=profiles,
        structs=structs,
        media_size=media_size,
    )


# ---------------------------------------------------------------------------
# 校验（不 fail-fast：一次返回全部问题）
# ---------------------------------------------------------------------------


def _check_type(text: str, schema: Schema, where: str, problems: list[str], *, depth: int = 0) -> None:
    """递归校验类型表达式：标量 / enum:X / struct:X / list<T>。"""
    try:
        kind, arg = parse_type(text)
    except SchemaError as exc:
        problems.append(f"{where}: 类型 {text!r} 无法解析（{exc.message}）")
        return
    if kind == "enum":
        if arg not in schema.enums:
            problems.append(f"{where}: 枚举 {arg} 未在 [enums] 声明")
    elif kind == "struct":
        if arg not in schema.structs:
            problems.append(f"{where}: 结构体 {arg} 未在 [struct.*] 声明")
    elif kind == "list":
        # 嵌套 list 在 depth>=1 的 list 节点上拒绝：list<enum:X> / list<Struct> 是合法的一层，
        # 它们递归进来时 kind 是 enum/struct 而不是 list（S-14②：旧判据 depth>1 放过了两层）。
        if depth >= 1:
            problems.append(f"{where}: 不支持嵌套 list")
            return
        if arg in SCALAR_TYPES:
            return
        _check_type(arg, schema, f"{where}（list 元素）", problems, depth=depth + 1)


def _check_allow_empty(field: Field, where: str, problems: list[str]) -> None:
    """allow_empty 只许标在 required 的 list 字段：它把「键存在」与「不得为空」分开。"""
    if not field.allow_empty:
        return
    try:
        kind, _arg = parse_type(field.type)
    except SchemaError:
        kind = "invalid"
    if kind != "list":
        problems.append(f"{where}: allow_empty 只能用于 list 字段（实际 {field.type}）")
    if not field.required:
        problems.append(f"{where}: allow_empty 只能用于 required 字段（可选字段本来就允许空表）")


def _check_required_struct(field: Field, schema: Schema, where: str, problems: list[str]) -> None:
    """required 结构体字段的「非空」判据落在结构体自己的必填字段上（Go/Dart 值类型无法区分缺键与零值）。

    因此被引用的结构体必须至少有一个 required 字段，否则零值结构体也能通过 Validate()，
    required 就退化成装饰（S-13）。
    """
    if not field.required:
        return
    try:
        kind, arg = parse_type(field.type)
    except SchemaError:
        return
    if kind != "struct":
        return
    struct = schema.structs.get(arg)
    if struct is None:
        return
    if not any(item.required for item in struct.fields):
        problems.append(f"{where}: required 结构体 {arg} 没有任何 required 字段，Go/Dart 无法区分缺键与零值")


def validate(schema: Schema) -> list[str]:
    """返回全部 schema 问题（空列表 = 通过）。"""
    problems: list[str] = []

    # meta
    version = schema.meta.get("protocol_version")
    if isinstance(version, bool) or not isinstance(version, int) or version < 1:
        problems.append("meta.protocol_version: 必须是 >=1 的整数")
    for key in ("schema_rev", "generator_version"):
        if not isinstance(schema.meta.get(key), str) or not schema.meta.get(key):
            problems.append(f"meta.{key}: 必须是非空字符串")

    # constants
    required_constants = (
        "control_port_tcp",
        "media_port_udp",
        "signaling_port",
        "heartbeat_ms",
        "heartbeat_miss",
        "reconnect_backoff_ms",
        "media_header_size",
        "max_fragment_payload",
    )
    for key in required_constants:
        if key not in schema.constants:
            problems.append(f"constants.{key}: 缺少必需常量")
            continue
        value = schema.constants[key]
        if key == "reconnect_backoff_ms":
            if isinstance(value, str) or not isinstance(value, list) or len(value) != 2:
                problems.append("constants.reconnect_backoff_ms: 必须是 [初始, 上限] 两个整数")
            elif any(isinstance(v, bool) or not isinstance(v, int) or v < 0 for v in value):
                problems.append("constants.reconnect_backoff_ms: 元素必须是非负整数")
            elif value[0] > value[1]:
                problems.append("constants.reconnect_backoff_ms: 初始值不得大于上限")
        elif isinstance(value, bool) or not isinstance(value, int) or value < 0:
            problems.append(f"constants.{key}: 必须是非负整数")

    # capability_prefixes：schema v3 起的能力位命名空间白名单（list<string>，非常量整数）
    prefixes = schema.constants.get("capability_prefixes")
    if not isinstance(prefixes, list) or not prefixes:
        problems.append("constants.capability_prefixes: 必须是非空字符串数组")
    else:
        for item in prefixes:
            if not isinstance(item, str) or not item or not item.endswith(":"):
                problems.append(f"constants.capability_prefixes: 元素 {item!r} 必须是非空且以 ':' 结尾的字符串")
        if len(set(prefixes)) != len(prefixes):
            problems.append("constants.capability_prefixes: 元素不得重复")

    # enums
    if not schema.enums:
        problems.append("enums: 至少需要一个枚举")
    for name, values in schema.enums.items():
        seen: set[str] = set()
        for value in values:
            if not _IDENT_RE.match(value):
                problems.append(f"enums.{name}: 值 {value!r} 不是合法标识符（生成器要求三语言可直接引用）")
            if value in seen:
                problems.append(f"enums.{name}: 值 {value!r} 重复")
            seen.add(value)

    # structs
    for name, struct in schema.structs.items():
        names: set[str] = set()
        for field in struct.fields:
            if field.name in names:
                problems.append(f"struct.{name}.{field.name}: 字段重复")
            names.add(field.name)
            _check_type(field.type, schema, f"struct.{name}.{field.name}", problems)
            _check_allow_empty(field, f"struct.{name}.{field.name}", problems)
            _check_required_struct(field, schema, f"struct.{name}.{field.name}", problems)

    # messages
    ids: dict[int, str] = {}
    session_ids: list[int] = []
    signaling_ids: list[int] = []
    for message in schema.messages:
        label = f"{message.ns}.{message.name}"
        if message.id in ids:
            problems.append(f"{label}.id: id={message.id} 与 {ids[message.id]} 冲突（MsgID 全局唯一）")
        else:
            ids[message.id] = label
        if message.direction not in ("both", "client_to_server", "server_to_client"):
            problems.append(f"{label}.direction: 非法值 {message.direction!r}")
        if message.encoding not in ("json", "binary"):
            problems.append(f"{label}.encoding: 非法值 {message.encoding!r}")
        field_names: set[str] = set()
        for field in message.fields:
            if field.name in field_names:
                problems.append(f"{label}.fields.{field.name}: 字段重复")
            field_names.add(field.name)
            if field.offset is not None:
                problems.append(f"{label}.fields.{field.name}: 非媒体消息不得带 offset")
            _check_type(field.type, schema, f"{label}.fields.{field.name}", problems)
            _check_allow_empty(field, f"{label}.fields.{field.name}", problems)
            _check_required_struct(field, schema, f"{label}.fields.{field.name}", problems)
        if message.ns == "session":
            session_ids.append(message.id)
        elif message.ns == "signaling":
            signaling_ids.append(message.id)

    if len(session_ids) != SESSION_COUNT:
        problems.append(f"session: 会话消息必须恰好 {SESSION_COUNT} 条，实际 {len(session_ids)} 条")
    if sorted(session_ids) != list(range(1, len(session_ids) + 1)):
        problems.append(f"session: id 必须从 1 连续递增，实际 {sorted(session_ids)}")
    if len(signaling_ids) != SIGNALING_COUNT:
        problems.append(f"signaling: 信令消息必须恰好 {SIGNALING_COUNT} 条，实际 {len(signaling_ids)} 条")
    if sorted(signaling_ids) != list(range(101, 101 + len(signaling_ids))):
        problems.append(f"signaling: id 必须从 101 连续递增，实际 {sorted(signaling_ids)}")
    if len(schema.messages) != MESSAGE_COUNT:
        problems.append(f"messages: 消息总数必须为 {MESSAGE_COUNT}，实际 {len(schema.messages)}")

    # media header：offset 连续、无洞、无重叠、总长 == media_header_size
    header_size = schema.constants.get("media_header_size")
    if isinstance(header_size, int) and not isinstance(header_size, bool):
        if schema.media_size != header_size:
            problems.append(
                f"media.header.size: {schema.media_size} 与 constants.media_header_size={header_size} 不一致"
            )
        ordered = sorted(schema.media.fields, key=lambda f: (f.offset if f.offset is not None else -1))
        cursor = 0
        for field in ordered:
            offset = field.offset if field.offset is not None else -1
            if offset != cursor:
                problems.append(
                    f"media.header.fields.{field.name}: offset={offset} 期望 {cursor}（必须连续、无洞、无重叠）"
                )
                cursor = offset
            try:
                kind, arg = parse_type(field.type)
            except SchemaError:
                problems.append(f"media.header.fields.{field.name}: 类型 {field.type!r} 无法解析")
                continue
            if kind != "scalar" or arg not in FIXED_WIDTH_TYPES:
                problems.append(
                    "media.header.fields."
                    f"{field.name}: 媒体包头只允许定长标量（u8/u16/u32/u64/i16/i32/f32），实际 {field.type}"
                )
                continue
            if field.allow_empty:
                problems.append(f"media.header.fields.{field.name}: 媒体包头字段不支持 allow_empty")
            cursor += BYTE_WIDTH[arg]
        if cursor != schema.media_size:
            problems.append(
                f"media.header.fields: 字段累计 {cursor} 字节，与 size={schema.media_size} 不一致"
            )

    # errors
    if len(schema.errors) != ERROR_COUNT:
        problems.append(f"errors: 错误码必须恰好 {ERROR_COUNT} 条，实际 {len(schema.errors)} 条")
    error_ids = [e.id for e in schema.errors]
    if sorted(error_ids) != list(range(1, len(error_ids) + 1)):
        problems.append(f"errors: id 必须从 1 连续递增，实际 {sorted(error_ids)}")
    names = {e.name for e in schema.errors}
    for name in NEW_ERROR_NAMES:
        if name not in names:
            problems.append(f"errors: 缺少新增错误码 {name}（信令必用）")
    for error in schema.errors:
        if not error.doc:
            problems.append(f"error.{error.name}.doc: 必须有文档说明")

    # profiles
    if set(schema.profiles) != set(PROFILE_NAMES):
        problems.append(f"profiles: 必须恰好是 {sorted(PROFILE_NAMES)}，实际 {sorted(schema.profiles)}")
    for name, profile in schema.profiles.items():
        values = dict(profile.values)
        expected = {field_name for field_name, _ in PROFILE_FIELD_SPECS}
        missing = expected - set(values)
        extra = set(values) - expected
        if missing:
            problems.append(f"profile.{name}: 缺少字段 {sorted(missing)}")
        if extra:
            problems.append(f"profile.{name}: 多出字段 {sorted(extra)}")
        for field_name, field_type in PROFILE_FIELD_SPECS:
            if field_name not in values:
                continue
            value = values[field_name]
            where = f"profile.{name}.{field_name}"
            kind, arg = parse_type(field_type)
            if kind == "scalar" and arg in ("u8", "u16", "u32", "u64"):
                if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
                    problems.append(f"{where}: 必须是正整数，实际 {value!r}")
            elif kind == "scalar" and arg == "bool":
                if not isinstance(value, bool):
                    problems.append(f"{where}: 必须是布尔值，实际 {value!r}")
            elif kind == "scalar" and arg == "string":
                if not isinstance(value, str) or not value:
                    problems.append(f"{where}: 必须是非空字符串，实际 {value!r}")
            elif kind == "enum":
                if value not in schema.enums.get(arg, ()):
                    problems.append(f"{where}: 必须是 {arg} 的取值 {schema.enums.get(arg)}, 实际 {value!r}")
            elif kind == "list":
                if isinstance(value, str) or not isinstance(value, list) or not value:
                    problems.append(f"{where}: 必须是非空字符串数组，实际 {value!r}")
                elif any(not isinstance(item, str) or not item for item in value):
                    problems.append(f"{where}: 数组元素必须是非空字符串，实际 {value!r}")

    return problems


__all__ = [
    "BYTE_WIDTH",
    "ERROR_COUNT",
    "ErrorDef",
    "FIXED_WIDTH_TYPES",
    "Field",
    "GENERATED_HEADER",
    "MESSAGE_COUNT",
    "Message",
    "NEW_ERROR_NAMES",
    "PROFILE_FIELD_SPECS",
    "PROFILE_NAMES",
    "ProfileDef",
    "SCALAR_TYPES",
    "SIGNALING_COUNT",
    "SESSION_COUNT",
    "Schema",
    "SchemaError",
    "Struct",
    "CPP_SCALARS",
    "DART_SCALARS",
    "GO_SCALARS",
    "banner_lines",
    "camel",
    "cpp_type",
    "dart_ident",
    "dart_type",
    "go_type",
    "load",
    "message_count_text",
    "message_span",
    "parse_type",
    "required_fields",
    "validate",
]
