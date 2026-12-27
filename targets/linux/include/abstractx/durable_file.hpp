/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A file that is replaced as a whole: after a power cut it is the old one or the new one ([SPEC-LINUX-FS-01])
 */
#ifndef TARGETS_LINUX_ABSTRACTX_DURABLE_FILE_HPP
#define TARGETS_LINUX_ABSTRACTX_DURABLE_FILE_HPP

#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace abstractx::target::linux_fs {

// step: the call that failed (a literal), nullptr: done. error: its errno.
struct ReplaceResult {
    const char* step{nullptr};
    int error{0};
    bool ok() const noexcept { return step == nullptr; }
};

// Writes "<path>.new", fsync, rename over path, fsync of the folder. Blocks for as long as the storage takes:
// not for a real-time thread. An error leaves path as it was.
// @impl [SPEC-LINUX-FS-01] targets/linux/SPECIFICATION.md
inline ReplaceResult replace_file(const char* path, const void* data, size_t size) noexcept {
    char fresh[PATH_MAX], folder[PATH_MAX];
    const size_t length = std::strlen(path);
    if (length == 0 || length + 5 > sizeof fresh) return {"path", ENAMETOOLONG};
    (void)std::snprintf(fresh, sizeof fresh, "%s.new", path);
    const char* slash = std::strrchr(path, '/');
    (void)std::snprintf(folder, sizeof folder, "%.*s", slash == nullptr ? 1 : slash == path ? 1 : static_cast<int>(slash - path), slash == nullptr ? "." : path);

    const int fd = ::open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return {"open", errno};
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (size_t at = 0; at < size;) {
        const ssize_t n = ::write(fd, bytes + at, size - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { const int e = n == 0 ? EIO : errno; (void)::close(fd); return {"write", e}; }
        at += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0) { const int e = errno; (void)::close(fd); return {"fsync", e}; }
    if (::close(fd) != 0) return {"close", errno};
    if (::rename(fresh, path) != 0) return {"rename", errno};
    const int dir = ::open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return {"open folder", errno};
    const int synced = ::fsync(dir) == 0 ? 0 : errno;   // the new name is on the storage too
    (void)::close(dir);
    return synced == 0 ? ReplaceResult{} : ReplaceResult{"fsync folder", synced};
}

} // namespace abstractx::target::linux_fs

#endif
