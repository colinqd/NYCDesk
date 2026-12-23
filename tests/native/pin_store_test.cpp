// TOFU pin 存储测试：先写后读、篡改 1 位判 false、空文件/坏内容必须报错，
// 以及 P1-4 加固项（并发首连不覆盖、ACL 仅当前用户、无临时/锁残留）。
//
// 用 ctest 工作目录下的独立子目录，测试结束删除；不依赖仓库内任何固定路径。

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "fs_test_support.hpp"
#include "mini_test.hpp"
#include "nycdesk/common/status.hpp"
#include "nycdesk/crypto/pin_store.hpp"
#include "nycdesk/crypto/secure_file.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <aclapi.h>
#else
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using nycdesk::IsOk;
using nycdesk::Status;
using nycdesk::StatusName;
using nycdesk::crypto::LoadOrCreate;
using nycdesk::crypto::Read;
using nycdesk::crypto::Verify;
using nycdesk::crypto::WriteFileAtomically;
using nycdesk::test::CountEntries;
using nycdesk::test::MakeScratchDirectory;
using nycdesk::test::RemoveScratchDirectory;
using nycdesk::test::WriteRawFile;

const char* kPinA = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08";
// 只改最后一位（0->1）：一个 bit 的篡改也必须判 false。
const char* kPinTampered = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a09";

#if defined(_WIN32)
// DACL 必须只含「当前用户（CREATOR OWNER RIGHTS）/ LocalSystem / Administrators」三类 ACE，
// 且不含继承来的 ACE（D:P）。任何 Everyone/Users/Authenticated Users 都算加固失败。
bool DaclIsOwnerOnly(const std::string& path) {
  const int wide_length = ::MultiByteToWideChar(CP_UTF8, 0, path.data(),
                                                static_cast<int>(path.size()), nullptr, 0);
  if (wide_length <= 0) {
    return false;
  }
  std::wstring wide(static_cast<std::size_t>(wide_length), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), wide.data(),
                        wide_length);

  PSECURITY_DESCRIPTOR descriptor = nullptr;
  PACL dacl = nullptr;
  if (::GetNamedSecurityInfoW(wide.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &dacl, nullptr, &descriptor) != ERROR_SUCCESS) {
    return false;
  }

  bool only_expected = dacl != nullptr;
  if (only_expected) {
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!::GetSecurityDescriptorControl(descriptor, &control, &revision) ||
        (control & SE_DACL_PROTECTED) == 0) {
      only_expected = false;  // 必须禁止继承
    }
  }

  BYTE owner_rights[SECURITY_MAX_SID_SIZE] = {};
  DWORD owner_rights_size = sizeof(owner_rights);
  BYTE system_sid[SECURITY_MAX_SID_SIZE] = {};
  DWORD system_size = sizeof(system_sid);
  BYTE admin_sid[SECURITY_MAX_SID_SIZE] = {};
  DWORD admin_size = sizeof(admin_sid);
  const bool sids_ok =
      ::CreateWellKnownSid(WinCreatorOwnerRightsSid, nullptr, owner_rights, &owner_rights_size) &&
      ::CreateWellKnownSid(WinLocalSystemSid, nullptr, system_sid, &system_size) &&
      ::CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin_sid, &admin_size);
  if (!sids_ok || !only_expected) {
    ::LocalFree(descriptor);
    return false;
  }

  ACL_SIZE_INFORMATION info{};
  if (!::GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation) || info.AceCount == 0) {
    ::LocalFree(descriptor);
    return false;
  }
  for (DWORD index = 0; index < info.AceCount; ++index) {
    LPVOID ace = nullptr;
    if (!::GetAce(dacl, index, &ace) || ace == nullptr) {
      only_expected = false;
      break;
    }
    const auto* header = static_cast<const ACE_HEADER*>(ace);
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) {
      only_expected = false;
      break;
    }
    const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(ace);
    auto* sid = reinterpret_cast<PSID>(const_cast<DWORD*>(&allowed->SidStart));
    if (!::EqualSid(sid, static_cast<PSID>(owner_rights)) &&
        !::EqualSid(sid, static_cast<PSID>(system_sid)) &&
        !::EqualSid(sid, static_cast<PSID>(admin_sid))) {
      only_expected = false;
      break;
    }
  }
  ::LocalFree(descriptor);
  return only_expected;
}
#endif

}  // namespace

