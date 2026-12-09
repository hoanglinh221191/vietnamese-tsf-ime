#pragma once
#include <windows.h>
#include "direct_app_mode.hpp"
#include <cstddef>
#include <cwchar>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include "types.hpp"

namespace vn_ime {

inline constexpr const wchar_t* DEFAULT_BLOCKED_APP_WINDOWS_TERMINAL = L"windowsterminal.exe";
inline constexpr const wchar_t* DEFAULT_BLOCKED_APP_OPEN_CONSOLE = L"openconsole.exe";
inline constexpr const wchar_t* DEFAULT_BLOCKED_APP_POWERSHELL = L"powershell.exe";
inline constexpr const wchar_t* DEFAULT_BLOCKED_APP_PWSH = L"pwsh.exe";
inline constexpr const wchar_t* DEFAULT_BLOCKED_APP_CMD = L"cmd.exe";
inline constexpr const wchar_t* DEFAULT_BLOCKED_APP_CONHOST = L"conhost.exe";

using core::CorrectionLevel;
using core::EnglishProtectionLevel;

enum class AppInputMode : uint8_t {
    Telex = 0,
    SimpleTelex = 1,
    VNI = 2,
    Off = 3,
};

enum class AppInputProfileOrigin : uint8_t {
    Manual = 0,
    Automatic = 1,
};

struct AppInputProfile {
    std::wstring process_name;
    bool enabled = true;
    core::InputMethod preferred_method = core::InputMethod::VNI;
    AppInputProfileOrigin origin = AppInputProfileOrigin::Manual;

    bool operator==(const AppInputProfile&) const = default;
};

// Where an app was last seen on disk. Advisory: a rule works without one, and
// a stale one costs nothing because every reader falls back to searching.
struct AppProfilePath {
    std::wstring process_name;
    std::wstring path;

    bool operator==(const AppProfilePath&) const = default;
};

struct IMEConfig {
    core::InputMethod input_method = core::InputMethod::VNI;
    bool enable_auto_correct = true;
    CorrectionLevel auto_correct_level = CorrectionLevel::Normal;
    EnglishProtectionLevel english_protection_level = EnglishProtectionLevel::Balanced;
    bool enable_fuzzy_input = false;
    DWORD fuzzy_input_flags = 0;
    bool enable_log = false;
    bool enable_shorthand = false;
    bool enable_smart_undo = true;
    bool enable_smart_context_protection = true;
    bool enable_auto_word_segmentation = false;
    // Whether a surface that cannot say where its composition is may be
    // switched to the synthetic path on the evidence rather than on a list.
    //
    // Off by default, because the detection is sound and the remedy is not
    // universal: the VBA editor cannot place a composition and the synthetic
    // path fixes it, Inkscape cannot either and the synthetic path leaves it
    // worse - it handles its own keys and the replay stalls after a few
    // characters. One signal, two opposite outcomes, so the switch is offered
    // rather than taken. See NoteCompositionPlacement.
    bool enable_auto_synthetic_fallback = false;
    // Whether the numeric keypad types VNI tones, or just numbers.
    //
    // A keypad digit and a number-row digit arrive as the same character, so
    // the keypad has always carried tones on VNI - which is what somebody
    // resting their right hand there wants, and the opposite of what somebody
    // entering figures wants. Off by default: a keypad is for numbers, and the
    // number row still types tones for anyone who wants them.
    bool enable_vni_numpad = false;
    // Where the mark goes on oa, oe and uy with nothing after them: hoà, khoẻ,
    // thuỷ (new style) or hòa, khỏe, thủy (old style). New style is the
    // default - it is what the dictionary is written in and what most input
    // methods now default to. Absent from the registry means new style, so
    // installs from before the option exist get it too.
    bool new_style_tone_placement = true;
    // UniKey's Quick Telex: tt is th, nn ng, cc ch, kk kh, pp ph, gg gi, qq
    // qu at the start of a word. Off by default, as it is in UniKey; it
    // changes what doubled consonants do, which nobody expects unasked.
    bool enable_quick_telex = false;
    // Alt+Backspace hands the word just typed back as the keys that typed it,
    // the way Esc does: "ì" goes back to "if". Telex and Simple Telex only,
    // where an English word can come out Vietnamese; VNI's marks are digits.
    // On by default. It acts only when the word before the caret is one
    // Neokey changed, and otherwise the application gets the key, so it costs
    // nothing where there is nothing to take back - and Esc is not always
    // there to use: the address bar gives it to the browser, dialogs close.
    bool enable_english_restore_hotkey = true;
    // Experimental, off by default, Telex. Backspace in a Vietnamese word gone
    // wrong - shown as its keys because they type nothing valid - takes the
    // word back to its letters with the marks and mark keys gone: "buowcdk" is
    // "buocd", then "buoc", ready for the marks again. VNI drops its mark
    // digits on the first Backspace whatever this says ("buo7c5dk" is
    // "buocdk"). English words, URLs and code shown as their keys lose one key
    // per Backspace either way.
    bool strip_marks_on_backspace = false;
    // Whether Windows' own keyboard-switch shortcut is turned off.
    //
    // Windows binds Ctrl+Shift to cycling keyboard layouts, and applications
    // that lean on Ctrl+Shift chords trip it: Photoshop and CorelDRAW users
    // report typing Vietnamese, switching to the other application, and coming
    // back to find the keyboard is now plain English (US) - not Neokey switched
    // off, Neokey no longer selected. Turning the shortcut off is a Windows
    // setting, so what was there before is remembered and put back when this is
    // unticked.
    bool disable_windows_layout_hotkey = false;
    bool enable_auto_capitalize = false;
    // There is one list of per-application rules, and this is it. What came
    // before - a list of blocked process names, a second list marking which of
    // those were learned, and one AppTypingMode_<exe> value per app - is read
    // once from the registry to migrate a machine that still has it, and then
    // removed. Those older values cannot express an app that is on, or which
    // input method it uses, so a machine carrying both could have the lossy one
    // quietly take over.
    bool enable_app_input_profiles = true;
    bool enable_auto_app_input_profiles = true;
    std::vector<AppInputProfile> app_input_profiles = {};
    // Advisory only - see REG_VAL_APP_PROFILE_PATHS.
    std::vector<AppProfilePath> app_profile_paths = {};
    bool enable_free_typing = false;
    // The correction level free typing raised when it was switched on, to be
    // put back when it is switched off - see ApplyFreeTypingChoice. Empty when
    // switching it on raised nothing, or the level has been chosen since.
    std::optional<CorrectionLevel> correction_level_before_free_typing;
    bool underscore_as_separator = false;
    std::vector<std::wstring> direct_apps = {};
    // Window classes whose keys are left to the host untouched - file lists and
    // trees, where a letter jumps to an item rather than starting a word. The
    // built-in Windows shell classes are handled in the DLL; this is the list a
    // user adds to when another program brings its own.
    std::vector<std::wstring> native_surface_classes = {};
    // Programs that need Enter put back after a commit. A host that acts on the
    // answer to OnTestKeyDown rather than the one to OnKeyDown drops the key,
    // and there is no way to ask a host which it does - so this is the list a
    // user adds to when they meet one, instead of waiting for a build.
    std::vector<std::wstring> native_enter_apps = {};
    DWORD typing_mode = 0; // 0 = Vietnamese, 1 = English
    // 0 = Ctrl+Shift, 1 = Alt+Z. Alt+Z is the default because the tray app can
    // claim it system-wide with RegisterHotKey, so it switches Vietnamese on and
    // off anywhere - on a canvas, a toolbar, the desktop, inside a game. Windows
    // will not register a modifier-only combination, so Ctrl+Shift can only ever
    // work where a TSF text input context has focus.
    DWORD hotkey_mode = 1;
    bool enable_auto_start = false;
    // 0 = synthetic backspaces (default), 1 = try a TSF range edit first.
    DWORD corel_inline_mode = 0;
    // 1 = pace multi-backspace CorelDRAW edits over the host's message pump.
    DWORD corel_paced_edit = 1;
    // Milliseconds an Android emulator gets between a rewrite's Backspaces and
    // its text. 0 sends both at once. See REG_VAL_EMULATOR_BACKSPACE_GAP_MS.
    DWORD emulator_backspace_gap_ms = 60;
    // Milliseconds an Android emulator gets when what is sent changes between
    // Vietnamese letters and keys. 0 sends them together. See
    // REG_VAL_EMULATOR_TEXT_GAP_MS.
    DWORD emulator_text_gap_ms = 25;
    // Milliseconds a JetBrains IDE gets between a rewrite's Backspaces and its
    // text. 0 sends both at once. See REG_VAL_JETBRAINS_BACKSPACE_GAP_MS.
    DWORD jetbrains_backspace_gap_ms = 30;
    // Underline under the composing word: 0 = none, 1 = dotted, 2 = solid.
    DWORD composition_underline = 0;
    // Ask GitHub every couple of days whether there is a newer release. On by
    // default: a fixed bug is no use to somebody still running the build that
    // has it, and nothing is sent - it is a plain GET of a public page. Off is
    // one checkbox away for anyone who would rather the machine asked nobody.
    bool enable_update_check = true;
};

// ---------------------------------------------------------------------------
// Release checking. Everything here is pure: no registry, no sockets, no
// windows - so the parts that decide whether to ask, whether an answer means
// anything, and what to do with a string that came off the network can be
// tested without any of those.
// ---------------------------------------------------------------------------

// Two days, in FILETIME units. A release is not urgent, and the check costs a
// request to somebody else's server.
inline constexpr unsigned long long kUpdateCheckIntervalTicks =
    2ULL * 24ULL * 60ULL * 60ULL * 10'000'000ULL;

// The repository the releases come from. One place, so the request and the page
// the user is sent to cannot drift apart.
inline constexpr std::wstring_view kReleaseRepositoryOwner = L"hoanglinh221191";
inline constexpr std::wstring_view kReleaseRepositoryName =
    L"vietnamese-tsf-ime";

struct ReleaseVersion {
    unsigned long major = 0;
    unsigned long minor = 0;
    unsigned long patch = 0;

