// SPDX-License-Identifier: Apache-2.0 OR GPL-3.0-only
// Service units and their dependency graph. Portable: no Linux calls here.
#pragma once
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace brianslinux::init {

enum class ServiceType {
    simple,  // up as soon as it has been started
    oneshot, // up once it has exited with status 0
    notify,  // up once it writes "READY=1\n" to the descriptor in $NOTIFY_FD
};
enum class RestartPolicy { no, on_failure, always };

struct ServiceUnit {
    std::string              name;
    std::vector<std::string> exec;
    std::string              slice = "system.slice";
    std::vector<std::string> after;    // ordering only: wait until these have settled
    std::vector<std::string> requires_; // as `after`, and skip this unit if one didn't come up
    std::vector<std::string> env;
    ServiceType              type = ServiceType::simple;
    RestartPolicy            restart = RestartPolicy::no;
    bool                     console = false; // stdio on /dev/console instead of a log file
    std::string              condition_path;    // skip unless this path exists
    std::string              condition_cmdline; // skip unless this word is on the kernel command line
    int                      start_timeout_s = 30;
    int                      stop_timeout_s = 5;
};

inline std::string trim(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return std::string(s.substr(b, e - b));
}

// Splits on blanks. '...' and "..." group words; backslash escapes outside '...'.
// There is no shell and no variable expansion.
inline std::vector<std::string> split_words(std::string_view s) {
    std::vector<std::string> out;
    std::string cur;
    bool in_word = false;
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (quote) {
            if (c == quote) quote = 0;
            else if (c == '\\' && quote == '"' && i + 1 < s.size()) cur += s[++i];
            else cur += c;
        } else if (c == '\'' || c == '"') {
            quote = c;
            in_word = true;
        } else if (c == '\\' && i + 1 < s.size()) {
            cur += s[++i];
            in_word = true;
        } else if (std::isspace(static_cast<unsigned char>(c))) {
            if (in_word) out.push_back(std::move(cur));
            cur.clear();
            in_word = false;
        } else {
            cur += c;
            in_word = true;
        }
    }
    if (quote) throw std::runtime_error("unterminated quote");
    if (in_word) out.push_back(std::move(cur));
    return out;
}

inline bool valid_unit_name(std::string_view n) {
    if (n.empty() || n.size() > 64 || n.front() == '.') return false;
    return std::all_of(n.begin(), n.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '@';
    });
}

// Parses `Key=value` lines. '#' starts a comment line. The unit's name is the file name.
inline ServiceUnit parse_unit(std::string name, std::istream& in) {
    ServiceUnit u;
    u.name = std::move(name);
    if (!valid_unit_name(u.name)) throw std::runtime_error("bad unit name '" + u.name + "'");
    auto fail = [&](int line, const std::string& what) {
        throw std::runtime_error(u.name + ":" + std::to_string(line) + ": " + what);
    };
    std::string raw;
    for (int line = 1; std::getline(in, raw); ++line) {
        std::string l = trim(raw);
        if (l.empty() || l[0] == '#') continue;
        size_t eq = l.find('=');
        if (eq == std::string::npos) fail(line, "expected Key=value");
        std::string key = trim(l.substr(0, eq)), val = trim(l.substr(eq + 1));
        auto append = [&](std::vector<std::string>& v) {
            for (auto& w : split_words(val)) v.push_back(std::move(w));
        };
        auto yes_no = [&]() {
            if (val != "yes" && val != "no") fail(line, key + " must be yes or no");
            return val == "yes";
        };
        auto seconds = [&]() {
            if (val.empty() || val.size() > 5 || val.find_first_not_of("0123456789") != std::string::npos)
                fail(line, key + " must be a number of seconds");
            return std::stoi(val);
        };
        try {
            if (key == "Exec") u.exec = split_words(val);
            else if (key == "Slice") {
                if (!valid_unit_name(val)) fail(line, "bad slice name");
                u.slice = val;
            }
            else if (key == "After") append(u.after);
            else if (key == "Requires") append(u.requires_);
            else if (key == "Env") append(u.env);
            else if (key == "Console") u.console = yes_no();
            else if (key == "ConditionPathExists") u.condition_path = val;
            else if (key == "ConditionKernelCommandLine") u.condition_cmdline = val;
            else if (key == "StartTimeout") u.start_timeout_s = seconds();
            else if (key == "StopTimeout") u.stop_timeout_s = seconds();
            else if (key == "Type") {
                if (val == "simple") u.type = ServiceType::simple;
                else if (val == "oneshot") u.type = ServiceType::oneshot;
                else if (val == "notify") u.type = ServiceType::notify;
                else fail(line, "unknown Type " + val);
            } else if (key == "Restart") {
                if (val == "no") u.restart = RestartPolicy::no;
                else if (val == "on-failure") u.restart = RestartPolicy::on_failure;
                else if (val == "always") u.restart = RestartPolicy::always;
                else fail(line, "unknown Restart " + val);
            } else fail(line, "unknown key " + key);
        } catch (const std::runtime_error& e) {
            if (std::string_view(e.what()).starts_with(u.name + ":")) throw;
            fail(line, e.what());
        }
    }
    if (u.exec.empty()) throw std::runtime_error(u.name + ": no Exec=");
    if (u.exec[0][0] != '/') throw std::runtime_error(u.name + ": Exec= needs an absolute path");
    if (u.type == ServiceType::oneshot && u.restart == RestartPolicy::always)
        throw std::runtime_error(u.name + ": Restart=always makes no sense for a oneshot");
    return u;
}

