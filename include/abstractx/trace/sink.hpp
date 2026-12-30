/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * AbstractX CTF 1.8 Trace Sinks (File, UDP, Shared SRAM, Null)
 * ------------------------------------------------------------
 * Zero-allocation C++ sinks for binary CTF trace packet emission.
 */

#ifndef ABSTRACTX_TRACE_SINK_HPP
#define ABSTRACTX_TRACE_SINK_HPP

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#endif

namespace abstractx::trace {

class ITraceSink {
public:
    virtual ~ITraceSink() = default;
    virtual bool open(const char* target) = 0;
    virtual void write(const uint8_t* data, size_t len) = 0;
    virtual void flush() = 0;
    virtual void close() = 0;
    virtual bool is_open() const noexcept = 0;
    virtual bool failed() const noexcept { return false; }   // data was refused; any thread may ask
};

// Null Sink (No-op)
class NullTraceSink final : public ITraceSink {
public:
    bool open(const char* /*target*/) override { return true; }
    void write(const uint8_t* /*data*/, size_t /*len*/) override {}
    void flush() override {}
    void close() override {}
    bool is_open() const noexcept override { return true; }
};

// File Sink (Babeltrace 2 / Trace Compass binary CTF file sink)
class FileTraceSink final : public ITraceSink {
public:
    FileTraceSink() = default;
    ~FileTraceSink() override { close(); }

    // Hosted only, like UdpTraceSink: on bare metal there is no filesystem, and newlib's
    // fopen links its allocator ([SPEC-E906-MEM-03]).
    // @impl [SPEC-E906-MEM-03] targets/allwinner_e906/SPECIFICATION.md
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
    bool open(const char* target) override {
        close();
        const char* path = (target && target[0] != '\0') ? target : "trace.ctf";
        file_ = std::fopen(path, "wb");
        failed_.store(false, std::memory_order_relaxed);
        if (file_ == nullptr) fail("can not be opened");
        return (file_ != nullptr);
    }

    void write(const uint8_t* data, size_t len) override {
        if (file_ && data && len > 0) {
            if (std::fwrite(data, 1, len, file_) != len) fail("refuses data");
        }
    }

    void flush() override {
        if (file_) {
            if (std::fflush(file_) != 0) fail("refuses data");
        }
    }

    void close() override {
        if (file_) {
            std::fflush(file_);
            std::fclose(file_);
            file_ = nullptr;
        }
    }

    bool is_open() const noexcept override { return file_ != nullptr; }
    bool failed() const noexcept override { return failed_.load(std::memory_order_relaxed); }

private:
    // @impl [SPEC-TRACE-11] docs/DESIGN_SPECIFICATION.md
    void fail(const char* what) {
        // NOLINTNEXTLINE(concurrency-mt-unsafe): strerror() is thread-safe since glibc 2.32; called once per file
        if (!failed_.exchange(true, std::memory_order_relaxed)) std::fprintf(stderr, "trace: the file %s: %s\n", what, std::strerror(errno));
    }
    std::FILE* file_{nullptr};
    std::atomic<bool> failed_{false};   // shared: the writer thread sets it, trace_finish() reads it
#else
    bool open(const char* /*target*/) override { return false; }
    void write(const uint8_t* /*data*/, size_t /*len*/) override {}
    void flush() override {}
    void close() override {}
    bool is_open() const noexcept override { return false; }
#endif
};

// UDP Sink (Network stream to Visualizer Studio on UDP port 9870)
class UdpTraceSink final : public ITraceSink {
public:
    UdpTraceSink() = default;
    ~UdpTraceSink() override { close(); }

    bool open(const char* target) override {
        close();
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) return false;

        // Parse target "IP:PORT" or default to "127.0.0.1:9870"
        char ip_str[64] = "127.0.0.1";
        uint16_t port = 9870;

        if (target && target[0] != '\0') {
            const char* colon = std::strchr(target, ':');
            if (colon) {
                size_t ip_len = static_cast<size_t>(colon - target);
                if (ip_len < sizeof(ip_str)) {
                    std::memcpy(ip_str, target, ip_len);
                    ip_str[ip_len] = '\0';
                }
                port = static_cast<uint16_t>(std::atoi(colon + 1));
            } else {
                std::strncpy(ip_str, target, sizeof(ip_str) - 1);
            }
        }

        std::memset(&dest_addr_, 0, sizeof(dest_addr_));
        dest_addr_.sin_family = AF_INET;
        dest_addr_.sin_port = htons(port);
        if (::inet_pton(AF_INET, ip_str, &dest_addr_.sin_addr) <= 0) {
            dest_addr_.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        }
        is_open_ = true;
        return true;
#else
        (void)target;
        return false;
#endif
    }

    void write(const uint8_t* data, size_t len) override {
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
        if (is_open_ && fd_ >= 0 && data && len > 0) {
            ::sendto(fd_, data, len, 0, reinterpret_cast<const struct sockaddr*>(&dest_addr_), sizeof(dest_addr_));
        }
#else
        (void)data;
        (void)len;
#endif
    }

    void flush() override {}

    void close() override {
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
#endif
        is_open_ = false;
    }

    bool is_open() const noexcept override { return is_open_; }

private:
#if defined(__linux__) || defined(__unix__) || defined(__APPLE__)
    int fd_{-1};
    struct sockaddr_in dest_addr_{};
#endif
    bool is_open_{false};
};

} // namespace abstractx::trace

#endif // ABSTRACTX_TRACE_SINK_HPP