    bool operator==(const ReleaseVersion&) const = default;
};

// Accepts "0.1.16", "v0.1.16" and "0.1.16-dev", and rejects anything else.
// A missing component reads as zero, so "0.2" is 0.2.0 - GitHub tags are
// written by hand and that one is a common way to write it.
inline std::optional<ReleaseVersion> ParseReleaseVersion(
    std::wstring_view text) {
    if (!text.empty() && (text.front() == L'v' || text.front() == L'V')) {
        text.remove_prefix(1);
    }
    // A prerelease or build suffix is not part of the ordering here. Neokey has
    // exactly one use for it - a -dev build of the version being worked on -
    // and that must not read as newer than the release of the same number.
    const size_t suffix = text.find_first_of(L"-+");
    if (suffix != std::wstring_view::npos) {
        text = text.substr(0, suffix);
    }
    if (text.empty() || text.length() > 32) {
        return std::nullopt;
    }

    ReleaseVersion version;
    unsigned long* const fields[] = {
        &version.major, &version.minor, &version.patch};
    size_t field = 0;
    size_t at = 0;
    while (at <= text.length()) {
        const size_t dot = text.find(L'.', at);
        const std::wstring_view part = text.substr(
            at, dot == std::wstring_view::npos ? std::wstring_view::npos
                                               : dot - at);
        if (part.empty() || part.length() > 9 || field >= std::size(fields)) {
            return std::nullopt;
        }
        unsigned long value = 0;
        for (const wchar_t ch : part) {
            if (ch < L'0' || ch > L'9') {
                return std::nullopt;
            }
            value = value * 10 + static_cast<unsigned long>(ch - L'0');
        }
        *fields[field++] = value;
        if (dot == std::wstring_view::npos) {
            break;
        }
        at = dot + 1;
    }
    return version;
}

inline bool IsNewerRelease(std::wstring_view installed,
                           std::wstring_view candidate) {
    const auto here = ParseReleaseVersion(installed);
    const auto there = ParseReleaseVersion(candidate);
    if (!here.has_value() || !there.has_value()) {
        // An unreadable version on either side means nothing is offered. The
        // alternative - guessing - offers an update to somebody who already has
        // it, and there is no way for them to tell that it is wrong.
        return false;
    }
    if (there->major != here->major) return there->major > here->major;
    if (there->minor != here->minor) return there->minor > here->minor;
    return there->patch > here->patch;
}

// A tag arrives from the network and ends up in a URL handed to the shell and
// in text shown to the user, so it is checked rather than trusted. Only what a
// version tag needs: letters, digits, dot, dash, underscore.
inline bool IsSafeReleaseTag(std::wstring_view tag) noexcept {
    if (tag.empty() || tag.length() > 64) {
        return false;
    }
    for (const wchar_t ch : tag) {
        const bool allowed =
            (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'z') ||
            (ch >= L'A' && ch <= L'Z') || ch == L'.' || ch == L'-' ||
            ch == L'_';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

// Pulls one string field out of a JSON document. Deliberately not a JSON
// parser: the answer needed from GitHub is a single tag name, and a parser for
// everything else in that document would be a great deal of code reading
// untrusted input. Escapes are refused rather than decoded, because a tag that
// needs them would fail IsSafeReleaseTag anyway.
inline std::optional<std::wstring> ExtractJsonStringField(
    std::wstring_view json, std::wstring_view field) {
    std::wstring needle;
    needle.reserve(field.length() + 3);
    needle.push_back(L'"');
    needle.append(field);
    needle.push_back(L'"');

    const size_t key = json.find(needle);
    if (key == std::wstring_view::npos) {
        return std::nullopt;
    }
    size_t at = key + needle.length();
    while (at < json.length() &&
           (json[at] == L' ' || json[at] == L'\t' || json[at] == L'\r' ||
            json[at] == L'\n')) {
        ++at;
    }
    if (at >= json.length() || json[at] != L':') {
        return std::nullopt;
    }
    ++at;
    while (at < json.length() &&
           (json[at] == L' ' || json[at] == L'\t' || json[at] == L'\r' ||
            json[at] == L'\n')) {
        ++at;
    }
    if (at >= json.length() || json[at] != L'"') {
        return std::nullopt;
    }
    ++at;
    const size_t start = at;
    while (at < json.length() && json[at] != L'"') {
        if (json[at] == L'\\') {
            return std::nullopt;
        }
        ++at;
    }
    if (at >= json.length()) {
        return std::nullopt;
    }
    return std::wstring(json.substr(start, at - start));
}

// A clock that has gone backwards - a machine that corrected its time, or a
// value written by a different install - reads as due rather than as a wait of
// however many years. Never asking again is the worse of the two failures.
inline bool ShouldAttemptUpdateCheck(bool enabled,
                                     unsigned long long last_attempt,
                                     unsigned long long now,
                                     unsigned long long interval) noexcept {
    if (!enabled) {
        return false;
    }
    if (last_attempt == 0 || now < last_attempt) {
        return true;
    }
    return now - last_attempt >= interval;
}

inline bool ShouldAnnounceRelease(std::wstring_view installed,
                                  std::wstring_view latest,
                                  std::wstring_view already_announced) {
    if (!IsSafeReleaseTag(latest) || !IsNewerRelease(installed, latest)) {
        return false;
    }
    // Announced once. Offering the same version every other day is how an
    // update notice turns into something people learn to dismiss unread.
    if (!already_announced.empty() &&
        !IsNewerRelease(already_announced, latest)) {
        return false;
    }
    return true;
}

// The tags in this repository are written "v0.1.14". The v belongs to the tag,
// and so to the URL, but not to a sentence - "Đã có 0.1.16" is what a user
// reads. Only ever for display: never store this or put it in a URL.
inline std::wstring FormatReleaseVersionForDisplay(std::wstring_view tag) {
    if (!tag.empty() && (tag.front() == L'v' || tag.front() == L'V') &&
        tag.length() > 1 && tag[1] >= L'0' && tag[1] <= L'9') {
        tag.remove_prefix(1);
    }
    return std::wstring(tag);
}

// What the notification area shows on hover.
//
// The version of a running copy is the first thing a bug report needs and the
// only thing about it that cannot be seen without opening something. The
// tooltip is where it costs nothing to look.
//
// Anything that is not a version is left off rather than shown: a VERSION file
// that is missing, empty or not a version at all gives plain "Neokey", which
// is also what a build from source says. szTip holds 127 characters and the
// tag check bounds this well inside that.
inline std::wstring BuildTrayTooltip(std::wstring_view version) {
    std::wstring tip = L"Neokey";
    if (!IsSafeReleaseTag(version)) {
        return tip;
    }
    const std::wstring shown = FormatReleaseVersionForDisplay(version);
    if (shown.empty()) {
        return tip;
    }
    tip.push_back(L' ');
    tip.append(shown);
    return tip;
}

inline std::wstring BuildReleasePageUrl(std::wstring_view tag) {
    std::wstring url = L"https://github.com/";
    url.append(kReleaseRepositoryOwner);
    url.push_back(L'/');
    url.append(kReleaseRepositoryName);
    url.append(L"/releases/");
    if (IsSafeReleaseTag(tag)) {
        url.append(L"tag/");
        url.append(tag);
    } else {
        // Should not be reachable - nothing unsafe gets this far - but a page
        // that exists is better than a malformed one if it ever is.
        url.append(L"latest");
    }
    return url;
}

inline constexpr DWORD kCompositionUnderlineNone = 0;
inline constexpr DWORD kCompositionUnderlineDotted = 1;
inline constexpr DWORD kCompositionUnderlineSolid = 2;

inline DWORD NormalizeCompositionUnderlineValue(DWORD value) noexcept {
    return value <= kCompositionUnderlineSolid ? value : kCompositionUnderlineNone;
}

inline CorrectionLevel NormalizeCorrectionLevelValue(DWORD value) noexcept {
    switch (value) {
        case 0:
            return CorrectionLevel::Off;
        case 1:
            return CorrectionLevel::Normal;
        case 2:
            return CorrectionLevel::Advanced;
        case 3:
            return CorrectionLevel::Experimental;
        default:
            return CorrectionLevel::Normal;
    }
}

inline DWORD CorrectionLevelToConfigIndex(CorrectionLevel level) noexcept {
    return static_cast<DWORD>(
        NormalizeCorrectionLevelValue(static_cast<DWORD>(level)));
}

inline EnglishProtectionLevel NormalizeEnglishProtectionLevelValue(DWORD value) noexcept {
    switch (value) {
        case 0:
            return EnglishProtectionLevel::Off;
        case 1:
            return EnglishProtectionLevel::Balanced;
        case 2:
            return EnglishProtectionLevel::EnglishFirst;
        default:
            return EnglishProtectionLevel::Balanced;
    }
}

inline EnglishProtectionLevel ResolveEnglishProtectionLevel(
    std::optional<DWORD> level_value,
    std::optional<DWORD> legacy_enabled_value) noexcept {
    if (level_value.has_value()) {
        return NormalizeEnglishProtectionLevelValue(*level_value);
    }
    if (legacy_enabled_value.has_value() && *legacy_enabled_value == 0) {
        return EnglishProtectionLevel::Off;
    }
    return EnglishProtectionLevel::Balanced;
}

inline DWORD EnglishProtectionLevelToConfigIndex(EnglishProtectionLevel level) noexcept {
    return static_cast<DWORD>(NormalizeEnglishProtectionLevelValue(static_cast<DWORD>(level)));
}

inline constexpr DWORD FUZZY_INPUT_FLAG_L_N = 1u << 0;
inline constexpr DWORD FUZZY_INPUT_FLAG_TR_CH = 1u << 1;
inline constexpr DWORD FUZZY_INPUT_FLAG_S_X = 1u << 2;
inline constexpr DWORD FUZZY_INPUT_FLAG_R_D_GI = 1u << 3;
inline constexpr DWORD FUZZY_INPUT_FLAG_HOI_NGA = 1u << 4;
inline constexpr DWORD FUZZY_INPUT_VALID_FLAGS =
    FUZZY_INPUT_FLAG_L_N |
    FUZZY_INPUT_FLAG_TR_CH |
    FUZZY_INPUT_FLAG_S_X |
    FUZZY_INPUT_FLAG_R_D_GI |
    FUZZY_INPUT_FLAG_HOI_NGA;

inline constexpr DWORD NormalizeFuzzyInputFlags(DWORD flags) noexcept {
    return flags & FUZZY_INPUT_VALID_FLAGS;
}

inline constexpr bool IsFuzzyInputEffectivelyEnabled(
    bool enabled, DWORD flags) noexcept {
    return enabled && NormalizeFuzzyInputFlags(flags) != 0;
}

inline bool NormalizeSmartUndoValue(DWORD value) noexcept {
    return value != 0;
}

inline bool ResolveSmartUndoEnabled(
    std::optional<DWORD> stored_value) noexcept {
    return stored_value.has_value()
        ? NormalizeSmartUndoValue(*stored_value)
        : true;
}

inline DWORD SmartUndoEnabledToRegistryValue(bool enabled) noexcept {
    return enabled ? 1u : 0u;
}

inline bool NormalizeSmartContextProtectionValue(DWORD value) noexcept {
    return value != 0;
}

inline bool ResolveSmartContextProtectionEnabled(
    std::optional<DWORD> stored_value) noexcept {
    return stored_value.has_value()
        ? NormalizeSmartContextProtectionValue(*stored_value)
        : true;
}

inline DWORD SmartContextProtectionEnabledToRegistryValue(
    bool enabled) noexcept {
    return enabled ? 1u : 0u;
}

inline bool NormalizeAutoWordSegmentationValue(DWORD value) noexcept {
    return value != 0;
}

inline bool ResolveAutoWordSegmentationEnabled(
    std::optional<DWORD> stored_value) noexcept {
    return stored_value.has_value()
        ? NormalizeAutoWordSegmentationValue(*stored_value)
        : false;
}

inline DWORD AutoWordSegmentationEnabledToRegistryValue(
    bool enabled) noexcept {
    return enabled ? 1u : 0u;
}

inline constexpr bool IsAutoWordSegmentationAvailable(
    CorrectionLevel level) noexcept {
    return level == CorrectionLevel::Experimental;
}

inline constexpr bool NormalizeAutoWordSegmentationEnabled(
    bool enabled,
    CorrectionLevel level) noexcept {
    return enabled && IsAutoWordSegmentationAvailable(level);
}

// Turning the splitter on turns on what decides when it may not.
//
// Splitting a run of keys in two is the most speculative thing Neokey does,
// and it already carries the correction level with it: the rule above refuses
// it anywhere but Experimental, so ticking the box moves that setting. English
// protection belongs in the same bundle, for the same kind of reason - a token
// that is an English word is not a Vietnamese pair, and nobody turning this on
// has asked to have "cover" read as two syllables.
//
// Raised, never lowered. Someone who has chosen the wider English setting
// keeps it; only Off moves, and only as far as the middle one.
inline constexpr EnglishProtectionLevel
EnglishProtectionLevelForAutoWordSegmentation(
    EnglishProtectionLevel current) noexcept {
    return current == EnglishProtectionLevel::Off
        ? EnglishProtectionLevel::Balanced
        : current;
}

// Turning free typing on turns on what lets it guess at all.
//
// A run with no spaces in it ends in the syllable still being written, and
// repairing a mistyped one lives at Advanced and above - see
// free_typing_repair.hpp for why, and for what it is worth: over the pair
// corpus it put right 6.6% of Telex slips on a mark key and broke nothing. So
// ticking the box moves the correction level, exactly as the splitter box does.
//
// Raised, never lowered. Someone already at Experimental keeps it, and dropping
// back to Normal afterwards is how a typist who finds the guessing intrusive
// turns it off while keeping free typing itself.
inline constexpr CorrectionLevel CorrectionLevelForFreeTyping(
    CorrectionLevel current) noexcept {
    return (current == CorrectionLevel::Advanced ||
            current == CorrectionLevel::Experimental)
        ? current
        : CorrectionLevel::Advanced;
}

// Free typing switched on or off, with the correction level that goes with it.
//
// Raised and never lowered, a level set to Normal came back Advanced after
// free typing had been on, for good - and from the tray menu with nothing on
// screen to say so: users reported the level "jumping to Advanced now and
// then". So the level it was raised from is kept, and switching free typing
// off puts it back - unless the level was chosen by hand in between, which
// NoteCorrectionLevelChosen records by forgetting it.
inline void ApplyFreeTypingChoice(IMEConfig& config, bool on) noexcept {
    if (on && !config.enable_free_typing) {
        const CorrectionLevel raised =
            CorrectionLevelForFreeTyping(config.auto_correct_level);
        if (raised != config.auto_correct_level) {
            config.correction_level_before_free_typing =
                config.auto_correct_level;
            config.auto_correct_level = raised;
        } else {
            config.correction_level_before_free_typing.reset();
        }
    } else if (!on && config.enable_free_typing) {
        if (config.correction_level_before_free_typing &&
            config.auto_correct_level ==
                CorrectionLevelForFreeTyping(
                    *config.correction_level_before_free_typing)) {
            config.auto_correct_level =
                *config.correction_level_before_free_typing;
        }
        config.correction_level_before_free_typing.reset();
    }
    config.enable_free_typing = on;
    config.enable_auto_correct =
        config.auto_correct_level != CorrectionLevel::Off;
}

// A correction level chosen by hand stays when free typing is switched off.
inline void NoteCorrectionLevelChosen(IMEConfig& config,
                                      CorrectionLevel level) noexcept {
    config.auto_correct_level = level;
    config.enable_auto_correct = level != CorrectionLevel::Off;
    config.correction_level_before_free_typing.reset();
}

// Registry path: HKCU\Software\Neokey
inline constexpr const wchar_t* REG_KEY_PATH = L"Software\\Neokey";
inline constexpr const wchar_t* REG_VAL_INPUT_METHOD = L"InputMethod";
inline constexpr const wchar_t* REG_VAL_AUTO_CORRECT = L"EnableAutoCorrect";
inline constexpr const wchar_t* REG_VAL_CORRECTION_LEVEL = L"CorrectionLevel";
inline constexpr const wchar_t* REG_VAL_ENABLE_ENGLISH_PROTECTION = L"EnableEnglishProtection";
inline constexpr const wchar_t* REG_VAL_ENGLISH_PROTECTION_LEVEL = L"EnglishProtectionLevel";
inline constexpr const wchar_t* REG_VAL_ENABLE_FUZZY_INPUT = L"EnableFuzzyInput";
inline constexpr const wchar_t* REG_VAL_FUZZY_INPUT_FLAGS = L"FuzzyInputFlags";
inline constexpr const wchar_t* REG_VAL_ENABLE_LOG = L"EnableLog";
inline constexpr const wchar_t* REG_VAL_ENABLE_SHORTHAND = L"EnableShorthand";
inline constexpr const wchar_t* REG_VAL_ENABLE_SMART_UNDO = L"EnableSmartUndo";
inline constexpr const wchar_t* REG_VAL_ENABLE_SMART_CONTEXT_PROTECTION =
    L"EnableSmartContextProtection";
inline constexpr const wchar_t* REG_VAL_ENABLE_AUTO_WORD_SEGMENTATION =
    L"EnableAutoWordSegmentation";
inline constexpr const wchar_t* REG_VAL_ENABLE_AUTO_SYNTHETIC_FALLBACK =
    L"EnableAutoSyntheticFallback";
inline constexpr const wchar_t* REG_VAL_ENABLE_VNI_NUMPAD =
    L"EnableVniNumpad";
inline constexpr const wchar_t* REG_VAL_NEW_STYLE_TONE_PLACEMENT =
    L"NewStyleTonePlacement";
inline constexpr const wchar_t* REG_VAL_ENABLE_QUICK_TELEX =
    L"EnableQuickTelex";
inline constexpr const wchar_t* REG_VAL_ENGLISH_RESTORE_HOTKEY =
    L"EnglishRestoreHotkey";
inline constexpr const wchar_t* REG_VAL_STRIP_MARKS_ON_BACKSPACE =
    L"StripMarksOnBackspace";
inline constexpr const wchar_t* REG_VAL_DISABLE_WIN_LAYOUT_HOTKEY =
    L"DisableWindowsLayoutHotkey";
// What HKCU\Keyboard Layout\Toggle held before Neokey touched it, so unticking
// the box puts it back rather than guessing a default.
inline constexpr const wchar_t* REG_VAL_SAVED_KEYBOARD_TOGGLE =
    L"SavedKeyboardToggle";
inline constexpr const wchar_t* REG_VAL_ENABLE_AUTO_CAPITALIZE = L"EnableAutoCapitalize";
inline constexpr const wchar_t* REG_VAL_ENABLE_APP_BLOCKLIST = L"EnableAppBlocklist";
inline constexpr const wchar_t* REG_VAL_BLOCKED_APPS = L"BlockedApps";
inline constexpr const wchar_t* REG_VAL_ENABLE_AUTO_EXCLUDE = L"EnableAutoExclude";
inline constexpr const wchar_t* REG_VAL_AUTO_BLOCKED_APPS = L"AutoBlockedApps";
inline constexpr const wchar_t* REG_VAL_ENABLE_APP_INPUT_PROFILES = L"EnableAppInputProfiles";
inline constexpr const wchar_t* REG_VAL_ENABLE_AUTO_APP_INPUT_PROFILES = L"EnableAutoAppInputProfiles";
inline constexpr const wchar_t* REG_VAL_APP_INPUT_PROFILES = L"AppInputProfiles";
// Where a value of the above that this build could not read is moved to, rather
// than being written over. See PreserveUnreadableAppInputProfiles.
inline constexpr const wchar_t* REG_VAL_APP_INPUT_PROFILES_UNREADABLE =
    L"AppInputProfilesUnreadable";
// Where each app was last seen, kept in its OWN registry value rather than as a
// fifth field of AppInputProfiles. At the time that was the only safe choice:
// the profile parser dropped any record carrying an extra field, so widening
// the format meant changing its schema line, and an older build that does not
// recognise the line discards every per-app rule.
//
// The parser tolerates trailing fields now, so a fifth field is an option. It
// is still the wrong one for anything that has to last. An older build reads
// four fields and writes four back, so a fifth survives until the first time
// somebody runs an older Neokey, and then it is gone with no sign that it went.
//
// The pattern to copy for anything new is this value, not that field:
//
//   - one registry value per extension, keyed by process name, not one value
//     per field. An extension whose records are "process<TAB>key=value..." can
//     carry as many fields as it ever needs without another value and without
//     another schema line.
//   - an older build does not know the value's name, so it neither reads nor
//     writes it, and the data survives untouched rather than being rewritten
//     without the parts that build did not understand.
//   - prune it against the profile list on save, the way
//     PruneAppProfilePathsToProfiles does here, or deleting a rule leaves its
//     extension record behind for ever.
//   - keep it advisory. A build that cannot read it should still work, because
//     one that predates it necessarily runs without it.
//
// This is a hint and nothing more: rules are matched by executable name, never
// by path, because Chrome, Teams, Discord and the Store apps all move to a new
// versioned folder on every update and a path-matched rule would die there.
inline constexpr const wchar_t* REG_VAL_APP_PROFILE_PATHS = L"AppProfilePaths";
inline constexpr const wchar_t* REG_APP_TYPING_MODE_PREFIX = L"AppTypingMode_";
// Free typing: text that is not prose. Syllables run together with no space,
// as in a file name built from a customer's name, so a following letter must
// not rewrite an earlier one and the display must not fall back to raw keys
// just because the result is not one valid Vietnamese syllable.
inline constexpr const wchar_t* REG_VAL_FREE_TYPING = L"FreeTyping";
// IMEConfig::correction_level_before_free_typing. Absent when there is none.
inline constexpr const wchar_t* REG_VAL_LEVEL_BEFORE_FREE_TYPING =
    L"CorrectionLevelBeforeFreeTyping";
// Underscores separate words instead of naming a variable. Ordinary typing:
// each syllable still gets tones and correction. Costs the snake_case
// protection, which is why it is asked rather than assumed.
inline constexpr const wchar_t* REG_VAL_UNDERSCORE_SEPARATOR =
    L"UnderscoreSeparator";
inline constexpr const wchar_t* REG_VAL_DIRECT_APPS = L"DirectApps";
// Window classes to leave entirely native, one per entry. Exists so that a file
// manager shipping its own list control does not need a new build to stop
// swallowing type-to-select keys.
inline constexpr const wchar_t* REG_VAL_NATIVE_SURFACE_CLASSES =
    L"NativeSurfaceClasses";
// Programs that need Enter handed back after the composition is committed, one
// process name per entry. Exists so that a host which drops the key does not
// need a new build to stop swallowing it - which is what every report of
// "Enter has to be pressed twice" has cost until now.
inline constexpr const wchar_t* REG_VAL_NATIVE_ENTER_APPS = L"NativeEnterApps";
// Selects how CorelDRAW inline edits reach the document.
//   0 (default) keeps the synthetic backspace batch.
//   1 asks TSF to replace the range instead: no composition window and no
//     synthetic backspaces. CorelDRAW grants the edit session but refuses to
//     shift a range back over text just inserted (TS_SS_TRANSITORY document),
//     so this currently degrades to mode 0 after the first refusal. Kept for
//     hosts whose TSF document is a real ACP store.
// Mode 1 falls back to mode 0's behaviour whenever the host refuses the edit
// session, so a keystroke is never lost either way.
inline constexpr const wchar_t* REG_VAL_COREL_INLINE_MODE = L"CorelInlineMode";
// CorelDRAW drops one of two Backspace keydowns that arrive together, which
// corrupts words like "lá»—i" into "lÃ´á»—i". With this set (the default) an edit
// that needs two or more backspaces is emitted one key per WM_TIMER instead of
// one burst: WM_TIMER is the lowest-priority message, so it only fires once the
// host has drained and processed everything already queued. Set to 0 to go back
// to the single-burst SendInput.
inline constexpr const wchar_t* REG_VAL_COREL_PACED_EDIT = L"CorelPacedEdit";
// A game running in MuMu Player applies an injected Backspace later than the
// text sent right behind it: "gõ" came out "go" and "đ" came out "d", the new
// letter typed and then deleted in place of the old one. The Backspaces go
// first and the text follows this many milliseconds later. There is no
// setting in the window for it: a second machine has to tune it without a
// rebuild, and nobody else should need to. Capped at
// kMaxEmulatorBackspaceGapMs.
inline constexpr const wchar_t* REG_VAL_EMULATOR_BACKSPACE_GAP_MS =
    L"EmulatorBackspaceGapMs";
inline constexpr DWORD kMaxEmulatorBackspaceGapMs = 500;

inline DWORD ClampEmulatorBackspaceGapMs(DWORD value) noexcept {
    return value > kMaxEmulatorBackspaceGapMs ? kMaxEmulatorBackspaceGapMs
                                              : value;
}
// The same game took a Vietnamese letter and an ASCII letter sent together in
// the wrong order: "việt" came out "vitệ", once in two. A Vietnamese letter
// goes in as text and the rest as keys (fake_backspace::EmulatorInputLane),
// and whatever comes after a change between the two waits this long. The
// user asked for 25 ms rather than the Backspace gap's 60. Tuned from the
// registry like that one, within the same bound.
inline constexpr const wchar_t* REG_VAL_EMULATOR_TEXT_GAP_MS =
    L"EmulatorTextGapMs";
// The same pacing for the JetBrains IDEs, where the letter right behind an
// injected Backspace could go missing: "gõ" came out "g", now and then
// (VietnameseIME::IsPacedRewriteHost). Its own value because the two hosts
// want different waits: IntelliJ kept every letter at 30 ms and typed
// noticeably slower at MuMu's 60. Tuned from the registry within the same
// bound, kMaxEmulatorBackspaceGapMs.
inline constexpr const wchar_t* REG_VAL_JETBRAINS_BACKSPACE_GAP_MS =
    L"JetBrainsBackspaceGapMs";
// Line style TSF hosts draw under the word still being composed (the
// TF_DISPLAYATTRIBUTE Neokey hands out for GUID_PROP_ATTRIBUTE): 0 = no
// underline (default), 1 = dotted (TF_LS_DOT, the old behaviour), 2 = solid.
// Hosts cache the attribute per process, so an application has to be
// restarted to pick up a change. Applications reached through the IMM32
// bridge draw their own ATTR_INPUT underline and ignore this value.
inline constexpr const wchar_t* REG_VAL_COMPOSITION_UNDERLINE = L"CompositionUnderline";
inline constexpr const wchar_t* REG_VAL_TYPING_MODE = L"TypingMode";
inline constexpr const wchar_t* REG_VAL_HOTKEY_MODE = L"HotkeyMode";
inline constexpr const wchar_t* REG_VAL_CONFIG_REVISION = L"ConfigRevision";
// Asking GitHub whether a newer release exists. A setting, because it is a
// request that leaves the machine.
inline constexpr const wchar_t* REG_VAL_ENABLE_UPDATE_CHECK =
    L"EnableUpdateCheck";
// The three below are bookkeeping, not settings, and each gets its own value so
// that saving the settings window cannot overwrite them and a check cannot
// overwrite the settings. Deliberately not written by SaveConfigToRegistry.
//
// When the last request was attempted, as a FILETIME. Attempted, not succeeded:
// a machine that is offline must wait the same interval as one that is not,
// otherwise a laptop with no network asks on every tick.
inline constexpr const wchar_t* REG_VAL_UPDATE_CHECK_LAST_ATTEMPT =
    L"UpdateCheckLastAttempt";
// The release already offered. Kept so that the same version is offered once
// and not every other day, and so "bỏ qua" can be permanent for that version
// without being permanent for the next one.
inline constexpr const wchar_t* REG_VAL_UPDATE_CHECK_ANNOUNCED =
    L"UpdateCheckAnnouncedVersion";
inline constexpr const wchar_t* SHORTHAND_FILE_NAME = L"neokey_shorthand.txt";
inline constexpr std::wstring_view APP_INPUT_PROFILES_SCHEMA_V1 =
    L"neokey.app-input-profiles\t1";
// Room for a workstation that has met a lot of applications over the years.
// Nothing evicts a rule, so this is a ceiling on a list that only grows; at
// 256 it was reachable, and reaching it stopped new rules being remembered
// with nothing said. Every use below is a bound, never an allocation.
inline constexpr size_t MAX_APP_INPUT_PROFILE_RULES = 4096;
inline constexpr size_t MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS = 260;
inline constexpr std::wstring_view APP_PROFILE_PATHS_SCHEMA_V1 =
    L"neokey.app-profile-paths\t1";
inline constexpr size_t MAX_APP_PROFILE_PATH_CHARS = 512;
inline constexpr size_t MAX_APP_PROFILE_PATH_RECORD_CHARS =
    MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS + 1 + MAX_APP_PROFILE_PATH_CHARS;
inline constexpr size_t MAX_APP_INPUT_PROFILE_RECORD_CHARS =
    MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS + 6;
inline constexpr size_t MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS =
    1 + APP_INPUT_PROFILES_SCHEMA_V1.length() + 1 +
    MAX_APP_INPUT_PROFILE_RULES *
        (MAX_APP_INPUT_PROFILE_RECORD_CHARS + 1);
inline constexpr size_t MAX_APP_PROFILE_PATHS_SERIALIZED_CHARS =
    1 + APP_PROFILE_PATHS_SCHEMA_V1.length() + 1 +
    MAX_APP_INPUT_PROFILE_RULES * (MAX_APP_PROFILE_PATH_RECORD_CHARS + 1);
inline constexpr size_t MAX_LEGACY_APP_TYPING_VALUES_SCANNED = 4096;
inline constexpr size_t MAX_SHORTHAND_RULES = 4096;
inline constexpr size_t MAX_SHORTHAND_KEY_CHARS = 128;
inline constexpr size_t MAX_SHORTHAND_VALUE_CHARS = 16384;
inline constexpr size_t MAX_SHORTHAND_LINE_CHARS =
    MAX_SHORTHAND_KEY_CHARS + 1 + MAX_SHORTHAND_VALUE_CHARS;
static_assert(
    MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS * sizeof(wchar_t) <= MAXDWORD,
    "App input profiles REG_MULTI_SZ must fit in a DWORD-sized registry value");

struct ShorthandRule {
    std::wstring key;
    std::wstring value;
};

struct ShorthandParseResult {
    std::vector<ShorthandRule> rules;
    size_t invalid_lines = 0;
    size_t duplicate_lines = 0;
    size_t limit_exceeded_lines = 0;
};

inline void TrimView(std::wstring_view& value) {
    while (!value.empty() && (value.front() == L' ' || value.front() == L'\t')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == L' ' || value.back() == L'\t' || value.back() == L'\r')) {
        value.remove_suffix(1);
    }
}

// A rule key is lowered exactly as the word typed is lowered when it is looked
// up (core::rules::ToLower): A-Z and the Vietnamese capitals, nothing else.
// Lowering only A-Z left "Đc=được" a rule nothing could ever match. The
// settings app reads this file without the engine, so the capitals are spelt
// out here; core_tests holds the two to the same result for every character.
inline wchar_t LowerShorthandKeyChar(wchar_t c) noexcept {
    if (c >= L'A' && c <= L'Z') {
        return static_cast<wchar_t>(c - L'A' + L'a');
    }
    constexpr std::wstring_view kUpper =
        L"ÁÀẢÃẠĂẮẰẲẴẶÂẤẦẨẪẬÉÈẺẼẸÊẾỀỂỄỆÍÌỈĨỊÓÒỎÕỌÔỐỒỔỖỘƠỚỜỞỠỢÚÙỦŨỤƯỨỪỬỮỰÝỲỶỸỴĐ";
    constexpr std::wstring_view kLower =
        L"áàảãạăắằẳẵặâấầẩẫậéèẻẽẹêếềểễệíìỉĩịóòỏõọôốồổỗộơớờởỡợúùủũụưứừửữựýỳỷỹỵđ";
    static_assert(kUpper.size() == kLower.size());
    const size_t at = kUpper.find(c);
    return at == std::wstring_view::npos ? c : kLower[at];
}

inline std::wstring NormalizeShorthandKey(std::wstring_view key) {
    TrimView(key);
    std::wstring result(key);
    for (wchar_t& c : result) {
        c = LowerShorthandKeyChar(c);
    }
    return result;
}

inline bool IsShorthandCommentLine(std::wstring_view line) {
    TrimView(line);
    return line.empty() || line.front() == L'#' || line.front() == L';';
}

inline ShorthandParseResult ParseShorthandRules(std::wstring_view text) {
    ShorthandParseResult result;
    std::unordered_map<std::wstring, size_t> rule_indices;
    rule_indices.reserve(256);
    size_t start = 0;
    while (start <= text.length()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring_view::npos) {
            end = text.length();
        }

        std::wstring_view line(text.data() + start, end - start);
        if (!line.empty() && line.back() == L'\r') {
            line.remove_suffix(1);
        }
        if (!IsShorthandCommentLine(line)) {
            if (line.length() > MAX_SHORTHAND_LINE_CHARS) {
                ++result.invalid_lines;
                ++result.limit_exceeded_lines;
            } else {
                size_t eq_pos = line.find(L'=');
                if (eq_pos == std::wstring_view::npos) {
                    ++result.invalid_lines;
                } else {
                    std::wstring_view key_view = line.substr(0, eq_pos);
                    std::wstring_view value_view = line.substr(eq_pos + 1);
                    TrimView(value_view);
                    std::wstring key = NormalizeShorthandKey(key_view);
                    if (key.empty() || value_view.empty()) {
                        ++result.invalid_lines;
                    } else if (key.length() > MAX_SHORTHAND_KEY_CHARS ||
                               value_view.length() >
                                   MAX_SHORTHAND_VALUE_CHARS) {
                        ++result.invalid_lines;
                        ++result.limit_exceeded_lines;
                    } else {
                        const auto existing = rule_indices.find(key);
                        if (existing != rule_indices.end()) {
                            result.rules[existing->second].value.assign(value_view);
                            ++result.duplicate_lines;
                        } else if (result.rules.size() >=
                                   MAX_SHORTHAND_RULES) {
                            ++result.invalid_lines;
                            ++result.limit_exceeded_lines;
                        } else {
                            const size_t index = result.rules.size();
                            rule_indices.emplace(key, index);
                            result.rules.push_back(
                                {std::move(key), std::wstring(value_view)});
                        }
                    }
                }
            }
        }

        if (end == text.length()) break;
        start = end + 1;
    }
    return result;
}

inline bool ReadUtf8TextFile(const std::wstring& filePath, std::wstring& content) {
    content.clear();
    HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    LARGE_INTEGER fileSize;
    if (!GetFileSizeEx(hFile, &fileSize)) {
        CloseHandle(hFile);
        return false;
    }
    if (fileSize.QuadPart <= 0 || fileSize.QuadPart > 16LL * 1024LL * 1024LL) {
        CloseHandle(hFile);
        return fileSize.QuadPart == 0;
    }

    std::string utf8Content(static_cast<size_t>(fileSize.QuadPart), '\0');
    DWORD bytesRead = 0;
    bool ok = ReadFile(hFile, utf8Content.data(), static_cast<DWORD>(utf8Content.size()), &bytesRead, nullptr) && bytesRead > 0;
    CloseHandle(hFile);
    if (!ok) {
        return false;
    }
    utf8Content.resize(bytesRead);

    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8Content.data(), static_cast<int>(utf8Content.length()), nullptr, 0);
    if (wlen <= 0) {
        return false;
    }

