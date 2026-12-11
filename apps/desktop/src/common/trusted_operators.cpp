#include "trusted_operators.h"

#include <openssl/rand.h>
#include <openssl/sha.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

#include <nlohmann/json.hpp>

#include "private_file.h"

namespace crossdesk::trusted_operators {
namespace {

std::mutex g_mutex;
constexpr size_t kMaxEntries = 64;

std::string Hex(const unsigned char* data, size_t size) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  out.reserve(size * 2);
  for (size_t i = 0; i < size; ++i) {
    out += digits[data[i] >> 4];
    out += digits[data[i] & 15];
  }
  return out;
}

std::string Hash(const std::string& key) {
  unsigned char digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const unsigned char*>(key.data()), key.size(), digest);
  return Hex(digest, sizeof(digest));
}

nlohmann::json Load(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return nlohmann::json::array();
  std::stringstream buffer;
  buffer << in.rdbuf();
  auto j = nlohmann::json::parse(buffer.str(), nullptr, false);
  return j.is_array() ? j : nlohmann::json::array();
}

bool Store(const std::filesystem::path& path, const nlohmann::json& j) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  const auto temporary = path.string() + ".tmp";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << j.dump(1);
    if (!out) return false;
  }
  std::filesystem::rename(temporary, path, ec);
  return !ec;
}

}  // namespace

bool ValidKey(const std::string& key) {
  return key.size() == 64 && key.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::filesystem::path HostStore(const std::filesystem::path& fallback_directory) {
#ifdef _WIN32
  if (const char* data = std::getenv("ProgramData"); data && *data)
    return std::filesystem::path(data) / "Teleruka" / "operators.json";
#endif
  return fallback_directory / "operators.json";
}

std::optional<int> Find(const std::filesystem::path& store, const std::string& key) {
  if (!ValidKey(key)) return std::nullopt;
  std::lock_guard lock(g_mutex);
  const auto hash = Hash(key);
  for (const auto& e : Load(store)) {
    if (e.is_object() && e.value("hash", "") == hash && e.contains("permissions") &&
        e["permissions"].is_number_integer())
      return e["permissions"].get<int>();
  }
  return std::nullopt;
}

std::string Add(const std::filesystem::path& store, const std::string& name, int permissions) {
  unsigned char bytes[32];
  if (RAND_bytes(bytes, sizeof(bytes)) != 1) return {};
  const auto key = Hex(bytes, sizeof(bytes));
  std::lock_guard lock(g_mutex);
  auto list = Load(store);
  if (list.size() >= kMaxEntries) list.erase(list.begin());
  const auto now = std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
  list.push_back({{"hash", Hash(key)}, {"name", name.substr(0, 64)},
                  {"permissions", permissions}, {"created", now}});
  return Store(store, list) ? key : std::string();
}

int Count(const std::filesystem::path& store) {
  std::lock_guard lock(g_mutex);
  return static_cast<int>(Load(store).size());
}

bool Clear(const std::filesystem::path& store) {
  std::lock_guard lock(g_mutex);
  std::error_code ec;
  std::filesystem::remove(store, ec);
  return !ec;
}

std::string OperatorKey(const std::filesystem::path& config_directory, const std::string& device) {
  std::lock_guard lock(g_mutex);
  try {
    auto j = nlohmann::json::parse(private_file::Read(config_directory / "operator_keys.json"),
                                   nullptr, false);
    if (j.is_object() && j.contains(device) && j[device].is_string()) {
      auto key = j[device].get<std::string>();
      if (ValidKey(key)) return key;
    }
  } catch (...) {
  }
  return {};
}

void SaveOperatorKey(const std::filesystem::path& config_directory, const std::string& device,
                     const std::string& key) {
  if (!ValidKey(key) || device.empty() || device.size() > 32) return;
  std::lock_guard lock(g_mutex);
  try {
    nlohmann::json j = nlohmann::json::object();
    try {
      j = nlohmann::json::parse(private_file::Read(config_directory / "operator_keys.json"),
                                nullptr, false);
      if (!j.is_object()) j = nlohmann::json::object();
    } catch (...) {
    }
    j[device] = key;
    private_file::Write(config_directory / "operator_keys.json", j.dump());
  } catch (...) {
  }
}

}  // namespace crossdesk::trusted_operators