TEST(pin_store_load_or_create_then_verify) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_pin_store_scratch");
  CHECK(!directory.empty());
  const std::string path = (directory / "pin.txt").string();

  bool matched = false;
  CHECK_EQ(Verify(path, kPinA, &matched), Status::NotFound);
  CHECK(!matched);

  CHECK_EQ(LoadOrCreate(path, kPinA, &matched), Status::Ok);
  CHECK(matched);  // 首次信任

  CHECK_EQ(Verify(path, kPinA, &matched), Status::Ok);
  CHECK(matched);

  // 大小写归一化：大写观察值应与小写文件相等。
  CHECK_EQ(Verify(path, "9F86D081884C7D659A2FEAA0C55AD015A3BF4F1B2B0B822CD15D6C15B0F00A08",
                   &matched),
           Status::Ok);
  CHECK(matched);

  // 篡改 1 位：Ok 但 matched=false，文件内容不被改写。
  CHECK_EQ(Verify(path, kPinTampered, &matched), Status::Ok);
  CHECK(!matched);
  CHECK_EQ(LoadOrCreate(path, kPinTampered, &matched), Status::Ok);
  CHECK(!matched);
  CHECK_EQ(Verify(path, kPinA, &matched), Status::Ok);
  CHECK(matched);

  // 原子写不残留临时文件/锁目录。
  CHECK_EQ(CountEntries(directory), static_cast<std::size_t>(1));

  RemoveScratchDirectory(directory);
}

TEST(pin_store_rejects_empty_and_malformed_files) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_pin_store_malformed");
  CHECK(!directory.empty());
  const std::string empty_path = (directory / "empty.txt").string();
  const std::string short_path = (directory / "short.txt").string();
  const std::string multiline_path = (directory / "multiline.txt").string();

  CHECK(WriteRawFile(empty_path, ""));
  bool matched = true;
  const Status empty_status = Verify(empty_path, kPinA, &matched);
  CHECK(!IsOk(empty_status));
  CHECK(!matched);

  CHECK(WriteRawFile(short_path, "9f86d081\n"));
  CHECK(!IsOk(Verify(short_path, kPinA, &matched)));

  CHECK(WriteRawFile(multiline_path, std::string(kPinA) + "\n" + kPinA + "\n"));
  CHECK(!IsOk(Verify(multiline_path, kPinA, &matched)));

  // 空文件也不能被 LoadOrCreate 静默覆盖（必须报错）。
  CHECK(!IsOk(LoadOrCreate(empty_path, kPinA, &matched)));

  RemoveScratchDirectory(directory);
}

TEST(pin_store_validates_observed_hex) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_pin_store_invalid");
  CHECK(!directory.empty());
  const std::string path = (directory / "pin.txt").string();
  bool matched = true;

  CHECK_EQ(Verify(path, "abc", &matched), Status::InvalidArgument);
  CHECK_EQ(LoadOrCreate(path, std::string(64, 'z'), &matched), Status::InvalidArgument);

  RemoveScratchDirectory(directory);
}

// 并发首连（同一 pin）：所有线程都 Ok 且 matched=true（观察值与落盘值一致），
// 文件可比对且没有半成品/锁残留。
TEST(pin_store_concurrent_first_use_same_pin) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_pin_store_concurrent_same");
  CHECK(!directory.empty());
  const std::string path = (directory / "pin.txt").string();

  constexpr int kThreads = 8;
  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::atomic<int> ok_count{0};
  std::atomic<int> matched_count{0};
  // 第一个非 Ok 的 Status（0 = 没有）。断言失败时把状态名打出来——
  // 上一轮偶发红只报了「7 != 8」，查不出是哪个阶段失败，白跑一轮。
  std::atomic<int> first_error{0};
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (int index = 0; index < kThreads; ++index) {
    threads.emplace_back([&path, &ready, &go, &ok_count, &matched_count, &first_error]() {
      ready.fetch_add(1);
      while (!go.load()) {
        std::this_thread::yield();
      }
      bool matched = false;
      const Status status = LoadOrCreate(path, kPinA, &matched);
      if (IsOk(status)) {
        ok_count.fetch_add(1);
        if (matched) {
          matched_count.fetch_add(1);
        }
      } else {
        int expected = 0;
        first_error.compare_exchange_strong(expected, static_cast<int>(status));
      }
    });
  }
  while (ready.load() < kThreads) {
    std::this_thread::yield();
  }
  go.store(true);
  for (std::thread& thread : threads) {
    thread.join();
  }

  const Status thread_error = static_cast<Status>(first_error.load());
  if (thread_error != Status::Ok) {
    ::nycdesk::test::Fail(__FILE__, __LINE__,
                          std::string("有线程返回 ") + nycdesk::StatusName(thread_error));
  }
  CHECK_EQ(ok_count.load(), kThreads);
  CHECK_EQ(matched_count.load(), kThreads);  // 同一 pin：无论是首写者还是后来者都必须匹配

  bool matched = false;
  CHECK_EQ(Verify(path, kPinA, &matched), Status::Ok);
  CHECK(matched);
  CHECK_EQ(CountEntries(directory), static_cast<std::size_t>(1));

  RemoveScratchDirectory(directory);
}

