#pragma once

class FileDescriptor {
public:
    explicit FileDescriptor(int fd = -1);
    ~FileDescriptor();

    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;

    FileDescriptor(FileDescriptor&& other) noexcept;
    FileDescriptor& operator=(FileDescriptor&& other) noexcept;

    int fd() const;
    bool valid() const;
    int release();
    void close();

private:
    int fd_;
};
