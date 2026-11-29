#pragma once

#include <string>
#include <string_view>
#include <optional>
#include <limits>
#include <utility>
#include <cstdint>

#include "commit_undo.hpp"
#include "engine.hpp"
#include "fuzzy_input.hpp"
#include "rules.hpp"
#include "secure_text.hpp"
#include "speller.hpp"

namespace vn_ime::core {

struct CommitTransformRequest {
    std::wstring_view raw_token;
    std::wstring_view display_token;
    InputMethod method = InputMethod::Telex;
    CorrectionLevel correction_level = CorrectionLevel::Normal;
    wchar_t delimiter = L'\0';
    bool enable_auto_word_segmentation = false;
    bool secure_input = false;
    bool shorthand_applied = false;
    bool enable_fuzzy_input = false;
    FuzzyInputFlags fuzzy_input_flags = 0;
    std::wstring_view previous_token;
    bool allow_previous_token_rewrite = false;
    std::wstring_view pre_speller_token;
    // Engine::SetNewStyleTonePlacement. A correction or a split made here is
    // spelled from the dictionary, which is new style; with the old style
    // chosen it is converted on the way out, so hoà cannot come back from a
    // commit that the typing itself showed as hòa.
    bool new_style_tone_placement = true;
    // Engine::KeepsTypedSpelling: a mark key was pressed twice to give the
    // letter back, or the word was edited with Backspace. Either way the
    // spelling on screen is the user's own and not a slip, and the repair
    // below must not undo it - VNI "vie66t" showed vie6t and landed as việt.
    bool keeps_typed_spelling = false;
    // The user's English protection and smart context settings, as the
    // engine has them. They were assumed here - Balanced, and smart context
    // on - so with protection turned Off a commit still kept inn, vii and amps
    // that the same words typed were corrected from.
    EnglishProtectionLevel english_protection_level =
        EnglishProtectionLevel::Balanced;
    bool smart_context_protection = true;
    // Engine::SetUnderscoreAsSeparator. With it on, "nguyeenx_hoafng" is
    // syllables, not a code token, and the commit reads a token the way
    // typing did. Typing ends a word at the underscore then, so a token with
    // one in it seldom gets here; it is passed so that the two never differ.
    bool underscore_starts_new_word = false;
};

enum class CommitRewriteScope : uint8_t {
    CurrentToken,
    PreviousAndCurrent,
};

struct CommitTransformDecision {
    std::wstring text;
    std::wstring expected_source;
    std::wstring undo_text;
    CommitRewriteScope rewrite_scope = CommitRewriteScope::CurrentToken;
    CommitUndoEntry::TransformKind transform_kind =
        CommitUndoEntry::TransformKind::None;

    bool ChangedFrom(std::wstring_view original) const noexcept {
        return text != original;
    }

    bool RequiresRewrite() const noexcept {
        return !expected_source.empty() && text != expected_source;
    }
};

struct CompositionPairRewritePlan {
    std::wstring_view source_previous;
    std::wstring_view source_current;
    std::wstring_view target_previous;
    std::wstring_view target_current;

