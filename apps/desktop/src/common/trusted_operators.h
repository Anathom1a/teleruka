// Teleruka: «Доверять оператору» — подключение по запросу доступа без нажатия «Разрешить».
//
// Хост хранит только SHA-256 ключа, имя и права; оператор хранит сам ключ.
// Ключ выдаётся один раз, когда владелец нажимает «Разрешить» с галочкой
// «Доверять», и приходит оператору вместе с одноразовым паролем.

#ifndef _TELERUKA_TRUSTED_OPERATORS_H_
#define _TELERUKA_TRUSTED_OPERATORS_H_

#include <filesystem>
#include <optional>
#include <string>

namespace crossdesk::trusted_operators {

// Хост. Общий для программы и службы файл (Windows: %ProgramData%\Teleruka).
std::filesystem::path HostStore(const std::filesystem::path& fallback_directory);
// Права доверенного оператора по его ключу или nullopt.
std::optional<int> Find(const std::filesystem::path& store, const std::string& key);
// Новый ключ (64 hex) для оператора с этими правами; пустая строка при ошибке.
std::string Add(const std::filesystem::path& store, const std::string& name, int permissions);
int Count(const std::filesystem::path& store);
bool Clear(const std::filesystem::path& store);

// Оператор: ключи, выданные компьютерами, по номеру компьютера.
std::string OperatorKey(const std::filesystem::path& config_directory, const std::string& device);
void SaveOperatorKey(const std::filesystem::path& config_directory, const std::string& device,
                     const std::string& key);

bool ValidKey(const std::string& key);

}  // namespace crossdesk::trusted_operators

#endif
