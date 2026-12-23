// Copyright (C) 2026 Tim Michals
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Kernel test for rpmsg_char: removing an endpoint twice (Linux 7.1 crashes, fixed by upstream
// 1f9c2897afb0 "rpmsg: char: Check for ongoing chrdev destroy"). Needs a running co-processor.
//
//   rpmsg_destroy_test               safe: create, open and remove an endpoint of a live co-processor
//   rpmsg_destroy_test --after-stop  opens an endpoint, waits up to 60 s for you to stop the co-processor
//                                    (echo stop > /sys/class/remoteproc/remoteproc0/state), then removes the
//                                    endpoint the kernel already removed. A KERNEL WITHOUT THE FIX CRASHES
//                                    HERE and the board needs a reboot.
//
// Exit code 0: passed. AbstractX itself never makes the second request (async_rpmsg.hpp).
#include <errno.h>
#include <fcntl.h>
#include <linux/rpmsg.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static void node(char *path, size_t len, int i) { snprintf(path, len, "/dev/rpmsg%d", i); }

int main(int argc, char **argv) {
    const int after_stop = argc > 1 && strcmp(argv[1], "--after-stop") == 0;
    char path[32];
    int there[32];
    for (int i = 0; i < 32; ++i) { node(path, sizeof path, i); there[i] = access(path, F_OK) == 0; }

    struct rpmsg_endpoint_info info = {.name = "destroy-test", .src = 0xFFFFFFFFu, .dst = 1024};
    const int ctrl = open("/dev/rpmsg_ctrl0", O_RDWR);
    if (ctrl < 0 || ioctl(ctrl, RPMSG_CREATE_EPT_IOCTL, &info) != 0) { perror("create endpoint"); return 2; }
    close(ctrl);

    int fd = -1;
    for (int i = 0; i < 32 && fd < 0; ++i) {
        node(path, sizeof path, i);
        if (!there[i] && access(path, F_OK) == 0) fd = open(path, O_RDWR | O_NONBLOCK);
    }
    if (fd < 0) { perror("open endpoint"); return 2; }
    printf("%s open\n", path);

    struct pollfd p = {.fd = fd, .events = 0};
    if (after_stop) {
        puts("stop the co-processor now");
        fflush(stdout);
        int gone = 0;
        for (int i = 0; i < 6000 && !gone; ++i) {
            gone = poll(&p, 1, 0) > 0 && (p.revents & POLLERR);
            usleep(10000);
        }
        if (!gone) { puts("FAIL: the co-processor was not stopped"); return 2; }
        puts("endpoint gone, removing it again");
        fflush(stdout);
        sync();
    }
    const int rc = ioctl(fd, RPMSG_DESTROY_EPT_IOCTL);
    printf("remove: %d (%s)\n", rc, rc ? strerror(errno) : "ok");
    if (!after_stop && (rc != 0 || access(path, F_OK) == 0)) { puts("FAIL: the device is still there"); return 1; }
    close(fd);
    puts("PASS");
    return 0;
}
