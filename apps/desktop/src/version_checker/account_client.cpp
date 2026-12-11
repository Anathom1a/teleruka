#include "account_client.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>
#include <vector>

#include "rd_log.h"

#ifdef _WIN32
#include <windows.h>
#include <wincrypt.h>
#endif

namespace crossdesk::account {
namespace {

using nlohmann::json;

httplib::Client MakeClient() {
  httplib::Client cli(std::string("https://") + kAccountHost);
  cli.set_connection_timeout(8);
  cli.set_read_timeout(15);
  cli.set_write_timeout(8);
  return cli;
}

Profile ParseProfile(const json& j) {
  Profile p;
  if (auto u = j.find("user"); u != j.end() && u->is_object()) {
    p.name = u->value("name", "");
    p.email = u->value("email", "");
  }
  if (auto pl = j.find("plan"); pl != j.end() && pl->is_object()) {
    p.plan_id = pl->value("id", "");
    p.plan_name = pl->value("name", "");
    p.daily_hours = pl->value("dailyHours", 0);
    p.max_computers = pl->value("maxComputers", 0);
    p.used_today_sec = pl->value("usedTodaySec", 0);
    if (auto until = pl->find("until"); until != pl->end() && until->is_string()) p.until = *until;
  }
  return p;
}

Result Fail(const httplib::Result& res) {
  Result r;
  if (!res) {
    LOG_WARN("Account request failed: {}", httplib::to_string(res.error()));
    r.error = "Нет связи с teleruka.ru. Проверьте интернет и попробуйте ещё раз.";
    return r;
  }
  r.status = res->status;
  if (res->status == 401) {
    r.error = "Неверная почта или пароль.";
  } else if (res->status == 429) {
    r.error = "Слишком много попыток. Подождите несколько минут.";
  } else {
    r.error = "Сервер ответил ошибкой " + std::to_string(res->status) + ". Попробуйте позже.";
  }
  return r;
}

std::filesystem::path TokenFile(const std::filesystem::path& dir) { return dir / "account.bin"; }

}  // namespace

Result Login(const std::string& email, const std::string& password,
             const std::string& device_id, const std::string& device_name) {
  auto cli = MakeClient();
  const json body = {{"email", email}, {"password", password},
                     {"deviceId", device_id}, {"deviceName", device_name}};
  auto res = cli.Post("/api/app/login", body.dump(), "application/json");
  if (!res || res->status != 200) return Fail(res);
  Result r;
  r.status = 200;
  try {
    const auto j = json::parse(res->body);
    r.token = j.value("token", "");
    r.profile = ParseProfile(j);
    r.ok = !r.token.empty();
  } catch (const std::exception&) {
  }
  if (!r.ok) r.error = "Сервер прислал непонятный ответ. Попробуйте позже.";
  return r;
}

Result Me(const std::string& token) {
  auto cli = MakeClient();
  auto res = cli.Get("/api/app/me", {{"Authorization", "Bearer " + token}});
  if (!res || res->status != 200) return Fail(res);
  Result r;
  r.status = 200;
  try {
    r.profile = ParseProfile(json::parse(res->body));
    r.ok = true;
  } catch (const std::exception&) {
    r.error = "Сервер прислал непонятный ответ. Попробуйте позже.";
  }
  return r;
}

DeviceCode StartDeviceLogin(const std::string& device_id, const std::string& device_name) {
  auto cli = MakeClient();
  const json body = {{"deviceId", device_id}, {"deviceName", device_name}};
  auto res = cli.Post("/api/app/device", body.dump(), "application/json");
  DeviceCode d;
  if (!res || res->status != 200) {
    d.error = Fail(res).error;
    return d;
  }
  try {
    const auto j = json::parse(res->body);
    d.device_code = j.value("deviceCode", "");
    d.user_code = j.value("userCode", "");
    d.verification_url = j.value("verificationUrl", "");
    d.interval = std::max(1, j.value("interval", 2));
    d.expires_in = j.value("expiresIn", 600);
    d.ok = !d.device_code.empty() && d.verification_url.rfind("https://", 0) == 0;
  } catch (const std::exception&) {
  }
  if (!d.ok) d.error = "Сервер прислал непонятный ответ. Попробуйте позже.";
  return d;
}

Result PollDeviceLogin(const std::string& device_code, std::string* status) {
  auto cli = MakeClient();
  const json body = {{"deviceCode", device_code}};
  auto res = cli.Post("/api/app/device/token", body.dump(), "application/json");
  *status = "pending";  // Network hiccups keep waiting.
  if (!res || res->status != 200) return Fail(res);
  Result r;
  r.status = 200;
  try {
    const auto j = json::parse(res->body);
    *status = j.value("status", "expired");
    if (*status == "ok") {
      r.token = j.value("token", "");
      r.profile = ParseProfile(j);
      r.ok = !r.token.empty();
    }
  } catch (const std::exception&) {
    *status = "expired";
  }
  return r;
}

void Logout(const std::string& token) {
  auto cli = MakeClient();
  cli.Post("/api/app/logout", {{"Authorization", "Bearer " + token}}, "", "application/json");
}

bool SaveToken(const std::filesystem::path& config_dir, const std::string& token) {
  std::vector<unsigned char> data(token.begin(), token.end());
#ifdef _WIN32
  DATA_BLOB in{static_cast<DWORD>(data.size()), data.data()}, out{};
  if (!CryptProtectData(&in, L"Teleruka account", nullptr, nullptr, nullptr,
                        CRYPTPROTECT_UI_FORBIDDEN, &out)) {
    return false;
  }
  data.assign(out.pbData, out.pbData + out.cbData);
  LocalFree(out.pbData);
#endif
  std::error_code ec;
  std::filesystem::create_directories(config_dir, ec);
  std::ofstream f(TokenFile(config_dir), std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
  return static_cast<bool>(f);
}

std::string LoadToken(const std::filesystem::path& config_dir) {
  std::ifstream f(TokenFile(config_dir), std::ios::binary);
  if (!f) return {};
  std::vector<unsigned char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (data.empty() || data.size() > 4096) return {};
#ifdef _WIN32
  DATA_BLOB in{static_cast<DWORD>(data.size()), data.data()}, out{};
  if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
    return {};
  }
  std::string token(reinterpret_cast<const char*>(out.pbData), out.cbData);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return token;
#else
  return std::string(data.begin(), data.end());
#endif
}

void ForgetToken(const std::filesystem::path& config_dir) {
  std::error_code ec;
  std::filesystem::remove(TokenFile(config_dir), ec);
}

std::string PlanSummary(const Profile& p) {
  std::string s = p.plan_name.empty() ? "Бесплатный" : p.plan_name;
  if (p.until.size() >= 10) {
    // 2027-01-10T... -> 10.01.2027
    s += " · до " + p.until.substr(8, 2) + "." + p.until.substr(5, 2) + "." + p.until.substr(0, 4);
  } else if (p.daily_hours > 0) {
    const int left = std::max(0, p.daily_hours * 3600 - p.used_today_sec) / 60;
    s += " · сегодня осталось ";
    if (left >= 60) s += std::to_string(left / 60) + " ч ";
    s += std::to_string(left % 60) + " мин";
  }
  return s;
}

}  // namespace crossdesk::account
