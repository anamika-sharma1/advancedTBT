#pragma once

// Read-only memory-mapped file. A full NASDAQ ITCH day is 5-10 GB; mmap
// lets the parser walk it as one big byte array with no read() copies
// into a user buffer, and the kernel handles readahead.

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace feed {

class MappedFile {
public:
    explicit MappedFile(const std::string& path) {
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) throw std::runtime_error("cannot open " + path);
        struct stat st {};
        if (::fstat(fd_, &st) != 0) throw std::runtime_error("cannot stat " + path);
        size_ = static_cast<std::size_t>(st.st_size);
        if (size_ == 0) return;
        void* p = ::mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd_, 0);
        if (p == MAP_FAILED) throw std::runtime_error("mmap failed for " + path);
        data_ = static_cast<const std::uint8_t*>(p);
        ::madvise(p, size_, MADV_SEQUENTIAL);
    }

    ~MappedFile() {
        if (data_) ::munmap(const_cast<std::uint8_t*>(data_), size_);
        if (fd_ >= 0) ::close(fd_);
    }

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;

    // Touch every page so the benchmark measures parsing, not disk I/O.
    std::uint64_t prefault() const {
        std::uint64_t sum = 0;
        for (std::size_t i = 0; i < size_; i += 4096) sum += data_[i];
        return sum;
    }

    const std::uint8_t* data() const { return data_; }
    std::size_t size() const { return size_; }

private:
    int                 fd_   = -1;
    const std::uint8_t* data_ = nullptr;
    std::size_t         size_ = 0;
};

}  // namespace feed
