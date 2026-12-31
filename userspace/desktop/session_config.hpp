// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
#pragma once
#include "units.hpp"
#include <functional>
#include <optional>

namespace brianslinux::desktop {

struct SessionConfig {
    std::vector<std::vector<std::string>> compositors; // in order of preference
    std::vector<std::vector<std::string>> daemons;     // started once the compositor is up
    std::vector<std::string>              env;         // KEY=value
};

inline SessionConfig parse_session(std::istream& in) {
    SessionConfig c;
    std::string raw;
    for (int line = 1; std::getline(in, raw); ++line) {
        std::string l = init::trim(raw);
        if (l.empty() || l[0] == '#') continue;
        size_t eq = l.find('=');
        std::string key = init::trim(l.substr(0, eq));
        std::string val = eq == std::string::npos ? "" : init::trim(l.substr(eq + 1));
        auto fail = [&](const std::string& w) {
            throw std::runtime_error("session.conf:" + std::to_string(line) + ": " + w);
        };
        if (key == "Env") {
            if (val.find('=') == std::string::npos) fail("Env needs KEY=value");
            c.env.push_back(val);
            continue;
        }
        if (key != "Compositor" && key != "Daemon") fail("unknown key " + key);
        auto words = init::split_words(val);
        if (words.empty() || words[0][0] != '/') fail(key + " needs an absolute path");
        (key == "Daemon" ? c.daemons : c.compositors).push_back(std::move(words));
    }
    if (c.compositors.empty()) throw std::runtime_error("session.conf: no Compositor=");
    return c;
}

// The first compositor that is installed.
inline std::optional<std::vector<std::string>> choose_compositor(
    const SessionConfig& c, const std::function<bool(const std::string&)>& installed) {
    for (const auto& cmd : c.compositors)
        if (installed(cmd[0])) return cmd;
    return std::nullopt;
}

} // namespace brianslinux::desktop
