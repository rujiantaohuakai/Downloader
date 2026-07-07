#pragma once

#include <stdexcept>
#include <string>

struct ParsedUrl {
    std::string scheme;
    std::string host;
    int port = 80;
    std::string path;
    std::string filename;

    std::string hostHeader() const;
};

class UrlParseException : public std::runtime_error {
public:
    explicit UrlParseException(const std::string& message);
};

class UrlParser {
public:
    static ParsedUrl parse(const std::string& url);
    static const char* unsupportedHttpsMessage();
};
