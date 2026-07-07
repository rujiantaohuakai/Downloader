#include "Connection.h"

#include <cerrno>
#include <cstring>
#include <mutex>
#include <netdb.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace {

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

std::string opensslErrorString() {
    unsigned long error = ERR_get_error();
    if (error == 0) {
        return "no OpenSSL error detail";
    }

    std::ostringstream oss;
    bool first = true;
    while (error != 0) {
        char buffer[256];
        ERR_error_string_n(error, buffer, sizeof(buffer));
        if (!first) {
            oss << "; ";
        }
        oss << buffer;
        first = false;
        error = ERR_get_error();
    }
    return oss.str();
}

void initializeOpenSsl() {
    static std::once_flag once;
    static bool initialized = false;
    static std::string errorMessage;

    std::call_once(once, []() {
        if (OPENSSL_init_ssl(OPENSSL_INIT_LOAD_SSL_STRINGS
                                 | OPENSSL_INIT_LOAD_CRYPTO_STRINGS,
                             nullptr)
            != 1) {
            errorMessage = "OpenSSL initialization failed: " + opensslErrorString();
            return;
        }
        initialized = true;
    });

    if (!initialized) {
        throw ConnectionException(errorMessage.empty()
                                      ? "OpenSSL initialization failed"
                                      : errorMessage);
    }
}

Socket connectSocket(const std::string& host, int port, int timeoutSeconds) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* rawInfo = nullptr;
    const std::string portText = std::to_string(port);
    const int rc = getaddrinfo(host.c_str(), portText.c_str(), &hints, &rawInfo);
    if (rc != 0) {
        throw ConnectionException("DNS lookup failed: " + std::string(gai_strerror(rc)));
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

    throw ConnectionException("TCP connection failed: " + lastError);
}

std::string sslIoError(SSL* ssl, int rc, const std::string& operation) {
    const int error = SSL_get_error(ssl, rc);
    if (error == SSL_ERROR_SYSCALL) {
        if (errno != 0) {
            return operation + " failed: " + std::string(std::strerror(errno));
        }
        return operation + " failed: connection closed unexpectedly";
    }
    if (error == SSL_ERROR_SSL) {
        return operation + " failed: " + opensslErrorString();
    }
    return operation + " failed: SSL error " + std::to_string(error);
}

} // namespace

ConnectionException::ConnectionException(const std::string& message)
    : std::runtime_error(message) {}

TcpConnection::TcpConnection(int timeoutSeconds)
    : timeoutSeconds_(timeoutSeconds) {}

TcpConnection::~TcpConnection() {
    close();
}

void TcpConnection::connectTo(const std::string& host, int port) {
    socket_ = connectSocket(host, port, timeoutSeconds_);
}

ssize_t TcpConnection::read(char* buffer, std::size_t size) {
    while (true) {
        const ssize_t received = ::recv(socket_.fd(), buffer, size, 0);
        if (received < 0 && errno == EINTR) {
            continue;
        }
        if (received < 0) {
            throw ConnectionException("TCP read failed: " + std::string(std::strerror(errno)));
        }
        return received;
    }
}

ssize_t TcpConnection::write(const char* buffer, std::size_t size) {
    while (true) {
        const ssize_t sent = ::send(socket_.fd(), buffer, size, 0);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent < 0) {
            throw ConnectionException("TCP write failed: " + std::string(std::strerror(errno)));
        }
        return sent;
    }
}

void TcpConnection::close() {
    socket_.close();
}

int TcpConnection::fd() const {
    return socket_.fd();
}

TlsConnection::TlsConnection(int timeoutSeconds)
    : timeoutSeconds_(timeoutSeconds), ctx_(nullptr), ssl_(nullptr) {}

TlsConnection::~TlsConnection() {
    close();
}

void TlsConnection::connectTo(const std::string& host, int port) {
    close();
    initializeOpenSsl();

    socket_ = connectSocket(host, port, timeoutSeconds_);

    ctx_ = SSL_CTX_new(TLS_client_method());
    if (ctx_ == nullptr) {
        throw ConnectionException("SSL_CTX creation failed: " + opensslErrorString());
    }

    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
    if (SSL_CTX_set_default_verify_paths(ctx_) != 1) {
        throw ConnectionException("CA default verify paths loading failed: "
                                  + opensslErrorString());
    }

    ssl_ = SSL_new(ctx_);
    if (ssl_ == nullptr) {
        throw ConnectionException("SSL object creation failed: " + opensslErrorString());
    }

    if (SSL_set_fd(ssl_, socket_.fd()) != 1) {
        throw ConnectionException("SSL_set_fd failed: " + opensslErrorString());
    }

    // SNI is required by many virtual-hosted HTTPS servers to return the
    // correct certificate during TLS handshake.
    if (SSL_set_tlsext_host_name(ssl_, host.c_str()) != 1) {
        throw ConnectionException("TLS SNI setup failed: " + opensslErrorString());
    }

    const int connectResult = SSL_connect(ssl_);
    if (connectResult != 1) {
        throw ConnectionException(sslIoError(ssl_, connectResult, "TLS handshake"));
    }

    const long verifyResult = SSL_get_verify_result(ssl_);
    if (verifyResult != X509_V_OK) {
        throw ConnectionException("TLS certificate verification failed: "
                                  + std::string(X509_verify_cert_error_string(verifyResult)));
    }

    X509* cert = SSL_get_peer_certificate(ssl_);
    if (cert == nullptr) {
        throw ConnectionException("TLS certificate verification failed: no peer certificate");
    }

    const int hostOk = X509_check_host(cert, host.c_str(), host.size(), 0, nullptr);
    X509_free(cert);
    if (hostOk != 1) {
        throw ConnectionException("TLS hostname verification failed");
    }
}

ssize_t TlsConnection::read(char* buffer, std::size_t size) {
    while (true) {
        const int rc = SSL_read(ssl_, buffer, static_cast<int>(size));
        if (rc > 0) {
            return rc;
        }

        const int error = SSL_get_error(ssl_, rc);
        if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
            continue;
        }
        if (error == SSL_ERROR_ZERO_RETURN) {
            return 0;
        }

        throw ConnectionException(sslIoError(ssl_, rc, "SSL_read"));
    }
}

ssize_t TlsConnection::write(const char* buffer, std::size_t size) {
    while (true) {
        const int rc = SSL_write(ssl_, buffer, static_cast<int>(size));
        if (rc > 0) {
            return rc;
        }

        const int error = SSL_get_error(ssl_, rc);
        if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
            continue;
        }

        throw ConnectionException(sslIoError(ssl_, rc, "SSL_write"));
    }
}

void TlsConnection::close() {
    if (ssl_ != nullptr) {
        SSL_shutdown(ssl_);
        SSL_free(ssl_);
        ssl_ = nullptr;
    }
    if (ctx_ != nullptr) {
        SSL_CTX_free(ctx_);
        ctx_ = nullptr;
    }
    socket_.close();
}

std::unique_ptr<IConnection> ConnectionFactory::create(const ParsedUrl& url,
                                                       int timeoutSeconds) {
    if (url.scheme == "http") {
        return std::make_unique<TcpConnection>(timeoutSeconds);
    }
    if (url.scheme == "https") {
        return std::make_unique<TlsConnection>(timeoutSeconds);
    }
    throw ConnectionException("Unsupported URL scheme: " + url.scheme);
}
