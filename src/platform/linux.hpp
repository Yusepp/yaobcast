#pragma once
#include <fcntl.h>
#include <unistd.h>

#include <string>
#include <utility>

// Owns an open file or device.
class FileDescriptor {
public:
    FileDescriptor() = default;
    FileDescriptor(const std::string& path, int flags)
        : fd_(::open(path.c_str(), flags | O_CLOEXEC)) {}
    FileDescriptor(FileDescriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    FileDescriptor& operator=(FileDescriptor&& other) noexcept {
        std::swap(fd_, other.fd_);
        return *this;
    }
    ~FileDescriptor() {
        if (fd_ >= 0) ::close(fd_);
    }

    explicit operator bool() const { return fd_ >= 0; }
    int get() const { return fd_; }

private:
    int fd_ = -1;
};
