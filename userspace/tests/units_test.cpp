// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
#include "check.hpp"
#include "session_config.hpp"
#include "units.hpp"

using namespace brianslinux::init;

static ServiceUnit parse(const std::string& text, const std::string& name = "x") {
    std::istringstream in(text);
    return parse_unit(name, in);
}

int main() {
    using V = std::vector<std::string>;
    CHECK(split_words("a  'b c' \"d \\\" e\" f\\ g ''") == (V{"a", "b c", "d \" e", "f g", ""}));
    CHECK_THROWS(split_words("'open"));

    ServiceUnit u = parse("# comment\nExec=/bin/a -x 'y z'\nSlice = ai.slice\nAfter=p q\nAfter=r\nType=notify\n"
                          "Restart=on-failure\nConsole=yes\nStartTimeout=7\nEnv=A=1 B=2\n");
    CHECK(u.exec == (V{"/bin/a", "-x", "y z"}) && u.slice == "ai.slice" && u.after == (V{"p", "q", "r"}));
    CHECK(u.type == ServiceType::notify && u.restart == RestartPolicy::on_failure && u.console);
    CHECK(u.start_timeout_s == 7 && u.env == (V{"A=1", "B=2"}));

    CHECK_THROWS(parse("After=a\n"));                                 // no Exec
    CHECK_THROWS(parse("Exec=relative\n"));
    CHECK_THROWS(parse("Exec=/a\nBogus=1\n"));
    CHECK_THROWS(parse("Exec=/a\nSlice=../../etc\n"));
    CHECK_THROWS(parse("Exec=/a\nStartTimeout=soon\n"));
    CHECK_THROWS(parse("Exec=/a\nType=oneshot\nRestart=always\n"));
    CHECK_THROWS(parse("Exec=/a\n", "../evil"));

    auto graph = [](std::initializer_list<ServiceUnit> us) {
        UnitGraph g;
        for (const auto& x : us) g.add(x);
        return g;
    };
    auto unit = [](std::string n, V after, V req = {}) {
        ServiceUnit s;
        s.name = std::move(n);
        s.exec = {"/bin/true"};
        s.after = std::move(after);
        s.requires_ = std::move(req);
        return s;
    };
    auto g = graph({unit("udev", {}), unit("cgroups", {}), unit("sched", {"cgroups"}),
                    unit("desktop", {"udev", "not-installed"}, {"sched"}), unit("vm", {"sched"})});
    CHECK(g.boot_waves() == (std::vector<V>{{"cgroups", "udev"}, {"sched"}, {"desktop", "vm"}}));
    CHECK_THROWS(graph({unit("a", {"b"}), unit("b", {}, {"a"})}).boot_waves());
    CHECK_THROWS(graph({unit("a", {}, {"missing"})}).boot_waves());
    CHECK_THROWS(graph({unit("a", {}), unit("a", {})}));

    using namespace brianslinux::desktop;
    std::istringstream conf("Compositor=/a\nCompositor=/b --x\nDaemon=/d\nEnv=K=v w\n");
    SessionConfig c = parse_session(conf);
    CHECK(c.compositors.size() == 2 && c.daemons.size() == 1 && c.env == (V{"K=v w"}));
    CHECK(*choose_compositor(c, [](const std::string& p) { return p == "/b"; }) == (V{"/b", "--x"}));
    CHECK(!choose_compositor(c, [](const std::string&) { return false; }));
    std::istringstream none("Daemon=/d\n"), rel("Compositor=weston\n");
    CHECK_THROWS(parse_session(none));
    CHECK_THROWS(parse_session(rel));

    std::cout << "[PASS] unit files, dependency graph, session config\n";
}
