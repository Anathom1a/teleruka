#include "usage_limits.h"

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>

#include "log.h"
#include "transmission_manager.h"

namespace {
constexpr auto kInterval = std::chrono::seconds(60);
}

std::unique_ptr<UsageLimits> UsageLimits::FromEnv(
    std::shared_ptr<TransmissionManager> transmissions) {
  const char* url = std::getenv("TELERUKA_USAGE_URL");
  const char* secret = std::getenv("TELERUKA_USAGE_SECRET");
  if (!url || !*url || !secret || std::string(secret).size() < 16) {
    LOG_INFO("Usage limits disabled: TELERUKA_USAGE_URL/TELERUKA_USAGE_SECRET not set");
    return nullptr;
  }
  return std::make_unique<UsageLimits>(std::move(transmissions), url, secret);
}

UsageLimits::UsageLimits(std::shared_ptr<TransmissionManager> transmissions, std::string url,
                         std::string secret)
    : transmissions_(std::move(transmissions)),
      secret_(std::move(secret)),
      blocked_(std::make_shared<const std::set<std::string>>()) {
  // https://teleruka.ru/api/server/usage -> "https://teleruka.ru" + "/api/server/usage"
  const auto scheme_end = url.find("://");
  const auto path_start = url.find('/', scheme_end == std::string::npos ? 0 : scheme_end + 3);
  scheme_host_ = url.substr(0, path_start);
  path_ = path_start == std::string::npos ? "/" : url.substr(path_start);
  LOG_INFO("Usage limits enabled: {}{}", scheme_host_, path_);
  thread_ = std::thread([this] { Run(); });
}

UsageLimits::~UsageLimits() {
  {
    std::lock_guard lock(stop_mutex_);
    stop_ = true;
  }
  stop_cv_.notify_all();
  if (thread_.joinable()) thread_.join();
}

bool UsageLimits::Blocked(const std::string& guest_id) const {
  std::shared_ptr<const std::set<std::string>> blocked;
  {
    std::lock_guard lock(mutex_);
    blocked = blocked_;
  }
  return blocked->count(guest_id) > 0;
}

void UsageLimits::Run() {
  auto last = std::chrono::steady_clock::now();
  // Fetch the blocked list right away so a restart does not open a gap.
  Report({}, 0);
  for (;;) {
    {
      std::unique_lock lock(stop_mutex_);
      if (stop_cv_.wait_for(lock, kInterval, [this] { return stop_; })) return;
    }
    const auto now = std::chrono::steady_clock::now();
    const int seconds = static_cast<int>(
        std::min<long long>(180, std::chrono::duration_cast<std::chrono::seconds>(now - last).count()));
    last = now;

    std::set<std::string> active;
    for (const auto& t : transmissions_->GetTransmissionSnapshots()) {
      for (const auto& guest : t.guest_ids) {
        // Restored rooms without a live controller connection do not count.
        if (!transmissions_->GetWsHandle(guest).expired()) active.insert(guest);
      }
    }
    Report(active, seconds);
  }
}

void UsageLimits::Report(const std::set<std::string>& active, int seconds) {
  try {
    httplib::Client cli(scheme_host_);
    cli.set_connection_timeout(5);
    cli.set_read_timeout(10);
    cli.set_write_timeout(5);
#ifdef __linux__
    cli.set_ca_cert_path("/etc/ssl/certs/ca-certificates.crt");
#endif
    const nlohmann::json body = {{"seconds", seconds}, {"active", active}};
    auto res = cli.Post(path_, {{"Authorization", "Bearer " + secret_}}, body.dump(),
                        "application/json");
    if (!res) {
      LOG_WARN("Usage report failed: {}", httplib::to_string(res.error()));
      return;
    }
    if (res->status != 200) {
      LOG_WARN("Usage report rejected: HTTP {}", res->status);
      return;
    }
    const auto reply = nlohmann::json::parse(res->body);
    auto blocked = std::make_shared<std::set<std::string>>();
    if (auto it = reply.find("blocked"); it != reply.end() && it->is_array()) {
      for (const auto& id : *it)
        if (id.is_string()) blocked->insert(id.get<std::string>());
    }
    {
      std::lock_guard lock(mutex_);
      blocked_ = std::move(blocked);
    }
  } catch (const std::exception& e) {
    LOG_WARN("Usage report error: {}", e.what());
  }
}
