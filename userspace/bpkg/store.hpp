// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// The on-disk package store.
//
//   <state>/store/<sha256>-<name>-<version>/tree/...   unpacked files, never modified
//   <state>/store/<sha256>-<name>-<version>/listing    what the sha256 is the hash of
//   <state>/generations/<N>/manifest                   store directories, one per line
//   <state>/generations/<N>/root/...                   symlinks into the store
//   <state>/current -> generations/<N>                 the active generation
//
// Every change builds a complete new generation and then renames one symlink over
// `current`. A crash at any point leaves either the old generation or the new one.
#pragma once
#include "archive.hpp"
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <map>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace brianslinux::pkg {

class PackageStore {
public:
    explicit PackageStore(fs::path state) : state_(fs::absolute(state)) {
        fs::create_directories(state_ / "store");
        fs::create_directories(state_ / "generations");
        lock_fd_ = open((state_ / "lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (lock_fd_ < 0 || flock(lock_fd_, LOCK_EX) != 0) sys_fail("lock " + state_.string());
        if (!fs::is_symlink(state_ / "current")) {
            build_generation(0, {});
            activate(0);
        }
    }
    ~PackageStore() { if (lock_fd_ >= 0) close(lock_fd_); }
    PackageStore(const PackageStore&) = delete;
    PackageStore& operator=(const PackageStore&) = delete;

    using Manifest = std::map<std::string, std::string>; // package name -> store directory name

    [[nodiscard]] unsigned long current() const {
        return std::stoul(fs::read_symlink(state_ / "current").filename().string());
    }

    [[nodiscard]] std::vector<unsigned long> generations() const {
        std::vector<unsigned long> out;
        for (const auto& e : fs::directory_iterator(state_ / "generations")) {
            std::string n = e.path().filename().string();
            if (n.find_first_not_of("0123456789") == std::string::npos) out.push_back(std::stoul(n));
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    [[nodiscard]] Manifest manifest(unsigned long gen) const {
        std::ifstream in(gen_dir(gen) / "manifest");
        if (!in) throw std::runtime_error("no generation " + std::to_string(gen));
        Manifest m;
        for (std::string l; std::getline(in, l);) m[read_meta(l).name] = l;
        return m;
    }

    // Metadata of a package already in the store.
    [[nodiscard]] Package read_meta(const std::string& dir) const {
        std::istringstream in(slurp(state_ / "store" / dir / "listing"));
        std::string meta;
        for (std::string l; std::getline(in, l) && l.find('=') != std::string::npos && l[1] != ' ';) meta += l + "\n";
        Package p;
        parse_meta(p, meta);
        return p;
    }

    // Installs or upgrades all of `pkgs` in one step. Returns the new generation.
    unsigned long install(const std::vector<Package>& pkgs) {
        Manifest m = manifest(current());
        for (const auto& p : pkgs) {
            validate(p);
            m[p.name] = add_to_store(p);
        }
        return commit(m);
    }

    unsigned long remove(const std::vector<std::string>& names) {
        Manifest m = manifest(current());
        for (const auto& n : names)
            if (!m.erase(n)) throw std::runtime_error(n + " is not installed");
        return commit(m);
    }

    // Default: the newest generation older than the current one.
    unsigned long rollback(long target = -1) {
        auto gens = generations();
        unsigned long cur = current(), to;
        if (target >= 0) {
            to = static_cast<unsigned long>(target);
            if (std::find(gens.begin(), gens.end(), to) == gens.end())
                throw std::runtime_error("no generation " + std::to_string(to));
        } else {
            auto it = std::lower_bound(gens.begin(), gens.end(), cur);
            if (it == gens.begin()) throw std::runtime_error("no generation before " + std::to_string(cur));
            to = *--it;
        }
        activate(to);
        return to;
    }

    // Re-hashes every package in the current generation. Returns the problems found.
    [[nodiscard]] std::vector<std::string> verify() const {
        std::vector<std::string> bad;
        for (const auto& [name, dir] : manifest(current())) {
            try {
                Package want = read_meta(dir);
                Package have = package_from_tree(state_ / "store" / dir / "tree", want.name, want.version, want.depends);
                const std::string listing = slurp(state_ / "store" / dir / "listing");
                if (Sha256::of(listing) != dir.substr(0, 64)) {
                    bad.push_back(name + ": listing was modified");
                } else if (have.listing() != listing) {
                    std::set<std::string> expect, found;
                    auto lines = [](const std::string& t, std::set<std::string>& to) {
                        std::istringstream in(t);
                        for (std::string l; std::getline(in, l);) to.insert(l);
                    };
                    lines(listing, expect);
                    lines(have.listing(), found);
                    std::set<std::string> paths;
                    auto path_of = [](const std::string& l) {
                        size_t at = 0;
                        for (int i = 0; i < 3; ++i) at = l.find(' ', at) + 1;
                        return l.substr(at);
                    };
                    for (const auto& l : expect) if (!found.contains(l)) paths.insert(path_of(l));
                    for (const auto& l : found) if (!expect.contains(l)) paths.insert(path_of(l));
                    for (const auto& p : paths) bad.push_back(name + ": " + p + " was changed, added or removed");
                }
            } catch (const std::exception& e) {
                bad.push_back(name + ": " + e.what());
            }
        }
        return bad;
    }

    // Deletes all but the newest `keep` generations (never the current one), and
    // store entries no remaining generation uses. Returns how many of each.
    std::pair<size_t, size_t> gc(size_t keep) {
        size_t ngen = 0, nstore = 0;
        auto gens = generations();
        const unsigned long cur = current();
        for (size_t i = 0; i + keep < gens.size(); ++i) {
            if (gens[i] == cur) continue;
            fs::remove_all(gen_dir(gens[i]));
            ++ngen;
        }
        for (const auto& e : fs::directory_iterator(state_ / "generations")) // left by a crash
            if (e.path().filename().string().starts_with(".tmp-")) fs::remove_all(e.path());
        std::set<std::string> used;
        for (auto g : generations())
            for (const auto& [n, d] : manifest(g)) used.insert(d);
        for (const auto& e : fs::directory_iterator(state_ / "store")) {
            if (used.contains(e.path().filename().string())) continue;
            make_writable(e.path());
            fs::remove_all(e.path());
            ++nstore;
        }
        return {ngen, nstore};
    }

private:
    [[noreturn]] static void sys_fail(const std::string& what) {
        throw std::runtime_error(what + ": " + std::strerror(errno));
    }
    [[nodiscard]] fs::path gen_dir(unsigned long g) const { return state_ / "generations" / std::to_string(g); }

    static void make_writable(const fs::path& dir) {
        std::error_code ec;
        fs::permissions(dir, fs::perms::owner_all, fs::perm_options::add, ec);
        for (const auto& e : fs::recursive_directory_iterator(dir))
            if (e.is_directory() && !e.is_symlink()) fs::permissions(e.path(), fs::perms::owner_all, fs::perm_options::add, ec);
    }

    static void write_file(const fs::path& p, const std::string& data, unsigned mode) {
        int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) sys_fail("create " + p.string());
        for (size_t off = 0; off < data.size();) {
            ssize_t n = write(fd, data.data() + off, data.size() - off);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { close(fd); sys_fail("write " + p.string()); }
            off += static_cast<size_t>(n);
        }
        bool ok = fchmod(fd, static_cast<mode_t>(mode)) == 0;
        ok = close(fd) == 0 && ok;
        if (!ok) sys_fail("write " + p.string());
    }

    // Everything must be on disk before the rename that makes it visible.
    void flush() const {
#ifdef __linux__
        if (syncfs(lock_fd_) != 0) sys_fail("sync " + state_.string());
#else
        sync();
#endif
    }

    std::string add_to_store(const Package& p) {
        const std::string listing = p.listing();
        const std::string dir = Sha256::of(listing) + "-" + p.name + "-" + p.version;
        const fs::path final = state_ / "store" / dir;
        if (fs::exists(final)) return dir;

        const fs::path tmp = state_ / "store" / (".tmp-" + std::to_string(getpid()));
        if (fs::exists(tmp)) { make_writable(tmp); fs::remove_all(tmp); }
        fs::create_directories(tmp / "tree");
        for (const auto& e : p.entries) {
            const fs::path at = tmp / "tree" / e.path;
            fs::create_directories(at.parent_path());
            switch (e.kind) {
            case Entry::Kind::dir:     fs::create_directories(at); break;
            case Entry::Kind::symlink: fs::create_symlink(e.data, at); break;
            case Entry::Kind::file:    write_file(at, e.data, e.mode); break;
            }
        }
        for (auto it = p.entries.rbegin(); it != p.entries.rend(); ++it)
            if (it->kind == Entry::Kind::dir && chmod((tmp / "tree" / it->path).c_str(), static_cast<mode_t>(it->mode)) != 0)
                sys_fail("chmod " + it->path);
        write_file(tmp / "listing", listing, 0444);
        flush();
        fs::rename(tmp, final);
        return dir;
    }

    unsigned long commit(const Manifest& m) {
        for (const auto& [name, dir] : m)
            for (const auto& d : read_meta(dir).depends)
                if (!m.contains(d)) throw std::runtime_error(name + " needs " + d);
        if (m == manifest(current())) return current(); // nothing to do
        const unsigned long next = generations().back() + 1;
        build_generation(next, m);
        activate(next);
        return next;
    }

    void build_generation(unsigned long g, const Manifest& m) {
        const fs::path tmp = state_ / "generations" / (".tmp-" + std::to_string(getpid()));
        fs::remove_all(tmp);
        fs::create_directories(tmp / "root");
        std::string list;
        std::map<std::string, std::string> owner; // path -> package
        for (const auto& [name, dir] : m) {
            list += dir + "\n";
            const fs::path tree = state_ / "store" / dir / "tree";
            for (const auto& e : fs::recursive_directory_iterator(tree)) {
                const std::string rel = e.path().string().substr(tree.string().size() + 1);
                const fs::path at = tmp / "root" / rel;
                if (e.is_directory() && !e.is_symlink()) {
                    if (fs::is_symlink(at)) throw_conflict(rel, name, owner[rel], tmp);
                    fs::create_directories(at);
                } else {
                    if (fs::exists(fs::symlink_status(at))) throw_conflict(rel, name, owner[rel], tmp);
                    fs::create_symlink(e.path(), at);
                }
                owner.emplace(rel, name);
            }
        }
        write_file(tmp / "manifest", list, 0444);
        flush();
        fs::remove_all(gen_dir(g)); // a leftover from a crash before activation, if anything
        fs::rename(tmp, gen_dir(g));
    }

    [[noreturn]] static void throw_conflict(const std::string& path, const std::string& a, const std::string& b,
                                            const fs::path& tmp) {
        fs::remove_all(tmp);
        throw std::runtime_error(path + " is in both " + b + " and " + a);
    }

    void activate(unsigned long g) {
        const fs::path tmp = state_ / ".current.tmp";
        fs::remove(tmp);
        fs::create_symlink(fs::path("generations") / std::to_string(g), tmp);
        flush();
        fs::rename(tmp, state_ / "current"); // the one atomic step
        flush();
    }

    fs::path state_;
    int lock_fd_ = -1;
};

} // namespace brianslinux::pkg
