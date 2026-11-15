#pragma once

#include "tray_config_cache.hpp"

namespace vn_ime::tests {

template <typename Assert>
void RunTrayConfigCacheTests(Assert&& check) {
    IMEConfig stored;
    stored.enable_app_input_profiles = true;
    stored.enable_auto_app_input_profiles = true;
    stored.typing_mode = 0;
    stored.input_method = core::InputMethod::VNI;
    TrayConfigCache cache;
    unsigned reads = 0;
    const auto load = [&] {
        ++reads;
        return stored;
    };
    const auto enabled = [&](std::uint64_t revision, std::uint64_t now) {
        const IMEConfig& snapshot = cache.Read(revision, now, load);
        return ResolveEffectiveAppInputProfile(
            snapshot.enable_app_input_profiles, snapshot.app_input_profiles,
            L"chatgpt.exe", snapshot.typing_mode == 0,
            snapshot.input_method).enabled;
    };

    check(enabled(100, 1000) && reads == 1,
          "tray cache: first query loads the stored mode");
    check(enabled(100, 1500) && reads == 1,
          "tray cache: unchanged queries reuse a fresh snapshot");

    // The original failure: Deactivate learned Off, a query cached it, then
    // Activate restored On while GetTickCount64 still gave the same revision.
    check(LearnAutomaticOffOnDeactivate(stored, L"chatgpt.exe"),
          "tray cache: automatic deactivation changes the stored app to Off");
    cache.Invalidate();
    check(!enabled(100, 1500) && reads == 2,
          "tray cache: same-tick local Off save is visible immediately");
    check(RestoreAutomaticAppInputProfileOnActivate(stored, L"chatgpt.exe"),
          "tray cache: activation restores the stored automatic profile");
    cache.Invalidate();
    check(enabled(100, 1500) && reads == 3,
          "tray cache: same-tick local restore cannot leave IPC stuck Off");

    // An external writer can collide too, and its notification can be lost.
    // It must become visible without another save, focus change or restart.
    LearnAutomaticOffOnDeactivate(stored, L"chatgpt.exe");
    check(enabled(100, 2499) && reads == 3,
          "tray cache: an unnotified write may reuse the snapshot within its bound");
    check(!enabled(100, 2500) && reads == 4,
          "tray cache: TTL discovers an external same-revision Off write");
    RestoreAutomaticAppInputProfileOnActivate(stored, L"chatgpt.exe");
    check(enabled(100, 3500) && reads == 5,
          "tray cache: TTL also recovers from cached Off without another event");

    // The cache contains the entire config, including the method and profiles
    // of other apps. The time limit is on the snapshot, not on a single app.
    ApplyUserSelectedInputMode(stored, L"whatsapp.exe", AppInputMode::Telex);
    const IMEConfig& other_app = cache.Read(101, 3501, load);
    const auto whatsapp = ResolveEffectiveAppInputProfile(
        other_app.enable_app_input_profiles, other_app.app_input_profiles,
        L"whatsapp.exe", other_app.typing_mode == 0, other_app.input_method);
    check(reads == 6 && whatsapp.enabled &&
              whatsapp.input_method == core::InputMethod::Telex,
          "tray cache: a new revision refreshes every app and input method");

    stored.typing_mode = 1;
    cache.Invalidate(); // WM_USER_CONFIG_CHANGED, including an unchanged revision.
    check(cache.Read(101, 3501, load).typing_mode == 1 && reads == 7,
          "tray cache: a notification refreshes a same-revision global setting");
    stored.typing_mode = 0;
    check(cache.Read(std::nullopt, 3502, load).typing_mode == 0 && reads == 8,
          "tray cache: an unreadable revision does not pin an old mode");
    stored.typing_mode = 1;
    check(cache.Read(std::nullopt, 3503, load).typing_mode == 1 && reads == 9,
          "tray cache: repeated revision read failures still re-read values");
    check(cache.Read(101, 3504, load).typing_mode == 1 && reads == 10,
          "tray cache: revision recovery refreshes the previous unknown snapshot");

    // A smaller revision is still a change (another session or writer), and a
    // clock going backwards must not turn the lifetime bound into a long wait.
    stored.typing_mode = 0;
    check(cache.Read(1, 3505, load).typing_mode == 0 && reads == 11,
          "tray cache: a restarted writer's lower revision is noticed");
    stored.typing_mode = 1;
    check(cache.Read(1, 1, load).typing_mode == 1 && reads == 12,
          "tray cache: a clock reset refreshes instead of extending cache life");

    TrayConfigCache restarted;
    check(restarted.Read(1, 1, load).typing_mode == 1 && reads == 13,
          "tray cache: a new tray instance reads current settings immediately");
}

} // namespace vn_ime::tests