    content.resize(wlen);
    MultiByteToWideChar(CP_UTF8, 0, utf8Content.data(), static_cast<int>(utf8Content.length()), content.data(), wlen);
    if (!content.empty() && content.front() == L'\xFEFF') {
        content.erase(content.begin());
    }
    return true;
}

inline bool WriteUtf8TextFileAtomic(const std::wstring& filePath, const std::wstring& content) {
    const size_t separator = filePath.find_last_of(L"\\/");
    if (separator != std::wstring::npos) {
        const std::wstring parent = filePath.substr(0, separator);
        if (!parent.empty() &&
            !CreateDirectoryW(parent.c_str(), nullptr) &&
            GetLastError() != ERROR_ALREADY_EXISTS) {
            return false;
        }
    }

    std::wstring tempPath = filePath + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    HANDLE hFile = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return false;
    }

    const unsigned char bom[] = {0xEF, 0xBB, 0xBF};
    DWORD bytesWritten = 0;
    bool ok = WriteFile(hFile, bom, sizeof(bom), &bytesWritten, nullptr) != FALSE;
    if (ok && !content.empty()) {
        int len = WideCharToMultiByte(CP_UTF8, 0, content.data(), static_cast<int>(content.length()), nullptr, 0, nullptr, nullptr);
        if (len > 0) {
            std::string utf8Content(static_cast<size_t>(len), '\0');
            WideCharToMultiByte(CP_UTF8, 0, content.data(), static_cast<int>(content.length()), utf8Content.data(), len, nullptr, nullptr);
            ok = WriteFile(hFile, utf8Content.data(), static_cast<DWORD>(utf8Content.length()), &bytesWritten, nullptr) != FALSE;
        } else {
            ok = false;
        }
    }

    FlushFileBuffers(hFile);
    CloseHandle(hFile);

    if (!ok || !MoveFileExW(tempPath.c_str(), filePath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tempPath.c_str());
        return false;
    }
    return true;
}

inline std::wstring NormalizeProcessName(std::wstring name) {
    size_t first = name.find_first_not_of(L" \t\r\n\"");
    if (first == std::wstring::npos) return L"";
    size_t last = name.find_last_not_of(L" \t\r\n\"");
    name = name.substr(first, last - first + 1);

    size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        name = name.substr(slash + 1);
    }

    while (!name.empty() && (name.front() == L' ' || name.front() == L'\t' || name.front() == L'"')) {
        name.erase(name.begin());
    }
    while (!name.empty() && (name.back() == L' ' || name.back() == L'\t' || name.back() == L'\r' || name.back() == L'\n' || name.back() == L'"')) {
        name.pop_back();
    }

    for (wchar_t& c : name) {
        if (c >= L'A' && c <= L'Z') {
            c = c - L'A' + L'a';
        }
    }
    return name;
}

inline bool IsValidAppInputMethod(core::InputMethod method) noexcept {
    return method == core::InputMethod::Telex ||
           method == core::InputMethod::SimpleTelex ||
           method == core::InputMethod::VNI;
}

inline bool IsValidAppInputProfileOrigin(
    AppInputProfileOrigin origin) noexcept {
    return origin == AppInputProfileOrigin::Manual ||
        origin == AppInputProfileOrigin::Automatic;
}

inline core::InputMethod NormalizeAppInputMethod(core::InputMethod method) noexcept {
    return IsValidAppInputMethod(method) ? method : core::InputMethod::VNI;
}

inline bool IsValidAppProfileProcessName(std::wstring_view process_name) noexcept {
    if (process_name.empty() ||
        process_name.length() > MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS) {
        return false;
    }
    for (const wchar_t ch : process_name) {
        if (ch < L' ' || ch == L'\t' || ch == L'\\' || ch == L'/') {
            return false;
        }
    }
    return true;
}

inline bool IsConfigurableAppProcessName(std::wstring_view process_name) {
    const std::wstring normalized = NormalizeProcessName(
        std::wstring(process_name));
    if (!IsValidAppProfileProcessName(normalized)) {
        return false;
    }
    if (!normalized.ends_with(L".exe")) {
        return false;
    }
    return normalized != L"explorer.exe" &&
        normalized != L"neokey_config.exe" &&
        normalized != L"searchhost.exe" &&
        normalized != L"startmenuexperiencehost.exe";
}

inline std::optional<size_t> FindAppInputProfileIndex(
    const std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name) {
    const std::wstring normalized = NormalizeProcessName(std::wstring(process_name));
    if (!IsValidAppProfileProcessName(normalized)) {
        return std::nullopt;
    }
    for (size_t i = profiles.size(); i > 0; --i) {
        const AppInputProfile& profile = profiles[i - 1];
        if (!IsValidAppInputMethod(profile.preferred_method) ||
            !IsValidAppInputProfileOrigin(profile.origin)) {
            continue;
        }
        if (NormalizeProcessName(profile.process_name) == normalized) {
            return i - 1;
        }
    }
    return std::nullopt;
}

inline std::optional<AppInputProfile> LookupAppInputProfile(
    const std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name) {
    const auto index = FindAppInputProfileIndex(profiles, process_name);
    if (!index.has_value()) {
        return std::nullopt;
    }
    AppInputProfile profile = profiles[*index];
    profile.process_name = NormalizeProcessName(std::move(profile.process_name));
    return profile;
}

// Last entry for a process wins and takes its place at the end of the list.
//
// Written with an index rather than a scan per entry: this used to search the
// whole result for every input and erase from the middle, which is quadratic
// with a string allocation inside the inner loop. At a couple of hundred rules
// nobody noticed; it is called at the top of every profile write, so at a few
// thousand it turns a hotkey press into a visible stall.
inline std::vector<AppInputProfile> NormalizeAppInputProfiles(
    const std::vector<AppInputProfile>& profiles) {
    std::vector<AppInputProfile> staged;
    std::vector<bool> alive;
    std::unordered_map<std::wstring, size_t> index;
    staged.reserve(profiles.size());
    alive.reserve(profiles.size());
    index.reserve(profiles.size());
    size_t live = 0;

    for (const auto& profile : profiles) {
        AppInputProfile item = profile;
        item.process_name = NormalizeProcessName(std::move(item.process_name));
        if (!IsValidAppProfileProcessName(item.process_name) ||
            !IsValidAppInputMethod(item.preferred_method) ||
            !IsValidAppInputProfileOrigin(item.origin)) {
            continue;
        }

        const auto existing = index.find(item.process_name);
        if (existing != index.end()) {
            alive[existing->second] = false;
            --live;
        } else if (live >= MAX_APP_INPUT_PROFILE_RULES) {
            continue;
        }
        index[item.process_name] = staged.size();
        staged.push_back(std::move(item));
        alive.push_back(true);
        ++live;
    }

    std::vector<AppInputProfile> normalized;
    normalized.reserve(live);
    for (size_t i = 0; i < staged.size(); ++i) {
        if (alive[i]) {
            normalized.push_back(std::move(staged[i]));
        }
    }
    return normalized;
}

inline bool IsValidAppProfilePath(std::wstring_view path) noexcept {
    if (path.empty() || path.length() > MAX_APP_PROFILE_PATH_CHARS) {
        return false;
    }
    for (const wchar_t c : path) {
        if (c == L'\t' || c == L'\0' || c == L'\r' || c == L'\n') {
            return false;
        }
    }
    return true;
}

inline std::vector<AppProfilePath> NormalizeAppProfilePaths(
    const std::vector<AppProfilePath>& paths) {
    std::vector<AppProfilePath> normalized;
    std::unordered_map<std::wstring, size_t> index;
    normalized.reserve(paths.size());
    index.reserve(paths.size());
    for (const auto& entry : paths) {
        AppProfilePath item = entry;
        item.process_name = NormalizeProcessName(std::move(item.process_name));
        if (!IsValidAppProfileProcessName(item.process_name) ||
            !IsValidAppProfilePath(item.path)) {
            continue;
        }
        const auto existing = index.find(item.process_name);
        if (existing != index.end()) {
            normalized[existing->second] = std::move(item);
            continue;
        }
        if (normalized.size() >= MAX_APP_INPUT_PROFILE_RULES) {
            continue;
        }
        index[item.process_name] = normalized.size();
        normalized.push_back(std::move(item));
    }
    return normalized;
}

inline std::optional<std::wstring> LookupAppProfilePath(
    const std::vector<AppProfilePath>& paths,
    std::wstring_view process_name) {
    const std::wstring normalized = NormalizeProcessName(
        std::wstring(process_name));
    if (!IsValidAppProfileProcessName(normalized)) {
        return std::nullopt;
    }
    for (const auto& entry : paths) {
        if (NormalizeProcessName(entry.process_name) == normalized &&
            IsValidAppProfilePath(entry.path)) {
            return entry.path;
        }
    }
    return std::nullopt;
}

inline bool UpsertAppProfilePath(
    std::vector<AppProfilePath>& paths,
    std::wstring_view process_name,
    std::wstring_view full_path) {
    const std::wstring normalized = NormalizeProcessName(
        std::wstring(process_name));
    if (!IsValidAppProfileProcessName(normalized) ||
        !IsValidAppProfilePath(full_path)) {
        return false;
    }
    paths = NormalizeAppProfilePaths(paths);
    for (auto& entry : paths) {
        if (entry.process_name == normalized) {
            if (entry.path == full_path) {
                return false;
            }
            entry.path.assign(full_path);
            return true;
        }
    }
    if (paths.size() >= MAX_APP_INPUT_PROFILE_RULES) {
        return false;
    }
    paths.push_back({normalized, std::wstring(full_path)});
    return true;
}

