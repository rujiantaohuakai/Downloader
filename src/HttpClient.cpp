#include "HttpClient.h"

#include "Socket.h"
#include "Utils.h"

#include <cerrno>
#include <cstring>
#include <netdb.h>
#include <sstream>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

namespace {

constexpr std::size_t kReadBufferSize = 8192;
constexpr std::size_t kMaxHeaderBytes = 64 * 1024;

class AddrInfo {
public:
    explicit AddrInfo(addrinfo* info) : info_(info) {}
    ~AddrInfo() {
        if (info_ != nullptr) {
            freeaddrinfo(info_);
        }
    }

    AddrInfo(const AddrInfo&) = delete;
    AddrInfo& operator=(const AddrInfo&) = delete;

    addrinfo* get() const {
        return info_;
    }

private:
    addrinfo* info_;
};

Socket connectToHost(const ParsedUrl& url, int timeoutSeconds) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* rawInfo = nullptr;
    const std::string port = std::to_string(url.port);
    const int rc = getaddrinfo(url.host.c_str(), port.c_str(), &hints, &rawInfo);
    if (rc != 0) {
        throw HttpException("DNS 解析失败: " + std::string(gai_strerror(rc)));
    }

    AddrInfo info(rawInfo);
    std::string lastError;
    for (addrinfo* item = info.get(); item != nullptr; item = item->ai_next) {
        Socket socketFd(::socket(item->ai_family, item->ai_socktype, item->ai_protocol));
        if (!socketFd.valid()) {
            lastError = std::strerror(errno);
            continue;
        }

        timeval timeout{};
        timeout.tv_sec = timeoutSeconds;
        timeout.tv_usec = 0;
        setsockopt(socketFd.fd(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(socketFd.fd(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        if (::connect(socketFd.fd(), item->ai_addr, item->ai_addrlen) == 0) {
            return socketFd;
        }
        lastError = std::strerror(errno);
    }

    throw HttpException("连接服务器失败: " + lastError);
}

std::string statusReasonFromLine(const std::string& line) {
    const std::size_t firstSpace = line.find(' ');
    if (firstSpace == std::string::npos) {
        return {};
    }
    const std::size_t secondSpace = line.find(' ', firstSpace + 1);
    if (secondSpace == std::string::npos) {
        return {};
    }
    return Utils::trim(line.substr(secondSpace + 1));
}

} // namespace

HttpException::HttpException(const std::string& message)
    : std::runtime_error(message) {}

std::string HttpResponse::header(const std::string& name) const {
    const auto it = headers.find(Utils::toLower(name));
    if (it == headers.end()) {
        return {};
    }
    return it->second;
}

std::optional<long long> HttpResponse::contentLength() const {
    const std::string value = header("Content-Length");
    if (value.empty()) {
        return std::nullopt;
    }
    try {
        return std::stoll(Utils::trim(value));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool HttpResponse::acceptRangesBytes() const {
    return Utils::iequals(header("Accept-Ranges"), "bytes");
}

bool HttpResponse::isRedirect() const {
    return statusCode == 301 || statusCode == 302;
}

HttpClient::HttpClient(int timeoutSeconds)
    : timeoutSeconds_(timeoutSeconds) {}

HttpResponse HttpClient::head(const ParsedUrl& url) const {
    return request(url, "HEAD", std::nullopt, nullptr);
}

HttpResponse HttpClient::get(const ParsedUrl& url, const DataCallback& onData) const {
    return request(url, "GET", std::nullopt, onData);
}

HttpResponse HttpClient::getRange(const ParsedUrl& url,
                                  long long start,
                                  long long end,
                                  const DataCallback& onData) const {
    return request(url, "GET", std::optional<HttpRange>(HttpRange{start, end}), onData);
}

HttpResponse HttpClient::request(const ParsedUrl& url,
                                 const std::string& method,
                                 const std::optional<HttpRange>& range,
                                 const DataCallback& onData) const {
    Socket socketFd = connectToHost(url, timeoutSeconds_);
    sendAll(socketFd.fd(), buildRequest(url, method, range));

    HeaderReadResult headerResult = readHeaders(socketFd.fd());
    HttpResponse response = headerResult.response;

    if (method == "HEAD" || !onData) {
        return response;
    }

    const bool canStreamBody = range.has_value()
                                   ? response.statusCode == 206
                                   : response.statusCode == 200;
    if (!canStreamBody) {
        return response;
    }

    if (!headerResult.bodyPrefix.empty()) {
        if (!onData(headerResult.bodyPrefix.data(), headerResult.bodyPrefix.size())) {
            return response;
        }
    }

    char buffer[kReadBufferSize];
    while (true) {
        const ssize_t received = ::recv(socketFd.fd(), buffer, sizeof(buffer), 0);
        if (received == 0) {
            break;
        }
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw HttpException("读取 HTTP 响应失败: " + std::string(std::strerror(errno)));
        }
        if (!onData(buffer, static_cast<std::size_t>(received))) {
            break;
        }
    }

    return response;
}

HttpClient::HeaderReadResult HttpClient::readHeaders(int fd) const {
    std::string buffer;
    buffer.reserve(kReadBufferSize);
    char chunk[kReadBufferSize];

    std::size_t headerEnd = std::string::npos;
    while (headerEnd == std::string::npos) {
        const ssize_t received = ::recv(fd, chunk, sizeof(chunk), 0);
        if (received == 0) {
            throw HttpException("服务器在响应头完成前关闭连接。");
        }
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw HttpException("读取 HTTP 响应头失败: " + std::string(std::strerror(errno)));
        }

        buffer.append(chunk, static_cast<std::size_t>(received));
        if (buffer.size() > kMaxHeaderBytes) {
            throw HttpException("HTTP 响应头过大。");
        }
        headerEnd = buffer.find("\r\n\r\n");
    }

    HeaderReadResult result;
    const std::size_t bodyStart = headerEnd + 4;
    result.response = parseHeaderText(buffer.substr(0, bodyStart));
    result.bodyPrefix.assign(buffer.begin() + static_cast<std::ptrdiff_t>(bodyStart), buffer.end());
    return result;
}

HttpResponse HttpClient::parseHeaderText(const std::string& headerText) {
    std::istringstream stream(headerText);
    std::string line;
    if (!std::getline(stream, line)) {
        throw HttpException("HTTP 响应头为空。");
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }

    std::istringstream statusStream(line);
    std::string httpVersion;
    int statusCode = 0;
    statusStream >> httpVersion >> statusCode;
    if (httpVersion.find("HTTP/") != 0 || statusCode == 0) {
        throw HttpException("非法 HTTP 状态行: " + line);
    }

    HttpResponse response;
    response.statusCode = statusCode;
    response.reason = statusReasonFromLine(line);
    response.rawHeaders = headerText;

    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            break;
        }

        const std::size_t colonPos = line.find(':');
        if (colonPos == std::string::npos) {
            continue;
        }
        const std::string key = Utils::toLower(Utils::trim(line.substr(0, colonPos)));
        const std::string value = Utils::trim(line.substr(colonPos + 1));
        response.headers[key] = value;
    }

    return response;
}

std::string HttpClient::buildRequest(const ParsedUrl& url,
                                     const std::string& method,
                                     const std::optional<HttpRange>& range) {
    std::ostringstream request;
    request << method << ' ' << url.path << " HTTP/1.1\r\n";
    request << "Host: " << url.hostHeader() << "\r\n";
    request << "User-Agent: cpp-downloader/1.0\r\n";
    request << "Accept: */*\r\n";
    if (range.has_value()) {
        // HTTP Range 请求：每个下载块只请求自己负责的 byte 区间。
        request << "Range: bytes=" << range->start << '-' << range->end << "\r\n";
    }
    request << "Connection: close\r\n\r\n";
    return request.str();
}

void HttpClient::sendAll(int fd, const std::string& data) {
    const char* cursor = data.data();
    std::size_t remaining = data.size();
    while (remaining > 0) {
        const ssize_t sent = ::send(fd, cursor, remaining, 0);
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw HttpException("发送 HTTP 请求失败: " + std::string(std::strerror(errno)));
        }
        if (sent == 0) {
            throw HttpException("发送 HTTP 请求失败: 连接已关闭。");
        }
        cursor += sent;
        remaining -= static_cast<std::size_t>(sent);
    }
}