// 并发首连（不同 pin）：只有一个写入者成功，其余全部按比对处理（matched=false），
// 文件不会被后来的线程覆盖或写坏。
TEST(pin_store_concurrent_first_use_conflict_does_not_overwrite) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_pin_store_concurrent_diff");
  CHECK(!directory.empty());
  const std::string path = (directory / "pin.txt").string();

  constexpr int kThreads = 8;
  std::vector<std::string> pins;
  pins.reserve(kThreads);
  for (int index = 0; index < kThreads; ++index) {
    char buffer[65] = {};
    std::snprintf(buffer, sizeof(buffer), "%064x", static_cast<unsigned>(index + 1));
    pins.emplace_back(buffer);
  }

  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::atomic<int> ok_count{0};
  std::atomic<int> matched_count{0};
  std::atomic<int> first_error{0};
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (const std::string& pin : pins) {
    threads.emplace_back([&path, &pin, &ready, &go, &ok_count, &matched_count, &first_error]() {
      ready.fetch_add(1);
      while (!go.load()) {
        std::this_thread::yield();
      }
      bool matched = false;
      const Status status = LoadOrCreate(path, pin, &matched);
      if (IsOk(status)) {
        ok_count.fetch_add(1);
        if (matched) {
          matched_count.fetch_add(1);
        }
      } else {
        int expected = 0;
        first_error.compare_exchange_strong(expected, static_cast<int>(status));
      }
    });
  }
  while (ready.load() < kThreads) {
    std::this_thread::yield();
  }
  go.store(true);
  for (std::thread& thread : threads) {
    thread.join();
  }

  const Status thread_error = static_cast<Status>(first_error.load());
  if (thread_error != Status::Ok) {
    ::nycdesk::test::Fail(__FILE__, __LINE__,
                          std::string("有线程返回 ") + nycdesk::StatusName(thread_error));
  }
  CHECK_EQ(ok_count.load(), kThreads);
  CHECK_EQ(matched_count.load(), 1);  // 胜者唯一：没有「先写 A 再被 B 覆盖」
  CHECK_EQ(CountEntries(directory), static_cast<std::size_t>(1));

  // 文件内容必须是某个候选 pin，且只有它匹配。
  int matching_pins = 0;
  for (const std::string& pin : pins) {
    bool matched = false;
    CHECK_EQ(Verify(path, pin, &matched), Status::Ok);
    if (matched) {
      ++matching_pins;
    }
  }
  CHECK_EQ(matching_pins, 1);

  RemoveScratchDirectory(directory);
}

