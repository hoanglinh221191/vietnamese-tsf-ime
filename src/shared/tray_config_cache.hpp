#pragma once

#include <cstdint>
#include <optional>

#include "config.hpp"

namespace vn_ime {

// Owned by the tray's UI thread. ConfigRevision is a change hint, not a unique
// version: two writers can publish the same GetTickCount64 value. Local writes
// and registry notifications invalidate immediately; the age bound also covers
// writes from other processes when their revision or notification is missed.
class TrayConfigCache {
public:
    static constexpr std::uint64_t kMaxAgeMs = 1000;

    void Invalidate() noexcept {
        config_.reset();
        revision_.reset();
    }

    template <typename ReadConfig>
    const IMEConfig& Read(
        std::optional<std::uint64_t> observed_revision,
        std::uint64_t now_ms,
        ReadConfig&& read_config) {
        if (!config_ || !observed_revision ||
            observed_revision != revision_ || now_ms < loaded_at_ms_ ||
            now_ms - loaded_at_ms_ >= kMaxAgeMs) {
            config_ = read_config();
            // The caller samples the revision before the values: a concurrent
            // save after that sample remains visible on the next query.
            revision_ = observed_revision;
            loaded_at_ms_ = now_ms;
        }
        return *config_;
    }

private:
    std::optional<IMEConfig> config_;
    std::optional<std::uint64_t> revision_;
    std::uint64_t loaded_at_ms_ = 0;
};

} // namespace vn_ime
