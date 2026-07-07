#include "UrlParser.h"

#include "Utils.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace {

bool containsWhitespace(const std::string& value) {
    return std::any_of(value.begin(), value.end(), [](unsigned char ch) {
        return std::isspace(ch) != 0;
    });
}

std::string filenameFromPath(const std::string& pathWithQuery) {
    const std::size_t queryPos = pathWithQuery.find('?');
    const std::string path = pathWithQuery.substr(0, queryPos);
    const std::size_t slashPos = path.find_last_of('/');
    if (slashPos == std::string::npos) {
        return path.empty() ? "index.html" : path;
    }
    const std::string filename = path.substr(slashPos + 1);
    return filename.empty() ? "index.html" : filename;
}

int parsePort(const std::string& value) {
    if (value.empty()) {
        throw UrlParseException("URL 端口不能为空。");
    }
    if (!std::all_of(value.begin(), value.end(), [](unsigned char ch) {
            return std::isdigit(ch) != 0;
        })) {
        throw UrlParseException("URL 端口必须是数字。");
    }

    const int port = std::stoi(value);
    if (port <= 0 || port > 65535) {
        throw UrlParseException("URL 端口必须在 1 到 65535 之间。");
    }
    return port;
}

} // namespace

std::string ParsedUrl::hostHeader() const {
    if ((scheme == "http" && port == 80) || (scheme == "https" && port == 443)) {
        return host;
    }
    return host + ":" + std::to_string(port);
}

UrlParseException::UrlParseException(const std::string& message)
    : std::runtime_error(message) {}

ParsedUrl UrlParser::parse(const std::string& input) {
    const std::string url = Utils::trim(input);
    if (url.empty()) {
        throw UrlParseException("URL 不能为空。");
    }
    if (containsWhitespace(url)) {
        throw UrlParseException("URL 中不能包含空白字符。");
    }

    const std::string lower = Utils::toLower(url);
    const std::size_t schemeEnd = lower.find("://");
    if (schemeEnd == std::string::npos) {
        throw UrlParseException("URL 必须包含协议，例如 http:// 或 https://。");
    }

    const std::string scheme = lower.substr(0, schemeEnd);
    if (scheme != "http" && scheme != "https") {
        throw UrlParseException("当前版本只支持 http:// 和 https:// URL。");
    }

    const std::string rest = url.substr(schemeEnd + 3);
    if (rest.empty()) {
        throw UrlParseException("URL 缺少主机名。");
    }

    const std::size_t slashPos = rest.find('/');
    const std::string authority = slashPos == std::string::npos
                                      ? rest
                                      : rest.substr(0, slashPos);
    std::string path = slashPos == std::string::npos ? "/" : rest.substr(slashPos);
    if (path.empty()) {
        path = "/";
    }

    if (authority.empty()) {
        throw UrlParseException("URL 缺少主机名。");
    }

    ParsedUrl parsed;
    parsed.scheme = scheme;
    parsed.port = scheme == "https" ? 443 : 80;
    parsed.path = path;

    const std::size_t colonPos = authority.rfind(':');
    if (colonPos != std::string::npos) {
        parsed.host = authority.substr(0, colonPos);
        parsed.port = parsePort(authority.substr(colonPos + 1));
    } else {
        parsed.host = authority;
    }

    if (parsed.host.empty()) {
        throw UrlParseException("URL 缺少主机名。");
    }
    if (parsed.host.find('/') != std::string::npos) {
        throw UrlParseException("URL 主机名非法。");
    }

    parsed.filename = filenameFromPath(parsed.path);
    return parsed;
}
