// Teleruka account: sign-in from the app (https://teleruka.ru/api/app/*).

#ifndef _TELERUKA_ACCOUNT_CLIENT_H_
#define _TELERUKA_ACCOUNT_CLIENT_H_

#include <filesystem>
#include <string>

namespace crossdesk::account {

inline constexpr char kAccountHost[] = "teleruka.ru";

struct Profile {
  std::string name;
  std::string email;
  std::string plan_id;
  std::string plan_name;
  // ISO date of the paid period end; empty for the free plan.
  std::string until;
  int daily_hours = 0;
  int max_computers = 0;
  // Connection time already used today (Moscow day), seconds.
  int used_today_sec = 0;
};

struct Result {
  bool ok = false;
  // HTTP status; 0 when the server could not be reached.
  int status = 0;
  std::string token;
  Profile profile;
  // Text for the user, in Russian.
  std::string error;
};

Result Login(const std::string& email, const std::string& password,
             const std::string& device_id, const std::string& device_name);
Result Me(const std::string& token);

// Sign-in through the site (device code): the app opens verification_url in
// the browser and polls until the user approves it there.
struct DeviceCode {
  bool ok = false;
  std::string device_code;
  std::string user_code;
  std::string verification_url;
  int interval = 2;
  int expires_in = 600;
  std::string error;
};
DeviceCode StartDeviceLogin(const std::string& device_id, const std::string& device_name);
// ok=true with a token once approved; status "pending", "denied" or "expired" otherwise.
Result PollDeviceLogin(const std::string& device_code, std::string* status);
void Logout(const std::string& token);

// The token is kept encrypted for the current Windows user (DPAPI).
bool SaveToken(const std::filesystem::path& config_dir, const std::string& token);
std::string LoadToken(const std::filesystem::path& config_dir);
void ForgetToken(const std::filesystem::path& config_dir);

// "Личный · до 10.01.2027", "Бесплатный · 3 ч в сутки".
std::string PlanSummary(const Profile& profile);

}  // namespace crossdesk::account

#endif