// Hints for apps that no longer have a rule are dead weight; drop them whenever
// the profiles are saved so this value cannot outgrow the list it describes.
inline bool PruneAppProfilePathsToProfiles(
    std::vector<AppProfilePath>& paths,
    const std::vector<AppInputProfile>& profiles) {
    std::vector<AppProfilePath> kept;
    kept.reserve(paths.size());
    for (const auto& entry : NormalizeAppProfilePaths(paths)) {
        if (FindAppInputProfileIndex(profiles, entry.process_name)
                .has_value()) {
            kept.push_back(entry);
        }
    }
    const bool changed = kept != paths;
    paths = std::move(kept);
    return changed;
}

inline std::vector<std::wstring> SerializeAppProfilePaths(
    const std::vector<AppProfilePath>& paths) {
    std::vector<std::wstring> records;
    const std::vector<AppProfilePath> normalized =
        NormalizeAppProfilePaths(paths);
    records.reserve(normalized.size() + 1);
    records.emplace_back(APP_PROFILE_PATHS_SCHEMA_V1);
    for (const auto& entry : normalized) {
        std::wstring record = entry.process_name;
        record.push_back(L'\t');
        record += entry.path;
        if (record.length() > MAX_APP_PROFILE_PATH_RECORD_CHARS) {
            continue;
        }
        records.push_back(std::move(record));
    }
    return records;
}

inline std::vector<AppProfilePath> ParseAppProfilePaths(
    const std::vector<std::wstring>& records) {
    std::vector<AppProfilePath> paths;
    if (records.empty() || records.front() != APP_PROFILE_PATHS_SCHEMA_V1) {
        return paths;
    }
    for (size_t i = 1; i < records.size(); ++i) {
        const std::wstring_view record(records[i]);
        const size_t tab = record.find(L'\t');
        if (tab == std::wstring_view::npos ||
            record.find(L'\t', tab + 1) != std::wstring_view::npos) {
            continue;
        }
        AppProfilePath entry;
        entry.process_name = NormalizeProcessName(
            std::wstring(record.substr(0, tab)));
        entry.path.assign(record.substr(tab + 1));
        if (!IsValidAppProfileProcessName(entry.process_name) ||
            !IsValidAppProfilePath(entry.path)) {
            continue;
        }
        paths.push_back(std::move(entry));
    }
    return NormalizeAppProfilePaths(paths);
}

struct ResolvedAppInputProfile {
    bool has_explicit_profile = false;
    bool enabled = true;
    core::InputMethod input_method = core::InputMethod::VNI;
};

inline ResolvedAppInputProfile ResolveAppInputProfile(
    const std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name,
    bool global_enabled,
    core::InputMethod global_method) {
    const core::InputMethod normalized_global = NormalizeAppInputMethod(global_method);
    const auto profile = LookupAppInputProfile(profiles, process_name);
    if (!profile.has_value() || !IsValidAppInputMethod(profile->preferred_method)) {
        return {false, global_enabled, normalized_global};
    }
    return {true, profile->enabled, profile->preferred_method};
}

inline ResolvedAppInputProfile ResolveAppInputProfile(
    const std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name,
    core::InputMethod global_method) {
    return ResolveAppInputProfile(
        profiles, process_name, true, global_method);
}

inline ResolvedAppInputProfile ResolveEffectiveAppInputProfile(
    bool enable_app_input_profiles,
    const std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name,
    bool global_enabled,
    core::InputMethod global_method) {
    if (!enable_app_input_profiles) {
        return {
            false, global_enabled, NormalizeAppInputMethod(global_method)};
    }
    return ResolveAppInputProfile(
        profiles, process_name, global_enabled, global_method);
}

inline bool IsExplicitAppInputProfileDisabled(
    bool enable_app_input_profiles,
    const ResolvedAppInputProfile& effective) noexcept {
    return enable_app_input_profiles && effective.has_explicit_profile &&
        !effective.enabled;
}

inline std::optional<core::InputMethod> InputMethodForAppInputMode(
    AppInputMode mode) noexcept {
    switch (mode) {
        case AppInputMode::Telex:
            return core::InputMethod::Telex;
        case AppInputMode::SimpleTelex:
            return core::InputMethod::SimpleTelex;
        case AppInputMode::VNI:
            return core::InputMethod::VNI;
        case AppInputMode::Off:
            return std::nullopt;
        default:
            return std::nullopt;
    }
}

inline AppInputMode AppInputModeForMethod(
    core::InputMethod method) noexcept {
    switch (method) {
        case core::InputMethod::Telex:
            return AppInputMode::Telex;
        case core::InputMethod::SimpleTelex:
            return AppInputMode::SimpleTelex;
        case core::InputMethod::VNI:
        default:
            return AppInputMode::VNI;
    }
}

inline AppInputMode AppInputModeForProfile(const AppInputProfile& profile) noexcept {
    return profile.enabled
        ? AppInputModeForMethod(profile.preferred_method)
        : AppInputMode::Off;
}

inline bool UpsertAppInputMode(
    std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name,
    AppInputMode mode,
    core::InputMethod fallback_method,
    std::optional<AppInputProfileOrigin> origin = std::nullopt) {
    profiles = NormalizeAppInputProfiles(profiles);
    const std::wstring normalized = NormalizeProcessName(std::wstring(process_name));
    if (!IsValidAppProfileProcessName(normalized) ||
        (origin.has_value() &&
         !IsValidAppInputProfileOrigin(*origin))) {
        return false;
    }

    const auto method = InputMethodForAppInputMode(mode);
    if (mode != AppInputMode::Off && !method.has_value()) {
        return false;
    }

    const auto existing = FindAppInputProfileIndex(profiles, normalized);
    if (existing.has_value()) {
        AppInputProfile updated = profiles[*existing];
        if (mode == AppInputMode::Off) {
            updated.enabled = false;
        } else {
            updated.enabled = true;
            updated.preferred_method = *method;
        }
        if (origin.has_value()) {
            updated.origin = *origin;
        }
        if (updated == profiles[*existing]) {
            return false;
        }
        profiles[*existing] = std::move(updated);
        return true;
    }

    if (profiles.size() >= MAX_APP_INPUT_PROFILE_RULES) {
        return false;
    }
    profiles.push_back({
        normalized,
        mode != AppInputMode::Off,
        method.value_or(NormalizeAppInputMethod(fallback_method)),
        origin.value_or(AppInputProfileOrigin::Manual),
    });
    return true;
}

// True when no further application can be remembered. Upsert and
// SetAppInputProfileEnabled both answer a full list with a plain false, which
// on its own is indistinguishable from "nothing to change", so callers that
// need to tell the user ask this first.
inline bool IsAppInputProfileListFull(
    const std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name) {
    if (profiles.size() < MAX_APP_INPUT_PROFILE_RULES) {
        return false;
    }
    const std::wstring normalized = NormalizeProcessName(
        std::wstring(process_name));
    return !FindAppInputProfileIndex(profiles, normalized).has_value();
}

inline bool UpsertManualAppInputMode(
    std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name,
    AppInputMode mode,
    core::InputMethod fallback_method) {
    return UpsertAppInputMode(
        profiles, process_name, mode, fallback_method,
        AppInputProfileOrigin::Manual);
}

// Puts every per-app rule back on the global typing method, leaving each rule's
// on/off state and origin alone. Returns how many rules actually moved.
//
// Exists because changing the global method does not touch an application that
// already has a rule - that is the whole point of a per-app rule - so switching
// from VNI to Telex leaves a scattering of applications still on VNI, and
// nothing says which. The result is worst where it is least expected: in VNI
// every digit is a tone or modifier key, so a file manager or a remote desktop
// left behind on VNI turns a filename full of numbers into marks.
//
// A rule that is switched off keeps its method here rather than being skipped.
// The method is invisible while the rule is off, and skipping it would bring
// the old one back the moment the rule was switched on again.
inline size_t ResetAppInputMethodsToGlobal(
    std::vector<AppInputProfile>& profiles,
    core::InputMethod global_method) {
    const core::InputMethod target = NormalizeAppInputMethod(global_method);
    size_t changed = 0;
    for (auto& profile : profiles) {
        if (profile.preferred_method != target) {
            profile.preferred_method = target;
            ++changed;
        }
    }
    return changed;
}

inline bool SetAppInputProfileEnabled(
    std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name,
    bool enabled,
    core::InputMethod fallback_method,
    std::optional<AppInputProfileOrigin> origin = std::nullopt) {
    profiles = NormalizeAppInputProfiles(profiles);
    const std::wstring normalized = NormalizeProcessName(std::wstring(process_name));
    if (!IsValidAppProfileProcessName(normalized) ||
        (origin.has_value() &&
         !IsValidAppInputProfileOrigin(*origin))) {
        return false;
    }
    const auto existing = FindAppInputProfileIndex(profiles, normalized);
    if (existing.has_value()) {
        AppInputProfile updated = profiles[*existing];
        updated.enabled = enabled;
        if (origin.has_value()) {
            updated.origin = *origin;
        }
        if (updated == profiles[*existing]) {
            return false;
        }
        profiles[*existing] = std::move(updated);
        return true;
    }
    if (profiles.size() >= MAX_APP_INPUT_PROFILE_RULES) {
        return false;
    }
    profiles.push_back({
        normalized, enabled, NormalizeAppInputMethod(fallback_method),
        origin.value_or(AppInputProfileOrigin::Manual)});
    return true;
}

inline bool ToggleAppInputProfileEnabled(
    std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name,
    core::InputMethod fallback_method,
    std::optional<AppInputProfileOrigin> origin = std::nullopt) {
    profiles = NormalizeAppInputProfiles(profiles);
    const std::wstring normalized = NormalizeProcessName(std::wstring(process_name));
    if (!IsValidAppProfileProcessName(normalized) ||
        (origin.has_value() &&
         !IsValidAppInputProfileOrigin(*origin))) {
        return false;
    }
    const auto existing = FindAppInputProfileIndex(profiles, normalized);
    if (existing.has_value()) {
        profiles[*existing].enabled = !profiles[*existing].enabled;
        if (origin.has_value()) {
            profiles[*existing].origin = *origin;
        }
        return true;
    }
    if (profiles.size() >= MAX_APP_INPUT_PROFILE_RULES) {
        return false;
    }
    profiles.push_back({
        normalized, false, NormalizeAppInputMethod(fallback_method),
        origin.value_or(AppInputProfileOrigin::Manual)});
    return true;
}

inline bool RemoveAppInputProfile(
    std::vector<AppInputProfile>& profiles,
    std::wstring_view process_name) {
    profiles = NormalizeAppInputProfiles(profiles);
    const auto existing = FindAppInputProfileIndex(profiles, process_name);
    if (!existing.has_value()) {
        return false;
    }
    profiles.erase(profiles.begin() + static_cast<std::ptrdiff_t>(*existing));
    return true;
}

struct AppInputProfilesParseResult {
    std::vector<AppInputProfile> profiles;
    size_t invalid_records = 0;
    size_t duplicate_records = 0;
    bool schema_valid = false;
    bool limit_exceeded = false;
};

inline wchar_t AppInputMethodPersistenceCode(core::InputMethod method) noexcept {
    switch (method) {
        case core::InputMethod::Telex:
            return L'0';
        case core::InputMethod::SimpleTelex:
            return L'1';
        case core::InputMethod::VNI:
            return L'2';
        default:
            return L'\0';
    }
}

inline std::optional<core::InputMethod> ParseAppInputMethodPersistenceCode(
    std::wstring_view value) noexcept {
    if (value == L"0") return core::InputMethod::Telex;
    if (value == L"1") return core::InputMethod::SimpleTelex;
    if (value == L"2") return core::InputMethod::VNI;
    return std::nullopt;
}

inline wchar_t AppInputProfileOriginPersistenceCode(
    AppInputProfileOrigin origin) noexcept {
    switch (origin) {
        case AppInputProfileOrigin::Manual:
            return L'0';
        case AppInputProfileOrigin::Automatic:
            return L'1';
        default:
            return L'\0';
    }
}

inline std::optional<AppInputProfileOrigin>
ParseAppInputProfileOriginPersistenceCode(
    std::wstring_view value) noexcept {
    if (value == L"0") return AppInputProfileOrigin::Manual;
    if (value == L"1") return AppInputProfileOrigin::Automatic;
    return std::nullopt;
}

inline std::optional<size_t> RawMultiStringCharCount(
    const std::vector<std::wstring>& values) noexcept {
    if (values.empty()) {
        return 2;
    }

    size_t total_chars = 1;
    for (const auto& value : values) {
        if (value.find(L'\0') != std::wstring::npos ||
            value.length() + 1 >
                MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS - total_chars) {
            return std::nullopt;
        }
        total_chars += value.length() + 1;
    }
    return total_chars;
}

inline std::optional<std::vector<AppInputProfile>>
NormalizeAppInputProfilesForPersistence(
    const std::vector<AppInputProfile>& profiles) {
    if (profiles.size() > MAX_APP_INPUT_PROFILE_RULES) {
        return std::nullopt;
    }

    std::vector<AppInputProfile> normalized;
    normalized.reserve(profiles.size());
    for (const auto& profile : profiles) {
        AppInputProfile item = profile;
        item.process_name = NormalizeProcessName(std::move(item.process_name));
        if (!IsValidAppProfileProcessName(item.process_name) ||
            !IsValidAppInputMethod(item.preferred_method) ||
            !IsValidAppInputProfileOrigin(item.origin)) {
            return std::nullopt;
        }
        const auto duplicate = FindAppInputProfileIndex(
            normalized, item.process_name);
        if (duplicate.has_value()) {
            normalized.erase(
                normalized.begin() + static_cast<std::ptrdiff_t>(*duplicate));
        }
        normalized.push_back(std::move(item));
    }
    return normalized;
}

struct AppInputProfilesSerializeResult {
    std::vector<std::wstring> records;
    size_t serialized_chars = 0;
    bool success = false;
};

inline AppInputProfilesSerializeResult SerializeAppInputProfiles(
    const std::vector<AppInputProfile>& profiles) {
    AppInputProfilesSerializeResult result;
    const auto normalized = NormalizeAppInputProfilesForPersistence(profiles);
    if (!normalized.has_value()) {
        return result;
    }

    std::vector<std::wstring> records;
    records.reserve(normalized->size() + 1);
    records.emplace_back(APP_INPUT_PROFILES_SCHEMA_V1);

    for (const auto& profile : *normalized) {
        const wchar_t method_code = AppInputMethodPersistenceCode(profile.preferred_method);
        const wchar_t origin_code =
            AppInputProfileOriginPersistenceCode(profile.origin);
        if (method_code == L'\0' || origin_code == L'\0') {
            return result;
        }
        std::wstring record = profile.process_name;
        record += profile.enabled ? L"\t1\t" : L"\t0\t";
        record.push_back(method_code);
        record.push_back(L'\t');
        record.push_back(origin_code);
        if (record.length() > MAX_APP_INPUT_PROFILE_RECORD_CHARS) {
            return result;
        }
        records.push_back(std::move(record));
    }

    const auto serialized_chars = RawMultiStringCharCount(records);
    if (!serialized_chars.has_value() ||
        *serialized_chars > MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS) {
        return result;
    }
    result.records = std::move(records);
    result.serialized_chars = *serialized_chars;
    result.success = true;
    return result;
}

inline AppInputProfilesParseResult ParseAppInputProfiles(
    const std::vector<std::wstring>& records) {
    AppInputProfilesParseResult result;
    if (records.empty() || records.front() != APP_INPUT_PROFILES_SCHEMA_V1) {
        return result;
    }
    result.schema_valid = true;
    if (records.size() > MAX_APP_INPUT_PROFILE_RULES + 1) {
        result.limit_exceeded = true;
        result.profiles.clear();
        return result;
    }

    size_t total_chars = 1;
    for (const auto& record : records) {
        if (record.length() > MAX_APP_INPUT_PROFILE_RECORD_CHARS ||
            total_chars + record.length() + 1 >
                MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS) {
            result.limit_exceeded = true;
            result.profiles.clear();
            return result;
        }
        total_chars += record.length() + 1;
    }

    for (size_t i = 1; i < records.size(); ++i) {
        const std::wstring_view record(records[i]);
        const size_t first_tab = record.find(L'\t');
        const size_t second_tab = first_tab == std::wstring_view::npos
            ? std::wstring_view::npos
            : record.find(L'\t', first_tab + 1);
        const size_t third_tab = second_tab == std::wstring_view::npos
            ? std::wstring_view::npos
            : record.find(L'\t', second_tab + 1);
        if (first_tab == std::wstring_view::npos ||
            second_tab == std::wstring_view::npos ||
            third_tab == std::wstring_view::npos) {
            ++result.invalid_records;
            continue;
        }
        // Anything past the fourth field is ignored rather than rejected. A
        // later version can then append a field and keep this schema line,
        // which matters because changing the line is what sends every older
        // build down the path where it cannot read the value at all and
        // replaces it with an empty list. An older build still drops the new
        // field when it writes the record back - one field, not every rule.
        const size_t fourth_tab = record.find(L'\t', third_tab + 1);
        const size_t origin_length =
            fourth_tab == std::wstring_view::npos
                ? std::wstring_view::npos
                : fourth_tab - third_tab - 1;

        std::wstring process_name = NormalizeProcessName(
            std::wstring(record.substr(0, first_tab)));
        const std::wstring_view enabled_value =
            record.substr(first_tab + 1, second_tab - first_tab - 1);
        const auto method = ParseAppInputMethodPersistenceCode(
            record.substr(second_tab + 1, third_tab - second_tab - 1));
        const auto origin = ParseAppInputProfileOriginPersistenceCode(
            record.substr(third_tab + 1, origin_length));
        if (!IsValidAppProfileProcessName(process_name) ||
            (enabled_value != L"0" && enabled_value != L"1") ||
            !method.has_value() || !origin.has_value()) {
            ++result.invalid_records;
            continue;
        }

        const auto duplicate = FindAppInputProfileIndex(result.profiles, process_name);
        if (duplicate.has_value()) {
            result.profiles.erase(
                result.profiles.begin() + static_cast<std::ptrdiff_t>(*duplicate));
            ++result.duplicate_records;
        }
        result.profiles.push_back({
            std::move(process_name), enabled_value == L"1", *method,
            *origin});
    }
    return result;
}

struct LegacyAppTypingMode {
    std::wstring process_name;
    DWORD mode = 0;
};

