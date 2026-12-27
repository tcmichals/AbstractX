/*
 * Copyright (C) 2026 Tim Michals
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * @verifies [SPEC-LINUX-FS-01] targets/linux/SPECIFICATION.md
 * replace_file(): the new content is there, nothing else is left, and each failure names its step and leaves the old file.
 */
#undef NDEBUG
#include "abstractx/durable_file.hpp"   // first: it must compile with nothing before it

#include <cassert>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <sys/resource.h>
#include <sys/stat.h>

using abstractx::target::linux_fs::replace_file;

namespace {
std::string read(const std::string& path) {
    std::string text;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        char part[4096];
        for (size_t n; (n = std::fread(part, 1, sizeof part, f)) > 0;) text.append(part, n);
        (void)std::fclose(f);
    }
    return text;
}
bool there(const std::string& path) { struct stat s; return ::stat(path.c_str(), &s) == 0; }
}  // namespace

int main() {
    char name[] = "/tmp/abx_durable_XXXXXX";
    assert(::mkdtemp(name) != nullptr);
    const std::string dir = name, file = dir + "/settings.bin";

    // 1. New, then replaced by a shorter one: exactly the new bytes, no ".new" left
    const std::string first(100'000, 'a'), second = "short";
    assert(replace_file(file.c_str(), first.data(), first.size()).ok() && read(file) == first);
    assert(replace_file(file.c_str(), second.data(), second.size()).ok() && read(file) == second && !there(file + ".new"));
    assert(replace_file(file.c_str(), nullptr, 0).ok() && read(file).empty());
    assert(replace_file(file.c_str(), second.data(), second.size()).ok());
    std::puts("[+] 1 written and replaced; nothing left beside it");

    // 2. A relative name in the current folder, and one in the root folder's form
    assert(::chdir(dir.c_str()) == 0 && replace_file("plain", "x", 1).ok() && read(dir + "/plain") == "x");
    std::puts("[+] 2 a name without a folder");

    // 3. Each failure names its step, and the old file stays
    auto r = replace_file((dir + "/none/x").c_str(), "y", 1);
    assert(!r.ok() && std::string(r.step) == "open" && r.error == ENOENT);
    assert(::mkdir((dir + "/taken").c_str(), 0755) == 0 && ::mkdir((dir + "/taken/sub").c_str(), 0755) == 0);
    r = replace_file((dir + "/taken").c_str(), "y", 1);          // a folder that is not empty can not be replaced by a file
    assert(!r.ok() && std::string(r.step) == "rename" && there(dir + "/taken/sub"));
    const std::string longer(PATH_MAX, 'n');
    r = replace_file(longer.c_str(), "y", 1);
    assert(!r.ok() && std::string(r.step) == "path");
    assert(!replace_file("", "y", 1).ok());
    const rlimit before = [] { rlimit l{}; assert(getrlimit(RLIMIT_FSIZE, &l) == 0); return l; }();
    (void)std::signal(SIGXFSZ, SIG_IGN);
    const rlimit small{10, before.rlim_max};                     // storage that takes 10 bytes only
    assert(setrlimit(RLIMIT_FSIZE, &small) == 0);
    r = replace_file(file.c_str(), first.data(), first.size());
    assert(setrlimit(RLIMIT_FSIZE, &before) == 0);
    assert(!r.ok() && std::string(r.step) == "write" && r.error == EFBIG && read(file) == second && "the old file is untouched");
    std::puts("[+] 3 no folder, a name that is taken, a name too long, storage that refuses: said, and the old file stays");

    assert(std::system(("rm -rf " + dir).c_str()) == 0);
    std::puts("test_linux_durable_file: PASS");
    return 0;
}