class UnitGraph {
public:
    void add(ServiceUnit u) {
        std::string key = u.name;
        if (!units_.emplace(key, std::move(u)).second)
            throw std::runtime_error("duplicate unit " + key);
    }

    [[nodiscard]] const std::map<std::string, ServiceUnit>& units() const noexcept { return units_; }

    // Groups units by the earliest point at which each can start. The supervisor doesn't
    // wait for a whole wave, only for a unit's own dependencies; this is for validation
    // and display. Throws on a cycle (naming its members) or a missing Requires=.
    [[nodiscard]] std::vector<std::vector<std::string>> boot_waves() const {
        for (const auto& [name, u] : units_)
            for (const auto& r : u.requires_)
                if (!units_.contains(r))
                    throw std::runtime_error(name + ": Requires=" + r + ", which doesn't exist");

        std::set<std::string> placed;
        std::vector<std::vector<std::string>> waves;
        while (placed.size() < units_.size()) {
            std::vector<std::string> wave;
            auto ready = [&](const std::vector<std::string>& deps) {
                return std::all_of(deps.begin(), deps.end(), [&](const std::string& d) {
                    return !units_.contains(d) || placed.contains(d);
                });
            };
            for (const auto& [name, u] : units_)
                if (!placed.contains(name) && ready(u.after) && ready(u.requires_)) wave.push_back(name);
            if (wave.empty()) {
                std::string left;
                for (const auto& [name, u] : units_)
                    if (!placed.contains(name)) left += " " + name;
                throw std::runtime_error("dependency cycle among:" + left);
            }
            placed.insert(wave.begin(), wave.end());
            waves.push_back(std::move(wave));
        }
        return waves;
    }

private:
    std::map<std::string, ServiceUnit> units_;
};

// Loads every *.unit in `dir`. A broken unit is reported and left out rather than
// stopping the boot; pass `errors` = nullptr to throw instead.
inline UnitGraph load_units(const std::filesystem::path& dir, std::vector<std::string>* errors) {
    UnitGraph g;
    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::directory_iterator(dir))
        if (e.path().extension() == ".unit") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (const auto& f : files) {
        try {
            std::ifstream in(f);
            if (!in) throw std::runtime_error("cannot read " + f.string());
            g.add(parse_unit(f.stem().string(), in));
        } catch (const std::exception& e) {
            if (!errors) throw;
            errors->push_back(e.what());
        }
    }
    return g;
}

} // namespace brianslinux::init