inline std::vector<AppInputProfile> MigrateAppInputProfiles(
    const std::vector<AppInputProfile>& new_profiles,
    const std::vector<std::wstring>& legacy_blocked_apps,
    const std::vector<std::wstring>& legacy_auto_blocked_apps,
    const std::vector<LegacyAppTypingMode>& legacy_typing_modes,
    core::InputMethod global_method) {
    std::vector<AppInputProfile> migrated = NormalizeAppInputProfiles(new_profiles);
    const std::vector<AppInputProfile> explicit_profiles = migrated;
    const core::InputMethod fallback = NormalizeAppInputMethod(global_method);

    std::vector<std::wstring> normalized_legacy_blocked;
    for (const auto& raw_process_name : legacy_blocked_apps) {
        const std::wstring process_name = NormalizeProcessName(raw_process_name);
        if (!IsValidAppProfileProcessName(process_name)) {
            continue;
        }
        bool duplicate = false;
        for (const auto& existing : normalized_legacy_blocked) {
            if (existing == process_name) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            normalized_legacy_blocked.push_back(process_name);
        }
    }
    std::vector<std::wstring> normalized_legacy_auto_blocked;
    for (const auto& raw_process_name : legacy_auto_blocked_apps) {
        const std::wstring process_name = NormalizeProcessName(raw_process_name);
        if (!IsValidAppProfileProcessName(process_name)) {
            continue;
        }
        bool duplicate = false;
        for (const auto& existing : normalized_legacy_auto_blocked) {
            if (existing == process_name) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            normalized_legacy_auto_blocked.push_back(process_name);
        }
    }
    const auto is_automatic_block = [&](std::wstring_view process_name) {
        for (const auto& automatic : normalized_legacy_auto_blocked) {
            if (automatic == process_name) {
                return true;
            }
        }
        return false;
    };
    for (const auto& process_name : normalized_legacy_blocked) {
        if (migrated.size() >= MAX_APP_INPUT_PROFILE_RULES) break;
        if (!FindAppInputProfileIndex(migrated, process_name).has_value()) {
            migrated.push_back({
                process_name, false, fallback,
                is_automatic_block(process_name)
                    ? AppInputProfileOrigin::Automatic
                    : AppInputProfileOrigin::Manual});
        }
    }
    for (const auto& legacy : legacy_typing_modes) {
        if (legacy.mode != 0 && legacy.mode != 1) {
            continue;
        }
        const std::wstring process_name = NormalizeProcessName(legacy.process_name);
        if (!IsValidAppProfileProcessName(process_name) ||
            FindAppInputProfileIndex(explicit_profiles, process_name).has_value()) {
            continue;
        }
        SetAppInputProfileEnabled(
            migrated, process_name, legacy.mode == 0, fallback,
            AppInputProfileOrigin::Automatic);
    }
    return migrated;
}

inline std::vector<AppInputProfile> MigrateAppInputProfiles(
    const std::vector<AppInputProfile>& new_profiles,
    const std::vector<std::wstring>& legacy_blocked_apps,
    const std::vector<LegacyAppTypingMode>& legacy_typing_modes,
    core::InputMethod global_method) {
    return MigrateAppInputProfiles(
        new_profiles, legacy_blocked_apps, {}, legacy_typing_modes,
        global_method);
}

inline std::vector<AppInputProfile> ResolveLoadedAppInputProfiles(
    bool authoritative_source_present,
    const std::vector<AppInputProfile>& persisted_profiles,
    const std::vector<std::wstring>& legacy_blocked_apps,
    const std::vector<std::wstring>& legacy_auto_blocked_apps,
    const std::vector<LegacyAppTypingMode>& legacy_typing_modes,
    core::InputMethod global_method) {
    if (authoritative_source_present) {
        return NormalizeAppInputProfiles(persisted_profiles);
    }
    return MigrateAppInputProfiles(
        {}, legacy_blocked_apps, legacy_auto_blocked_apps,
        legacy_typing_modes, global_method);
}

inline bool CanUseAutomaticAppInputProfile(
    const IMEConfig& config,
    std::wstring_view process_name) {
    const std::wstring normalized = NormalizeProcessName(
        std::wstring(process_name));
    return config.enable_app_input_profiles &&
        config.enable_auto_app_input_profiles &&
        IsValidAppProfileProcessName(normalized);
}

inline bool ApplyAppInputModeWithOrigin(
    IMEConfig& config,
    std::wstring_view process_name,
    AppInputMode mode,
    AppInputProfileOrigin origin) {
    const std::wstring normalized = NormalizeProcessName(
        std::wstring(process_name));
    const auto method = InputMethodForAppInputMode(mode);
    if (!IsValidAppProfileProcessName(normalized) ||
        (mode != AppInputMode::Off && !method.has_value())) {
        return false;
    }

    const std::vector<AppInputProfile> previous_profiles =
        config.app_input_profiles;
    UpsertAppInputMode(
        config.app_input_profiles, normalized, mode, config.input_method,
        origin);
    const auto applied = LookupAppInputProfile(
        config.app_input_profiles, normalized);
    if (!applied.has_value() ||
        AppInputModeForProfile(*applied) != mode ||
        applied->origin != origin) {
        return false;
    }
    return previous_profiles != config.app_input_profiles;
}

inline bool ApplyAutomaticAppInputMode(
    IMEConfig& config,
    std::wstring_view process_name,
    AppInputMode mode) {
    return ApplyAppInputModeWithOrigin(
        config, process_name, mode, AppInputProfileOrigin::Automatic);
}

inline bool RestoreAutomaticAppInputProfileOnActivate(
    IMEConfig& config,
    std::wstring_view process_name) {
    if (!CanUseAutomaticAppInputProfile(config, process_name)) {
        return false;
    }
    const auto profile = LookupAppInputProfile(
        config.app_input_profiles, process_name);
    if (!profile.has_value() || profile->enabled ||
        profile->origin != AppInputProfileOrigin::Automatic) {
        return false;
    }

    const std::vector<AppInputProfile> previous_profiles =
        config.app_input_profiles;
    SetAppInputProfileEnabled(
        config.app_input_profiles, process_name, true,
        config.input_method, AppInputProfileOrigin::Automatic);
    return previous_profiles != config.app_input_profiles;
}

inline bool ShouldLearnAutomaticOffOnDeactivate(
    bool enable_app_input_profiles,
    bool enable_auto_app_input_profiles,
    bool activation_ready,
    bool process_valid,
    bool foreground_process_matches,
    bool foreground_thread_matches) noexcept {
    return enable_app_input_profiles && enable_auto_app_input_profiles &&
        activation_ready && process_valid && foreground_process_matches &&
        foreground_thread_matches;
}

inline bool LearnAutomaticOffOnDeactivate(
    IMEConfig& config,
    std::wstring_view process_name) {
    if (!CanUseAutomaticAppInputProfile(config, process_name)) {
        return false;
    }

    // A Manual Off rule is left alone; a Manual On one is deliberately not,
    // because switching the input method away inside an app is an explicit
    // action and is meant to be learned. See the manual-on.exe test.
    const auto existing = LookupAppInputProfile(
        config.app_input_profiles, process_name);
    if (existing.has_value() && !existing->enabled &&
        existing->origin == AppInputProfileOrigin::Manual) {
        return false;
    }

    return ApplyAutomaticAppInputMode(
        config, process_name, AppInputMode::Off);
}

enum class AppInputUpdateTarget : uint8_t {
    Global = 0,
    ExistingProfile = 1,
    AutomaticProfile = 2,
};

struct AppInputUpdateResult {
    AppInputUpdateTarget target = AppInputUpdateTarget::Global;
    bool changed = false;
};

inline AppInputUpdateTarget ResolveAppInputUpdateTarget(
    const IMEConfig& config,
    std::wstring_view process_name) {
    const std::wstring normalized = NormalizeProcessName(
        std::wstring(process_name));
    if (!config.enable_app_input_profiles ||
        !IsValidAppProfileProcessName(normalized)) {
        return AppInputUpdateTarget::Global;
    }
    if (LookupAppInputProfile(
            config.app_input_profiles, normalized).has_value()) {
        return AppInputUpdateTarget::ExistingProfile;
    }
    return config.enable_auto_app_input_profiles
        ? AppInputUpdateTarget::AutomaticProfile
        : AppInputUpdateTarget::Global;
}

inline AppInputUpdateResult ApplyUserSelectedInputMode(
    IMEConfig& config,
    std::wstring_view process_name,
    AppInputMode mode) {
    const AppInputUpdateTarget target = ResolveAppInputUpdateTarget(
        config, process_name);
    if (target == AppInputUpdateTarget::AutomaticProfile) {
        // Reaching this function at all means a person asked for it - the tray
        // menu, or the on/off hotkey. That is a hand-made rule, so it is Manual
        // and it lasts: an Automatic one would be cleared again by the next
        // Activate, which is why switching an app off with the hotkey never
        // stuck. It also shows up in the settings window like any other rule.
        return {
            target,
            ApplyAppInputModeWithOrigin(
                config, process_name, mode, AppInputProfileOrigin::Manual)};
    }
    if (target == AppInputUpdateTarget::ExistingProfile) {
        const auto existing = LookupAppInputProfile(
            config.app_input_profiles, process_name);
        if (!existing.has_value()) {
            return {target, false};
        }
        const auto method = InputMethodForAppInputMode(mode);
        if (mode != AppInputMode::Off && !method.has_value()) {
            return {target, false};
        }

        // An explicit choice owns the rule, including one initially learned
        // automatically. A tray click or global hotkey never reaches the IME's
        // local cancellation path; leaving this Automatic would let a pending
        // activation restore undo the user's newer Off choice. Manual rules
        // remain Manual, and their preferred input method is preserved.
        return {
            target,
            UpsertAppInputMode(
                config.app_input_profiles, process_name, mode,
                config.input_method, AppInputProfileOrigin::Manual)};
    }

    const auto method = InputMethodForAppInputMode(mode);
    if (mode != AppInputMode::Off && !method.has_value()) {
        return {target, false};
    }
    const DWORD previous_typing_mode = config.typing_mode;
    const core::InputMethod previous_method = config.input_method;
    if (mode == AppInputMode::Off) {
        config.typing_mode = 1;
    } else {
        config.typing_mode = 0;
        config.input_method = *method;
    }
    return {
        target,
        previous_typing_mode != config.typing_mode ||
            previous_method != config.input_method};
}

inline AppInputUpdateResult ToggleUserInputMode(
    IMEConfig& config,
    std::wstring_view process_name) {
    const AppInputUpdateTarget target = ResolveAppInputUpdateTarget(
        config, process_name);
    if (target != AppInputUpdateTarget::Global) {
        const ResolvedAppInputProfile effective =
            ResolveEffectiveAppInputProfile(
                true, config.app_input_profiles, process_name,
                config.typing_mode == 0, config.input_method);
        const AppInputMode next_mode = effective.enabled
            ? AppInputMode::Off
            : AppInputModeForMethod(effective.input_method);
        return ApplyUserSelectedInputMode(config, process_name, next_mode);
    }
    return ApplyUserSelectedInputMode(
        config, process_name,
        config.typing_mode == 0 ? AppInputMode::Off
                                : AppInputModeForMethod(config.input_method));
}

inline bool ResolveAppInputProfileSetting(
    std::optional<DWORD> new_value,
    std::optional<DWORD> legacy_value,
    bool default_value = true) noexcept {
    if (new_value.has_value() && *new_value <= 1) {
        return *new_value != 0;
    }
    if (legacy_value.has_value() && *legacy_value <= 1) {
        return *legacy_value != 0;
    }
    return default_value;
}

inline bool ResolveEnableAppInputProfiles(
    std::optional<DWORD> new_value,
    std::optional<DWORD> legacy_enable_app_blocklist,
    std::optional<DWORD> legacy_enable_auto_exclude) noexcept {
    const bool legacy_default = ResolveAppInputProfileSetting(
        std::nullopt, legacy_enable_auto_exclude, true);
    return ResolveAppInputProfileSetting(
        new_value, legacy_enable_app_blocklist, legacy_default);
}

inline bool IsBuiltInNativeBypassProcess(std::wstring_view process_name) {
    return NormalizeProcessName(std::wstring(process_name)) == L"taskmgr.exe";
}

inline bool ShouldTreatShellSurfaceAsNative(bool focused_win32_edit, bool native_surface_match) noexcept {
    return native_surface_match && !focused_win32_edit;
}

// Enter and Tab are eaten to commit the composition first, and then have to
// reach the host, or the keystroke is simply lost.
//
// Tab always replays. Its whole meaning is "move on" - to the next cell, the
// next field - so swallowing it strands the typist, which is what happened in
// an Excel cell: the surface is neither a single-line Edit nor a scope that
// asks for replay, so the first Tab after typing went nowhere.
//
// Enter is not unconditional. It sends the message, submits the form, runs the
// cell - so it replays only where a host is known to need it, or where the
// surface says so.
//
// A held modifier makes no difference here, and a version that stopped the
// replay for one turned Shift+Enter in Telegram into two keypresses: the first
// committed and the second made the new line.
//
// The replay does lose something under Shift, but not what that guard assumed.
// What it loses is the character a shifted key would have produced - a replayed
// Shift+0 arrives as "0" rather than ")" - which is why the web rich-text
// branch will not use it and says so. Enter and Tab produce no character. The
// virtual key is the same either way, the host reads the modifier state itself,
// and the user is still holding the key down when the replay goes out.
inline bool ShouldReplayNativeKeyAfterCommit(
    bool is_tab,
    bool native_enter_app,
    bool focus_single_line_edit,
    bool context_single_line_edit,
    bool replay_scope) noexcept {
    return is_tab || native_enter_app || focus_single_line_edit ||
           context_single_line_edit || replay_scope;
}

// The file-name box in a Save As or Open dialog, and Explorer's address and
// rename boxes. What they have in common is a shell suggestion list, and the
// list refreshes on WM_CHAR and on nothing else - so text that arrives through
// TSF, which sends no keyboard message at all, leaves it showing whatever it
// was showing before. That is why a name had to be typed out almost in full
// before its own file appeared underneath it.
//
// The pairing is what makes this safe to act on. A bare Edit is every text box
// in Windows; an Edit inside a dialog or an Explorer frame is the small set
// that actually has a list to refresh.
inline bool EqualsIgnoreCaseAscii(
    std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        wchar_t lhs = a[i];
        wchar_t rhs = b[i];
        if (lhs >= L'A' && lhs <= L'Z') lhs = lhs - L'A' + L'a';
        if (rhs >= L'A' && rhs <= L'Z') rhs = rhs - L'A' + L'a';
        if (lhs != rhs) {
            return false;
        }
    }
    return true;
}

inline bool IsShellSuggestionSurfaceClass(
    std::wstring_view focus_class, std::wstring_view frame_class) noexcept {
    if (!EqualsIgnoreCaseAscii(focus_class, L"Edit")) {
        return false;
    }
    return EqualsIgnoreCaseAscii(frame_class, L"#32770") ||
           EqualsIgnoreCaseAscii(frame_class, L"CabinetWClass") ||
           EqualsIgnoreCaseAscii(frame_class, L"ExploreWClass");
}

// Identity of the settings program's own file, as it was when the program
// started. An update replaces the file on disk while the old one keeps running
// from memory, and the two then disagree about what a setting means - the tray
// writes what its build understood, the freshly installed service reads what
// its build expects, and a setting changed from the tray appears not to take.
// That is not a hypothetical: it is a day's worth of a user changing a setting,
// seeing no effect, and neither of us knowing why.
struct BinaryStamp {
    unsigned long long write_time = 0;
    unsigned long long size = 0;
    bool operator==(const BinaryStamp&) const = default;
};

// Restart only when the file has actually changed and the user is not in the
// middle of something. Settings being edited would be lost, and the update can
// wait for the window to close - nothing about it is urgent.
inline bool ShouldRestartForUpdatedBuild(
    const BinaryStamp& started_with,
    const BinaryStamp& on_disk,
    bool settings_window_open) noexcept {
    if (on_disk.write_time == 0 && on_disk.size == 0) {
        return false;  // unreadable: say nothing rather than restart blindly
    }
    if (started_with == on_disk) {
        return false;
    }
    return !settings_window_open;
}

// Firefox does not give a key back once it has been told the key was taken.
//
// Ending a word costs two answers: the key is reported eaten so the host asks
// the service to finish the composition first, and then reported not eaten so
// the page receives it. Every other browser honours the second answer. Firefox
// acts on the first and drops the key, which is why a space typed at the end of
// a word in a page did nothing until it was typed again - the first one only
// finished the word.
inline bool IsFirefoxProcessName(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring file = NormalizeProcessName(std::wstring(process_name));
    for (wchar_t& c : file) {
        if (c >= L'A' && c <= L'Z') {
            c = c - L'A' + L'a';
        }
    }
    return file == L"firefox.exe";
}

// A control where a letter means "jump to the entry starting with it" rather
// than "type this". Opening a composition there swallows the key and the jump
// never happens - pressing "a" in a Save dialog's "Save as type" box stopped
// selecting the .ai entry.
//
// Only the drop-down list form of a combo box takes the focus itself. The kind
// with a text field hands the focus to an Edit child instead, so it never
// reaches this test and goes on typing Vietnamese as it should.
inline bool IsTypeToSelectControlClass(std::wstring_view focus_class) noexcept {
    return EqualsIgnoreCaseAscii(focus_class, L"ComboBox");
}

