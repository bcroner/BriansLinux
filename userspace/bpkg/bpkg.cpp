// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
#include "store.hpp"
#include <iostream>

using namespace brianslinux::pkg;

namespace {

int usage(int rc) {
    std::cout <<
        "usage: bpkg [--state DIR] COMMAND\n"
        "  build TREE -n NAME -v VERSION [-d DEP]... -o FILE.bpkg\n"
        "  info FILE.bpkg            metadata, id and contents\n"
        "  install FILE.bpkg...      install or upgrade, all in one step\n"
        "  remove NAME...\n"
        "  list                      packages in the current generation\n"
        "  generations               all generations, * marks the current one\n"
        "  rollback [N]              switch to generation N, or the previous one\n"
        "  verify                    re-hash everything that is installed\n"
        "  gc [KEEP]                 keep the newest KEEP generations (default 5), drop the rest\n"
        "\nThe state directory is /var/lib/bpkg, or $BPKG_STATE. Installed files are under\n"
        "<state>/current/root.\n";
    return rc;
}

unsigned long number(const std::string& s) {
    if (s.empty() || s.size() > 9 || s.find_first_not_of("0123456789") != std::string::npos)
        throw std::runtime_error("not a number: " + s);
    return std::stoul(s);
}

int build(const std::vector<std::string>& a) {
    std::string tree, name, version, out;
    std::vector<std::string> deps;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].size() == 2 && a[i][0] == '-') {
            if (i + 1 == a.size()) return usage(2);
            const std::string& v = a[i + 1];
            switch (a[i++][1]) {
            case 'n': name = v; break;
            case 'v': version = v; break;
            case 'd': deps.push_back(v); break;
            case 'o': out = v; break;
            default: return usage(2);
            }
        } else if (tree.empty()) tree = a[i];
        else return usage(2);
    }
    if (tree.empty() || name.empty() || version.empty() || out.empty()) return usage(2);
    Package p = package_from_tree(tree, name, version, deps);
    std::string bytes = serialize(p);
    (void)deserialize(bytes); // prove it can be read back before writing it
    std::ofstream f(out, std::ios::binary);
    f << bytes;
    f.close();
    if (!f) throw std::runtime_error("cannot write " + out);
    std::cout << p.id() << "  " << out << "\n";
    return 0;
}

int run(std::vector<std::string> a) {
    const char* env = std::getenv("BPKG_STATE");
    std::string state = env && *env ? env : "/var/lib/bpkg";
    if (a.size() >= 2 && a[0] == "--state") {
        state = a[1];
        a.erase(a.begin(), a.begin() + 2);
    }
    if (a.empty()) return usage(2);
    const std::string cmd = a[0];
    a.erase(a.begin());

    if (cmd == "--help" || cmd == "help") return usage(0);
    if (cmd == "build") return build(a);
    if (cmd == "info" && a.size() == 1) {
        Package p = deserialize(slurp(a[0]));
        std::cout << "id=" << p.id() << "\n" << p.listing();
        return 0;
    }

    if (cmd == "install" && !a.empty()) {
        std::vector<Package> pkgs;
        for (const auto& f : a) pkgs.push_back(deserialize(slurp(f)));
        std::cout << "generation " << PackageStore(state).install(pkgs) << "\n";
    } else if (cmd == "remove" && !a.empty()) {
        std::cout << "generation " << PackageStore(state).remove(a) << "\n";
    } else if (cmd == "rollback" && a.size() <= 1) {
        std::cout << "generation " << PackageStore(state).rollback(a.empty() ? -1 : static_cast<long>(number(a[0]))) << "\n";
    } else if (cmd == "list" && a.empty()) {
        PackageStore s(state);
        for (const auto& [name, dir] : s.manifest(s.current()))
            std::cout << name << " " << s.read_meta(dir).version << " " << dir.substr(0, 12) << "\n";
    } else if (cmd == "generations" && a.empty()) {
        PackageStore s(state);
        for (auto g : s.generations()) {
            std::cout << (g == s.current() ? "* " : "  ") << g << ":";
            for (const auto& [name, dir] : s.manifest(g)) std::cout << " " << name << "-" << s.read_meta(dir).version;
            std::cout << "\n";
        }
    } else if (cmd == "verify" && a.empty()) {
        auto bad = PackageStore(state).verify();
        for (const auto& b : bad) std::cerr << b << "\n";
        if (!bad.empty()) return 1;
        std::cout << "all packages intact\n";
    } else if (cmd == "gc" && a.size() <= 1) {
        size_t keep = a.empty() ? 5 : number(a[0]);
        if (keep == 0) throw std::runtime_error("gc must keep at least 1 generation");
        auto [g, s] = PackageStore(state).gc(keep);
        std::cout << "removed " << g << " generations and " << s << " store entries\n";
    } else {
        return usage(2);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        return run({argv + 1, argv + argc});
    } catch (const std::exception& e) {
        std::cerr << "bpkg: " << e.what() << "\n";
        return 1;
    }
}
