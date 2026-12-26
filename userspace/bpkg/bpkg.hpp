#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace brianslinux::pkg {

struct AtomicPackage {
    std::string name;
    std::string version;
    uint64_t    content_hash;
};

struct SystemGeneration {
    uint64_t generation_id;
    std::unordered_map<std::string, AtomicPackage> manifest;
};

class AtomicPackageStore {
public:
    AtomicPackageStore() {
        generations_.push_back(SystemGeneration{.generation_id = 0, .manifest = {}});
    }

    static uint64_t fnv1a_64(std::string_view data) noexcept {
        uint64_t hash = 14695981039346656037ULL;
        for (unsigned char c : data) {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        return hash;
    }

    uint64_t install_atomic(std::string name, std::string version, std::string_view payload) {
        SystemGeneration next = current_generation();
        next.generation_id = generations_.size();
        uint64_t digest = fnv1a_64(payload);
        next.manifest[name] = AtomicPackage{std::move(name), std::move(version), digest};
        generations_.push_back(std::move(next));
        active_gen_idx_ = generations_.size() - 1;
        return active_gen_idx_;
    }

    void rollback_to(uint64_t generation_id) {
        if (generation_id >= generations_.size()) throw std::out_of_range("Invalid generation");
        active_gen_idx_ = static_cast<size_t>(generation_id);
    }

    [[nodiscard]] const SystemGeneration& current_generation() const noexcept {
        return generations_[active_gen_idx_];
    }

private:
    std::vector<SystemGeneration> generations_;
    size_t active_gen_idx_ = 0;
};

} // namespace brianslinux::pkg