// Two Vietnamese input methods running together is the commonest cause of a
// "Neokey is broken" report that is not Neokey. Both answer the same keystroke
// and each one re-reads what the other typed, which pushes a character out of
// the word and strands the caret inside it - "lai" arriving with a space in the
// middle of it. It is usually noticed after waking from sleep, because that is
// when the other one starts again and switches itself on, so a check that runs
// only at startup would miss the very case that prompts the report.
//
// Returns the name to show the user, or empty when this is not one of them.
inline std::wstring_view CompetingVietnameseImeName(
    std::wstring_view process_name) noexcept {
    struct Known {
        const wchar_t* exe;
        const wchar_t* shown;
    };
    static constexpr Known kKnown[] = {
        {L"unikey.exe", L"UniKey"},
        {L"unikeynt.exe", L"UniKey"},
        {L"evkey.exe", L"EVKey"},
        // The two EVKey ships in its release folder (lamquangminh/EVKey).
        {L"evkey32.exe", L"EVKey"},
        {L"evkey64.exe", L"EVKey"},
        {L"vietkey.exe", L"VietKey"},
        {L"gotiengviet.exe", L"GoTiengViet"},
        {L"openkey.exe", L"OpenKey"},
        // OpenKey's Windows shell under another name (ketviet/VNKey).
        {L"vnkey.exe", L"VNKey"},
        // phatMT97/VKey, standard and Classic editions.
        {L"vkey.exe", L"VKey"},
        {L"vkeyclassic.exe", L"VKey"},
        // gau.io.vn: Gau-win.zip holds only Gau.exe, "Gau (Vietnamese Input
        // Method)", original name gau.exe.
        {L"gau.exe", L"Gau"},
    };
    for (const Known& known : kKnown) {
        if (EqualsIgnoreCaseAscii(process_name, known.exe)) {
            return known.shown;
        }
    }
    // Funput/Funput: the Store build runs as funput.exe, and the portable one
    // is named for its version, "Funput-1.2026.85.exe".
    constexpr std::wstring_view kFunput = L"funput";
    constexpr std::wstring_view kExe = L".exe";
    if (process_name.size() >= kFunput.size() + kExe.size() &&
        EqualsIgnoreCaseAscii(process_name.substr(0, kFunput.size()), kFunput) &&
        EqualsIgnoreCaseAscii(process_name.substr(process_name.size() - kExe.size()), kExe)) {
        return L"Funput";
    }
    return {};
}

inline bool ShouldUseNotepadPlusPlusDirectInline(std::wstring_view process_name, std::wstring_view class_name) {
    if (NormalizeProcessName(std::wstring(process_name)) != L"notepad++.exe") {
        return false;
    }

    std::wstring normalized_class(class_name);
    for (wchar_t& c : normalized_class) {
        if (c >= L'A' && c <= L'Z') {
            c = c - L'A' + L'a';
        }
    }
    return normalized_class == L"edit" || normalized_class == L"scintilla";
}

// Notepad as it was before Windows 11: one multi-line Edit control. A
// composition there is drawn in a window of its own over the text after the
// caret, and the word only goes into the text when it ends. A user typing in
// the middle of a line saw "thiếu" cover the "dữ" after it until Space, and a
// click elsewhere carried the unfinished word to the new place. Written
// straight into the Edit, as Notepad++'s boxes are, the word is part of the
// text as it is typed. Windows 11's Notepad types into a RichEditD2DPT window,
// not an Edit, and keeps its composition. "notepad.exe:composition" in the
// direct-app list brings the composition back here too.
inline bool ShouldUseClassicNotepadDirectInline(
    std::wstring_view process_name, std::wstring_view class_name) {
    if (NormalizeProcessName(std::wstring(process_name)) != L"notepad.exe") {
        return false;
    }
    std::wstring normalized_class(class_name);
    for (wchar_t& c : normalized_class) {
        if (c >= L'A' && c <= L'Z') {
            c = c - L'A' + L'a';
        }
    }
    return normalized_class == L"edit";
}

inline bool ShouldCommitNotepadPlusPlusDirectInlineBoundary(
    std::wstring_view process_name,
    std::wstring_view class_name,
    wchar_t ch) {
    return ch == L' ' && ShouldUseNotepadPlusPlusDirectInline(process_name, class_name);
}

// Whether a console window's title names a program that wants Esc for itself
// - an editor or a remote shell running in the console - so that Esc on a word
// being typed is passed on to it as well as reverting the word. Matched as
// whole words, the title split at anything not a letter or digit: found
// anywhere in it, "vi" matched "antigravity", "service", "review" and
// "Visual", and Esc reached PowerShell and CMD, which clear the whole line.
inline bool ConsoleTitleNamesEscapeProgram(std::wstring_view title) noexcept {
    constexpr std::wstring_view kPrograms[] = {
        L"vi", L"vim", L"nvim", L"ssh", L"nano", L"tmux", L"emacs", L"wsl",
        L"bash"};
    wchar_t word[16] = {};
    size_t length = 0;
    bool too_long = false;
    const auto word_names_program = [&] {
        if (length == 0 || too_long) {
            return false;
        }
        const std::wstring_view found(word, length);
        for (const std::wstring_view program : kPrograms) {
            if (found == program) {
                return true;
            }
        }
        return false;
    };
    for (const wchar_t c : title) {
        const bool letter = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
        const bool digit = c >= L'0' && c <= L'9';
        if (letter || digit) {
            if (length < std::size(word)) {
                word[length++] = (c >= L'A' && c <= L'Z')
                    ? static_cast<wchar_t>(c - L'A' + L'a')
                    : c;
            } else {
                too_long = true;
            }
            continue;
        }
        if (word_names_program()) {
            return true;
        }
        length = 0;
        too_long = false;
    }
    return word_names_program();
}

// Whether the caret is still where Neokey left it, at the end of the word it
// is writing straight into the control, so the next key goes on with that word.
// Anywhere else and the word is over: the next key would rewrite a span of
// text that is no longer the word. Being past the word's start used to be
// enough, and a Ctrl+End, Ctrl+Backspace or Ctrl+Z in the middle of a word -
// none of which ends it - had the next letter overwrite whatever now lay where
// the word had been. Scintilla counts in bytes, a Win32 Edit in characters.
inline bool CanContinueScintillaDirectInline(
    bool has_inline,
    size_t inline_start,
    size_t inline_byte_length,
    size_t selection_start,
    size_t selection_end) noexcept {
    return has_inline && selection_start == selection_end &&
           selection_start == inline_start + inline_byte_length;
}

// No caret recorded for a word written into a Win32 Edit.
inline constexpr size_t kNoDirectInlineCaret = static_cast<size_t>(-1);

inline bool CanContinueWin32EditDirectInline(
    size_t inline_length,
    size_t inline_caret,
    size_t selection_start,
    size_t selection_end) noexcept {
    return inline_length > 0 && inline_caret != kNoDirectInlineCaret &&
           inline_caret >= inline_length && selection_start == selection_end &&
           selection_start == inline_caret;
}

inline std::vector<std::wstring> NormalizeProcessList(const std::vector<std::wstring>& apps) {
    std::vector<std::wstring> normalized;
    for (const auto& app : apps) {
        std::wstring name = NormalizeProcessName(app);
        if (name.empty()) continue;

        bool exists = false;
        for (const auto& existing : normalized) {
            if (existing == name) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            normalized.push_back(std::move(name));
        }
    }
    return normalized;
}

// Window class names, not process names: no path to strip and no ".exe" to
// assume. Trimmed, lower-cased so the list compares the way ClassNameEquals
// does, and de-duplicated.
inline std::vector<std::wstring> NormalizeWindowClassList(
    const std::vector<std::wstring>& classes) {
    std::vector<std::wstring> normalized;
    for (const auto& raw : classes) {
        std::wstring name(raw);
        const size_t first = name.find_first_not_of(L" \t\r\n\"");
        if (first == std::wstring::npos) continue;
        const size_t last = name.find_last_not_of(L" \t\r\n\"");
        name = name.substr(first, last - first + 1);
        if (name.empty()) continue;

        for (wchar_t& c : name) {
            if (c >= L'A' && c <= L'Z') {
                c = static_cast<wchar_t>(c - L'A' + L'a');
            }
        }

        bool exists = false;
        for (const auto& existing : normalized) {
            if (existing == name) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            normalized.push_back(std::move(name));
        }
    }
    return normalized;
}

inline std::vector<std::wstring> ParseProcessListText(std::wstring_view text) {
    std::vector<std::wstring> apps;
    size_t start = 0;
    while (start <= text.length()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring_view::npos) {
            end = text.length();
        }

        apps.emplace_back(text.substr(start, end - start));
        if (end == text.length()) break;
        start = end + 1;
    }
    return NormalizeProcessList(apps);
}

// Rewrites each line as "name:mode" through the very parser the IME reads it
// back with. It used to re-implement that parsing and knew only inline and
// commit, so every "app.exe:sendkey" the settings window offered was silently
// saved as "app.exe:inline" - the mode could be typed but never took effect.
inline std::vector<std::wstring> NormalizeDirectAppsList(const std::vector<std::wstring>& apps) {
    std::vector<std::wstring> normalized;
    for (const auto& app : apps) {
        const DirectAppEntry parsed = ParseDirectAppEntry(app);
        std::wstring norm_name = NormalizeProcessName(parsed.process_name);
        if (norm_name.empty()) continue;

        bool exists = false;
        for (const auto& existing : normalized) {
            const size_t ext_colon = existing.find_last_of(L':');
            const std::wstring ext_name = ext_colon != std::wstring::npos
                ? existing.substr(0, ext_colon)
                : existing;
            if (ext_name == norm_name) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            normalized.push_back(
                norm_name + L":" + DirectAppModeName(parsed.mode));
        }
    }
    return normalized;
}

inline std::vector<std::wstring> ParseDirectAppsListText(std::wstring_view text) {
    std::vector<std::wstring> apps;
    size_t start = 0;
    while (start <= text.length()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring_view::npos) {
            end = text.length();
        }

        apps.emplace_back(text.substr(start, end - start));
        if (end == text.length()) break;
        start = end + 1;
    }
    return NormalizeDirectAppsList(apps);
}

inline std::wstring ProcessListToText(const std::vector<std::wstring>& apps) {
    std::wstring text;
    for (const auto& app : apps) {
        if (!text.empty()) {
            text += L"\r\n";
        }
        text += app;
    }
    return text;
}

inline bool ContainsProcessName(const std::vector<std::wstring>& apps, std::wstring_view process_name) {
    std::wstring name = NormalizeProcessName(std::wstring(process_name));
    if (name.empty()) {
        return false;
    }
    for (const auto& app : apps) {
        if (app == name) {
            return true;
        }
    }
    return false;
}

inline bool EraseProcessName(std::vector<std::wstring>& apps, std::wstring_view process_name) {
    std::wstring name = NormalizeProcessName(std::wstring(process_name));
    if (name.empty()) {
        return false;
    }

    bool erased = false;
    std::vector<std::wstring> kept;
    kept.reserve(apps.size());
    for (const auto& app : apps) {
        if (app == name) {
            erased = true;
        } else {
            kept.push_back(app);
        }
    }
    apps = std::move(kept);
    return erased;
}

inline std::optional<std::vector<AppInputProfile>>
PrepareAppInputProfilesForSave(
    const std::vector<AppInputProfile>& profiles) {
    return NormalizeAppInputProfilesForPersistence(profiles);
}

inline std::vector<std::wstring> ReadMultiStringValue(HKEY hKey, const wchar_t* valueName) {
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != REG_MULTI_SZ || size == 0) {
        return {};
    }

    std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buffer.data()), &size) != ERROR_SUCCESS || type != REG_MULTI_SZ) {
        return {};
    }

    std::vector<std::wstring> values;
    const wchar_t* cur = buffer.data();
    while (*cur != L'\0') {
        std::wstring value(cur);
        values.push_back(std::move(value));
        cur += wcslen(cur) + 1;
    }
    return NormalizeProcessList(values);
}

// Same read, without the process-name normalisation: callers holding something
// that is not a process name do their own.
inline std::vector<std::wstring> ReadRawMultiStringValue(
    HKEY hKey, const wchar_t* valueName) {
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &size) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ || size == 0) {
        return {};
    }

    std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buffer.data()), &size) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ) {
        return {};
    }

    std::vector<std::wstring> values;
    const wchar_t* cur = buffer.data();
    while (*cur != L'\0') {
        values.emplace_back(cur);
        cur += wcslen(cur) + 1;
    }
    return values;
}

inline bool WriteMultiStringValue(HKEY hKey, const wchar_t* valueName, const std::vector<std::wstring>& values) {
    std::vector<std::wstring> normalized = NormalizeProcessList(values);
    std::vector<wchar_t> buffer;
    for (const auto& value : normalized) {
        buffer.insert(buffer.end(), value.begin(), value.end());
        buffer.push_back(L'\0');
    }
    if (normalized.empty()) {
        buffer.push_back(L'\0');
    }
    buffer.push_back(L'\0');

    return RegSetValueExW(
               hKey, valueName, 0, REG_MULTI_SZ,
               reinterpret_cast<const BYTE*>(buffer.data()),
               static_cast<DWORD>(buffer.size() * sizeof(wchar_t))) ==
        ERROR_SUCCESS;
}

inline std::optional<DWORD> ReadRegistryDword(HKEY hKey, const wchar_t* value_name) {
    DWORD type = 0;
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegQueryValueExW(
            hKey, value_name, nullptr, &type,
            reinterpret_cast<LPBYTE>(&value), &size) != ERROR_SUCCESS ||
        type != REG_DWORD || size != sizeof(value)) {
        return std::nullopt;
    }
    return value;
}

inline std::optional<std::vector<std::wstring>> ReadBoundedRawMultiStringValue(
    HKEY hKey,
    const wchar_t* value_name,
    size_t max_serialized_chars = MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS,
    size_t max_records = MAX_APP_INPUT_PROFILE_RULES + 1) {
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(hKey, value_name, nullptr, &type, nullptr, &size) !=
            ERROR_SUCCESS ||
        type != REG_MULTI_SZ || size < 2 * sizeof(wchar_t) ||
        size % sizeof(wchar_t) != 0 ||
        size > max_serialized_chars * sizeof(wchar_t)) {
        return std::nullopt;
    }

    std::vector<wchar_t> buffer(size / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(
            hKey, value_name, nullptr, &type,
            reinterpret_cast<LPBYTE>(buffer.data()), &size) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ) {
        return std::nullopt;
    }

    const size_t char_count = size / sizeof(wchar_t);
    if (char_count < 2 || buffer[char_count - 1] != L'\0' ||
        buffer[char_count - 2] != L'\0') {
        return std::nullopt;
    }

    std::vector<std::wstring> records;
    size_t offset = 0;
    while (offset < char_count - 1 && buffer[offset] != L'\0') {
        size_t end = offset;
        while (end < char_count && buffer[end] != L'\0') {
            ++end;
        }
        if (end == char_count) {
            return std::nullopt;
        }
        records.emplace_back(buffer.data() + offset, end - offset);
        if (records.size() > max_records) {
            return std::nullopt;
        }
        offset = end + 1;
    }
    return records;
}

inline bool WriteRawMultiStringValue(
    HKEY hKey,
    const wchar_t* value_name,
    const std::vector<std::wstring>& values) {
    const auto total_chars = RawMultiStringCharCount(values);
    if (!total_chars.has_value() ||
        *total_chars > MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS) {
        return false;
    }

    std::vector<wchar_t> buffer;
    buffer.reserve(*total_chars);
    for (const auto& value : values) {
        buffer.insert(buffer.end(), value.begin(), value.end());
        buffer.push_back(L'\0');
    }
    if (values.empty()) {
        buffer.push_back(L'\0');
    }
    buffer.push_back(L'\0');
    if (buffer.size() != *total_chars) {
        return false;
    }
    return RegSetValueExW(
               hKey, value_name, 0, REG_MULTI_SZ,
               reinterpret_cast<const BYTE*>(buffer.data()),
               static_cast<DWORD>(buffer.size() * sizeof(wchar_t))) == ERROR_SUCCESS;
}

// Moves aside an AppInputProfiles value this build could not read, so that
// writing a fresh list over it does not destroy it.
//
// The realistic way to get here is a value written by a newer Neokey whose
// schema line this build does not recognise: a downgrade, or a portable copy of
// an older build run once. That build loads no rules, and without this its next
// save would replace the value it could not read with its own empty list, and
// the rules would be gone rather than merely unread.
//
// Written once. A later pass must not overwrite the original with whatever this
// build put there in between.
inline void PreserveUnreadableAppInputProfiles(HKEY hKey) {
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(
            hKey, REG_VAL_APP_INPUT_PROFILES, nullptr, &type, nullptr,
            &size) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ || size == 0) {
        return;
    }
    // A value this large is not ours whatever it is, and copying it would only
    // move junk around.
    constexpr DWORD kMaxPreservedBytes = 1024u * 1024u;
    if (size > kMaxPreservedBytes) {
        return;
    }
    if (RegQueryValueExW(
            hKey, REG_VAL_APP_INPUT_PROFILES_UNREADABLE, nullptr, nullptr,
            nullptr, nullptr) == ERROR_SUCCESS) {
        return;
    }

    // Read with room to spare: a value that fails the ordinary bound is exactly
    // one of the cases worth keeping, and it must not be dismissed as absent.
    const auto records = ReadBoundedRawMultiStringValue(
        hKey, REG_VAL_APP_INPUT_PROFILES,
        MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS * 4,
        (MAX_APP_INPUT_PROFILE_RULES + 1) * 4);
    if (records.has_value()) {
        const AppInputProfilesParseResult parsed =
            ParseAppInputProfiles(*records);
        if (parsed.schema_valid && !parsed.limit_exceeded) {
            // Readable. The caller is entitled to replace it.
            return;
        }
    }

    std::vector<BYTE> raw(size, 0);
    DWORD read_size = size;
    if (RegQueryValueExW(
            hKey, REG_VAL_APP_INPUT_PROFILES, nullptr, &type, raw.data(),
            &read_size) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ || read_size == 0) {
        return;
    }
    RegSetValueExW(
        hKey, REG_VAL_APP_INPUT_PROFILES_UNREADABLE, 0, REG_MULTI_SZ,
        raw.data(), read_size);
}

inline bool WriteAppInputProfilesToRegistry(
    HKEY hKey,
    const std::vector<AppInputProfile>& profiles) {
    PreserveUnreadableAppInputProfiles(hKey);
    const AppInputProfilesSerializeResult serialized =
        SerializeAppInputProfiles(profiles);
    if (!serialized.success ||
        !WriteRawMultiStringValue(
            hKey, REG_VAL_APP_INPUT_PROFILES, serialized.records)) {
        return false;
    }
    return true;
}