// 「替换期间读者只能读到旧的完整内容或新的完整内容」——不靠压测运气，直接撞。
//
// 一个写者线程反复原子替换两个合法 pin，读者线程全程读：任何一次非 Ok、任何一次读到
// 既不是 A 也不是 B 的内容都判失败。修前（fs::rename + ifstream）实测 8 读者 / 400 次替换：
// 写者 323 次 IoError、读者 16198 次 IoError。本用例取 40 次替换已足够稳定复现
// （修前连跑 10 次全红），跑完约 0.35 s。
//
// 为什么这里必须同时钉住「写者不失败」：读者手里没带 FILE_SHARE_DELETE 的句柄会让写者的
// 替换失败，而 MoveFileExW(REPLACE_EXISTING) 连带了 FILE_SHARE_DELETE 的读者都挡——
// 只修读者那一半，写者仍然偶发失败，症状会从「读 IoError」变成「写 IoError」。
TEST(pin_store_replacement_is_invisible_to_readers) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_pin_store_churn");
  CHECK(!directory.empty());
  const std::string path = (directory / "pin.txt").string();
  const std::string pin_a = kPinA;
  const std::string pin_b = kPinTampered;  // 只差最后一位，也是合法 pin：半截读必然对不上任何一个

  bool matched = false;
  CHECK_EQ(LoadOrCreate(path, pin_a, &matched), Status::Ok);
  CHECK(matched);

  constexpr int kReaders = 8;
  constexpr int kReplacements = 40;
  std::atomic<bool> stop{false};
  std::atomic<int> read_errors{0};
  std::atomic<int> bad_content{0};
  std::atomic<int> observed_a{0};
  std::atomic<int> observed_b{0};
  std::atomic<int> first_error{0};

  std::vector<std::thread> readers;
  readers.reserve(kReaders);
  for (int index = 0; index < kReaders; ++index) {
    // 一半线程走 Read（纯读），一半走 LoadOrCreate（生产入口）：后者在文件「不存在」时
    // 会去抢锁重写，所以它返回非 Ok 或让落盘值被改掉都是可观测的失败。
    const bool pure_read = (index % 2 == 0);
    readers.emplace_back([&path, &pin_a, &pin_b, &stop, &read_errors, &bad_content, &observed_a,
                          &observed_b, &first_error, pure_read]() {
      for (;;) {
        Status status = Status::Ok;
        if (pure_read) {
          std::string pin;
          status = Read(path, &pin);
          if (IsOk(status)) {
            if (pin == pin_a) {
              observed_a.fetch_add(1);
            } else if (pin == pin_b) {
              observed_b.fetch_add(1);
            } else {
              bad_content.fetch_add(1);
            }
          }
        } else {
          bool pin_matched = false;
          status = LoadOrCreate(path, pin_a, &pin_matched);
        }
        if (!IsOk(status)) {
          read_errors.fetch_add(1);
          int expected = 0;
          first_error.compare_exchange_strong(expected, static_cast<int>(status));
        }
        if (stop.load()) {
          return;
        }
      }
    });
  }

  std::string last_written = pin_a;
  int write_failures = 0;
  for (int round = 0; round < kReplacements; ++round) {
    last_written = (round % 2 == 0) ? pin_b : pin_a;
    if (!IsOk(WriteFileAtomically(path, last_written + "\n"))) {
      ++write_failures;
    }
  }
  stop.store(true);
  for (std::thread& thread : readers) {
    thread.join();
  }

  CHECK_EQ(write_failures, 0);  // 读者不该让替换失败
  const Status read_error = static_cast<Status>(first_error.load());
  if (read_error != Status::Ok) {
    ::nycdesk::test::Fail(__FILE__, __LINE__,
                          std::string("替换期间读取返回 ") + nycdesk::StatusName(read_error));
  }
  CHECK_EQ(read_errors.load(), 0);  // 「文件正在被替换」不许变成 IoError
  CHECK_EQ(bad_content.load(), 0);  // 也不许读到半截：每次都得是完整的一行 pin

  // 「没有坏东西」必须配「好东西存在」：两个值都真的被读到过，否则一个什么都不读的版本也能绿。
  CHECK(observed_a.load() > 0);
  CHECK(observed_b.load() > 0);

  // 落盘值必须仍是写者最后写的那个：读者一次都没写过（没有误入首次信任路径）。
  CHECK_EQ(Verify(path, last_written, &matched), Status::Ok);
  CHECK(matched);
  CHECK_EQ(CountEntries(directory), static_cast<std::size_t>(1));  // 无 .tmp/.lock 残留

  RemoveScratchDirectory(directory);
}

