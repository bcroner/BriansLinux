// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// The .bpkg format: a plain ustar archive whose first member, .BPKG, is the metadata.
// `tar tvf file.bpkg` lists it. The same input tree always gives the same bytes.
#pragma once
#include "sha256.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace brianslinux::pkg {
namespace fs = std::filesystem;

struct Entry {
    enum class Kind { dir, file, symlink } kind = Kind::file;
    std::string path;   // relative, normalised, no ".."
    unsigned    mode = 0644;
    std::string data;   // file contents, or the symlink target
};

struct Package {
    std::string name, version;
    std::vector<std::string> depends; // package names
    std::vector<Entry> entries;       // sorted by path

    // One line per entry; the hash of this text identifies the package.
    [[nodiscard]] std::string listing() const {
        std::ostringstream out;
        out << meta();
        for (const auto& e : entries) {
            char mode[8];
            std::snprintf(mode, sizeof(mode), "%04o", e.mode & 07777u);
            const char k = e.kind == Entry::Kind::dir ? 'd' : e.kind == Entry::Kind::file ? 'f' : 'l';
            out << k << ' ' << mode << ' ' << (k == 'd' ? "-" : Sha256::of(e.data)) << ' ' << e.path << '\n';
        }
        return out.str();
    }
    [[nodiscard]] std::string id() const { return Sha256::of(listing()); }

    [[nodiscard]] std::string meta() const {
        std::string m = "name=" + name + "\nversion=" + version + "\n";
        for (const auto& d : depends) m += "depends=" + d + "\n";
        return m;
    }
};

inline bool valid_token(const std::string& s) {
    return !s.empty() && s.size() <= 64 && s[0] != '.' && s[0] != '-' &&
           s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._+-") == std::string::npos;
}

inline void parse_meta(Package& p, const std::string& text) {
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);) {
        if (l.starts_with("name=")) p.name = l.substr(5);
        else if (l.starts_with("version=")) p.version = l.substr(8);
        else if (l.starts_with("depends=")) p.depends.push_back(l.substr(8));
        else throw std::runtime_error("bad package metadata: " + l);
    }
    if (!valid_token(p.name) || !valid_token(p.version)) throw std::runtime_error("bad package name or version");
    for (const auto& d : p.depends)
        if (!valid_token(d)) throw std::runtime_error("bad dependency name: " + d);
}

// Rejects anything that could land outside the package's own directory.
inline void validate(const Package& p) {
    std::set<std::string> seen, not_dirs;
    for (const auto& e : p.entries) {
        if (e.path.empty() || e.path[0] == '/' || e.path.find_first_of(std::string("\n\\\0", 3)) != std::string::npos)
            throw std::runtime_error("unsafe path in package: " + e.path);
        std::string prefix;
        std::istringstream parts(e.path + "/");
        for (std::string part; std::getline(parts, part, '/');) {
            if (part.empty() || part == "." || part == "..") throw std::runtime_error("unsafe path in package: " + e.path);
            if (!prefix.empty() && not_dirs.contains(prefix))
                throw std::runtime_error("package puts " + e.path + " inside a file or symlink");
            prefix += (prefix.empty() ? "" : "/") + part;
        }
        if (!seen.insert(e.path).second) throw std::runtime_error("duplicate path in package: " + e.path);
        if (e.kind != Entry::Kind::dir) not_dirs.insert(e.path);
        if (e.kind == Entry::Kind::symlink && (e.data.empty() || e.data.size() > 100))
            throw std::runtime_error("bad symlink in package: " + e.path);
    }
    for (const auto& s : seen) // the file may come after what is "inside" it
        for (size_t i = s.find('/'); i != std::string::npos; i = s.find('/', i + 1))
            if (not_dirs.contains(s.substr(0, i))) throw std::runtime_error("package puts " + s + " inside a file or symlink");
}

inline std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + p.string());
    std::ostringstream ss;
    ss << in.rdbuf();
    return std::move(ss).str();
}