inline std::vector<LegacyAppTypingMode> EnumerateLegacyAppTypingModes(HKEY hKey) {
    std::vector<LegacyAppTypingMode> modes;
    constexpr size_t value_name_capacity =
        MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS + 64;
    const std::wstring_view prefix(REG_APP_TYPING_MODE_PREFIX);

    for (DWORD index = 0;
         index < MAX_LEGACY_APP_TYPING_VALUES_SCANNED;
         ++index) {
        wchar_t value_name[value_name_capacity] = {};
        DWORD value_name_length = static_cast<DWORD>(value_name_capacity);
        DWORD type = 0;
        DWORD value = 0;
        DWORD value_size = sizeof(value);
        const LONG status = RegEnumValueW(
            hKey, index, value_name, &value_name_length, nullptr, &type,
            reinterpret_cast<LPBYTE>(&value), &value_size);
        if (status == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (status != ERROR_SUCCESS || type != REG_DWORD ||
            value_size != sizeof(value) || value_name_length <= prefix.length()) {
            continue;
        }

        const std::wstring_view full_name(value_name, value_name_length);
        if (full_name.substr(0, prefix.length()) != prefix) {
            continue;
        }
        std::wstring process_name = NormalizeProcessName(
            std::wstring(full_name.substr(prefix.length())));
        if (!IsValidAppProfileProcessName(process_name)) {
            continue;
        }
        modes.push_back({std::move(process_name), value});
        if (modes.size() >= MAX_APP_INPUT_PROFILE_RULES) {
            break;
        }
    }
    return modes;
}

// Takes away the values app input profiles replaced, once the replacement has
// been written. Called only after a successful write: removing them first would
// leave a machine with neither list if the write then failed.
//
// Leaving them in place is what makes them dangerous. They are a lossy view -
// they can say an app is off, and nothing else - so a machine holding both can
// have the lossy one take over whenever the newer value fails to load, and the
// user is left with rules they cannot see in the app and did not ask for.
inline void RemoveLegacyAppProfileValues(HKEY hKey) {
    RegDeleteValueW(hKey, REG_VAL_BLOCKED_APPS);
    RegDeleteValueW(hKey, REG_VAL_AUTO_BLOCKED_APPS);
    RegDeleteValueW(hKey, REG_VAL_ENABLE_APP_BLOCKLIST);
    RegDeleteValueW(hKey, REG_VAL_ENABLE_AUTO_EXCLUDE);

    // Names are collected before anything is deleted. RegEnumValueW walks by
    // index, and removing a value mid-walk moves the ones behind it up past the
    // cursor, so a delete-as-you-go loop skips every second match.
    std::vector<std::wstring> typing_mode_values;
    constexpr size_t value_name_capacity =
        MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS + 64;
    const std::wstring_view prefix(REG_APP_TYPING_MODE_PREFIX);
    for (DWORD index = 0;
         index < MAX_LEGACY_APP_TYPING_VALUES_SCANNED;
         ++index) {
        wchar_t value_name[value_name_capacity] = {};
        DWORD value_name_length = static_cast<DWORD>(value_name_capacity);
        const LONG status = RegEnumValueW(
            hKey, index, value_name, &value_name_length, nullptr, nullptr,
            nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (status != ERROR_SUCCESS || value_name_length <= prefix.length()) {
            continue;
        }
        const std::wstring_view full_name(value_name, value_name_length);
        if (full_name.substr(0, prefix.length()) == prefix) {
            typing_mode_values.emplace_back(full_name);
        }
    }
    for (const auto& value_name : typing_mode_values) {
        RegDeleteValueW(hKey, value_name.c_str());
    }
}

inline IMEConfig LoadConfigFromRegistry() {
    IMEConfig config;
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD dwType;
        DWORD dwSize = sizeof(DWORD);
        DWORD dwInputMethod = 0;
        if (RegQueryValueExW(hKey, REG_VAL_INPUT_METHOD, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwInputMethod), &dwSize) == ERROR_SUCCESS) {
            if (dwInputMethod == 0) {
                config.input_method = core::InputMethod::Telex;
            } else if (dwInputMethod == 1) {
                config.input_method = core::InputMethod::SimpleTelex;
            } else if (dwInputMethod == 2) {
                config.input_method = core::InputMethod::VNI;
            }
        }
        DWORD dwCorrectionLevel = 1; // Default to Normal (1)
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_CORRECTION_LEVEL, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwCorrectionLevel), &dwSize) == ERROR_SUCCESS) {
            config.auto_correct_level = NormalizeCorrectionLevelValue(dwCorrectionLevel);
            config.enable_auto_correct = (config.auto_correct_level != CorrectionLevel::Off);
        } else {
            DWORD dwAutoCorrect = 1;
            dwSize = sizeof(DWORD);
            if (RegQueryValueExW(hKey, REG_VAL_AUTO_CORRECT, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwAutoCorrect), &dwSize) == ERROR_SUCCESS) {
                config.enable_auto_correct = (dwAutoCorrect != 0);
                config.auto_correct_level = config.enable_auto_correct ? CorrectionLevel::Normal : CorrectionLevel::Off;
            }
        }
        std::optional<DWORD> englishProtectionLevel;
        DWORD dwEnglishProtectionLevel = 1;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_ENGLISH_PROTECTION_LEVEL, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwEnglishProtectionLevel), &dwSize) == ERROR_SUCCESS) {
            englishProtectionLevel = dwEnglishProtectionLevel;
        }
        std::optional<DWORD> legacyEnglishProtection;
        DWORD dwEnableEnglishProtection = 1;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_ENABLE_ENGLISH_PROTECTION, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwEnableEnglishProtection), &dwSize) == ERROR_SUCCESS) {
            legacyEnglishProtection = dwEnableEnglishProtection;
        }
        config.english_protection_level = ResolveEnglishProtectionLevel(
            englishProtectionLevel, legacyEnglishProtection);
        config.fuzzy_input_flags = NormalizeFuzzyInputFlags(
            ReadRegistryDword(hKey, REG_VAL_FUZZY_INPUT_FLAGS).value_or(0));
        config.enable_fuzzy_input = IsFuzzyInputEffectivelyEnabled(
            ReadRegistryDword(hKey, REG_VAL_ENABLE_FUZZY_INPUT).value_or(0) != 0,
            config.fuzzy_input_flags);
        DWORD dwEnableLog = 0;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_ENABLE_LOG, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwEnableLog), &dwSize) == ERROR_SUCCESS) {
            config.enable_log = (dwEnableLog != 0);
        }
        DWORD dwEnableShorthand = 0;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_ENABLE_SHORTHAND, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwEnableShorthand), &dwSize) == ERROR_SUCCESS) {
            config.enable_shorthand = (dwEnableShorthand != 0);
        }
        config.enable_smart_undo = ResolveSmartUndoEnabled(
            ReadRegistryDword(hKey, REG_VAL_ENABLE_SMART_UNDO));
        config.enable_smart_context_protection =
            ResolveSmartContextProtectionEnabled(ReadRegistryDword(
                hKey, REG_VAL_ENABLE_SMART_CONTEXT_PROTECTION));
        // Both default to off: they change what ordinary typing produces, so
        // an absent value must mean the behaviour nobody asked to change.
        config.enable_free_typing =
            ReadRegistryDword(hKey, REG_VAL_FREE_TYPING).value_or(0) != 0;
        if (const std::optional<DWORD> before =
                ReadRegistryDword(hKey, REG_VAL_LEVEL_BEFORE_FREE_TYPING);
            before && config.enable_free_typing) {
            config.correction_level_before_free_typing =
                NormalizeCorrectionLevelValue(*before);
        }
        config.underscore_as_separator =
            ReadRegistryDword(hKey, REG_VAL_UNDERSCORE_SEPARATOR)
                .value_or(0) != 0;
        config.enable_auto_synthetic_fallback =
            ReadRegistryDword(
                hKey, REG_VAL_ENABLE_AUTO_SYNTHETIC_FALLBACK).value_or(0) != 0;
        config.enable_vni_numpad =
            ReadRegistryDword(hKey, REG_VAL_ENABLE_VNI_NUMPAD).value_or(0) != 0;
        config.new_style_tone_placement =
            ReadRegistryDword(
                hKey, REG_VAL_NEW_STYLE_TONE_PLACEMENT).value_or(1) != 0;
        config.enable_quick_telex =
            ReadRegistryDword(hKey, REG_VAL_ENABLE_QUICK_TELEX).value_or(0) != 0;
        config.enable_english_restore_hotkey =
            ReadRegistryDword(
                hKey, REG_VAL_ENGLISH_RESTORE_HOTKEY).value_or(1) != 0;
        config.strip_marks_on_backspace =
            ReadRegistryDword(
                hKey, REG_VAL_STRIP_MARKS_ON_BACKSPACE).value_or(0) != 0;
        config.disable_windows_layout_hotkey =
            ReadRegistryDword(
                hKey, REG_VAL_DISABLE_WIN_LAYOUT_HOTKEY).value_or(0) != 0;
        config.enable_auto_word_segmentation =
            NormalizeAutoWordSegmentationEnabled(
                ResolveAutoWordSegmentationEnabled(ReadRegistryDword(
                    hKey, REG_VAL_ENABLE_AUTO_WORD_SEGMENTATION)),
                config.auto_correct_level);
        DWORD dwEnableAutoCapitalize = 0;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_ENABLE_AUTO_CAPITALIZE, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwEnableAutoCapitalize), &dwSize) == ERROR_SUCCESS) {
            config.enable_auto_capitalize = (dwEnableAutoCapitalize != 0);
        }
        // Locals, deliberately. These are the shape Neokey used before app
        // input profiles, and they exist here only long enough to migrate a
        // machine that still carries them. Nothing downstream sees them, so
        // nothing downstream can start depending on them again.
        const std::optional<DWORD> legacyEnableAppBlocklist =
            ReadRegistryDword(hKey, REG_VAL_ENABLE_APP_BLOCKLIST);
        std::vector<std::wstring> legacyBlockedApps;
        DWORD dwBlockedAppsType = 0;
        DWORD dwBlockedAppsSize = 0;
        if (RegQueryValueExW(hKey, REG_VAL_BLOCKED_APPS, nullptr, &dwBlockedAppsType, nullptr, &dwBlockedAppsSize) == ERROR_SUCCESS &&
            dwBlockedAppsType == REG_MULTI_SZ) {
            legacyBlockedApps = ReadMultiStringValue(hKey, REG_VAL_BLOCKED_APPS);
        }
        const std::optional<DWORD> legacyEnableAutoExclude =
            ReadRegistryDword(hKey, REG_VAL_ENABLE_AUTO_EXCLUDE);
        std::vector<std::wstring> legacyAutoBlockedApps;
        DWORD dwAutoBlockedAppsType = 0;
        DWORD dwAutoBlockedAppsSize = 0;
        if (RegQueryValueExW(hKey, REG_VAL_AUTO_BLOCKED_APPS, nullptr, &dwAutoBlockedAppsType, nullptr, &dwAutoBlockedAppsSize) == ERROR_SUCCESS &&
            dwAutoBlockedAppsType == REG_MULTI_SZ) {
            legacyAutoBlockedApps = ReadMultiStringValue(hKey, REG_VAL_AUTO_BLOCKED_APPS);
        }
        config.enable_app_input_profiles = ResolveAppInputProfileSetting(
            ReadRegistryDword(hKey, REG_VAL_ENABLE_APP_INPUT_PROFILES),
            legacyEnableAppBlocklist, true);
        config.enable_auto_app_input_profiles = ResolveAppInputProfileSetting(
            ReadRegistryDword(
                hKey, REG_VAL_ENABLE_AUTO_APP_INPUT_PROFILES),
            legacyEnableAutoExclude, true);

        bool authoritativeProfilesPresent = false;
        std::vector<AppInputProfile> persistedProfiles;
        const auto persistedProfileRecords =
            ReadBoundedRawMultiStringValue(hKey, REG_VAL_APP_INPUT_PROFILES);
        if (persistedProfileRecords.has_value()) {
            AppInputProfilesParseResult parsedProfiles =
                ParseAppInputProfiles(*persistedProfileRecords);
            // invalid_records is deliberately not part of this test. A single
            // corrupt line used to disqualify the whole value, which sent the
            // load down the migration path and rebuilt the list from the older
            // values - and those can only name apps that are off. One bad
            // record would silently drop every app the user had turned on, and
            // every per-app input method. Now it drops that record.
            if (parsedProfiles.schema_valid && !parsedProfiles.limit_exceeded) {
                authoritativeProfilesPresent = true;
                persistedProfiles = std::move(parsedProfiles.profiles);
            }
        }
        config.app_input_profiles = ResolveLoadedAppInputProfiles(
            authoritativeProfilesPresent,
            persistedProfiles,
            legacyBlockedApps,
            legacyAutoBlockedApps,
            EnumerateLegacyAppTypingModes(hKey),
            config.input_method);
        const auto persistedPathRecords = ReadBoundedRawMultiStringValue(
            hKey, REG_VAL_APP_PROFILE_PATHS,
            MAX_APP_PROFILE_PATHS_SERIALIZED_CHARS,
            MAX_APP_INPUT_PROFILE_RULES + 1);
        if (persistedPathRecords.has_value()) {
            config.app_profile_paths =
                ParseAppProfilePaths(*persistedPathRecords);
        }
        DWORD dwDirectAppsType = 0;
        DWORD dwDirectAppsSize = 0;
        if (RegQueryValueExW(hKey, REG_VAL_DIRECT_APPS, nullptr, &dwDirectAppsType, nullptr, &dwDirectAppsSize) == ERROR_SUCCESS &&
            dwDirectAppsType == REG_MULTI_SZ) {
            config.direct_apps = ReadMultiStringValue(hKey, REG_VAL_DIRECT_APPS);
        }
        config.native_surface_classes = NormalizeWindowClassList(
            ReadRawMultiStringValue(hKey, REG_VAL_NATIVE_SURFACE_CLASSES));
        config.native_enter_apps = NormalizeProcessList(
            ReadMultiStringValue(hKey, REG_VAL_NATIVE_ENTER_APPS));
        config.enable_update_check =
            ReadRegistryDword(hKey, REG_VAL_ENABLE_UPDATE_CHECK)
                .value_or(1) != 0;
        DWORD dwTypingMode = 0;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_TYPING_MODE, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwTypingMode), &dwSize) == ERROR_SUCCESS) {
            config.typing_mode = dwTypingMode;
        }
        DWORD dwCorelInlineMode = 0;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_COREL_INLINE_MODE, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwCorelInlineMode), &dwSize) == ERROR_SUCCESS &&
            dwType == REG_DWORD) {
            config.corel_inline_mode = dwCorelInlineMode != 0 ? 1u : 0u;
        }
        DWORD dwCorelPacedEdit = 0;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_COREL_PACED_EDIT, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwCorelPacedEdit), &dwSize) == ERROR_SUCCESS &&
            dwType == REG_DWORD) {
            config.corel_paced_edit = dwCorelPacedEdit != 0 ? 1u : 0u;
        }
        if (const std::optional<DWORD> emulator_gap = ReadRegistryDword(
                hKey, REG_VAL_EMULATOR_BACKSPACE_GAP_MS)) {
            config.emulator_backspace_gap_ms =
                ClampEmulatorBackspaceGapMs(*emulator_gap);
        }
        if (const std::optional<DWORD> emulator_text_gap = ReadRegistryDword(
                hKey, REG_VAL_EMULATOR_TEXT_GAP_MS)) {
            config.emulator_text_gap_ms =
                ClampEmulatorBackspaceGapMs(*emulator_text_gap);
        }
        if (const std::optional<DWORD> jetbrains_gap = ReadRegistryDword(
                hKey, REG_VAL_JETBRAINS_BACKSPACE_GAP_MS)) {
            config.jetbrains_backspace_gap_ms =
                ClampEmulatorBackspaceGapMs(*jetbrains_gap);
        }
        DWORD dwCompositionUnderline = 0;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_COMPOSITION_UNDERLINE, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwCompositionUnderline), &dwSize) == ERROR_SUCCESS &&
            dwType == REG_DWORD) {
            config.composition_underline = NormalizeCompositionUnderlineValue(dwCompositionUnderline);
        }
        DWORD dwHotkeyMode = 0;
        dwSize = sizeof(DWORD);
        if (RegQueryValueExW(hKey, REG_VAL_HOTKEY_MODE, nullptr, &dwType, reinterpret_cast<LPBYTE>(&dwHotkeyMode), &dwSize) == ERROR_SUCCESS) {
            config.hotkey_mode = dwHotkeyMode;
        }
        RegCloseKey(hKey);
    }

    // Check if auto-start is enabled
    config.enable_auto_start = false;
    HKEY hRunKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_READ, &hRunKey) == ERROR_SUCCESS) {
        if (RegQueryValueExW(hRunKey, L"Neokey", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
            config.enable_auto_start = true;
        }
        RegCloseKey(hRunKey);
    }

    return config;
}

inline bool WriteRegistryDwordValue(
    HKEY key, const wchar_t* value_name, DWORD value) {
    return RegSetValueExW(
               key, value_name, 0, REG_DWORD,
               reinterpret_cast<const BYTE*>(&value), sizeof(value)) ==
        ERROR_SUCCESS;
}

// Release-check bookkeeping. Its own reader and writer, touching its own two
// values and nothing else, so that a settings save and a release check can
// happen in either order without either losing what the other wrote.
inline unsigned long long ReadUpdateCheckLastAttempt() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, KEY_READ, &key) !=
        ERROR_SUCCESS) {
        return 0;
    }
    unsigned long long stamp = 0;
    DWORD type = 0;
    DWORD size = sizeof(stamp);
    if (RegQueryValueExW(key, REG_VAL_UPDATE_CHECK_LAST_ATTEMPT, nullptr,
                         &type, reinterpret_cast<LPBYTE>(&stamp),
                         &size) != ERROR_SUCCESS ||
        type != REG_QWORD || size != sizeof(stamp)) {
        stamp = 0;
    }
    RegCloseKey(key);
    return stamp;
}

inline bool WriteUpdateCheckLastAttempt(unsigned long long stamp) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const bool ok = RegSetValueExW(
                        key, REG_VAL_UPDATE_CHECK_LAST_ATTEMPT, 0, REG_QWORD,
                        reinterpret_cast<const BYTE*>(&stamp),
                        sizeof(stamp)) == ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}

inline std::wstring ReadUpdateCheckAnnouncedVersion() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, KEY_READ, &key) !=
        ERROR_SUCCESS) {
        return L"";
    }
    std::wstring value;
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(key, REG_VAL_UPDATE_CHECK_ANNOUNCED, nullptr, &type,
                         nullptr, &size) == ERROR_SUCCESS &&
        type == REG_SZ && size >= sizeof(wchar_t) &&
        size <= 128 * sizeof(wchar_t)) {
        std::wstring buffer(size / sizeof(wchar_t), L'\0');
        if (RegQueryValueExW(key, REG_VAL_UPDATE_CHECK_ANNOUNCED, nullptr,
                             &type,
                             reinterpret_cast<LPBYTE>(buffer.data()),
                             &size) == ERROR_SUCCESS) {
            buffer.resize(wcsnlen(buffer.c_str(), buffer.size()));
            value = std::move(buffer);
        }
    }
    RegCloseKey(key);
    // Written by this program, but read back as if it were not: a hand-edited
    // value must not reach a URL or a balloon.
    return IsSafeReleaseTag(value) ? value : std::wstring();
}

