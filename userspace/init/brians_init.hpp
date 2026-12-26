#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace brianslinux::init {

struct ServiceUnit {
    std::string              name;
    std::string              exec_path;
    std::string              cgroup_slice;
    std::vector<std::string> after;
    bool                     running = false;
};

class ParallelInitGraph {
public:
    void register_unit(ServiceUnit unit) {
        std::string key = unit.name;
        units_.insert_or_assign(std::move(key), std::move(unit));
    }

    [[nodiscard]] std::vector<std::vector<std::string>> resolve_boot_waves() const {
        std::unordered_set<std::string> started;
        std::vector<std::vector<std::string>> waves;
        while (started.size() < units_.size()) {
            std::vector<std::string> current_wave;
            for (const auto& [name, unit] : units_) {
                if (started.contains(name)) continue;
                bool deps_ready = true;
                for (const auto& dep : unit.after) {
                    if (units_.contains(dep) && !started.contains(dep)) {
                        deps_ready = false;
                        break;
                    }
                }
                if (deps_ready) current_wave.push_back(name);
            }
            if (current_wave.empty()) throw std::runtime_error("Cyclic service dependency");
            for (const auto& name : current_wave) started.insert(name);
            waves.push_back(std::move(current_wave));
        }
        return waves;
    }

    size_t boot_all() {
        auto waves = resolve_boot_waves();
        size_t count = 0;
        for (const auto& wave : waves) {
            for (const auto& name : wave) {
                units_.at(name).running = true;
                count++;
            }
        }
        return count;
    }

private:
    std::unordered_map<std::string, ServiceUnit> units_;
};

} // namespace brianslinux::init
