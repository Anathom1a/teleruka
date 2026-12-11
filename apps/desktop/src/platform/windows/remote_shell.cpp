#include "remote_shell.h"

#include <windows.h>
#include <userenv.h>
#include <wtsapi32.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <mutex>
#include <set>
#include <vector>

namespace crossdesk {
namespace {

constexpr size_t kMaxOutput = 64 * 1024;

std::wstring Widen(const std::string& text) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring out(size > 0 ? size : 0, L'\0');
  if (size > 0)
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
  return out;
}

std::string Narrow(const std::wstring& text) {
  if (text.empty()) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string out(size > 0 ? size : 0, '\0');
  if (size > 0)
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
  return out;
}

bool ValidUtf8(const std::string& s) {
  return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0 || s.empty();
}

// Console programs that ignore the UTF-8 code page write in the OEM one.
std::string ToUtf8(std::string bytes) {
  if (ValidUtf8(bytes)) return bytes;
  // A cut in the middle of a character at the size limit: drop the tail.
  for (int cut = 1; cut <= 3 && bytes.size() > static_cast<size_t>(cut); ++cut) {
    const auto head = bytes.substr(0, bytes.size() - cut);
    if (ValidUtf8(head)) return head;
  }
  const int size = MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
  std::wstring wide(size > 0 ? size : 0, L'\0');
  if (size > 0) MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), static_cast<int>(bytes.size()), wide.data(), size);
  return Narrow(wide);
}

std::string Base64Utf16(const std::wstring& text) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  const size_t n = text.size() * sizeof(wchar_t);
  std::string out;
  for (size_t i = 0; i < n; i += 3) {
    const uint32_t v = (bytes[i] << 16) | (i + 1 < n ? bytes[i + 1] << 8 : 0) | (i + 2 < n ? bytes[i + 2] : 0);
    out += t[(v >> 18) & 63];
    out += t[(v >> 12) & 63];
    out += i + 1 < n ? t[(v >> 6) & 63] : '=';
    out += i + 2 < n ? t[v & 63] : '=';
  }
  return out;
}

bool TokenElevated(HANDLE token) {
  TOKEN_ELEVATION elevation{};
  DWORD size = 0;
  return GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) &&
         elevation.TokenIsElevated;
}

HANDLE PrimaryCopy(HANDLE token) {
  HANDLE primary = nullptr;
  if (!DuplicateTokenEx(token, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation, TokenPrimary, &primary))
    return nullptr;
  return primary;
}

DWORD UserSession() {
  DWORD session = 0;
  if (ProcessIdToSessionId(GetCurrentProcessId(), &session) && session != 0) return session;
  return WTSGetActiveConsoleSessionId();
}

std::wstring EnvPath(const wchar_t* name, const wchar_t* fallback) {
  wchar_t buffer[MAX_PATH] = L"";
  const DWORD n = GetEnvironmentVariableW(name, buffer, MAX_PATH);
  return n && n < MAX_PATH ? std::wstring(buffer) : std::wstring(fallback);
}

std::wstring JournalPath(bool as_service) {
  const std::wstring base = as_service ? EnvPath(L"ProgramData", L"C:\\ProgramData")
                                       : EnvPath(L"LOCALAPPDATA", L"C:\\ProgramData");
  const std::wstring dir = base + L"\\Teleruka";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir + L"\\commands.log";
}

}  // namespace

