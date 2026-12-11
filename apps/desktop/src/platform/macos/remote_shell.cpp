// Teleruka: команды на этом Mac по запросу оператора (как «Командная строка» в Windows).
// Выполняются в zsh от имени текущего пользователя; права администратора без
// пароля на macOS получить нельзя, поэтому admin отклоняется.
#include "platform/windows/remote_shell.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <vector>

extern char** environ;

namespace crossdesk {
namespace {
constexpr size_t kMaxOutput = 256 * 1024;

std::filesystem::path JournalPath() {
  const char* home = std::getenv("HOME");
  std::filesystem::path dir = std::filesystem::path(home && *home ? home : "/tmp") / "Library" / "Logs" / "Teleruka";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return dir / "commands.log";
}

std::string AppleScriptString(const std::string& text) {
  std::string out = "\"";
  for (char c : text) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + "\"";
}
}  // namespace

RemoteShellResult RunRemoteShell(const std::string& command, bool powershell, bool admin,
                                 int timeout_ms, bool /*as_service*/) {
  RemoteShellResult result;
  if (admin) {
    result.error = "ADMIN_NOT_SUPPORTED";
    return result;
  }
  int pipe_fds[2];
  if (pipe(pipe_fds) != 0) {
    result.error = "SPAWN_FAILED";
    return result;
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDERR_FILENO);
  posix_spawn_file_actions_addclose(&actions, pipe_fds[0]);
  posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
  posix_spawnattr_t attr;
  posix_spawnattr_init(&attr);
  posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
  posix_spawnattr_setpgroup(&attr, 0);
  // «powershell» с Windows-стороны означает «основная оболочка» — здесь zsh.
  const std::string shell = powershell ? "/bin/zsh" : "/bin/sh";
  std::vector<char*> argv = {const_cast<char*>(shell.c_str()), const_cast<char*>("-c"),
                             const_cast<char*>(command.c_str()), nullptr};
  pid_t pid = 0;
  const int spawned = posix_spawn(&pid, shell.c_str(), &actions, &attr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  posix_spawnattr_destroy(&attr);
  close(pipe_fds[1]);
  if (spawned != 0) {
    close(pipe_fds[0]);
    result.error = "SPAWN_FAILED";
    return result;
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  char buffer[8192];
  for (;;) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0) {
      result.timed_out = true;
      kill(-pid, SIGKILL);
      break;
    }
    pollfd p{pipe_fds[0], POLLIN, 0};
    const int ready = poll(&p, 1, static_cast<int>(std::min<long long>(left, 500)));
    if (ready < 0) break;
    if (ready == 0) continue;
    const ssize_t n = read(pipe_fds[0], buffer, sizeof(buffer));
    if (n <= 0) break;
    if (result.output.size() < kMaxOutput)
      result.output.append(buffer, std::min<size_t>(n, kMaxOutput - result.output.size()));
    else
      result.truncated = true;
  }
  close(pipe_fds[0]);
  int status = 0;
  waitpid(pid, &status, 0);
  result.ok = true;
  result.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  return result;
}

void RecordRemoteShell(const std::string& controller, const std::string& command, bool admin,
                       const RemoteShellResult& result, bool /*as_service*/) {
  static std::mutex mutex;
  static std::set<std::string> told;
  const auto path = JournalPath();
  std::lock_guard lock(mutex);
  {
    std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &local);
    std::string shown = command.substr(0, 1000);
    for (auto& c : shown)
      if (c == '\r' || c == '\n') c = ' ';
    std::ofstream journal(path, std::ios::app | std::ios::binary);
    journal << stamp << "  " << controller << (admin ? "  [админ]" : "") << "  "
            << (result.ok ? (result.timed_out ? "timeout" : "exit=" + std::to_string(result.exit_code))
                          : result.error)
            << "  " << shown << "\n";
  }
  if (!told.insert(controller).second) return;
  // Уведомление в Центре уведомлений: человек у Mac видит, что выполняются команды.
  const std::string text = "Оператор выполняет команды на этом Mac через Teleruka. Журнал: " + path.string();
  const std::string script = "display notification " + AppleScriptString(text) +
                             " with title \"Teleruka · выполняются команды\"";
  pid_t pid = 0;
  std::vector<char*> argv = {const_cast<char*>("/usr/bin/osascript"), const_cast<char*>("-e"),
                             const_cast<char*>(script.c_str()), nullptr};
  if (posix_spawn(&pid, "/usr/bin/osascript", nullptr, nullptr, argv.data(), environ) == 0)
    waitpid(pid, nullptr, 0);
}

}  // namespace crossdesk
