// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// brians-initctl: talks to a running brians-init over its control socket.
#include <cerrno>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char** argv) {
    std::string run_dir = "/run/brians-init", line;
    int i = 1;
    if (argc > 2 && std::string(argv[1]) == "--run-dir") {
        run_dir = argv[2];
        i = 3;
    }
    for (; i < argc; ++i) line += (line.empty() ? "" : " ") + std::string(argv[i]);
    if (line.empty() || line == "--help") {
        std::cout << "usage: brians-initctl [--run-dir DIR] status\n"
                     "       brians-initctl [--run-dir DIR] start|stop|restart UNIT\n"
                     "       brians-initctl [--run-dir DIR] poweroff|reboot|halt\n";
        return line.empty() ? 2 : 0;
    }
    if (line.size() > 200) return 2;
    line += "\n";

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::string path = run_dir + "/control";
    if (path.size() >= sizeof(addr.sun_path)) return 2;
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        send(fd, line.data(), line.size(), 0) != static_cast<ssize_t>(line.size())) {
        std::cerr << "brians-initctl: " << path << ": " << strerror(errno) << "\n";
        return 1;
    }
    std::string reply;
    char buf[4096];
    for (ssize_t n; (n = read(fd, buf, sizeof(buf))) > 0;) reply.append(buf, static_cast<size_t>(n));
    close(fd);
    if (!reply.starts_with("ok\n")) {
        std::cerr << "brians-initctl: " << (reply.empty() ? "no reply\n" : reply);
        return 1;
    }
    std::cout << reply.substr(3);
    return 0;
}
