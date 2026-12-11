// Teleruka: commands run on this computer at a controller's request.
// Allowed only when the person here ticked «Командная строка» in the access
// request («С правами администратора» for elevated commands).
#ifndef _REMOTE_SHELL_H_
#define _REMOTE_SHELL_H_

#include <string>

namespace crossdesk {

struct RemoteShellResult {
  bool ok = false;
  std::string error;  // machine-readable code when !ok
  int exit_code = -1;
  std::string output;  // stdout and stderr together, UTF-8
  bool truncated = false;
  bool timed_out = false;
  bool elevated = false;
};

// as_service: this process is the SYSTEM-owned persistent host. Then plain
// commands run as the signed-in user and elevated ones with that user's
// administrator token (or as SYSTEM when the user has none).
RemoteShellResult RunRemoteShell(const std::string& command, bool powershell, bool admin,
                                 int timeout_ms, bool as_service);

// Appends to the journal and, on a controller's first command, tells the
// person at this computer where to find it.
void RecordRemoteShell(const std::string& controller, const std::string& command, bool admin,
                       const RemoteShellResult& result, bool as_service);

}  // namespace crossdesk

#endif