    bool CurrentChanges() const noexcept {
        return source_current != target_current;
    }
};

inline std::optional<CompositionPairRewritePlan>
BuildCompositionPairRewritePlan(
    const CommitTransformDecision& decision,
    std::wstring_view previous_token,
    std::wstring_view current_token) noexcept {
    if (decision.rewrite_scope != CommitRewriteScope::PreviousAndCurrent ||
        previous_token.empty() || current_token.empty()) {
        return std::nullopt;
    }

    const auto split_pair = [](std::wstring_view pair)
        -> std::optional<std::pair<std::wstring_view, std::wstring_view>> {
        const size_t separator = pair.find(L' ');
        if (separator == std::wstring_view::npos || separator == 0 ||
            separator + 1 >= pair.length() ||
            pair.find(L' ', separator + 1) != std::wstring_view::npos) {
            return std::nullopt;
        }
        return std::pair{
            pair.substr(0, separator), pair.substr(separator + 1)};
    };
    const auto source = split_pair(decision.expected_source);
    const auto target = split_pair(decision.text);
    if (!source || !target || source->first != previous_token ||
        source->second != current_token ||
        source->first.length() > kMaxFuzzyInputTokenLength ||
        source->second.length() > kMaxFuzzyInputTokenLength ||
        target->first.length() > kMaxFuzzyInputTokenLength ||
        target->second.length() > kMaxFuzzyInputTokenLength ||
        source->first == target->first) {
        return std::nullopt;
    }
    return CompositionPairRewritePlan{
        source->first, source->second, target->first, target->second};
}

inline std::optional<std::wstring_view>
ExtractImmediatePreviousToken(
    std::wstring_view text_before_caret,
    std::wstring_view current_token,
    bool truncated_left = false) noexcept {
    if (current_token.empty() ||
        text_before_caret.length() <= current_token.length() ||
        !text_before_caret.ends_with(current_token)) {
        return std::nullopt;
    }

    const size_t current_start =
        text_before_caret.length() - current_token.length();
    if (current_start == 0 || text_before_caret[current_start - 1] != L' ') {
        return std::nullopt;
    }

    const size_t previous_end = current_start - 1;
    size_t previous_start = previous_end;
    while (previous_start > 0 &&
           rules::IsWordChar(text_before_caret[previous_start - 1])) {
        --previous_start;
    }
    if (previous_start == previous_end ||
        previous_end - previous_start > kMaxFuzzyInputTokenLength ||
        (truncated_left && previous_start == 0)) {
        return std::nullopt;
    }
    return text_before_caret.substr(
        previous_start, previous_end - previous_start);
}

enum class HostOwnedSpaceCommitTarget : uint8_t {
    None,
    Composition,
    DirectInline,
};

struct HostOwnedSpaceCommitPlan {
    HostOwnedSpaceCommitTarget target =
        HostOwnedSpaceCommitTarget::None;
    wchar_t host_owned_commit_delimiter = L'\0';
    wchar_t ime_insertion_character = L'\0';
    bool pass_key_to_host = true;
};

inline constexpr HostOwnedSpaceCommitPlan
DecideHostOwnedSpaceCommit(
    bool is_space_key,
    bool is_web_rich_text_host,
    bool is_word_inline_host,
    bool has_active_composition,
    bool has_word_direct_inline) noexcept {
    if (!is_space_key) {
        return {};
    }
    if (has_active_composition &&
        (is_web_rich_text_host || is_word_inline_host)) {
        return {
            HostOwnedSpaceCommitTarget::Composition, L' ', L'\0', true,
        };
    }
    if (is_word_inline_host && has_word_direct_inline) {
        return {
            HostOwnedSpaceCommitTarget::DirectInline, L'\0', L' ', false,
        };
    }
    return {};
}

inline constexpr wchar_t ResolveCommitTransformDelimiter(
    wchar_t ime_insertion_character,
    wchar_t host_owned_commit_delimiter) noexcept {
    return ime_insertion_character != L'\0'
        ? ime_insertion_character
        : host_owned_commit_delimiter;
}

struct DirectCommitRewriteSpan {
    size_t start = 0;
    size_t old_end = 0;
    size_t new_caret = 0;
};

inline std::optional<DirectCommitRewriteSpan>
ComputeDirectCommitRewriteSpan(
    size_t caret, size_t old_length, size_t new_length) noexcept {
    if (old_length == 0 || old_length > caret ||
        new_length > (std::numeric_limits<size_t>::max)() -
                         (caret - old_length)) {
        return std::nullopt;
    }
    const size_t start = caret - old_length;
    return DirectCommitRewriteSpan{
        start, caret, start + new_length,
    };
}

// A token the commit leaves as it is: a path, an address, a camelCase name
// (while smart context is on), or a common English word (while English
// protection is).
inline bool IsNarrowSegmentationProtectedToken(
    std::wstring_view raw_token,
    bool smart_context_protection = true,
    EnglishProtectionLevel english_protection_level =
        EnglishProtectionLevel::Balanced,
    bool underscore_starts_new_word = false) {
    if (smart_context_protection &&
        ClassifySmartContextToken(raw_token, underscore_starts_new_word) !=
            SmartContextKind::None) {
        return true;
    }
    return english_protection_level != EnglishProtectionLevel::Off &&
           speller::IsCommonEnglishWord(raw_token);
}

inline CommitTransformDecision DecideCommitTransformInNewStyle(
    const CommitTransformRequest& request);

inline CommitTransformDecision DecideCommitTransform(
    const CommitTransformRequest& request) {
    CommitTransformDecision decision = DecideCommitTransformInNewStyle(request);
    // Only text this produced is restyled. What was already on screen is in
    // the user's style, and a shorthand expansion is the user's own spelling.
    if (!request.new_style_tone_placement &&
        decision.transform_kind !=
            CommitUndoEntry::TransformKind::ShorthandExpansion &&
        decision.text != decision.expected_source) {
        decision.text = rules::ToOldStyleTonePlacement(decision.text);
    }
    return decision;
}

inline CommitTransformDecision DecideCommitTransformInNewStyle(
    const CommitTransformRequest& request) {
    CommitTransformDecision decision;
    decision.text.assign(request.display_token);
    decision.expected_source.assign(request.display_token);

    if (request.shorthand_applied) {
        decision.transform_kind =
            CommitUndoEntry::TransformKind::ShorthandExpansion;
        return decision;
    }

    // A Telex w on its own is shown as ư, so that the next key can make ừ,
    // ưa or những of it - but a word that ends as that one key is not ư. It is
    // w: w3schools, a path ending in /w, "w." Ending the word on ư turned all
    // of those into ư3, /ư, ư. once a lone w started being read as ư. The ư
    // someone means is "uw", which is two keys and untouched here.
    if (request.method == InputMethod::Telex &&
        (request.raw_token == L"w" || request.raw_token == L"W") &&
        (request.display_token == L"ư" ||
         request.display_token == L"Ư")) {
        decision.text.assign(request.raw_token);
        return decision;
    }
    const bool protected_token = request.raw_token.empty() ||
        request.display_token.empty() ||
        IsNarrowSegmentationProtectedToken(
            request.raw_token, request.smart_context_protection,
            request.english_protection_level,
            request.underscore_starts_new_word);
    // Fuzzy Input evaluates the VNI/Telex-normalized surface before the
    // spelling engine. The host source remains display_token because that is
    // the exact text that must be verified before any replacement.
    if (request.enable_fuzzy_input && request.delimiter == L' ' &&
        !request.secure_input && !protected_token &&
        SanitizeFuzzyInputFlags(request.fuzzy_input_flags) != 0) {
        const std::wstring_view fuzzy_source =
            request.pre_speller_token.empty()
                ? request.display_token
                : request.pre_speller_token;
        FuzzyInputDecision fuzzy = DecideFuzzyInput(
            request.previous_token, fuzzy_source,
            request.fuzzy_input_flags);
        if (fuzzy.Changed()) {
            if (fuzzy.scope == FuzzyInputScope::CurrentToken) {
                std::wstring display_new_style =
                    rules::ToNewStyleTonePlacement(request.display_token);
                const bool changed = fuzzy.replacement != display_new_style;
                ZeroText(display_new_style);
                if (changed) {
                    decision.text = std::move(fuzzy.replacement);
                    decision.undo_text = std::move(fuzzy.original);
                    decision.transform_kind =
                        CommitUndoEntry::TransformKind::FuzzyInput;
                    return decision;
                }
            } else {
                const size_t replacement_separator =
                    fuzzy.replacement.find(L' ');
                const bool exactly_two_replacement_tokens =
                    replacement_separator != std::wstring::npos &&
                    replacement_separator > 0 &&
                    replacement_separator + 1 <
                        fuzzy.replacement.length() &&
                    fuzzy.replacement.find(
                        L' ', replacement_separator + 1) ==
                        std::wstring::npos;
                if (exactly_two_replacement_tokens) {
                    const std::wstring_view replacement_previous(
                        fuzzy.replacement.data(), replacement_separator);
                    const std::wstring_view replacement_current(
                        fuzzy.replacement.data() + replacement_separator + 1,
                        fuzzy.replacement.length() -
                            replacement_separator - 1);
                    // The replacement is in the new style and the screen in
                    // the user's, so they are compared in the new style: with
                    // the old one, "thụy" against the pair's "thuỵ" read as
                    // a change, and "thụy xĩ" rewrote both words to put right
                    // the second.
                    std::wstring previous_new_style =
                        rules::ToNewStyleTonePlacement(request.previous_token);
                    std::wstring display_new_style =
                        rules::ToNewStyleTonePlacement(request.display_token);
                    const bool previous_changed =
                        replacement_previous != previous_new_style;
                    const bool current_changed =
                        replacement_current != display_new_style;
                    ZeroText(previous_new_style);
                    ZeroText(display_new_style);

                    if (!previous_changed && current_changed) {
                        decision.text.assign(replacement_current);
                        decision.undo_text.assign(fuzzy_source);
                        decision.transform_kind =
                            CommitUndoEntry::TransformKind::FuzzyInput;
                        return decision;
                    }
                    if (request.allow_previous_token_rewrite &&
                        previous_changed) {
                        decision.expected_source.assign(
                            request.previous_token);
                        decision.expected_source.push_back(L' ');
                        decision.expected_source.append(
                            request.display_token);
                        decision.text = std::move(fuzzy.replacement);
                        decision.undo_text = std::move(fuzzy.original);
                        decision.rewrite_scope =
                            CommitRewriteScope::PreviousAndCurrent;
                        decision.transform_kind =
                            CommitUndoEntry::TransformKind::FuzzyInput;
                        return decision;
                    }
                }
            }
        }
    }

    // The adjacent-key sweep runs on every keystroke, where it has to treat a
    // valid prefix as a word that is not finished yet and stand down. At the
    // delimiter that is no longer true, so it gets one more attempt under the
    // stricter reading. Measured over the dictionary, one key moved onto a
    // neighbour: 136 further Telex slips repaired and 63 on VNI, none wrong.
    //
    // Guarded the same way the segmentation below is - a real delimiter, not a
    // password field, not a token the narrow protection already claimed - and
    // it only ever replaces the current token, so an accepted repair is one
    // Backspace away from what the user typed.
    if (request.delimiter != L'\0' && !request.secure_input &&
        !protected_token && !request.keeps_typed_spelling &&
        request.correction_level >= CorrectionLevel::Normal) {
        // The previous token travels with it: at Experimental it is what
        // decides between two readings the keystrokes cannot separate.
        const speller::CorrectionResult repaired = speller::CorrectCommittedWord(
            request.display_token, request.raw_token,
            request.correction_level, request.method,
            request.english_protection_level, request.previous_token);
        // And the horn that uo plus w put on the wrong vowel: "huow" is hươ
        // while it could still become hương, and huơ once it is finished.
        // And a key struck twice as the last key of the word: left on screen
        // while it could still be the middle of comment or summer, dropped
        // once the word is finished - "emm" is em, VNI "a8nn" is ăn.
        if (repaired.changed && repaired.high_confidence &&
            (repaired.kind == speller::CorrectionKind::AdjacentKeySwap ||
             repaired.kind == speller::CorrectionKind::UoVowelSubstitution ||
             repaired.kind == speller::CorrectionKind::KeyBounce) &&
            repaired.word != request.display_token) {
            decision.text = repaired.word;
            decision.transform_kind =
                CommitUndoEntry::TransformKind::SpellerCorrection;
            return decision;
        }
    }

    // Not gated on keeps_typed_spelling, unlike the repair above, and on
    // purpose. In free typing that flag is set for every joined run, so the
    // gate would switch the splitter off in exactly the mode where a joined
    // run is typed - "vieetjnam" shows việtnam and lands as Việt Nam. Free
    // typing does not turn the splitter on: it raises the level to Advanced,
    // and the splitter runs at Experimental with its own box ticked. A typist
    // who has ticked both has asked for both, so the settings window and the
    // tray say what that does when free typing is switched on with it - see
    // FreeTypingSplitsJoinedRunsNote in config-app/main.cpp. The same holds
    // for Fuzzy Input above, which is off unless chosen.
    if (request.enable_auto_word_segmentation &&
        request.delimiter == L' ' && !request.secure_input &&
        request.correction_level == CorrectionLevel::Experimental &&
        !protected_token) {
        auto candidate = speller::BuildAutoWordSegmentationCandidate(
            request.raw_token, request.display_token, request.method,
            request.correction_level);
        if (candidate && candidate->high_confidence &&
            candidate->text != request.display_token) {
            decision.text = std::move(candidate->text);
            decision.transform_kind =
                CommitUndoEntry::TransformKind::WordSegmentation;
            return decision;
        }
    }

    return decision;
}

} // namespace vn_ime::core
