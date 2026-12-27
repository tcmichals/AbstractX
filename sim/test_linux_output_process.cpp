/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * @verifies [SPEC-LINUX-OUT-01] targets/linux/SPECIFICATION.md
 * divert_output(): a reader that never reads does not hold the program up; what was printed arrives in order, the
 * last words too; a reader that goes away does not end the program; a program that starts itself again keeps its helper.
 * Each printing program is this test started again with the program's name: divert_output() needs a process that
 * has not printed yet.
 */
#undef NDEBUG
#include "abstractx/output_process.hpp"   // first: it must compile with nothing before it

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

using abstractx::target::linux_out::divert_output;

namespace {
constexpr const char* kVariable = "ABX_TEST_OUTPUT_PROCESS";
constexpr const char* kHelperName = "abx_output";

int flood() {                                 // 8 MB, far more than the pipes hold
    if (!divert_output(kVariable, kHelperName)) return 2;
    const auto start = std::chrono::steady_clock::now();
    char line[1024];
    std::memset(line, 'x', sizeof line);
    line[sizeof line - 1] = '\n';
    for (int i = 0; i < 8192; ++i) (void)!::write(1, line, sizeof line);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    return ms < 2000 ? 0 : 3;
}
int lines() {                                 // a program that prints now and then
    if (!divert_output(kVariable, kHelperName)) return 2;
    for (int i = 0; i < 100; ++i) {
        std::printf("out %d\n", i);
        std::fprintf(stderr, "err %d\n", i);
        (void)::usleep(200);
    }
    std::printf("last words");                // no line end: still in stdio's buffer at exit
    return 0;
}
int slow() {
    if (!divert_output(kVariable, kHelperName)) return 2;
    for (int i = 0; i < 2000; ++i) { std::printf("line %d\n", i); (void)::usleep(500); }
    return 0;
}
int again(const char* self, bool second) {    // starts itself again, as a program does after a setting was changed
    const char* before = std::getenv(kVariable);
    const std::string helper = before != nullptr ? before : "";
    if (!divert_output(kVariable, kHelperName)) return 2;
    if (second) {
        if (helper.empty() || helper != std::getenv(kVariable)) return 4;   // the same helper, not a second one
        std::printf("second run, helper kept\n");
        return 0;
    }
    std::printf("first run\n");
    (void)std::fflush(nullptr);
    (void)::execl(self, self, "again2", static_cast<char*>(nullptr));
    return 5;
}

// Starts this test again as the program `name`, with its stdout and stderr on the write end of `to`
pid_t program(const char* self, const char* name, int to[2]) {
    (void)std::fflush(nullptr);
    const pid_t child = ::fork();
    assert(child >= 0);
    if (child == 0) {
        (void)::unsetenv(kVariable);
        if (::dup2(to[1], 1) < 0 || ::dup2(to[1], 2) < 0) ::_exit(90);
        (void)::close(to[0]);
        (void)::close(to[1]);
        (void)::execl(self, self, name, static_cast<char*>(nullptr));
        ::_exit(91);
    }
    (void)::close(to[1]);
    return child;
}
std::string read_all(int fd) {                // to the end: the helper has ended too
    std::string text;
    char part[65536];
    for (ssize_t n; (n = ::read(fd, part, sizeof part)) > 0;) text.append(part, static_cast<size_t>(n));
    return text;
}
int wait_for(pid_t child, int seconds) {      // its exit code; -1: still running after that time
    for (int ms = 0; ms < seconds * 1000; ++ms) {
        int status = 0;
        if (::waitpid(child, &status, WNOHANG) == child) return WIFEXITED(status) ? WEXITSTATUS(status) : 100 + WTERMSIG(status);
        (void)::usleep(1000);
    }
    return -1;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2) {
        const std::string name = argv[1];
        return name == "flood" ? flood() : name == "lines" ? lines() : name == "slow" ? slow() : again(argv[0], name == "again2");
    }
    const char* self = "/proc/self/exe";
    int to[2];

    // 1. Nobody reads while 8 MB are printed: the program ends in time, and its own clock says printing did not wait
    assert(::pipe(to) == 0);
    pid_t child = program(self, "flood", to);
    assert(wait_for(child, 20) == 0 && "printing into a full pipe did not wait");
    std::string got = read_all(to[0]);
    assert(!got.empty() && got.size() < 8u * 1024 * 1024 && "what did not fit was lost, not waited for");
    (void)::close(to[0]);
    std::printf("[+] 1 8 MB printed with nobody reading: not held up; %zu bytes were passed on later\n", got.size());

    // 2. A reader: everything arrives, stdout and stderr in the order they were printed, and the last words before exit
    assert(::pipe(to) == 0);
    child = program(self, "lines", to);
    got = read_all(to[0]);
    assert(wait_for(child, 10) == 0);
    std::string want;
    for (int i = 0; i < 100; ++i) want += "out " + std::to_string(i) + "\nerr " + std::to_string(i) + "\n";
    assert(got == want + "last words" && "all of it, in the order it was printed");
    (void)::close(to[0]);
    std::puts("[+] 2 with a reader: 200 lines of stdout and stderr in order, and the last words");

    // 3. The reader goes away (a terminal that is closed): the program goes on and ends by itself
    assert(::pipe(to) == 0);
    child = program(self, "slow", to);
    char some[64];
    assert(::read(to[0], some, sizeof some) > 0);
    (void)::close(to[0]);                     // from now on the helper's writes fail
    assert(wait_for(child, 20) == 0 && "not ended by SIGPIPE, not stuck");
    std::puts("[+] 3 the reader went away: the program went on to its end");

    // 4. The program starts itself again: the same helper, and both runs' lines arrive
    assert(::pipe(to) == 0);
    child = program(self, "again", to);
    got = read_all(to[0]);
    assert(wait_for(child, 10) == 0 && got == "first run\nsecond run, helper kept\n");
    (void)::close(to[0]);
    std::puts("[+] 4 started again: one helper for both runs, nothing lost between them");

    std::puts("test_linux_output_process: PASS");
    return 0;
}
