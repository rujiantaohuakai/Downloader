#include "Utils.h"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace Utils {

std::string trim(const std::string& value) {
    const auto begin = std::find_if_not(value.begin(), value.end(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
    });
    const auto end = std::find_if_not(value.rbegin(), value.rend(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
    }).base();

    if (begin >= end) {
        return {};
    }
    return std::string(begin, end);
}

std::string toLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

bool startsWith(const std::string& value, const std::string& prefix) {
    return value.size() >= prefix.size()
           && std::equal(prefix.begin(), prefix.end(), value.begin());
}

bool iequals(const std::string& lhs, const std::string& rhs) {
    return toLower(lhs) == toLower(rhs);
}

std::string formatBytes(long long bytes) {
    if (bytes < 0) {
        return "unknown";
    }

    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    std::size_t unitIndex = 0;
    while (value >= 1024.0 && unitIndex + 1 < sizeof(units) / sizeof(units[0])) {
        value /= 1024.0;
        ++unitIndex;
    }

    std::ostringstream oss;
    if (unitIndex == 0) {
        oss << bytes << ' ' << units[unitIndex];
    } else {
        oss << std::fixed << std::setprecision(2) << value << ' ' << units[unitIndex];
    }
    return oss.str();
}

std::string formatSpeed(double bytesPerSecond) {
    if (bytesPerSecond <= 0.0) {
        return "0 B/s";
    }
    return formatBytes(static_cast<long long>(bytesPerSecond)) + "/s";
}

std::string formatEta(long long seconds) {
    if (seconds < 0) {
        return "--";
    }

    const long long hours = seconds / 3600;
    seconds %= 3600;
    const long long minutes = seconds / 60;
    seconds %= 60;

    std::ostringstream oss;
    if (hours > 0) {
        oss << hours << "h ";
    }
    if (hours > 0 || minutes > 0) {
        oss << minutes << "m ";
    }
    oss << seconds << 's';
    return oss.str();
}

long long parseLongLong(const std::string& value, const std::string& fieldName) {
    try {
        std::size_t parsed = 0;
        const long long result = std::stoll(trim(value), &parsed);
        if (parsed != trim(value).size()) {
            throw std::invalid_argument("trailing data");
        }
        return result;
    } catch (const std::exception&) {
        throw std::runtime_error("invalid integer for " + fieldName + ": " + value);
    }
}

bool parseBool(const std::string& value) {
    const std::string normalized = toLower(trim(value));
    return normalized == "1" || normalized == "true" || normalized == "yes";
}

std::string boolToString(bool value) {
    return value ? "true" : "false";
}

} // namespace Utils
