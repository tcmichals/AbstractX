/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Printing that never holds up the program ([SPEC-LINUX-OUT-01])
 */
#ifndef TARGETS_LINUX_ABSTRACTX_OUTPUT_PROCESS_HPP
#define TARGETS_LINUX_ABSTRACTX_OUTPUT_PROCESS_HPP

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <initializer_list>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace abstractx::target::linux_out {
namespace detail {
inline const char* g_variable = nullptr;    // names the helper's process number; set once, before other threads

inline bool is_pipe(int fd) noexcept { struct stat s; return ::fstat(fd, &s) == 0 && S_ISFIFO(s.st_mode); }
inline bool same_place(int a, int b) noexcept {
    struct stat x, y;
    return ::fstat(a, &x) == 0 && ::fstat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
inline void pass_on(int to, const char* data, ssize_t size) noexcept {   // may wait; if the terminal is gone the text is lost
    while (size > 0) {
        const ssize_t n = ::write(to, data, static_cast<size_t>(size));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) { pollfd p{to, POLLOUT, 0}; (void)::poll(&p, 1, -1); continue; }
        if (n <= 0) return;
        data += n;
        size -= n;
    }
}
// Ends when the last holder of the pipes has ended. Only system calls: it is a copy of a program that may have had threads.
[[noreturn]] inline void helper(const int from[2], const char* name) noexcept {
    for (const int s : {SIGINT, SIGTERM, SIGQUIT, SIGHUP, SIGPIPE}) (void)std::signal(s, SIG_IGN);
    (void)::prctl(PR_SET_NAME, name);
    pollfd p[2] = {{from[0], POLLIN, 0}, {from[1], POLLIN, 0}};
    char text[4096];
    while (p[0].fd >= 0 || p[1].fd >= 0) {
        if (::poll(p, 2, -1) < 0) continue;
        for (int i = 0; i < 2; ++i) {
            if (p[i].fd < 0 || p[i].revents == 0) continue;
            const ssize_t n = ::read(p[i].fd, text, sizeof text);
            if (n > 0) pass_on(i + 1, text, n);
            else if (n == 0 || errno != EINTR) p[i].fd = -1;
        }
    }
    ::_exit(0);
}
inline void last_words() noexcept {         // at exit: the helper gets up to 1 s to write what is still in the pipe
    const char* number = g_variable != nullptr ? std::getenv(g_variable) : nullptr;
    if (number == nullptr) return;
    (void)std::fflush(nullptr);
    (void)::close(1);
    (void)::close(2);
    for (int ms = 0; ms < 1000 && ::waitpid(static_cast<pid_t>(std::atoi(number)), nullptr, WNOHANG) == 0; ++ms) (void)::usleep(1000);
}
}  // namespace detail

// From now on stdout and stderr go through a pipe to a second process, which writes them to where they went before.
// A full pipe loses the text instead of making the writer wait. A process and not a thread: it also writes the last
// words of a program that crashes. Call it before any other thread runs and before anything is printed.
// variable: an environment variable that keeps the helper's process number, so that a program which starts itself
// again (exec) goes on with the same helper. helper_name: the helper's name in ps. SIGPIPE and SIGHUP are ignored
// from then on: a terminal or an ssh connection that goes away does not end the program.
// True: printing never waits. False: it is as it was (no pipe or no process could be made).
// @impl [SPEC-LINUX-OUT-01] targets/linux/SPECIFICATION.md
inline bool divert_output(const char* variable, const char* helper_name) noexcept {
    detail::g_variable = variable;
    (void)std::signal(SIGPIPE, SIG_IGN);
    (void)std::signal(SIGHUP, SIG_IGN);
    (void)std::setvbuf(stdout, nullptr, _IOLBF, 0);
    (void)std::atexit(detail::last_words);
    if (std::getenv(variable) != nullptr && detail::is_pipe(1) && detail::is_pipe(2)) return true;   // started again
    int first[2], second[2] = {-1, -1};
    const bool one = detail::same_place(1, 2);              // then the order of the messages is kept
    if (::pipe2(first, O_CLOEXEC | O_NONBLOCK) != 0) return false;
    if (!one && ::pipe2(second, O_CLOEXEC | O_NONBLOCK) != 0) return false;
    const pid_t child = ::fork();
    if (child < 0) return false;
    if (child == 0) {
        (void)::close(first[1]);
        if (!one) (void)::close(second[1]);
        const int from[2] = {first[0], second[0]};
        detail::helper(from, helper_name);
    }
    if (::dup2(first[1], 1) < 0 || ::dup2(one ? first[1] : second[1], 2) < 0) return false;
    for (const int fd : {first[0], first[1], second[0], second[1]}) {
        if (fd > 2) (void)::close(fd);
    }
    char number[16];
    (void)std::snprintf(number, sizeof number, "%d", static_cast<int>(child));
    (void)::setenv(variable, number, 1);
    return true;
}

} // namespace abstractx::target::linux_out

#endif