inline Package package_from_tree(const fs::path& root, std::string name, std::string version,
                                 std::vector<std::string> depends) {
    Package p{std::move(name), std::move(version), std::move(depends), {}};
    std::sort(p.depends.begin(), p.depends.end());
    if (!fs::is_directory(root)) throw std::runtime_error(root.string() + " is not a directory");
    for (const auto& de : fs::recursive_directory_iterator(root)) {
        Entry e;
        e.path = fs::relative(de.path().parent_path(), root).append(de.path().filename().string()).lexically_normal().generic_string();
        auto st = de.symlink_status();
        e.mode = static_cast<unsigned>(st.permissions()) & 07777u;
        if (fs::is_symlink(st)) {
            e.kind = Entry::Kind::symlink;
            e.mode = 0777;
            e.data = fs::read_symlink(de.path()).string();
        } else if (fs::is_directory(st)) {
            e.kind = Entry::Kind::dir;
        } else if (fs::is_regular_file(st)) {
            e.data = slurp(de.path());
        } else {
            throw std::runtime_error("only files, directories and symlinks can be packaged: " + e.path);
        }
        p.entries.push_back(std::move(e));
    }
    std::sort(p.entries.begin(), p.entries.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    Package check;
    parse_meta(check, p.meta()); // same checks as when reading
    validate(p);
    return p;
}

namespace detail {
inline void put_octal(char* field, size_t width, uint64_t v) {
    std::string s(width - 1, '0');
    for (size_t i = width - 1; i-- > 0 && v;) {
        s[i] = static_cast<char>('0' + (v & 7));
        v >>= 3;
    }
    if (v) throw std::runtime_error("value too large for the archive format");
    std::memcpy(field, s.data(), s.size());
}

inline uint64_t get_octal(const char* field, size_t width) {
    uint64_t v = 0;
    for (size_t i = 0; i < width && field[i] && field[i] != ' '; ++i) {
        if (field[i] < '0' || field[i] > '7') throw std::runtime_error("corrupt archive header");
        v = v * 8 + static_cast<uint64_t>(field[i] - '0');
    }
    return v;
}

inline unsigned header_sum(const char* h) {
    unsigned sum = 0;
    for (size_t i = 0; i < 512; ++i) sum += i >= 148 && i < 156 ? ' ' : static_cast<unsigned char>(h[i]);
    return sum;
}

inline void put_member(std::string& out, const Entry& e) {
    char h[512] = {};
    std::string path = e.path + (e.kind == Entry::Kind::dir ? "/" : "");
    if (path.size() > 100) {
        size_t cut = path.find('/', path.size() - 101);
        if (cut == std::string::npos || cut > 155 || cut + 1 == path.size())
            throw std::runtime_error("path too long to package: " + e.path);
        std::memcpy(h + 345, path.data(), cut);
        path.erase(0, cut + 1);
    }
    std::memcpy(h, path.data(), path.size());
    const bool file = e.kind == Entry::Kind::file;
    put_octal(h + 100, 8, e.mode);
    put_octal(h + 108, 8, 0);
    put_octal(h + 116, 8, 0);
    put_octal(h + 124, 12, file ? e.data.size() : 0);
    put_octal(h + 136, 12, 0);
    h[156] = file ? '0' : e.kind == Entry::Kind::symlink ? '2' : '5';
    if (e.kind == Entry::Kind::symlink) std::memcpy(h + 157, e.data.data(), e.data.size());
    std::memcpy(h + 257, "ustar\00000", 8);
    put_octal(h + 148, 7, header_sum(h));
    h[155] = ' ';
    out.append(h, 512);
    if (file) {
        out += e.data;
        out.append((512 - e.data.size() % 512) % 512, '\0');
    }
}
} // namespace detail

inline std::string serialize(const Package& p) {
    std::string out;
    detail::put_member(out, Entry{Entry::Kind::file, ".BPKG", 0644, p.meta()});
    for (const auto& e : p.entries) detail::put_member(out, e);
    out.append(1024, '\0');
    return out;
}

inline Package deserialize(const std::string& bytes) {
    Package p;
    size_t off = 0;
    bool first = true;
    while (true) {
        if (off + 512 > bytes.size()) throw std::runtime_error("truncated package");
        const char* h = bytes.data() + off;
        if (std::all_of(h, h + 512, [](char c) { return c == 0; })) break;
        off += 512;
        if (std::memcmp(h + 257, "ustar", 5) != 0 || detail::get_octal(h + 148, 8) != detail::header_sum(h))
            throw std::runtime_error("corrupt archive header");
        Entry e;
        auto text = [&](size_t at, size_t max) { return std::string(h + at, strnlen(h + at, max)); };
        std::string prefix = text(345, 155);
        e.path = (prefix.empty() ? "" : prefix + "/") + text(0, 100);
        e.mode = static_cast<unsigned>(detail::get_octal(h + 100, 8)) & 07777u;
        uint64_t size = detail::get_octal(h + 124, 12);
        if (h[156] == '0') {
            if (size > bytes.size() - off) throw std::runtime_error("truncated package");
            e.data = bytes.substr(off, size);
            off += size + (512 - size % 512) % 512;
        } else if (h[156] == '2') {
            e.kind = Entry::Kind::symlink;
            e.data = text(157, 100);
        } else if (h[156] == '5') {
            e.kind = Entry::Kind::dir;
            if (e.path.ends_with('/')) e.path.pop_back();
        } else {
            throw std::runtime_error("unsupported member type in package: " + e.path);
        }
        if (first) {
            if (e.path != ".BPKG" || e.kind != Entry::Kind::file) throw std::runtime_error("not a bpkg package");
            parse_meta(p, e.data);
            first = false;
        } else {
            p.entries.push_back(std::move(e));
        }
    }
    if (first) throw std::runtime_error("not a bpkg package");
    validate(p);
    return p;
}

} // namespace brianslinux::pkg
