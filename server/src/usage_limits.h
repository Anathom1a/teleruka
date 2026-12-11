// Teleruka: free-plan daily connection time.
//
// Once a minute the server reports which controllers (guests) are in an
// active session to the account site; the site adds the minutes to the daily
// total and answers with the controllers that used up their free time today.
// New connections from those controllers are refused until midnight (Moscow
// time); sessions already running are not interrupted.

#ifndef _USAGE_LIMITS_H_
#define _USAGE_LIMITS_H_

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

class TransmissionManager;

class UsageLimits {
 public:
  // Disabled (nullptr) unless TELERUKA_USAGE_URL and TELERUKA_USAGE_SECRET are set.
  static std::unique_ptr<UsageLimits> FromEnv(std::shared_ptr<TransmissionManager> transmissions);

  UsageLimits(std::shared_ptr<TransmissionManager> transmissions, std::string url,
              std::string secret);
  ~UsageLimits();

  bool Blocked(const std::string& guest_id) const;

 private:
  void Run();
  void Report(const std::set<std::string>& active, int seconds);

  std::shared_ptr<TransmissionManager> transmissions_;
  std::string scheme_host_;
  std::string path_;
  std::string secret_;
  mutable std::mutex mutex_;
  std::shared_ptr<const std::set<std::string>> blocked_;
  std::condition_variable stop_cv_;
  std::mutex stop_mutex_;
  bool stop_ = false;
  std::thread thread_;
};

#endif
