#pragma once

#include "Socket.h"
#include "UrlParser.h"

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <sys/types.h>

struct ssl_st;
struct ssl_ctx_st;

class ConnectionException : public std::runtime_error {
public:
    explicit ConnectionException(const std::string& message);
};

class IConnection {
public:
    virtual ~IConnection() = default;

    virtual void connectTo(const std::string& host, int port) = 0;
    virtual ssize_t read(char* buffer, std::size_t size) = 0;
    virtual ssize_t write(const char* buffer, std::size_t size) = 0;
    virtual void close() = 0;
};

class TcpConnection : public IConnection {
public:
    explicit TcpConnection(int timeoutSeconds = 20);
    ~TcpConnection() override;

    TcpConnection(const TcpConnection&) = delete;
    TcpConnection& operator=(const TcpConnection&) = delete;

    void connectTo(const std::string& host, int port) override;
    ssize_t read(char* buffer, std::size_t size) override;
    ssize_t write(const char* buffer, std::size_t size) override;
    void close() override;

protected:
    int fd() const;

private:
    int timeoutSeconds_;
    Socket socket_;
};

class TlsConnection : public IConnection {
public:
    explicit TlsConnection(int timeoutSeconds = 20);
    ~TlsConnection() override;

    TlsConnection(const TlsConnection&) = delete;
    TlsConnection& operator=(const TlsConnection&) = delete;

    void connectTo(const std::string& host, int port) override;
    ssize_t read(char* buffer, std::size_t size) override;
    ssize_t write(const char* buffer, std::size_t size) override;
    void close() override;

private:
    int timeoutSeconds_;
    Socket socket_;
    ssl_ctx_st* ctx_;
    ssl_st* ssl_;
};

class ConnectionFactory {
public:
    static std::unique_ptr<IConnection> create(const ParsedUrl& url,
                                               int timeoutSeconds = 20);
};