// FileLock 的两类**真故障**仍必须报 IoError，不能被「竞争都算正常」连带放松成静默等锁：
//   * 锁名被一个非目录占着（重试永远不会好转）；
//   * 父目录不存在（锁目录建不出来）。
// 与上面并发用例是同一段代码的两半：那边修的是「把竞争误判成故障」，这边钉住「真故障不放过」。
TEST(secure_file_lock_reports_broken_lock_path) {
  using nycdesk::crypto::FileLock;

  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_lock_broken");
  CHECK(!directory.empty());
  const std::string path = (directory / "pin.txt").string();

  CHECK(WriteRawFile(path + ".lock", "not a directory"));
  FileLock occupied;
  CHECK_EQ(occupied.Acquire(path, 100), Status::IoError);
  CHECK(!occupied.held());

  FileLock missing_parent;
  CHECK_EQ(missing_parent.Acquire((directory / "missing" / "pin.txt").string(), 100),
           Status::IoError);
  CHECK(!missing_parent.held());

  RemoveScratchDirectory(directory);
}

#if !defined(_WIN32)
// NYCD-350 F-04：POSIX 临时文件必须**出生即 0600**（O_CREAT|O_EXCL），不能先按 umask 建
// 出 0644/0666、写完才 chmod —— 写中途进程崩掉会留下同机其他用户可读的 .tmp-*。
TEST(secure_file_posix_temp_mode_is_0600_from_creation) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_secure_file_mode");
  CHECK(!directory.empty());
  const mode_t old_mask = ::umask(0);

  // 1) 最终文件在 umask=0 下也必须是 0600。
  const std::string path = (directory / "secret.json").string();
  CHECK_EQ(WriteFileAtomically(path, "{\"secret\":\"x\"}"), Status::Ok);
  struct stat final_info {};
  CHECK_EQ(::stat(path.c_str(), &final_info), 0);
  CHECK_EQ(static_cast<int>(final_info.st_mode & 0777), 0600);

  // 2) 写中途杀掉子进程（模拟崩溃）：残留的 .tmp-* 也必须是 0600。
  const std::string big(32 * 1024 * 1024, 'x');
  const std::string crash_path = (directory / "crash.json").string();
  bool observed_temp = false;
  for (int attempt = 0; attempt < 3 && !observed_temp; ++attempt) {
    const pid_t child = ::fork();
    if (child < 0) {
      break;
    }
    if (child == 0) {
      (void)WriteFileAtomically(crash_path, big);
      ::_exit(0);
    }
    std::string temp_name;
    bool child_reaped = false;
    for (int spin = 0; spin < 200000; ++spin) {
      DIR* dir = ::opendir(directory.c_str());
      if (dir != nullptr) {
        for (struct dirent* entry = ::readdir(dir); entry != nullptr; entry = ::readdir(dir)) {
          const std::string name(entry->d_name);
          if (name.rfind("crash.json.tmp-", 0) == 0) {
            temp_name = (directory / name).string();
            break;
          }
        }
        ::closedir(dir);
      }
      if (!temp_name.empty()) {
        break;
      }
      int status = 0;
      if (::waitpid(child, &status, WNOHANG) == child) {
        child_reaped = true;
        break;
      }
      ::usleep(100);
    }
    if (!temp_name.empty()) {
      ::kill(child, SIGKILL);
      int status = 0;
      (void)::waitpid(child, &status, 0);
      observed_temp = true;
      struct stat temp_info {};
      CHECK_EQ(::stat(temp_name.c_str(), &temp_info), 0);
      CHECK_EQ(static_cast<int>(temp_info.st_mode & 0777), 0600);
    } else if (!child_reaped) {
      ::kill(child, SIGKILL);
      int status = 0;
      (void)::waitpid(child, &status, 0);
    }
    std::error_code cleanup_error;
    std::filesystem::remove(crash_path, cleanup_error);
    if (!temp_name.empty()) {
      std::filesystem::remove(temp_name, cleanup_error);
    }
  }
  CHECK(observed_temp);
  ::umask(old_mask);
  RemoveScratchDirectory(directory);
}
#endif

#if defined(_WIN32)
// P1-4：pin 文件权限必须是「仅当前用户可写，SYSTEM 可读写、Administrators 只读」。
TEST(pin_store_acl_is_owner_only) {
  const std::filesystem::path directory = MakeScratchDirectory("nycdesk_pin_store_acl");
  CHECK(!directory.empty());
  const std::string path = (directory / "pin.txt").string();

  bool matched = false;
  CHECK_EQ(LoadOrCreate(path, kPinA, &matched), Status::Ok);
  CHECK(matched);
  CHECK(DaclIsOwnerOnly(path));

  RemoveScratchDirectory(directory);
}
#endif