inline bool WriteUpdateCheckAnnouncedVersion(std::wstring_view version) {
    if (!IsSafeReleaseTag(version)) {
        return false;
    }
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const std::wstring text(version);
    const bool ok =
        RegSetValueExW(
            key, REG_VAL_UPDATE_CHECK_ANNOUNCED, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(text.c_str()),
            static_cast<DWORD>((text.length() + 1) * sizeof(wchar_t))) ==
        ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}

inline bool SaveConfigToRegistry(
    const IMEConfig& config,
    bool update_auto_start = false) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER, REG_KEY_PATH, 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey,
            nullptr) != ERROR_SUCCESS) {
        return false;
    }

    bool success = true;
    DWORD dwInputMethod = 0;
    if (config.input_method == core::InputMethod::SimpleTelex) {
        dwInputMethod = 1;
    } else if (config.input_method == core::InputMethod::VNI) {
        dwInputMethod = 2;
    }
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_INPUT_METHOD, dwInputMethod) && success;

    const CorrectionLevel normalizedCorrectionLevel =
        NormalizeCorrectionLevelValue(
            static_cast<DWORD>(config.auto_correct_level));
    const DWORD dwAutoCorrect =
        normalizedCorrectionLevel != CorrectionLevel::Off ? 1 : 0;
    const DWORD dwCorrectionLevel =
        static_cast<DWORD>(normalizedCorrectionLevel);
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_AUTO_CORRECT, dwAutoCorrect) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_CORRECTION_LEVEL, dwCorrectionLevel) &&
        success;

    const EnglishProtectionLevel normalizedEnglishProtection =
        NormalizeEnglishProtectionLevelValue(
            static_cast<DWORD>(config.english_protection_level));
    const DWORD dwEnglishProtectionLevel =
        static_cast<DWORD>(normalizedEnglishProtection);
    const DWORD dwEnableEnglishProtection =
        normalizedEnglishProtection != EnglishProtectionLevel::Off ? 1 : 0;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_ENGLISH_PROTECTION_LEVEL,
                  dwEnglishProtectionLevel) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_ENABLE_ENGLISH_PROTECTION,
                  dwEnableEnglishProtection) && success;

    const DWORD normalizedFuzzyInputFlags =
        NormalizeFuzzyInputFlags(config.fuzzy_input_flags);
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_ENABLE_FUZZY_INPUT,
                  IsFuzzyInputEffectivelyEnabled(
                      config.enable_fuzzy_input, normalizedFuzzyInputFlags)
                      ? 1u
                      : 0u) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_FUZZY_INPUT_FLAGS,
                  normalizedFuzzyInputFlags) && success;

    const auto write_bool = [&](const wchar_t* name, bool enabled) {
        success = WriteRegistryDwordValue(
                      hKey, name, enabled ? 1u : 0u) && success;
    };
    write_bool(REG_VAL_ENABLE_LOG, config.enable_log);
    write_bool(REG_VAL_ENABLE_SHORTHAND, config.enable_shorthand);
    write_bool(REG_VAL_ENABLE_AUTO_SYNTHETIC_FALLBACK,
               config.enable_auto_synthetic_fallback);
    write_bool(REG_VAL_ENABLE_VNI_NUMPAD, config.enable_vni_numpad);
    write_bool(REG_VAL_NEW_STYLE_TONE_PLACEMENT,
               config.new_style_tone_placement);
    write_bool(REG_VAL_ENABLE_QUICK_TELEX, config.enable_quick_telex);
    write_bool(REG_VAL_ENGLISH_RESTORE_HOTKEY,
               config.enable_english_restore_hotkey);
    write_bool(REG_VAL_STRIP_MARKS_ON_BACKSPACE,
               config.strip_marks_on_backspace);
    write_bool(REG_VAL_DISABLE_WIN_LAYOUT_HOTKEY,
               config.disable_windows_layout_hotkey);
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_ENABLE_SMART_UNDO,
                  SmartUndoEnabledToRegistryValue(
                      config.enable_smart_undo)) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_ENABLE_SMART_CONTEXT_PROTECTION,
                  SmartContextProtectionEnabledToRegistryValue(
                      config.enable_smart_context_protection)) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_FREE_TYPING,
                  config.enable_free_typing ? 1u : 0u) && success;
    if (config.enable_free_typing &&
        config.correction_level_before_free_typing) {
        success = WriteRegistryDwordValue(
                      hKey, REG_VAL_LEVEL_BEFORE_FREE_TYPING,
                      static_cast<DWORD>(NormalizeCorrectionLevelValue(
                          static_cast<DWORD>(
                              *config.correction_level_before_free_typing)))) &&
            success;
    } else {
        RegDeleteValueW(hKey, REG_VAL_LEVEL_BEFORE_FREE_TYPING);
    }
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_UNDERSCORE_SEPARATOR,
                  config.underscore_as_separator ? 1u : 0u) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_ENABLE_AUTO_WORD_SEGMENTATION,
                  AutoWordSegmentationEnabledToRegistryValue(
                      NormalizeAutoWordSegmentationEnabled(
                          config.enable_auto_word_segmentation,
                          normalizedCorrectionLevel))) && success;
    write_bool(
        REG_VAL_ENABLE_AUTO_CAPITALIZE,
        config.enable_auto_capitalize);
    write_bool(
        REG_VAL_ENABLE_APP_INPUT_PROFILES,
        config.enable_app_input_profiles);
    write_bool(
        REG_VAL_ENABLE_AUTO_APP_INPUT_PROFILES,
        config.enable_auto_app_input_profiles);

    const auto profilesToSave = PrepareAppInputProfilesForSave(
        config.app_input_profiles);
    success = profilesToSave.has_value() && success;
    if (profilesToSave.has_value()) {
        const bool profilesWritten =
            WriteAppInputProfilesToRegistry(hKey, *profilesToSave);
        success = profilesWritten && success;
        if (profilesWritten) {
            RemoveLegacyAppProfileValues(hKey);
        }
        std::vector<AppProfilePath> pathsToSave = config.app_profile_paths;
        PruneAppProfilePathsToProfiles(pathsToSave, *profilesToSave);
        // Advisory data: losing it costs an accuracy point in the "remove
        // missing apps" check and nothing else, so it never fails a save.
        WriteRawMultiStringValue(
            hKey, REG_VAL_APP_PROFILE_PATHS,
            SerializeAppProfilePaths(pathsToSave));
    }
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_ENABLE_UPDATE_CHECK,
                  config.enable_update_check ? 1u : 0u) && success;
    success = WriteMultiStringValue(
                  hKey, REG_VAL_DIRECT_APPS, config.direct_apps) && success;
    success = WriteMultiStringValue(
                  hKey, REG_VAL_NATIVE_ENTER_APPS,
                  NormalizeProcessList(config.native_enter_apps)) && success;
    success = WriteRawMultiStringValue(
                  hKey, REG_VAL_NATIVE_SURFACE_CLASSES,
                  NormalizeWindowClassList(config.native_surface_classes)) &&
              success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_TYPING_MODE, config.typing_mode) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_HOTKEY_MODE, config.hotkey_mode) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_COREL_INLINE_MODE, config.corel_inline_mode) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_COREL_PACED_EDIT, config.corel_paced_edit) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_EMULATOR_BACKSPACE_GAP_MS,
                  ClampEmulatorBackspaceGapMs(
                      config.emulator_backspace_gap_ms)) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_EMULATOR_TEXT_GAP_MS,
                  ClampEmulatorBackspaceGapMs(
                      config.emulator_text_gap_ms)) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_JETBRAINS_BACKSPACE_GAP_MS,
                  ClampEmulatorBackspaceGapMs(
                      config.jetbrains_backspace_gap_ms)) && success;
    success = WriteRegistryDwordValue(
                  hKey, REG_VAL_COMPOSITION_UNDERLINE, config.composition_underline) && success;

    // Publish the revision last so readers do not intentionally reload a
    // partially written configuration.
    if (success) {
        const ULONGLONG revision = GetTickCount64();
        success = RegSetValueExW(
                      hKey, REG_VAL_CONFIG_REVISION, 0, REG_QWORD,
                      reinterpret_cast<const BYTE*>(&revision),
                      sizeof(revision)) == ERROR_SUCCESS;
    }
    success = RegCloseKey(hKey) == ERROR_SUCCESS && success;
    if (!success) {
        return false;
    }

    // The IME DLL runs inside arbitrary host processes. Only the standalone
    // config app may derive its executable path and update the Run entry.
    if (!update_auto_start) {
        return true;
    }

    // Save auto-start separately under the standard per-user Run key.
    HKEY hRunKey = nullptr;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr,
            &hRunKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    bool run_success = true;
    if (config.enable_auto_start) {
        wchar_t path[MAX_PATH]{};
        const DWORD path_length =
            GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (path_length == 0 || path_length >= MAX_PATH) {
            run_success = false;
        } else {
            const std::wstring run_command =
                L"\"" + std::wstring(path, path_length) + L"\" -silent";
            run_success = RegSetValueExW(
                              hRunKey, L"Neokey", 0, REG_SZ,
                              reinterpret_cast<const BYTE*>(
                                  run_command.c_str()),
                              static_cast<DWORD>(
                                  (run_command.length() + 1) *
                                  sizeof(wchar_t))) == ERROR_SUCCESS;
        }
    } else {
        const LONG delete_status = RegDeleteValueW(hRunKey, L"Neokey");
        run_success = delete_status == ERROR_SUCCESS ||
            delete_status == ERROR_FILE_NOT_FOUND;
    }
    return RegCloseKey(hRunKey) == ERROR_SUCCESS && run_success;
}

inline bool SaveBlocklistConfigToRegistry(const IMEConfig& config) {
    HKEY hKey;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    const auto profiles_to_save =
        PrepareAppInputProfilesForSave(config.app_input_profiles);
    bool success = profiles_to_save.has_value() &&
        WriteAppInputProfilesToRegistry(hKey, *profiles_to_save);
    if (success) {
        RemoveLegacyAppProfileValues(hKey);
    }
    if (profiles_to_save.has_value()) {
        std::vector<AppProfilePath> paths_to_save = config.app_profile_paths;
        PruneAppProfilePathsToProfiles(paths_to_save, *profiles_to_save);
        WriteRawMultiStringValue(
            hKey, REG_VAL_APP_PROFILE_PATHS,
            SerializeAppProfilePaths(paths_to_save));
    }
    ULONGLONG revision = GetTickCount64();
    success = RegSetValueExW(
        hKey, REG_VAL_CONFIG_REVISION, 0, REG_QWORD,
        reinterpret_cast<const BYTE*>(&revision), sizeof(revision)) ==
        ERROR_SUCCESS && success;
    RegCloseKey(hKey);
    return success;
}

// Windows' keyboard-switch shortcut, turned off and put back.
//
// The three values under HKCU\Keyboard Layout\Toggle each name a chord: "1" is
// Left Alt+Shift, "2" is Ctrl+Shift, "3" is none. Windows writes them when a
// shortcut is picked in Advanced keyboard settings and reads them on the next
// switch, so nothing has to be restarted.
//
// Whatever is there first is copied into Neokey's own settings as "name=value",
// one entry per value that exists. A value that is absent gets no entry, which
// is how absence is remembered: REG_MULTI_SZ cannot hold an empty string, so an
// empty entry could not have meant anything. Unticking the box writes the saved
// entries back and deletes the ones that were never there, so a shortcut chosen
// on purpose survives having been turned off.
//
// Confirmed against Windows rather than assumed, which the "3" needed: ticking
// the box leaves Advanced keyboard settings showing None, unticking it shows
// Left Alt+Shift again. That last part holds on either path - the shortcut was
// saved and put back, or there was none to save and deleting the values returns
// Windows to its own default, which is Left Alt+Shift. Both are correct and the
// window cannot tell them apart.
inline constexpr const wchar_t* kKeyboardTogglePath =
    L"Keyboard Layout\\Toggle";
inline constexpr const wchar_t* kKeyboardToggleValues[] = {
    L"Hotkey", L"Language Hotkey", L"Layout Hotkey"};
inline constexpr const wchar_t* kKeyboardToggleNone = L"3";

inline std::optional<std::wstring> ReadKeyboardToggleValue(
    HKEY key, const wchar_t* name) {
    DWORD type = 0;
    DWORD bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) !=
            ERROR_SUCCESS ||
        type != REG_SZ || bytes == 0) {
        return std::nullopt;
    }
    std::wstring text(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD size = static_cast<DWORD>(text.size() * sizeof(wchar_t));
    if (RegQueryValueExW(key, name, nullptr, &type,
                         reinterpret_cast<BYTE*>(text.data()),
                         &size) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    text.resize(wcsnlen(text.c_str(), text.size()));
    return text;
}

inline bool WriteKeyboardToggleValue(
    HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(
               key, name, 0, REG_SZ,
               reinterpret_cast<const BYTE*>(value.c_str()),
               static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) ==
           ERROR_SUCCESS;
}

// The saved value for `name`, or nothing when it was not there to begin with.
inline std::optional<std::wstring> FindSavedKeyboardToggle(
    const std::vector<std::wstring>& saved, std::wstring_view name) {
    for (const std::wstring& record : saved) {
        const size_t split = record.find(L'=');
        if (split != std::wstring::npos &&
            std::wstring_view(record).substr(0, split) == name) {
            return record.substr(split + 1);
        }
    }
    return std::nullopt;
}

// True when the shortcut now matches what was asked for. Failure is reported
// rather than swallowed: this is the user's own Windows configuration, and a
// box that ticks itself without having changed anything is worse than an error.
inline bool ApplyWindowsLayoutHotkeySetting(bool disable) {
    HKEY toggle = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kKeyboardTogglePath, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr,
                        &toggle, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    HKEY settings = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr,
                        &settings, nullptr) != ERROR_SUCCESS) {
        RegCloseKey(toggle);
        return false;
    }

    bool ok = true;
    if (disable) {
        std::vector<std::wstring> saved;
        for (const wchar_t* name : kKeyboardToggleValues) {
            if (const auto value = ReadKeyboardToggleValue(toggle, name)) {
                saved.push_back(std::wstring(name) + L"=" + *value);
            }
        }
        // Recorded before anything is overwritten, so a failure part way
        // through still leaves a record of what to put back.
        if (!saved.empty()) {
            ok = WriteMultiStringValue(
                     settings, REG_VAL_SAVED_KEYBOARD_TOGGLE, saved) && ok;
        }
        for (const wchar_t* name : kKeyboardToggleValues) {
            ok = WriteKeyboardToggleValue(toggle, name, kKeyboardToggleNone) &&
                 ok;
        }
    } else {
        const std::vector<std::wstring> saved =
            ReadMultiStringValue(settings, REG_VAL_SAVED_KEYBOARD_TOGGLE);
        for (const wchar_t* name : kKeyboardToggleValues) {
            if (const auto value = FindSavedKeyboardToggle(saved, name)) {
                ok = WriteKeyboardToggleValue(toggle, name, *value) && ok;
            } else {
                const LONG status = RegDeleteValueW(toggle, name);
                ok = (status == ERROR_SUCCESS ||
                      status == ERROR_FILE_NOT_FOUND) && ok;
            }
        }
        RegDeleteValueW(settings, REG_VAL_SAVED_KEYBOARD_TOGGLE);
    }
    RegCloseKey(settings);
    RegCloseKey(toggle);
    return ok;
}

// The revision the settings were last saved at, or nothing when no copy of the
// config app has ever written one.
//
// It is written on every save and, for a long time, never read: it existed so
// that the key's last-write time would change and RegNotifyChangeKeyValue would
// fire. Some applications went on typing with the old settings anyway, so the
// DLL now reads this value on a timer as well. Which applications miss the
// notification, and why, has not been established - an earlier explanation here
// blamed MSIX containers and was wrong - but a poll does not depend on knowing.
inline std::optional<ULONGLONG> ReadConfigRevision() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, KEY_READ, &hKey) !=
        ERROR_SUCCESS) {
        return std::nullopt;
    }
    ULONGLONG revision = 0;
    DWORD type = 0;
    DWORD size = sizeof(revision);
    const LONG status = RegQueryValueExW(
        hKey, REG_VAL_CONFIG_REVISION, nullptr, &type,
        reinterpret_cast<BYTE*>(&revision), &size);
    RegCloseKey(hKey);
    if (status != ERROR_SUCCESS || type != REG_QWORD ||
        size != sizeof(revision)) {
        return std::nullopt;
    }
    return revision;
}

inline void TouchConfigRevision() {
    HKEY hKey;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        ULONGLONG revision = GetTickCount64();
        RegSetValueExW(hKey, REG_VAL_CONFIG_REVISION, 0, REG_QWORD, reinterpret_cast<const BYTE*>(&revision), sizeof(revision));
        RegCloseKey(hKey);
    }
}

inline std::wstring BuildUserShorthandFilePath(std::wstring_view localAppData) {
    if (localAppData.empty()) {
        return L"";
    }

    std::wstring path(localAppData);
    if (path.back() != L'\\' && path.back() != L'/') {
        path.push_back(L'\\');
    }
    path += L"Neokey\\";
    path += SHORTHAND_FILE_NAME;
    return path;
}

inline std::wstring GetLegacyShorthandFilePath(HINSTANCE hInst = nullptr) {
    wchar_t path[MAX_PATH];
    if (GetModuleFileNameW(hInst, path, MAX_PATH) == 0) {
        return L"";
    }
    std::wstring pathStr(path);
    size_t pos = pathStr.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        return pathStr.substr(0, pos + 1) + SHORTHAND_FILE_NAME;
    }
    return SHORTHAND_FILE_NAME;
}

inline std::wstring GetShorthandFilePath(HINSTANCE hInst = nullptr) {
    const DWORD required =
        GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (required > 1 && required <= 32768) {
        std::wstring local_app_data(required, L'\0');
        const DWORD length = GetEnvironmentVariableW(
            L"LOCALAPPDATA", local_app_data.data(), required);
        if (length > 0 && length < required) {
            local_app_data.resize(length);
            return BuildUserShorthandFilePath(local_app_data);
        }
    }
    return GetLegacyShorthandFilePath(hInst);
}

} // namespace vn_ime
