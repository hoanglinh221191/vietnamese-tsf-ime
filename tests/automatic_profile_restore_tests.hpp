#pragma once

#include "automatic_profile_restore.hpp"
#include "config.hpp"

namespace vn_ime::tests {

template <typename Assert>
void RunAutomaticProfileRestoreTests(Assert check) {
    AutomaticProfileRestoreRetry retry;
    check(!retry.CanAttempt(1000), "No restoration before activation");
    retry.Begin();
    check(retry.CanAttempt(1000), "Background activation keeps its first restoration pending");
    retry.Attempted(1000);
    check(retry.Pending() && !retry.CanAttempt(1001) && !retry.CanAttempt(1499),
          "Failed restoration stays pending without retrying every key");
    check(retry.CanAttempt(1500), "Restoration retries when the tray can be reached later");
    retry.Attempted(1500);
    retry.Cancel();
    check(!retry.CanAttempt(2000), "Completed restoration does not repeat on later focus");
    retry.Begin();
    retry.Attempted(3000);
    retry.Cancel();
    check(!retry.Pending() && !retry.CanAttempt(4000), "Deactivation cancels an uncompleted restore");
    retry.Begin();
    check(retry.CanAttempt(3001), "A new activation does not inherit the previous retry delay");
    retry.Attempted(5000);
    check(retry.CanAttempt(4999), "A clock moving backwards does not strand a pending restore");

    IMEConfig config;
    config.enable_app_input_profiles = true;
    config.enable_auto_app_input_profiles = true;
    ApplyAutomaticAppInputMode(config, L"chatgpt.exe", AppInputMode::Off);
    check(RestoreAutomaticAppInputProfileOnActivate(config, L"chatgpt.exe"),
          "Deferred restore enables the Automatic Off profile");
    auto profile = LookupAppInputProfile(config.app_input_profiles, L"chatgpt.exe");
    check(profile && profile->enabled && profile->origin == AppInputProfileOrigin::Automatic,
          "Restoration preserves the automatic profile origin");
    ApplyAppInputModeWithOrigin(config, L"whatsapp.exe", AppInputMode::Off,
                               AppInputProfileOrigin::Manual);
    check(!RestoreAutomaticAppInputProfileOnActivate(config, L"whatsapp.exe"),
          "A retry must not enable a manually disabled app");
    profile = LookupAppInputProfile(config.app_input_profiles, L"whatsapp.exe");
    check(profile && !profile->enabled && profile->origin == AppInputProfileOrigin::Manual,
          "Manual Off survives activation restoration");
    ApplyAutomaticAppInputMode(config, L"chatgpt.exe", AppInputMode::VNI);
    retry.Begin();
    const auto toggled = ToggleUserInputMode(config, L"chatgpt.exe");
    profile = LookupAppInputProfile(config.app_input_profiles, L"chatgpt.exe");
    check(toggled.changed && profile && !profile->enabled &&
              profile->origin == AppInputProfileOrigin::Manual && retry.Pending(),
          "Tray hotkey owns an existing automatic rule while IME restore is pending");
    check(!RestoreAutomaticAppInputProfileOnActivate(config, L"chatgpt.exe"),
          "Pending restore cannot undo the newer tray Off choice");
    ApplyAutomaticAppInputMode(config, L"chatgpt.exe", AppInputMode::Off);
    const auto selected = ApplyUserSelectedInputMode(config, L"chatgpt.exe", AppInputMode::Off);
    profile = LookupAppInputProfile(config.app_input_profiles, L"chatgpt.exe");
    check(selected.changed && profile && profile->origin == AppInputProfileOrigin::Manual &&
              !RestoreAutomaticAppInputProfileOnActivate(config, L"chatgpt.exe"),
          "Explicit Off in the tray menu records ownership even when the mode was already Off");
    config.enable_auto_app_input_profiles = false;
    check(!RestoreAutomaticAppInputProfileOnActivate(config, L"whatsapp.exe"),
          "Disabled automatic profiles do not get restored");
}

}  // namespace vn_ime::tests
