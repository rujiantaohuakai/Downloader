#pragma once

#include <cstdint>
#include <string>

namespace Utils {

std::string trim(const std::string& value);
std::string toLower(std::string value);
bool startsWith(const std::string& value, const std::string& prefix);
bool iequals(const std::string& lhs, const std::string& rhs);

std::string formatBytes(long long bytes);
std::string formatSpeed(double bytesPerSecond);
std::string formatEta(long long seconds);

long long parseLongLong(const std::string& value, const std::string& fieldName);
bool parseBool(const std::string& value);
std::string boolToString(bool value);

} // namespace Utils
