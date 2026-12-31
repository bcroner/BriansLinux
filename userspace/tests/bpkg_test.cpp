// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
#include "check.hpp"
#include "store.hpp"
#include <cstdlib>

using namespace brianslinux::pkg;

namespace {
Entry file(std::string path, std::string data, unsigned mode = 0644) { return {Entry::Kind::file, std::move(path), mode, std::move(data)}; }
Entry symlink_to(std::string path, std::string to) { return {Entry::Kind::symlink, std::move(path), 0777, std::move(to)}; }

Package pkg(std::string name, std::string ver, std::vector<Entry> e, std::vector<std::string> deps = {}) {
    // As the builder would: every parent directory is an entry of its own.
    std::set<std::string> dirs;
    for (const auto& x : e)
        for (size_t i = x.path.find('/'); i != std::string::npos; i = x.path.find('/', i + 1)) dirs.insert(x.path.substr(0, i));
    for (const auto& d : dirs) e.push_back({Entry::Kind::dir, d, 0755, ""});
    std::sort(e.begin(), e.end(), [](const Entry& a, const Entry& b) { return a.path < b.path; });
    return {std::move(name), std::move(ver), std::move(deps), std::move(e)};
}
} // namespace

int main() {
    CHECK(Sha256::of("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(Sha256::of("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256::of(std::string(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    char tmpl[] = "/tmp/bpkg-test-XXXXXX";
    CHECK(mkdtemp(tmpl));
    const fs::path dir = tmpl, root = dir / "s/current/root";

    // Archive round trip, long paths included; the id covers contents, modes and metadata.
    const std::string deep = std::string(80, 'd') + "/" + std::string(80, 'e') + "/file";
    Package a = pkg("app", "1.0", {file("bin/app", "one", 0755), symlink_to("bin/alias", "app"), file(deep, std::string(5000, 'x'))}, {"lib"});
    Package back = deserialize(serialize(a));
    CHECK(back.listing() == a.listing() && back.entries.size() == a.entries.size());
    CHECK(serialize(back) == serialize(a));
    CHECK(pkg("app", "1.0", {file("f", "x")}).id() != pkg("app", "1.0", {file("f", "x", 0600)}).id());
    CHECK(pkg("app", "1.0", {file("f", "x")}).id() != pkg("app", "1.1", {file("f", "x")}).id());

    // Damaged and hostile packages.
    std::string bytes = serialize(a);
    CHECK_THROWS(deserialize(bytes.substr(0, 700)));
    CHECK_THROWS(deserialize("hello"));
    CHECK_THROWS(deserialize(std::string(2048, '\0')));
    for (std::string bad : {"/etc/passwd", "../x", "a/../../x", "a//b", "./x"})
        CHECK_THROWS(deserialize(serialize({"evil", "1", {}, {file(bad, "x")}})));
    CHECK_THROWS(deserialize(serialize({"evil", "1", {}, {symlink_to("d", "/etc"), file("d/passwd", "x")}})));
    CHECK_THROWS(deserialize(serialize({"evil", "1", {}, {file("d/passwd", "x"), symlink_to("d", "/etc")}})));
    CHECK_THROWS(deserialize(serialize({"evil", "1", {}, {file("x", "1"), file("x", "2")}})));
    CHECK_THROWS(deserialize(serialize({"../evil", "1", {}, {}})));

    {
        PackageStore s(dir / "s");
        CHECK(s.current() == 0);
        CHECK_THROWS(s.install({a})); // its dependency is missing
        CHECK(s.current() == 0);

        Package lib = pkg("lib", "1", {file("lib/l", "lib")});
        CHECK(s.install({a, lib}) == 1);
        CHECK(slurp(root / "bin/app") == "one" && slurp(root / "bin/alias") == "one" && slurp(root / "lib/l") == "lib");
        CHECK(s.install({a}) == 1); // already installed: no new generation

        CHECK(s.install({pkg("app", "2.0", {file("bin/app", "two", 0755)}, {"lib"})}) == 2);
        CHECK(slurp(root / "bin/app") == "two" && !fs::exists(root / "bin/alias"));
        CHECK_THROWS(s.remove({"lib"}));    // still needed
        CHECK_THROWS(s.remove({"absent"}));
        CHECK_THROWS(s.install({pkg("other", "1", {file("bin/app", "clash")})}));
        CHECK_THROWS(s.install({pkg("other", "1", {file("bin", "clash")})}));
        CHECK(s.current() == 2 && slurp(root / "bin/app") == "two");
    }
    {
        PackageStore s(dir / "s"); // reopened from disk
        CHECK(s.current() == 2 && s.manifest(2).size() == 2);
        CHECK(s.rollback() == 1 && slurp(root / "bin/app") == "one");
        CHECK_THROWS(s.rollback(9));
        CHECK(s.remove({"app", "lib"}) == 3 && s.manifest(3).empty()); // ids are never reused
        CHECK(s.rollback(1) == 1);

        CHECK(s.verify().empty());
        const fs::path real = fs::read_symlink(root / "bin/app");
        std::ofstream(real, std::ios::app) << "!";
        CHECK(s.verify().size() == 1);
        std::ofstream(real) << "one";
        CHECK(s.verify().empty());
        std::ofstream(real.parent_path() / "extra") << "x";
        CHECK(s.verify().size() == 1);
        fs::remove(real.parent_path() / "extra");

        auto [gens, stored] = s.gc(1); // keeps 3 (newest) and 1 (current); app 2.0 goes,
        CHECK(gens == 2 && stored == 3);  // and so do the two packages that were refused
        CHECK(s.generations() == (std::vector<unsigned long>{1, 3}));
        CHECK(slurp(root / "bin/app") == "one" && s.verify().empty());
    }
    fs::remove_all(dir);
    std::cout << "[PASS] bpkg archive and store\n";
}