RemoteShellResult RunRemoteShell(const std::string& command, bool powershell, bool admin,
                                 int timeout_ms, bool as_service) {
  RemoteShellResult result;
  // Choose whose rights the command gets.
  HANDLE token = nullptr;  // nullptr: this process's own token
  bool own_token_elevated = false;
  {
    HANDLE self = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &self)) {
      own_token_elevated = TokenElevated(self);
      CloseHandle(self);
    }
  }
  if (as_service) {
    HANDLE user = nullptr;
    if (WTSQueryUserToken(UserSession(), &user)) {
      if (!admin) {
        token = PrimaryCopy(user);
      } else if (TokenElevated(user)) {
        token = PrimaryCopy(user);
        result.elevated = true;
      } else {
        TOKEN_LINKED_TOKEN linked{};
        DWORD size = 0;
        if (GetTokenInformation(user, TokenLinkedToken, &linked, sizeof(linked), &size)) {
          if (TokenElevated(linked.LinkedToken)) {
            token = PrimaryCopy(linked.LinkedToken);
            result.elevated = token != nullptr;
          }
          CloseHandle(linked.LinkedToken);
        }
        // The user is not an administrator: the service's own rights.
        if (!token) result.elevated = true;
      }
      CloseHandle(user);
      if (!admin && !token) { result.error = "NO_USER_SESSION"; return result; }
    } else if (admin) {
      result.elevated = true;  // Nobody signed in: run as the service.
    } else {
      result.error = "NO_USER_SESSION";
      return result;
    }
  } else if (admin) {
    if (!own_token_elevated) { result.error = "ADMIN_REQUIRES_SERVICE"; return result; }
    result.elevated = true;
  }

  const std::wstring system_root = EnvPath(L"SystemRoot", L"C:\\Windows");
  std::wstring line;
  if (powershell) {
    const std::wstring script =
        L"$ProgressPreference='SilentlyContinue';"
        L"[Console]::OutputEncoding=[System.Text.Encoding]::UTF8;" + Widen(command);
    line = L"\"" + system_root + L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe\" "
           L"-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " +
           Widen(Base64Utf16(script));
  } else {
    line = L"\"" + system_root + L"\\System32\\cmd.exe\" /d /s /c \"chcp 65001>nul & " +
           Widen(command) + L"\"";
  }
  if (line.size() >= 32000) {
    if (token) CloseHandle(token);
    result.error = "COMMAND_TOO_LONG";
    return result;
  }

  SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  HANDLE read = nullptr, write = nullptr;
  if (!CreatePipe(&read, &write, &inherit, 0)) {
    if (token) CloseHandle(token);
    result.error = "START_FAILED";
    return result;
  }
  SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
  HANDLE null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  &inherit, OPEN_EXISTING, 0, nullptr);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  si.hStdInput = null_input;
  si.hStdOutput = write;
  si.hStdError = write;
  wchar_t desktop[] = L"winsta0\\default";
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> mutable_line(line.begin(), line.end());
  mutable_line.push_back(L'\0');
  BOOL started = FALSE;
  const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT;
  if (token) {
    void* environment = nullptr;
    CreateEnvironmentBlock(&environment, token, FALSE);
    wchar_t profile[MAX_PATH] = L"";
    DWORD profile_size = MAX_PATH;
    const bool has_profile = GetUserProfileDirectoryW(token, profile, &profile_size);
    si.lpDesktop = desktop;
    started = CreateProcessAsUserW(token, nullptr, mutable_line.data(), nullptr, nullptr, TRUE,
                                   flags, environment, has_profile ? profile : nullptr, &si, &pi);
    if (environment) DestroyEnvironmentBlock(environment);
    CloseHandle(token);
  } else {
    started = CreateProcessW(nullptr, mutable_line.data(), nullptr, nullptr, TRUE, flags,
                             nullptr, nullptr, &si, &pi);
  }
  CloseHandle(write);
  if (null_input != INVALID_HANDLE_VALUE) CloseHandle(null_input);
  if (!started) {
    CloseHandle(read);
    result.error = "START_FAILED";
    return result;
  }
  // Everything the command starts dies with it on timeout.
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  if (job) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    AssignProcessToJobObject(job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  std::string bytes;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  char chunk[8192];
  const auto drain = [&] {
    DWORD available = 0;
    while (PeekNamedPipe(read, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
      DWORD got = 0;
      if (!ReadFile(read, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
      if (bytes.size() < kMaxOutput) bytes.append(chunk, std::min<size_t>(got, kMaxOutput - bytes.size()));
      if (bytes.size() >= kMaxOutput) result.truncated = true;
    }
  };
  for (;;) {
    drain();
    if (WaitForSingleObject(pi.hProcess, 40) == WAIT_OBJECT_0) {
      drain();
      break;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      result.timed_out = true;
      if (job) TerminateJobObject(job, 1);
      else TerminateProcess(pi.hProcess, 1);
      WaitForSingleObject(pi.hProcess, 2000);
      drain();
      break;
    }
  }
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  if (job) CloseHandle(job);
  CloseHandle(read);
  result.exit_code = static_cast<int>(code);
  result.output = ToUtf8(std::move(bytes));
  result.ok = true;
  return result;
}

void RecordRemoteShell(const std::string& controller, const std::string& command, bool admin,
                       const RemoteShellResult& result, bool as_service) {
  static std::mutex mutex;
  static std::set<std::string> told;
  const std::wstring path = JournalPath(as_service);
  std::lock_guard lock(mutex);
  {
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
    std::string shown = command.substr(0, 1000);
    for (auto& c : shown)
      if (c == '\r' || c == '\n') c = ' ';
    std::ofstream journal(path, std::ios::app | std::ios::binary);
    journal << stamp << "  " << controller << (admin ? "  [админ]" : "") << "  "
            << (result.ok ? (result.timed_out ? "timeout" : "exit=" + std::to_string(result.exit_code))
                          : result.error)
            << "  " << shown << "\r\n";
  }
  if (!told.insert(controller).second) return;
  std::string pretty;
  const std::string id = controller.rfind("C-", 0) == 0 ? controller.substr(2) : controller;
  for (size_t i = 0; i < id.size(); ++i) {
    if (i && (id.size() - i) % 3 == 0) pretty += ' ';
    pretty += id[i];
  }
  std::wstring title = L"Teleruka \u00b7 выполняются команды";
  std::wstring text = Widen("Оператор с компьютера " + pretty +
                            " выполняет команды на этом компьютере через Teleruka.\n"
                            "Все команды записываются в журнал:\n") + path +
                      Widen("\n\nОтключить оператора можно в окне Teleruka.");
  DWORD response = 0;
  WTSSendMessageW(WTS_CURRENT_SERVER_HANDLE, UserSession(), title.data(),
                  static_cast<DWORD>(title.size() * sizeof(wchar_t)), text.data(),
                  static_cast<DWORD>(text.size() * sizeof(wchar_t)),
                  MB_OK | MB_ICONINFORMATION | MB_TOPMOST, 30, &response, FALSE);
}

}  // namespace crossdesk
