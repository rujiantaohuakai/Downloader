#pragma once

class Socket {
public:
    explicit Socket(int fd = -1);
    ~Socket();

    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;

    int fd() const;
    bool valid() const;
    int release();
    void close();

private:
    int fd_;
};
