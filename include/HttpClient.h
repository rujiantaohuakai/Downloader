#pragma once

#include "Connection.h"
#include "UrlParser.h"

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

struct HttpRange {
    long long start = 0;
    long long end = 0;
};

struct HttpResponse {
    int statusCode = 0;
    std::string reason;
    std::map<std::string, std::string> headers;
    std::string rawHeaders;

    std::string header(const std::string& name) const;
    std::optional<long long> contentLength() const;
    bool acceptRangesBytes() const;
    bool isRedirect() const;
};

class HttpException : public std::runtime_error {
public:
    explicit HttpException(const std::string& message);
};

class HttpClient {
public:
    using DataCallback = std::function<bool(const char* data, std::size_t size)>;

    explicit HttpClient(int timeoutSeconds = 20);

    HttpResponse head(const ParsedUrl& url) const;
    HttpResponse get(const ParsedUrl& url, const DataCallback& onData) const;
    HttpResponse getRange(const ParsedUrl& url,
                          long long start,
                          long long end,
                          const DataCallback& onData) const;

private:
    struct HeaderReadResult {
        HttpResponse response;
        std::vector<char> bodyPrefix;
    };

    HttpResponse request(const ParsedUrl& url,
                         const std::string& method,
                         const std::optional<HttpRange>& range,
                         const DataCallback& onData) const;

    HeaderReadResult readHeaders(IConnection& connection) const;
    static HttpResponse parseHeaderText(const std::string& headerText);
    static std::string buildRequest(const ParsedUrl& url,
                                    const std::string& method,
                                    const std::optional<HttpRange>& range);
    static void sendAll(IConnection& connection, const std::string& data);

    int timeoutSeconds_;
};
