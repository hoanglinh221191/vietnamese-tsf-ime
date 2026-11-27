#include "speller.hpp"
#include "speller_data.hpp"
#include "english_protection_words.hpp"
#include "english_lexicon_generated.hpp"
#include "vietnamese_bigrams_generated.hpp"
#include "vietnamese_frequency_generated.hpp"
#include "rules.hpp"
#include "engine.hpp"
#include "secure_text.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>
#include <cwctype>
#include <windows.h>

namespace vn_ime::core::speller {

namespace {

inline constexpr size_t kMaxShapeModifierEventsForCorrection = 4;

// Helper to strip the tone from a word and return the flat word + tone mark
std::wstring StripTone(std::wstring_view word, ToneMark& tone) {
    std::wstring flat;
    flat.reserve(word.length());
    tone = ToneMark::None;
    
    for (wchar_t c : word) {
        rules::VowelData vd;
        if (rules::GetVowelData(c, vd)) {
            flat.push_back(rules::MakeVowel(vd.raw, ToneMark::None, vd.is_upper));
            if (vd.tone != ToneMark::None) {
                tone = vd.tone;
            }
        } else {
            flat.push_back(c);
        }
    }
    return flat;
}

// Replaces a substring in a wstring
std::wstring ReplaceAll(std::wstring str, std::wstring_view from, std::wstring_view to) {
    size_t start_pos = 0;
    while ((start_pos = str.find(from, start_pos)) != std::wstring::npos) {
        str.replace(start_pos, from.length(), to);
        start_pos += to.length();
    }
    return str;
}

bool EndsWith(std::wstring_view value, std::wstring_view suffix) {
    return value.length() >= suffix.length() &&
           value.substr(value.length() - suffix.length()) == suffix;
}

bool ShouldTryMissingFinalTCorrection(std::wstring_view flat_word, ToneMark active_tone) {
    if (active_tone == ToneMark::None || flat_word.empty()) {
        return false;
    }

    // Keep this typo correction intentionally narrow. It exists for common
    // iê/uyê cases such as vies -> viết, tie61 -> tiết, thuyes -> thuyết;
    // broad open-syllable correction turns valid words like khoá into khoát.
    return EndsWith(flat_word, L"ie") ||
           EndsWith(flat_word, L"iê") ||
           EndsWith(flat_word, L"uye") ||
           EndsWith(flat_word, L"uyê");
}

bool IsAllowedMissingFinalTRawKeys(std::wstring_view raw_lower) {
    if (raw_lower.length() < 3) return false;
    return EndsWith(raw_lower, L"ees") ||
           EndsWith(raw_lower, L"e61") ||
           EndsWith(raw_lower, L"uyes") ||
           EndsWith(raw_lower, L"uye61") ||
           EndsWith(raw_lower, L"uye1") ||
           EndsWith(raw_lower, L"ies") ||
           EndsWith(raw_lower, L"i61") ||
           EndsWith(raw_lower, L"i1");
}

} // namespace

bool IsInDictionary(std::wstring_view word) {
    return DictionaryIndexOf(word) >= 0;
}

namespace {

int ExactDictionaryIndexOf(std::wstring_view word) noexcept {
    const std::wstring_view* const end = DICTIONARY + DICTIONARY_SIZE;
    const std::wstring_view* const found =
        std::lower_bound(DICTIONARY, end, word);
    if (found == end || *found != word) {
        return -1;
    }
    return static_cast<int>(found - DICTIONARY);
}

} // namespace

// The dictionary writes open oa, oe and uy in the new style - hoà, thuỷ - and
// the engine works in it, but a word read back out of a document is in
// whichever style the user writes. So a miss is retried in the new style: hòa
// is hoà. Dictionary words are at most seven letters, which a std::wstring
// holds without allocating, so this stays noexcept in fact.
inline constexpr size_t kLongestDictionaryWordForStyleRetry = 7;

int DictionaryIndexOf(std::wstring_view word) noexcept {
    const int exact = ExactDictionaryIndexOf(word);
    if (exact >= 0 || word.length() > kLongestDictionaryWordForStyleRetry) {
        return exact;
    }
    const std::wstring new_style = rules::ToNewStyleTonePlacement(word);
    return new_style == word ? -1 : ExactDictionaryIndexOf(new_style);
}

// The tiers are emitted in DICTIONARY order, so the index of the word is the
// index of its tier. Nothing keeps the two in step but the generator, so say so
// here where it will fail the build rather than quietly read the wrong tier.
static_assert(
    data::kSyllableFrequencyCount == DICTIONARY_SIZE,
    "vietnamese_frequency_generated.hpp is out of step with the dictionary - "
    "rerun tools/generate_vietnamese_frequency.py");

uint8_t SyllableFrequencyTier(std::wstring_view word) noexcept {
    const int index = DictionaryIndexOf(word);
    if (index < 0) {
        return 0;
    }
    return data::kSyllableFrequencyTiers[static_cast<size_t>(index)];
}

// A letter for casing purposes: one that has a distinct upper and lower form in
// rules::ToUpper/ToLower. This deliberately does NOT use std::iswalpha, which
// classifies by the process locale - and Neokey runs inside whatever host
// process loaded it, so that locale is not ours to set. Under locale "C",
// iswalpha(L'\u0110') is false and PreserveCasing("\u0110\u01B0\u1EDDgn",
// "\u0111\u01B0\u1EDDng") dropped the capital, silently lowercasing the first
// letter of any corrected word that starts with a Vietnamese letter.
inline bool IsCasedLetter(wchar_t character) noexcept {
    return rules::ToLower(character) != rules::ToUpper(character);
}

std::wstring PreserveCasing(std::wstring_view original, std::wstring_view corrected) {
    if (original.empty() || corrected.empty()) {
        return std::wstring(corrected);
    }
    
    bool all_upper = true;
    bool has_alpha = false;
    for (wchar_t c : original) {
        if (IsCasedLetter(c)) {
            has_alpha = true;
            if (c != rules::ToUpper(c)) {
                all_upper = false;
                break;
            }
        }
    }
    
    if (has_alpha && all_upper) {
        std::wstring result;
        result.reserve(corrected.length());
        for (wchar_t c : corrected) {
            result.push_back(rules::ToUpper(c));
        }
        return result;
    }
    
    if (IsCasedLetter(original[0]) && original[0] == rules::ToUpper(original[0])) {
        std::wstring result(corrected);
        result[0] = rules::ToUpper(result[0]);
        return result;
    }
    
    return std::wstring(corrected);
}

namespace {

std::optional<ToneMark> ToneFromTelexKey(wchar_t key) {
    switch (key) {
        case L's': return ToneMark::Sacute;
        case L'f': return ToneMark::Grave;
        case L'r': return ToneMark::Hook;
        case L'x': return ToneMark::Tilde;
        case L'j': return ToneMark::Dot;
        case L'z': return std::nullopt;
        default: return std::nullopt;
    }
}

std::vector<wchar_t> NearbyTelexToneKeys(wchar_t typo_key) {
    switch (typo_key) {
        case L't': return {L'f'};
        default: return {};
    }
}

std::optional<std::wstring> BuildKnownIeyueFinalToneCandidate(
    std::wstring_view raw_stem,
    wchar_t final_consonant,
    ToneMark tone) {
    std::wstring flat(raw_stem);
    if (EndsWith(flat, L"uye")) {
        flat.replace(flat.length() - 3, 3, L"uy\u00EA");
    } else if (EndsWith(flat, L"ie")) {
        flat.replace(flat.length() - 2, 2, L"i\u00EA");
    } else {
        return std::nullopt;
    }

    flat.push_back(final_consonant);
    std::wstring candidate = rules::ApplyTone(flat, tone);
    if (IsInDictionary(candidate)) {
        return candidate;
    }
    return std::nullopt;
}

// Whether the keys were typed all in capitals: two letters or more, and not
// one small. Acronyms are typed that way - VIE, ENG, CEO - and a key in one
// that sits beside a tone key is a letter of the acronym, not a slip: "VIE"
// came out VỈ, its E read as the R beside it. The slip rules leave these
// alone; a Vietnamese word typed in capitals keeps every other correction.
bool TypedInCapitals(std::wstring_view raw_keys) noexcept {
    size_t letters = 0;
    for (const wchar_t key : raw_keys) {
        if (key >= L'a' && key <= L'z') {
            return false;
        }
        if (key >= L'A' && key <= L'Z') {
            ++letters;
        }
    }
    return letters >= 2;
}

bool IsKnownIeyueTnTypo(std::wstring_view raw_lower) {
    return raw_lower == L"tuyetn" ||
           raw_lower == L"vietn" ||
           raw_lower == L"thietn";
}

std::optional<CorrectionResult> TryTelexToneKeyAdjacencyCorrection(
    std::wstring_view word,
    std::wstring_view raw_lower,
    CorrectionLevel level) {
    if (level == CorrectionLevel::Off || raw_lower.length() < 4) {
        return std::nullopt;
    }

    // Keep the first Normal-level Telex adjacency rule scoped to the observed
    // typo family until broader corpus gates are available.
    if (!IsKnownIeyueTnTypo(raw_lower)) {
        return std::nullopt;
    }

    const wchar_t typo_key = raw_lower[raw_lower.length() - 2];
    const wchar_t final_consonant = raw_lower.back();
    const std::wstring_view raw_stem = raw_lower.substr(0, raw_lower.length() - 2);

    std::vector<std::wstring> matched_candidates;
    for (wchar_t nearby_key : NearbyTelexToneKeys(typo_key)) {
        auto tone = ToneFromTelexKey(nearby_key);
        if (!tone) {
            continue;
        }
        auto candidate = BuildKnownIeyueFinalToneCandidate(raw_stem, final_consonant, *tone);
        if (candidate &&
            std::find(matched_candidates.begin(), matched_candidates.end(), *candidate) == matched_candidates.end()) {
            matched_candidates.push_back(*candidate);
        }
    }

    if (matched_candidates.size() != 1) {
        return std::nullopt;
    }

    CorrectionResult result;
    result.word = PreserveCasing(word, matched_candidates[0]);
    result.kind = CorrectionKind::AdjacentKeySwap;
    result.score = 900;
    result.changed = true;
    result.high_confidence = true;
    return result;
}

// The tone/modifier keys a slipped finger most likely meant. Geometry is the
// standard QWERTY stagger: the number row sits half a key to the left of the
// letters below it, so each of q..o straddles exactly two digits, and row 3 is
// offset a quarter key from row 2.
//
// Only the number row is modelled. On a desktop many VNI typists reach for the
// numpad instead, where a slip lands on another DIGIT - 1 for 2, 4 for 5 - and
// that is deliberately not corrected here: a wrong tone almost always spells
// another real word (má/mà/mả/mã/mạ), so there is nothing to detect and
// guessing between them would be worse than leaving it.
// The keys a finger could have meant, for one it struck.
//
// A view over a string literal, not a vector: this is asked once per position
// of every token the sweep looks at, on every keystroke, and returning a
// container by value made that a heap allocation per position for a table that
// never changes. The literals have static storage, so the view outlives every
// caller.
std::wstring_view GetNearbyDauKeys(wchar_t key, InputMethod method) {
    if (method == InputMethod::Telex || method == InputMethod::SimpleTelex) {
        switch (key) {
            case L'a': return L"szw";
            case L'd': return L"sfrx";
            // Not 'z'. It used to stand in for the s or x beside it, and it
            // could only ever reach here on a word it had no tone to take off -
            // which used to swallow it, so the rule never fired. It types a z
            // now, and one z after "vo" is voz, not võ.
            case L'w': return L"sw";
            case L'q': return L"w";
            // Not 's': 'e' is three quarters of a key from it, and offering it
            // makes "vae" ambiguous between vả and vá, which loses the fix.
            case L'e': return L"wr";
            case L'g': return L"fj";
            case L'r': return L"fr";
            case L'v': return L"f";
            case L'c': return L"fx";
            case L't': return L"rf";
            case L's': return L"xzws";
            case L'h': return L"j";
            case L'k': return L"j";
            case L'u': return L"j";
            case L'i': return L"j";
            case L'n': return L"j";
            case L'm': return L"j";
            default: break;
        }
    } else if (method == InputMethod::VNI) {
        switch (key) {
            case L'q': return L"12";
            case L'w': return L"23";
            case L'e': return L"34";
            case L'r': return L"45";
            case L't': return L"56";
            case L'y': return L"67";
            case L'u': return L"78";
            // 9 is the VNI key for d-stroke, so o and i straddle it too.
            case L'i': return L"89";
            case L'o': return L"9";
            // And the number row among itself. Everything above catches a hand
            // that fell a row, onto the letter under the digit it wanted. This
            // catches one that stayed on the row and landed one key along.
            //
            // It is a slip Telex cannot make. Telex spends a single "w" on the
            // horn and the breve alike, so a finger that wants either reaches
            // the same key; VNI spends 6, 7 and 8 and sets them side by side.
            // "hoa75c" is "hoặc" with the finger one key left of the 8, and
            // nothing reached it before, because a digit had no neighbours here.
            case L'1': return L"2";
            case L'2': return L"13";
            case L'3': return L"24";
            case L'4': return L"35";
            case L'5': return L"46";
            case L'6': return L"57";
            case L'7': return L"68";
            case L'8': return L"79";
            case L'9': return L"8";
            default: break;
        }
    }
    return {};
}

void SecureEraseText(std::wstring& text) noexcept;

// Catches a finger that landed on the letter below the tone digit it was aiming
// for - on QWERTY '3' sits over 'e', '5' over 't', '7' over 'u' - and puts the
// digit back. Every one of those keys is also an ordinary Vietnamese letter, so
// the rule is only allowed to fire on a word that does NOT already read as
// Vietnamese. Without that guard it rewrote the 'e' of a legitimate "oe" rime
// into a tone: "nhoe" became "nhỏ", so "nhòe" reached the page as "nhò" with a
// letter silently gone, and the same happened to lòe, tòe, hòe, khòe, chòe,
// thòe, tròe, ngòe and the rest of that family.
// Defined with the bounce rule further down; needed here so the adjacent-key
// rule can ask whether a bounce explains the token before it answers.
bool IsMeaningfulWhenDoubled(wchar_t key, InputMethod method) noexcept;

// Whether one key struck twice already explains the token.
//
// A doubled key that means nothing in the active method is a keyboard bouncing,
// not a spelling choice - it is a physical fault with a signature nothing else
// produces. That is stronger evidence than "one key was a mistyped tone", so
// when both readings exist the bounce wins and this rule stands down.
//
// "ttoi" is the case: as a bounce it is "toi", and as a mistyped tone key it is
// "troi" - a real word, and a different one. Checked only once a single
// candidate has been found, so it costs nothing on tokens that were never going
// to be corrected.
bool ABouncedKeyAlsoExplainsToken(
    std::wstring_view raw_lower, Engine& engine, InputMethod method) {
    for (size_t i = 0; i + 1 < raw_lower.length(); ++i) {
        if (raw_lower[i] != raw_lower[i + 1] ||
            IsMeaningfulWhenDoubled(raw_lower[i], method)) {
            continue;
        }
        std::wstring shortened(raw_lower);
        shortened.erase(i, 1);

        engine.SecureClear();
        for (wchar_t ch : shortened) {
            engine.ProcessKey(ch);
        }
        std::wstring candidate = engine.GetDisplayString();
        std::wstring lower_candidate;
        lower_candidate.reserve(candidate.length());
        for (wchar_t c : candidate) {
            lower_candidate.push_back(rules::ToLower(c));
        }
        const bool known = IsInDictionary(lower_candidate);
        SecureEraseText(candidate);
        SecureEraseText(lower_candidate);
        SecureEraseText(shortened);
        if (known) {
            return true;
        }
    }
    return false;
}

// Whether two neighbouring keys in the wrong order already explain the token.
//
// That reading keeps every key the user struck and only reorders them; this
// rule cannot say the same, because the key it replaces is consumed as a tone
// and disappears from the word. So when both readings exist, the swap is the
// one that throws less away and this rule stands down.
//
// "dduowgnf" is the case that showed it: read as a swap it is "đường", and read
// as a mistyped tone key it is "đườn" - a real dictionary word, and not the one
// being typed. Checked only once a single candidate has already been found, so
// it costs nothing on the tokens that were never going to be corrected.
bool ATranspositionAlsoExplainsToken(
    std::wstring_view raw_lower, Engine& engine) {
    for (size_t i = 0; i + 1 < raw_lower.length(); ++i) {
        if (raw_lower[i] == raw_lower[i + 1]) {
            continue;
        }
        std::wstring swapped(raw_lower);
        std::swap(swapped[i], swapped[i + 1]);

        engine.SecureClear();
        for (wchar_t ch : swapped) {
            engine.ProcessKey(ch);
        }
        std::wstring candidate = engine.GetDisplayString();
        std::wstring lower_candidate;
        lower_candidate.reserve(candidate.length());
        for (wchar_t c : candidate) {
            lower_candidate.push_back(rules::ToLower(c));
        }
        const bool known = IsInDictionary(lower_candidate);
        SecureEraseText(candidate);
        SecureEraseText(lower_candidate);
        SecureEraseText(swapped);
        if (known) {
            return true;
        }
    }
    return false;
}

std::optional<CorrectionResult> TryAdjacentKeyToneCorrection(
    std::wstring_view word,
    std::wstring_view raw_lower,
    CorrectionLevel level,
    InputMethod method,
    bool at_commit,
    std::wstring_view previous_word) {

    // Normal, not Advanced. It sat at Advanced because it guesses, and at the
    // time that was all that could be said about it. Since then it has grown
    // three things that decide when it may not: it takes exactly one candidate
    // from the dictionary, it stands down when a transposition or a bounced key
    // explains the token better, and where two spellings are both real words it
    // needs one to be about 256 times commoner before it will choose.
    //
    // Measured over the dictionary, mistyping one key onto a neighbour the way
    // a finger slips, and counting how many come back:
    //
    //   Telex   Normal 17 of 4,585 (0.4%)   ->  Advanced 1,795 (39.1%)
    //   VNI     Normal  0 of 2,106 (0.0%)   ->  Advanced 1,167 (55.4%)
    //
    // Against no extra risk that could be found: English words rewritten by the
    // corrector were identical at both levels, so nothing this rule does
    // reaches them. And a correctly typed syllable is never touched at either
    // level - all 7,201 of them come back unchanged - because a word that reads
    // as Vietnamese never enters here at all.
    //
    // Default settings are Normal, so at Advanced none of this reached anybody
    // who had not gone looking for it.
    if (level < CorrectionLevel::Normal) {
        return std::nullopt;
    }

    // The sweep is quadratic in the token, and the display is rebuilt on every
    // keystroke, so a long token pays that cost again at every length. Measured
    // on VNI before this bound: 318us of extra work per key at 29 raw keys,
    // 4.5ms at 64, and 20.8ms per key at the 128-key composition limit - which
    // is lag a typist feels, from a rule that could not have helped anyway.
    //
    // Sixteen is chosen from what the rule can actually repair. The longest
    // Vietnamese syllable is about nine raw keys ("nghieengs", "nguyeenx"), and
    // free typing running names together reaches eleven ("nguyenvanan"). Past
    // that the token is a password, a licence key or a path: not a word with a
    // mistyped tone in it.
    //
    // And a floor, for the opposite reason. A two-key token is hardly ever a
    // mistyped syllable: it is a command, a file extension, an abbreviation.
    // The lexicon cannot defend those because they are not English words - "ls"
    // is not in it, and neither are cd, rm, git or npm. They survive only by
    // luck, when no neighbour happens to spell a real syllable, and "ls" is
    // where the luck runs out: s sits beside w, and "lư" is a word. Same for
    // "ps" and "ci". Measured over all 676 two-letter tokens, the rule rewrites
    // 42 of them on Telex and 5 on VNI, and over the dictionary it repairs 0
    // two-key slips on Telex and 1 on VNI. It is paying 42 to buy nothing.
    //
    // Three, not four. The older narrow rules all refused under four keys, but
    // they were written before the general rule existed; at four this would
    // give up Telex "vat" -> "và", the f slipped onto the t beside it, along
    // with the other three-key repairs (59 on Telex and 25 on VNI when this
    // was measured, before VNI stopped reading a letter as a digit below).
    if (raw_lower.length() < kMinCorrectableTokenKeys ||
        raw_lower.length() > kMaxAdjacentKeySweepKeys) {
        return std::nullopt;
    }

    // In VNI a word with no digit in it was typed without a single mark, and
    // reading one of its letters as the digit above it guesses a mark the
    // typist never reached for. Most such words are English, names or
    // abbreviations, and the guess spelled a syllable out of them: "hat" came
    // out hạ, "kit" kị, "tie" tỉ, "bye" bê, and "CEO" and "Sony" turned into
    // CỎ and Sơn while they were still being typed. The user's choice is to
    // give the letter-for-digit repair up for these words, and it is the one
    // place English wins over a Vietnamese slip: measured over the dictionary
    // with the tone typed at every position, it costs 5,874 of 46,837 VNI
    // repairs ("vaq" is no longer và) and spares 72 English words. A word that
    // has a digit keeps both repairs, the letter-for-digit one and the slip
    // from one digit onto the next ("hoa75c" is hoặc).
    if (method == InputMethod::VNI &&
        raw_lower.find_first_of(L"0123456789") == std::wstring_view::npos) {
        return std::nullopt;
    }

    std::wstring lower_typed;
    lower_typed.reserve(word.length());
    for (wchar_t c : word) {
        lower_typed.push_back(rules::ToLower(c));
    }
    // in_progress: this runs on a word the user is still typing, so a spelling
    // that is only a valid PREFIX still has to be left alone. "chet" cannot
    // carry no tone in finished Vietnamese, but it is on its way to "chết", and
    // reading its final t as a mistyped '5' turned it into "chê". The same for
    // dat, dit, dut, hat, hoc, hop, bac - every syllable that closes on p/t/c.
    //
    // At commit the word is not on its way anywhere. The delimiter has been
    // struck, so a spelling that is only a valid prefix is a spelling the user
    // has finished with, and reading it as finished is what lets the rule see
    // "bait" for "bại" at all. Measured over the
    // dictionary: 136 more Telex slips repaired and 63 more on VNI, and none
    // of them wrong.
    //
    // This reading may only be used once, at the delimiter. Applied on every
    // keystroke it is ruinous - it rewrites "bie" to "bỉ" while the user is
    // still four keys from "biếm" - and the measurement says how ruinous:
    // across every prefix of every correctly typed syllable it takes Telex
    // from 241 rewrites to 1,148 and VNI from 145 to 1,301. The whole
    // difference between the two is that one runs while the word is alive and
    // the other after it is finished. Words the dictionary knows never reach
    // here either way; CorrectWordEx returns them long before this.
    const bool typed_reads_as_vietnamese =
        rules::IsValidVietnamese(lower_typed, /*in_progress=*/!at_commit);
    SecureEraseText(lower_typed);
    if (typed_reads_as_vietnamese) {
        return std::nullopt;
    }

    std::vector<std::wstring> matched_words;

    // One engine for the whole sweep. This tries every position, so a fresh
    // Engine per candidate key meant O(n^2) constructions per call.
    // SecureClear() leaves the method and the disabled correction/protection
    // settings in place, so reuse is equivalent.
    Engine temp_engine(method);
    temp_engine.SetAutoCorrect(false);
    temp_engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    temp_engine.SetSmartContextProtection(false);

    // Every position, in both methods. Telex used to look at the last key
    // only, which meant a tone key mistyped in the middle of a word was never
    // repaired there while the same slip was repaired on VNI - "dduowkc" for
    // "dduowcj" kept the k, because a Telex tone key may be struck anywhere
    // after the vowel and this one was not last. The bound above is what makes
    // sweeping affordable enough to treat the two methods alike.
    // Two buffers for the whole sweep rather than two per candidate. Each is
    // written over, never appended to, so the capacity survives the loop.
    std::wstring candidate_word;
    std::wstring lower_candidate_word;

    // The keys BEFORE the slip are typed once, not once per candidate.
    //
    // Every candidate at position i begins with the same keys 0..i-1, and the
    // sweep used to wipe the engine and retype all of them for each one. On a
    // nine-key token with seven digit positions that is 117 keystrokes replayed
    // where 60 would do, and replaying is where the time goes: measured, the
    // retyping was 44 of the call's 83 microseconds, while clearing the engine,
    // reading the display back and looking the result up in the dictionary
    // together came to under half a microsecond.
    //
    // So this engine walks the token once, holding keys 0..i-1 as i advances,
    // and each candidate starts from a copy of it. Copy-assignment into one
    // reused engine keeps the strings' capacity, so the copy does not allocate
    // after the first few.
    Engine prefix_engine = temp_engine;

    // A Telex mark key is also a letter, and where it has nothing to mark it
    // is typed as one. The rule is about a finger that meant a mark, so a key
    // put back that lands as a letter is not a mark put back but a different
    // word: "tea" read its e as the r of "tra", "ceo" its c as the x of "xeo",
    // both on screen while the word was still being typed.
    const bool marks_are_letters =
        method == InputMethod::Telex || method == InputMethod::SimpleTelex;
    std::wstring prefix_shown;
    std::wstring key_shown;

    for (size_t i = 0; i < raw_lower.length(); ++i) {
        const wchar_t typo_key = raw_lower[i];
        if (marks_are_letters) {
            // Erased before each new text is moved in, or the buffer it
            // replaces is freed with the last one still in it.
            SecureEraseText(prefix_shown);
            prefix_shown = prefix_engine.GetDisplayString();
        }
        for (const wchar_t correct_key : GetNearbyDauKeys(typo_key, method)) {
            if (correct_key == typo_key) {
                continue;
            }

            temp_engine = prefix_engine;
            temp_engine.ProcessKey(correct_key);
            if (marks_are_letters) {
                SecureEraseText(key_shown);
                key_shown = temp_engine.GetDisplayString();
                const bool typed_as_letter =
                    key_shown.length() == prefix_shown.length() + 1 &&
                    key_shown.back() == correct_key &&
                    std::wstring_view(key_shown).substr(
                        0, prefix_shown.length()) == prefix_shown;
                if (typed_as_letter) {
                    continue;
                }
            }
            for (size_t rest = i + 1; rest < raw_lower.length(); ++rest) {
                temp_engine.ProcessKey(raw_lower[rest]);
            }

            SecureEraseText(candidate_word);
            candidate_word = temp_engine.GetDisplayString();
            SecureEraseText(lower_candidate_word);
            for (wchar_t c : candidate_word) {
                lower_candidate_word.push_back(rules::ToLower(c));
            }

            if (IsInDictionary(lower_candidate_word)) {
                if (std::find(matched_words.begin(), matched_words.end(),
                              candidate_word) == matched_words.end()) {
                    matched_words.push_back(candidate_word);
                }
            }
        }
        prefix_engine.ProcessKey(typo_key);
    }
    prefix_engine.SecureClear();

    // These held the typed text and every guess made about it.
    SecureEraseText(prefix_shown);
    SecureEraseText(key_shown);
    SecureEraseText(candidate_word);
    SecureEraseText(lower_candidate_word);

    // More than one spelling in the dictionary used to end the attempt here:
    // the rule will not choose between two real words. It still will not, when
    // the choice is close. But "cuae" is one keystroke from both "của" and
    // "cưa" - e sits between w and r, so the keyboard says nothing - and
    // declining left the commonest word in the language unrepairable because a
    // word for a saw exists. Frequency answers that, and only that: a candidate
    // has to be about 256 times commoner than every rival to win. Anything
    // closer still declines.
    // The word before it may decide what the token alone cannot.
    //
    // "bauq" is báu or bàu and the keystrokes say nothing, but "kho báu" is a
    // pair the corpus recorded and "kho bàu" is not. This is asked before
    // frequency because a recorded collocation is evidence about these two
    // words, where a frequency gap is only a prior about one of them.
    //
    // Experimental, and only at the delimiter: the previous word is not known
    // until the commit path hands it over, and it is not stable while the user
    // is still typing. Measured against a corpus sample covering 93.5% of
    // running text, over the ambiguities the corrector declines today:
    //
    //   Telex   70.2% resolved right, 0.8% wrong
    //   VNI     70.5%                 0.5%
    //
    // Nothing is lost when it cannot help, because the rule was about to give
    // up anyway - these are tokens Neokey leaves exactly as typed today.
    if (matched_words.size() > 1 && level >= CorrectionLevel::Experimental &&
        !previous_word.empty()) {
        std::wstring lower_previous;
        lower_previous.reserve(previous_word.length());
        for (wchar_t c : previous_word) {
            lower_previous.push_back(rules::ToLower(c));
        }
        const int previous_index = DictionaryIndexOf(lower_previous);
        SecureEraseText(lower_previous);

        if (previous_index >= 0) {
            std::vector<std::wstring> allowed;
            for (const std::wstring& candidate : matched_words) {
                std::wstring lower_candidate;
                lower_candidate.reserve(candidate.length());
                for (wchar_t c : candidate) {
                    lower_candidate.push_back(rules::ToLower(c));
                }
                const bool follows = HasVietnameseBigram(
                    previous_index, DictionaryIndexOf(lower_candidate));
                SecureEraseText(lower_candidate);
                if (follows) {
                    allowed.push_back(candidate);
                }
            }
            // One survivor is an answer. None means the context knows nothing
            // about any of them, and several means it knows about too many;
            // both fall through to frequency, which is where they were going.
            if (allowed.size() == 1) {
                for (std::wstring& discarded : matched_words) {
                    SecureEraseText(discarded);
                }
                matched_words.clear();
                matched_words.push_back(std::move(allowed[0]));
            }
            for (std::wstring& discarded : allowed) {
                SecureEraseText(discarded);
            }
        }
    }

    if (matched_words.size() > 1) {
        size_t best = 0;
        int best_tier = -1;
        int runner_up_tier = -1;
        for (size_t i = 0; i < matched_words.size(); ++i) {
            std::wstring lower_candidate;
            lower_candidate.reserve(matched_words[i].length());
            for (wchar_t c : matched_words[i]) {
                lower_candidate.push_back(rules::ToLower(c));
            }
            const int tier =
                static_cast<int>(SyllableFrequencyTier(lower_candidate));
            SecureEraseText(lower_candidate);
            if (tier > best_tier) {
                runner_up_tier = best_tier;
                best_tier = tier;
                best = i;
            } else if (tier > runner_up_tier) {
                runner_up_tier = tier;
            }
        }
        if (best_tier - runner_up_tier >= kFrequencyTieBreakTiers) {
            std::wstring winner = std::move(matched_words[best]);
            for (std::wstring& discarded : matched_words) {
                SecureEraseText(discarded);
            }
            matched_words.clear();
            matched_words.push_back(std::move(winner));
        } else {
            for (std::wstring& discarded : matched_words) {
                SecureEraseText(discarded);
            }
            matched_words.clear();
        }
    }

    // Both stand-downs prefer a reading that keeps what the user struck: a swap
    // reorders keys and a bounce removes one that could not have been meant,
    // while this rule replaces a key and loses it to a tone.
    if (matched_words.size() == 1 &&
        (ATranspositionAlsoExplainsToken(raw_lower, temp_engine) ||
         ABouncedKeyAlsoExplainsToken(raw_lower, temp_engine, method))) {
        matched_words.clear();
    }

    temp_engine.SecureClear();

    if (matched_words.size() == 1) {
        CorrectionResult result;
        result.word = PreserveCasing(word, matched_words[0]);
        result.kind = CorrectionKind::AdjacentKeySwap;
        result.score = 900;
        result.changed = true;
        result.high_confidence = true;
        return result;
    }

    return std::nullopt;
}

std::wstring NormalizeModifierBeforeVowel(std::wstring_view raw, InputMethod method) {
    std::wstring result(raw);
    bool is_vni = (method == InputMethod::VNI);

    auto is_vowel = [](wchar_t c) {
        wchar_t l = rules::ToLower(c);
        return l == L'a' || l == L'e' || l == L'o' || l == L'u' || l == L'i' || l == L'y';
    };

    auto can_modify = [](wchar_t mod, wchar_t vowel, bool is_vni) {
        if (is_vni) {
            if (mod == L'6') return vowel == L'a' || vowel == L'e' || vowel == L'o';
            if (mod == L'7') return vowel == L'u' || vowel == L'o';
            if (mod == L'8') return vowel == L'a';
            return false;
        } else {
            if (mod == L'w') return vowel == L'a' || vowel == L'o' || vowel == L'u';
            return false;
        }
    };

    auto is_tone = [](wchar_t c, bool is_vni) {
        if (is_vni) {
            return c >= L'1' && c <= L'5';
        } else {
            return c == L's' || c == L'f' || c == L'r' || c == L'x' || c == L'j';
        }
    };

    for (size_t i = 0; i < result.length(); ++i) {
        wchar_t m = result[i];
        bool is_mod = can_modify(m, L'a', is_vni) || can_modify(m, L'e', is_vni) || can_modify(m, L'o', is_vni) || can_modify(m, L'u', is_vni);
        bool is_t = is_tone(m, is_vni);

        if (is_mod || is_t) {
            // A word-initial r/s/x - and the r of a tr- onset - is a real
            // Vietnamese consonant, not a tone key that arrived too early.
            // Without this, raij was rewritten to airj and reached the page as
            // "ai" with the r gone, and traj became ta; 107 valid syllables
            // outside the dictionary lost their onset that way. Those two
            // positions are the only ones where a Telex tone letter can spell
            // an onset, so "chsa" is still relocated to "chas" -> cha.
            if (is_t && !is_vni &&
                (m == L'r' || m == L's' || m == L'x') &&
                (i == 0 ||
                 (i == 1 && m == L'r' && rules::ToLower(result[0]) == L't'))) {
                continue;
            }
            size_t target_vowel_pos = std::wstring::npos;
            for (size_t j = i + 1; j < result.length(); ++j) {
                wchar_t next_char = result[j];
                if (can_modify(next_char, L'a', is_vni) || can_modify(next_char, L'e', is_vni) || 
                    can_modify(next_char, L'o', is_vni) || can_modify(next_char, L'u', is_vni) || 
                    is_tone(next_char, is_vni)) {
                    break;
                }
                if (is_vowel(next_char)) {
                    if (is_t || can_modify(m, next_char, is_vni)) {
                        target_vowel_pos = j;
                        break;
                    }
                }
            }

            if (target_vowel_pos != std::wstring::npos) {
                result.erase(i, 1);
                result.insert(target_vowel_pos, 1, m);
                --i;
            }
        }
    }

    return result;
}

std::optional<CorrectionResult> TryModifierBeforeVowelCorrection(
    std::wstring_view word,
    std::wstring_view raw_lower,
    InputMethod method) {

    // A modifier typed before its vowel is a slip inside one syllable, so a
    // token longer than any syllable is not what this repairs. Without the
    // bound it replayed the whole token through a freshly built engine on every
    // keystroke, and because Telex writes its shape modifiers as letters - the
    // a, e, o of aa/ee/oo, the w of ơ/ư, the d of đ - an ordinary run of those
    // letters kept the rule firing all the way to the composition limit.
    //
    // Measured at 64 raw keys of nothing but those letters: 4.3ms on Telex
    // against 0.36ms on VNI, where the modifiers are digits and a token without
    // digits leaves at the first line. The same bound as the adjacent-key sweep
    // and the transposition rule, for the same reason.
    if (raw_lower.length() > kMaxAdjacentKeySweepKeys) {
        return std::nullopt;
    }

    std::wstring normalized = NormalizeModifierBeforeVowel(raw_lower, method);
    if (normalized == raw_lower) {
        return std::nullopt;
    }

    // Process through the engine to see what it produces
    Engine temp_engine(method);
    temp_engine.SetAutoCorrect(false); // prevent infinite recursion
    temp_engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    temp_engine.SetSmartContextProtection(false);
    
    for (wchar_t ch : normalized) {
        temp_engine.ProcessKey(ch);
    }

    std::wstring candidate = temp_engine.GetDisplayString();
    if (candidate.empty()) {
        return std::nullopt;
    }

    std::wstring lower_candidate;
    lower_candidate.reserve(candidate.length());
    for (wchar_t c : candidate) {
        lower_candidate.push_back(rules::ToLower(c));
    }

    if (IsInDictionary(lower_candidate)) {
        CorrectionResult result;
        result.word = PreserveCasing(word, candidate);
        result.kind = CorrectionKind::AdjacentKeySwap;
        result.score = 900;
        result.changed = true;
        result.high_confidence = true;
        return result;
    }

    return std::nullopt;
}

bool IsTelexMethod(InputMethod method) noexcept {
    return method == InputMethod::Telex ||
           method == InputMethod::SimpleTelex;
}

bool IsTelexCircumflexKey(wchar_t key) noexcept {
    return key == L'a' || key == L'e' || key == L'o';
}

std::optional<std::vector<size_t>> CollectShapeModifierPositions(
    std::wstring_view raw_lower,
    InputMethod method) {
    std::vector<size_t> positions;
    positions.reserve(4);

    if (method == InputMethod::VNI) {
        for (size_t i = 0; i < raw_lower.length(); ++i) {
            const wchar_t key = raw_lower[i];
            if (key < L'6' || key > L'8') {
                continue;
            }
            if (i > 0 && raw_lower[i - 1] == key) {
                return std::nullopt;
            }
            positions.push_back(i);
        }
        return positions;
    }

    if (!IsTelexMethod(method)) {
        return std::nullopt;
    }

    for (size_t i = 0; i < raw_lower.length(); ++i) {
        const wchar_t key = raw_lower[i];
        if (key == L'w') {
            if (i > 0 && raw_lower[i - 1] == L'w') {
                return std::nullopt;
            }
            positions.push_back(i);
            continue;
        }

        // The second key in aa/ee/oo is a shape modifier. Treat only the
        // first pair in a run as an event so aaa keeps its literal fallback.
        if (IsTelexCircumflexKey(key) && i > 0 &&
            raw_lower[i - 1] == key &&
            (i < 2 || raw_lower[i - 2] != key)) {
            positions.push_back(i);
        }
    }
    return positions;
}

std::wstring ReplayRawWithoutCorrection(
    std::wstring_view raw,
    InputMethod method) {
    Engine engine(method);
    engine.SetCorrectionLevel(CorrectionLevel::Off);
    engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    engine.SetSmartContextProtection(false);
    for (const wchar_t key : raw) {
        engine.ProcessKey(key);
    }
    std::wstring display = engine.GetDisplayString();
    engine.SecureClear();
    return display;
}

std::optional<CorrectionResult> TryStaleModifierOverrideCorrection(
    std::wstring_view word,
    std::wstring_view raw_lower,
    InputMethod method) {
    if (rules::ValidateVietnameseSyllable(word) !=
        rules::SyllableValidity::Invalid) {
        return std::nullopt;
    }

    auto positions = CollectShapeModifierPositions(raw_lower, method);
    if (!positions || positions->size() < 2 ||
        positions->size() > kMaxShapeModifierEventsForCorrection) {
        return std::nullopt;
    }

    std::optional<std::wstring> unique_candidate;
    const size_t newest_modifier = positions->back();
    for (const size_t stale_modifier : *positions) {
        if (stale_modifier >= newest_modifier) {
            break;
        }

        std::wstring candidate_raw(raw_lower);
        candidate_raw.erase(stale_modifier, 1);
        std::wstring candidate = ReplayRawWithoutCorrection(
            candidate_raw, method);
        if (candidate == word ||
            rules::ValidateVietnameseSyllable(candidate) ==
                rules::SyllableValidity::Invalid) {
            continue;
        }

        if (unique_candidate && *unique_candidate != candidate) {
            return std::nullopt;
        }
        unique_candidate = std::move(candidate);
    }

    if (!unique_candidate) {
        return std::nullopt;
    }

    CorrectionResult result;
    result.word = PreserveCasing(word, *unique_candidate);
    result.kind = CorrectionKind::StaleModifierOverride;
    result.score = 950;
    result.changed = true;
    result.high_confidence = true;
    return result;
}

inline wchar_t StripAccentCharacter(wchar_t character) {
    rules::VowelData vowel{};
    if (rules::GetVowelData(character, vowel)) {
        return vowel.raw;
    }
    if (character == L'đ' || character == L'Đ') {
        return L'd';
    }
    return rules::ToLower(character);
}

inline constexpr size_t kMaxDamerauWordLength = 14;

// kMaxDamerauWordLength bounds the INPUT, which may be any token a typist
// produces. A dictionary entry is a Vietnamese syllable, and the longest one
// there is is seven characters ("nghiêng"). Sizing the entries by the input's
// bound put seven unused characters in every one of them, and the scan below
// streams all of them on every keystroke - a hundred kilobytes of padding, in a
// loop whose cost is memory rather than arithmetic. A longer entry, should the
// dictionary ever gain one, is left out of this rule exactly as one longer than
// kMaxDamerauWordLength always was; the tests assert that there is none.
inline constexpr size_t kMaxDictionaryWordLength = 7;
static_assert(kMaxDictionaryWordLength == kLongestDictionaryWordForStyleRetry,
              "DictionaryIndexOf retries tone styles only up to this length");

struct FlatDictionaryWord {
    std::array<wchar_t, kMaxDictionaryWordLength> characters{};
    unsigned char length = 0;
    // Which letters the word uses, ignoring order and repetition. Two strings
    // one edit apart differ by at most one letter on each side, so their masks
    // can differ by at most two bits - a two-instruction rejection that keeps
    // the scan off the dynamic-programming matrix for almost every entry.
    uint32_t letter_mask = 0;
};

inline uint32_t LetterMaskBit(wchar_t character) noexcept {
    if (character >= L'a' && character <= L'z') {
        return 1u << static_cast<unsigned>(character - L'a');
    }
    return 1u << 26;
}

const std::array<FlatDictionaryWord, DICTIONARY_SIZE>&
FlatDamerauDictionary() {
    static const auto flat_words =
        [] {
            auto result = std::make_unique<
                std::array<FlatDictionaryWord, DICTIONARY_SIZE>>();
            for (size_t word_index = 0; word_index < DICTIONARY_SIZE;
                 ++word_index) {
                const std::wstring_view word = DICTIONARY[word_index];
                // Left at length zero, which every input of three characters
                // or more is more than one edit away from, so the scan rejects
                // it without needing a special case of its own.
                if (word.length() > kMaxDictionaryWordLength) {
                    continue;
                }
                (*result)[word_index].length =
                    static_cast<unsigned char>(word.length());
                uint32_t letter_mask = 0;
                for (size_t character_index = 0;
                     character_index < word.length(); ++character_index) {
                    const wchar_t flat_character =
                        StripAccentCharacter(word[character_index]);
                    (*result)[word_index].characters[character_index] =
                        flat_character;
                    letter_mask |= LetterMaskBit(flat_character);
                }
                (*result)[word_index].letter_mask = letter_mask;
            }
            return result;
        }();
    return *flat_words;
}

std::wstring StripAllAccents(std::wstring_view str) {
    std::wstring result;
    result.reserve(str.length());
    for (wchar_t character : str) {
        result.push_back(StripAccentCharacter(character));
    }
    return result;
}

// A letter with every mark off, the shape marks as well as the tone: ế is e,
// ư is u, đ is d. StripAccentCharacter keeps the shape (ế is ê), which is what
// the edit-distance scan wants and not what a typist without marks produces.
inline wchar_t UnmarkedCharacter(wchar_t character) {
    rules::VowelData vowel{};
    if (rules::GetVowelData(character, vowel)) {
        return vowel.base;
    }
    if (character == L'đ' || character == L'Đ') {
        return L'd';
    }
    return rules::ToLower(character);
}

// The letters of every dictionary syllable with its marks taken off - "hoc"
// for học, hóc and hộc, "cuu" for cứu and cừu, "duoc" for được - sorted and
// built once. Public data, so nothing here needs erasing.
const std::vector<std::wstring>& UnmarkedDictionarySpellings() {
    static const std::vector<std::wstring> spellings = [] {
        std::vector<std::wstring> result;
        result.reserve(DICTIONARY_SIZE);
        for (size_t index = 0; index < DICTIONARY_SIZE; ++index) {
            std::wstring unmarked;
            unmarked.reserve(DICTIONARY[index].length());
            for (const wchar_t character : DICTIONARY[index]) {
                unmarked.push_back(UnmarkedCharacter(character));
            }
            result.push_back(std::move(unmarked));
        }
        std::sort(result.begin(), result.end());
        result.erase(std::unique(result.begin(), result.end()), result.end());
        result.shrink_to_fit();
        return result;
    }();
    return spellings;
}

// The word was typed without a single mark, and its letters are a real
// syllable's letters: "hoc", "vat", "cuu", "tieu", "benh".
//
// That is somebody writing without marks, which is the commonest way
// Vietnamese is typed in a chat, and not a slip. Every rule in CorrectWordEx
// would choose marks for them, and the ones that do it by replacing a key read
// a letter they meant as the tone they did not type. Measured over the 1,673
// unmarked spellings the dictionary has, Normal changed 194 of them at the
// delimiter and 73 while they were typed: "hoc" became hò, its c read as the f
// beside it, "toi di hoc" committed as "toi di hò", "cac" was cà, "mat" mà,
// "tieu" tỉu and "benh" bẹn on screen, and the bounce rule took a u off "cuu",
// "luu" and "huu". The measurement the sweep was tuned on mistyped words that
// had marks in them, so none of these were in it.
//
// "Typed without a mark" is the keys and the word being the same letters: a
// Telex key that marked anything, or a VNI digit, makes them differ.
bool IsTypedWithoutMarks(std::wstring_view lower_word,
                         std::wstring_view raw_lower) {
    if (lower_word.empty() || lower_word != raw_lower) {
        return false;
    }
    for (const wchar_t character : lower_word) {
        if (character < L'a' || character > L'z') {
            return false;
        }
    }
    const std::vector<std::wstring>& spellings = UnmarkedDictionarySpellings();
    const auto found = std::lower_bound(
        spellings.begin(), spellings.end(), lower_word,
        [](const std::wstring& entry, std::wstring_view value) {
            return std::wstring_view(entry) < value;
        });
    return found != spellings.end() && std::wstring_view(*found) == lower_word;
}

size_t LengthDifference(size_t first, size_t second) noexcept {
    return first > second ? first - second : second - first;
}

size_t CalculateBoundedDamerauLevenshtein(
    std::wstring_view flat_input,
    std::wstring_view flat_dictionary_word,
    size_t max_distance) {
    const size_t input_length = flat_input.length();
    const size_t dictionary_length = flat_dictionary_word.length();
    const size_t rejected_distance = max_distance + 1;
    if (input_length > kMaxDamerauWordLength ||
        dictionary_length > kMaxDamerauWordLength ||
        LengthDifference(input_length, dictionary_length) > max_distance) {
        return rejected_distance;
    }

    constexpr size_t kMatrixExtent = kMaxDamerauWordLength + 2;
    std::array<unsigned char, kMatrixExtent * kMatrixExtent> distance{};
    distance.fill(static_cast<unsigned char>(rejected_distance));
    const auto cell = [&distance](size_t row, size_t column)
        -> unsigned char& {
        return distance[row * kMatrixExtent + column];
    };
    cell(0, 0) = 0;
    for (size_t index = 1;
         index <= input_length && index <= max_distance; ++index) {
        cell(index, 0) = static_cast<unsigned char>(index);
    }
    for (size_t index = 1;
         index <= dictionary_length && index <= max_distance; ++index) {
        cell(0, index) = static_cast<unsigned char>(index);
    }

    for (size_t input_index = 1; input_index <= input_length; ++input_index) {
        const size_t dictionary_begin = input_index > max_distance
            ? input_index - max_distance
            : 1;
        const size_t dictionary_end = (std::min)(
            dictionary_length, input_index + max_distance);
        for (size_t dictionary_index = dictionary_begin;
             dictionary_index <= dictionary_end; ++dictionary_index) {
            const wchar_t dictionary_character =
                flat_dictionary_word[dictionary_index - 1];
            const unsigned char substitution_cost =
                flat_input[input_index - 1] == dictionary_character ? 0 : 1;
            const unsigned char deletion = static_cast<unsigned char>(
                cell(input_index - 1, dictionary_index) + 1);
            const unsigned char insertion = static_cast<unsigned char>(
                cell(input_index, dictionary_index - 1) + 1);
            const unsigned char substitution = static_cast<unsigned char>(
                cell(input_index - 1, dictionary_index - 1) +
                substitution_cost);
            cell(input_index, dictionary_index) =
                (std::min)({deletion, insertion, substitution});

            if (input_index > 1 && dictionary_index > 1 &&
                flat_input[input_index - 1] ==
                    flat_dictionary_word[dictionary_index - 2] &&
                flat_input[input_index - 2] == dictionary_character) {
                const unsigned char transposition =
                    static_cast<unsigned char>(
                        cell(input_index - 2, dictionary_index - 2) +
                        substitution_cost);
                cell(input_index, dictionary_index) = (std::min)(
                    cell(input_index, dictionary_index), transposition);
            }
        }
    }
    return cell(input_length, dictionary_length);
}

std::optional<CorrectionResult> TryDamerauLevenshteinCorrection(
    std::wstring_view word,
    const std::wstring& lower_word,
    CorrectionLevel level) {
    if (level < CorrectionLevel::Experimental) return std::nullopt;
    std::wstring flat_lower = StripAllAccents(lower_word);
    TextsZeroedOnExit erased_flat(flat_lower);
    // The same floor the adjacent-key sweep has, for the same reason, and it
    // was missing here: at two letters almost anything is one edit from a real
    // syllable, so this was rewriting 70 of the 676 two-letter tokens on both
    // methods - ab to ba, el to le, et to te. "qw" became "qu" on VNI, where
    // the w passes the modifier-key gate below without meaning anything.
    if (flat_lower.length() < kMinCorrectableTokenKeys ||
        flat_lower.length() > kMaxDamerauWordLength) {
        return std::nullopt;
    }
    if (flat_lower == lower_word) {
        bool has_tone_or_mod_key = false;
        for (wchar_t c : lower_word) {
            if (c == L'w' || c == L'f' || c == L'r' || c == L'x' || c == L'j' ||
                c == L'1' || c == L'2' || c == L'3' || c == L'4' || c == L'5' ||
                c == L'6' || c == L'7' || c == L'8' || c == L'9') {
                has_tone_or_mod_key = true;
                break;
            }
        }
        if (!has_tone_or_mod_key) {
            return std::nullopt;
        }
    }

    // One edit, at every length. Two edits let the rule delete the first two
    // letters of a long word: "bathroom" arrives here as the Telex-processed
    // "bathom", which is two deletions from "thom", and reached the page as
    // "thom". A Vietnamese syllable is at most seven letters, so a second edit
    // buys almost nothing - measured over the dictionary typo corpus it
    // recovered 9 extra words - while opening that class of rewrite.
    const size_t max_allowed_dist = 1;
    uint32_t input_letter_mask = 0;
    for (const wchar_t character : flat_lower) {
        input_letter_mask |= LetterMaskBit(character);
    }
    size_t min_dist = max_allowed_dist + 1;
    std::wstring_view best_match;
    size_t match_count = 0;
    const auto& flat_dictionary = FlatDamerauDictionary();

    for (size_t i = 0; i < DICTIONARY_SIZE; ++i) {
        // The length is read from the flattened entry rather than from
        // DICTIONARY, which is a second array of string views a hundred and
        // fifteen kilobytes wide. It says the same thing - stripping an accent
        // replaces one character with one character - and the entry beside it
        // is about to be read anyway.
        const FlatDictionaryWord& flat_dict_word = flat_dictionary[i];
        if (LengthDifference(flat_dict_word.length, flat_lower.length()) >
            max_allowed_dist) {
            continue;
        }
        if (std::popcount(
                input_letter_mask ^ flat_dict_word.letter_mask) >
            2 * static_cast<int>(max_allowed_dist)) {
            continue;
        }
        const size_t distance_limit =
            (std::min)(max_allowed_dist, min_dist);
        const size_t dist = CalculateBoundedDamerauLevenshtein(
            flat_lower,
            std::wstring_view(
                flat_dict_word.characters.data(), flat_dict_word.length),
            distance_limit);
        if (dist > max_allowed_dist) continue;
        if (dist == 0 && rules::IsValidVietnamese(lower_word, true)) {
            // The typed word already spells this entry. Stop, rather than drop
            // it from the count: skipping it let a neighbour one edit away
            // become the "only" candidate and overwrite a correctly spelled
            // word.
            return std::nullopt;
        }

        if (dist < min_dist) {
            min_dist = dist;
            // The accented spelling is only wanted for an entry that survived,
            // which is why DICTIONARY is not touched in the pass above.
            best_match = DICTIONARY[i];
            match_count = 1;
        } else if (dist == min_dist) {
            match_count++;
        }
    }

    if (match_count == 1 && !best_match.empty()) {
        CorrectionResult result;
        result.word = PreserveCasing(word, best_match);
        result.kind = CorrectionKind::EditDistance;
        result.score = 850;
        result.changed = true;
        // Not high confidence: this is the one rule that reaches a word the
        // keystrokes do not spell, so a caller weighing whether to rewrite
        // committed text should treat it differently from the adjacency rules.
        result.high_confidence = false;
        return result;
    }

    return std::nullopt;
}

bool IsEnglishConsonantClusterSuffix(std::wstring_view word) {
    if (word.length() < 3) return false;
    std::wstring_view suffix = word.substr(word.length() - 2);
    static const std::wstring_view english_suffixes[] = {
        L"st", L"ct", L"ld", L"nd", L"ft", L"mp", L"lt",
        L"sk", L"sp", L"pt", L"ll", L"ss", L"ff", L"zz",
        L"de", L"ce", L"ge", L"se", L"te", L"me", L"ne", L"ke", L"pe", L"re", L"ve", L"le"
    };
    for (const auto& s : english_suffixes) {
        if (suffix == s) return true;
    }
    return false;
}

inline constexpr std::wstring_view COMMON_ENGLISH_WORDS[] = {
        L"about", L"accept", L"access", L"action", L"active", L"add", L"admin", L"after", L"all", L"allow",
        L"also", L"am", L"an", L"and", L"api", L"app", L"apps", L"array", L"as", L"at", L"auto",
        L"back", L"bad", L"bag", L"bar", L"base", L"bat", L"be", L"best", L"beta", L"big",
        L"bit", L"blog", L"body", L"book", L"bool", L"bot", L"box", L"boy", L"bug", L"build", L"bus",
        L"but", L"buy", L"by", L"byte", L"call", L"can", L"cancel", L"car", L"card", L"cat",
        L"cell", L"chat", L"check", L"city", L"class", L"clean", L"clear", L"click", L"close", L"cmd",
        L"code", L"const", L"copy", L"core", L"cpu", L"css", L"custom", L"cut", L"data", L"date",
        L"db", L"debug", L"def", L"del", L"delete", L"demo", L"desk", L"dev", L"dir", L"disk",
        L"dl", L"dll", L"do", L"doc", L"docs", L"dog", L"done", L"dos", L"dot", L"download",
        L"draw", L"drive", L"drop", L"each", L"edit", L"else", L"em", L"email", L"end", L"env",
        L"err", L"error", L"etc", L"event", L"ex", L"exe", L"exec", L"exit", L"export", L"fact",
        L"fail", L"false", L"fan", L"fast", L"file", L"files", L"find", L"fix", L"flag", L"flow",
        L"font", L"foo", L"for", L"form", L"free", L"from", L"full", L"func", L"game", L"get", L"git",
        L"go", L"good", L"gpu", L"graph", L"group", L"had", L"has", L"have", L"he", L"head",
        L"help", L"her", L"his", L"home", L"host", L"hot", L"how", L"html", L"icon", L"id", L"if", L"image", L"img",
        L"import", L"in", L"index", L"info", L"init", L"input", L"int", L"into", L"ip", L"is",
        L"it", L"item", L"items", L"its", L"job", L"join", L"js", L"json", L"key", L"keys", L"kill",
        L"kind", L"lang", L"last", L"left", L"len", L"let", L"level", L"lib", L"like", L"line",
        L"link", L"list", L"load", L"lock", L"log", L"login", L"logs", L"long", L"look", L"loop", L"mac",
        L"main", L"make", L"map", L"maps", L"math", L"max", L"me", L"media", L"menu", L"min",
        L"mode", L"model", L"most", L"msg", L"my", L"name", L"net", L"new", L"next", L"no", L"node",
        L"none", L"not", L"now", L"null", L"num", L"of", L"off", L"ok", L"old", L"on", L"one",
        L"open", L"opt", L"option", L"or", L"order", L"org", L"os", L"out", L"output", L"pack",
        L"page", L"param", L"parse", L"pass", L"password", L"path", L"pdf", L"pen", L"ping", L"pipe", L"pkg",
        L"plan", L"play", L"plugin", L"png", L"point", L"port", L"post", L"print", L"pub", L"push",
        L"put", L"query", L"quit", L"ram", L"rank", L"raw", L"rd", L"read", L"real", L"ref",
        L"reg", L"remove", L"req", L"res", L"reset", L"result", L"root", L"row", L"run", L"save",
        L"scan", L"scope", L"search", L"see", L"select", L"set", L"she", L"shift", L"show", L"sit", L"site", L"size",
        L"skip", L"so", L"socket", L"sort", L"source", L"sql", L"src", L"st", L"stat", L"state",
        L"std", L"step", L"stop", L"str", L"string", L"struct", L"sub", L"success", L"sun", L"sync", L"sys",
        L"tab", L"table", L"tag", L"task", L"tax", L"team", L"temp", L"test", L"text", L"th", L"that",
        L"the", L"theme", L"there", L"these", L"this", L"time", L"title", L"to", L"tool", L"top", L"true", L"try",
        L"ts", L"two", L"txt", L"type", L"ui", L"unit", L"up", L"update", L"upload", L"url", L"us",
        L"usage", L"use", L"user", L"ux", L"val", L"value", L"var", L"version", L"view", L"views",
        L"vs", L"we", L"web", L"who", L"win", L"window", L"word", L"work", L"write", L"xml", L"zip"
};

static_assert(std::is_sorted(std::begin(COMMON_ENGLISH_WORDS), std::end(COMMON_ENGLISH_WORDS)));
static_assert(std::is_sorted(
    std::begin(data::STRONG_ENGLISH_PROTECTION_WORDS),
    std::end(data::STRONG_ENGLISH_PROTECTION_WORDS)));

constexpr bool EnglishProtectionTablesAreDisjoint() noexcept {
    for (const std::wstring_view strong_word :
         data::STRONG_ENGLISH_PROTECTION_WORDS) {
        for (const std::wstring_view common_word : COMMON_ENGLISH_WORDS) {
            if (strong_word == common_word) {
                return false;
            }
        }
    }
    return true;
}

static_assert(EnglishProtectionTablesAreDisjoint());

inline constexpr std::wstring_view CERTAIN_CODE_TERMS[] = {
    L"api", L"cmd", L"css", L"db", L"dll", L"exe", L"exec", L"gpu",
    L"html", L"img", L"js", L"json", L"pdf", L"pkg", L"png", L"res",
    L"sql", L"src", L"std", L"struct", L"ts", L"txt", L"ui", L"url", L"xml",
};

static_assert(std::is_sorted(std::begin(CERTAIN_CODE_TERMS), std::end(CERTAIN_CODE_TERMS)));

int CompareCaseInsensitive(std::wstring_view left, std::wstring_view right) noexcept {
    const size_t shared_length = (std::min)(left.length(), right.length());
    for (size_t i = 0; i < shared_length; ++i) {
        const wchar_t left_char = rules::ToLower(left[i]);
        const wchar_t right_char = rules::ToLower(right[i]);
        if (left_char < right_char) return -1;
        if (left_char > right_char) return 1;
    }
    if (left.length() < right.length()) return -1;
    if (left.length() > right.length()) return 1;
    return 0;
}

template <size_t N>
bool ContainsCaseInsensitive(
    const std::wstring_view (&sorted_values)[N],
    std::wstring_view value) noexcept {
    const auto it = std::lower_bound(
        std::begin(sorted_values), std::end(sorted_values), value,
        [](std::wstring_view candidate, std::wstring_view target) {
            return CompareCaseInsensitive(candidate, target) < 0;
        });
    return it != std::end(sorted_values) && CompareCaseInsensitive(*it, value) == 0;
}

EnglishLexiconTier LookupGeneratedEnglishLexicon(
    std::wstring_view word) noexcept {
    if (word.length() < data::kEnglishLexiconMinWordLength ||
        word.length() > data::kEnglishLexiconMaxWordLength) {
        return EnglishLexiconTier::None;
    }

    std::array<char, data::kEnglishLexiconMaxWordLength> normalized{};
    for (size_t index = 0; index < word.length(); ++index) {
        const wchar_t character = word[index];
        if (character >= L'a' && character <= L'z') {
            normalized[index] = static_cast<char>(character);
        } else if (character >= L'A' && character <= L'Z') {
            normalized[index] = static_cast<char>(character - L'A' + L'a');
        } else {
            return EnglishLexiconTier::None;
        }
    }

    const size_t first_letter =
        static_cast<size_t>(normalized[0] - 'a');
    const size_t length_offset =
        word.length() - data::kEnglishLexiconMinWordLength;
    const size_t bucket = length_offset * 26 + first_letter;
    const size_t begin_index = data::kEnglishLexiconBucketStarts[bucket];
    const size_t end_index = data::kEnglishLexiconBucketStarts[bucket + 1];
    const std::string_view target(normalized.data(), word.length());

    const auto begin = data::kEnglishLexiconOffsets.begin() + begin_index;
    const auto end = data::kEnglishLexiconOffsets.begin() + end_index;
    const auto found = std::lower_bound(
        begin, end, target,
        [length = word.length()](uint32_t offset, std::string_view value) {
            return std::string_view(
                       data::kEnglishLexiconBlob + offset, length) < value;
        });
    if (found == end ||
        std::string_view(
            data::kEnglishLexiconBlob + *found, word.length()) != target) {
        return EnglishLexiconTier::None;
    }

    const size_t index = static_cast<size_t>(
        std::distance(data::kEnglishLexiconOffsets.begin(), found));
    return static_cast<EnglishLexiconTier>(data::kEnglishLexiconTiers[index]);
}

bool IsDictionaryWordCaseInsensitive(std::wstring_view word) noexcept {
    const auto found = [](std::wstring_view target) {
        const auto it = std::lower_bound(
            DICTIONARY, DICTIONARY + DICTIONARY_SIZE, target,
            [](std::wstring_view candidate, std::wstring_view wanted) {
                return CompareCaseInsensitive(candidate, wanted) < 0;
            });
        return it != DICTIONARY + DICTIONARY_SIZE &&
               CompareCaseInsensitive(*it, target) == 0;
    };
    if (found(word)) {
        return true;
    }
    if (word.length() > kLongestDictionaryWordForStyleRetry) {
        return false;
    }
    // Either tone style, as in DictionaryIndexOf.
    const std::wstring new_style = rules::ToNewStyleTonePlacement(word);
    return new_style != word && found(new_style);
}

bool EqualsCaseInsensitive(std::wstring_view left, std::wstring_view right) noexcept {
    return CompareCaseInsensitive(left, right) == 0;
}

void SecureEraseText(std::wstring& text) noexcept {
    ZeroText(text);
}

bool IsVietnameseCoda(std::wstring_view coda) noexcept {
    static constexpr std::wstring_view CODAS[] = {
        L"c", L"ch", L"m", L"n", L"ng", L"nh", L"p", L"t",
    };
    return std::binary_search(std::begin(CODAS), std::end(CODAS), coda);
}

bool MatchesToneBeforeCoda(
    std::wstring_view raw_keys,
    std::wstring_view canonical_keys,
    InputMethod method) noexcept {
    if (raw_keys.length() != canonical_keys.length() || canonical_keys.length() < 3 ||
        !rules::IsToneKey(canonical_keys.back(), method)) {
        return false;
    }

    for (const size_t coda_length : {size_t{1}, size_t{2}}) {
        if (canonical_keys.length() <= coda_length + 1) continue;
        const size_t prefix_length = canonical_keys.length() - coda_length - 1;
        const std::wstring_view coda = canonical_keys.substr(prefix_length, coda_length);
        if (!IsVietnameseCoda(coda)) continue;

        bool matches = true;
        for (size_t i = 0; i < prefix_length; ++i) {
            matches = matches &&
                rules::ToLower(raw_keys[i]) == rules::ToLower(canonical_keys[i]);
        }
        matches = matches && rules::ToLower(raw_keys[prefix_length]) ==
                               rules::ToLower(canonical_keys.back());
        for (size_t i = 0; i < coda_length; ++i) {
            matches = matches &&
                rules::ToLower(raw_keys[prefix_length + 1 + i]) ==
                rules::ToLower(canonical_keys[prefix_length + i]);
        }
        if (matches) return true;
    }
    return false;
}

bool MatchesCanonicalVietnameseRaw(
    std::wstring_view raw_keys,
    std::wstring_view processed_word,
    InputMethod method) {
    std::wstring canonical_keys = rules::ReconstructRawKeys(processed_word, method);
    const bool matches = EqualsCaseInsensitive(raw_keys, canonical_keys) ||
        MatchesToneBeforeCoda(raw_keys, canonical_keys, method);
    SecureEraseText(canonical_keys);
    return matches;
}

// The Telex keys as taught - "teen" for tên, "dduwowcj" for được - and the
// single-w "uow" that horns both vowels of ươ at once.
//
// MatchesCanonicalVietnameseRaw above only knew the shape keys gathered after
// the word, so the commonest way of typing a word read as not a standard way
// at all, and an English word spelled the same won: tên came out "teen", bên
// "been", and ơn - cảm ơn - "own".
bool MatchesMarksInPlaceTelexRaw(
    std::wstring_view raw_keys,
    std::wstring_view processed_word,
    InputMethod method) {
    if (method != InputMethod::Telex && method != InputMethod::SimpleTelex) {
        return false;
    }
    std::wstring keys = rules::ReconstructTelexKeysMarksInPlace(processed_word);
    bool matches = EqualsCaseInsensitive(raw_keys, keys) ||
        MatchesToneBeforeCoda(raw_keys, keys, method);
    if (!matches) {
        std::wstring lower;
        lower.reserve(keys.length());
        for (const wchar_t ch : keys) {
            lower.push_back(rules::ToLower(ch));
        }
        const size_t horns = lower.find(L"uwow");
        if (horns != std::wstring::npos) {
            keys.erase(horns + 1, 1);
            matches = EqualsCaseInsensitive(raw_keys, keys) ||
                MatchesToneBeforeCoda(raw_keys, keys, method);
        }
        SecureEraseText(lower);
    }
    SecureEraseText(keys);
    return matches;
}

// Whether `key` is the Telex shape key of `vowel`: the vowel again for â, ê
// and ô, w for ă, ơ and ư.
bool IsTelexShapeKeyFor(wchar_t vowel, wchar_t key) noexcept {
    vowel = rules::ToLower(vowel);
    key = rules::ToLower(key);
    if (key == vowel && (vowel == L'a' || vowel == L'e' || vowel == L'o')) {
        return true;
    }
    return key == L'w' && (vowel == L'a' || vowel == L'o' || vowel == L'u');
}

// The marks in place, with the tone key anywhere after a vowel rather than at
// the end of the word: "vary" for vảy, "visa" for vía, "hero" for hẻo, "usa"
// for úa. People put the tone down as soon as its vowel is typed, and Telex
// reads it the same wherever it falls. Never between a vowel and its own
// shape key, though - "reset" is r, e, a tone, then the e that makes ê, and
// that is not how anybody types rết.
bool MatchesToneAfterVowelTelexRaw(
    std::wstring_view raw_keys,
    std::wstring_view processed_word,
    InputMethod method) {
    if (method != InputMethod::Telex && method != InputMethod::SimpleTelex) {
        return false;
    }
    std::wstring keys = rules::ReconstructTelexKeysMarksInPlace(processed_word);
    if (keys.empty() || !rules::IsToneKey(keys.back(), method)) {
        SecureEraseText(keys);
        return false;
    }
    const wchar_t tone = rules::ToLower(keys.back());
    keys.pop_back();
    // And the single w that horns both vowels of uo.
    std::wstring one_w(keys);
    for (size_t i = 0; i + 3 < one_w.length(); ++i) {
        if (rules::ToLower(one_w[i]) == L'u' && rules::ToLower(one_w[i + 1]) == L'w' &&
            rules::ToLower(one_w[i + 2]) == L'o' && rules::ToLower(one_w[i + 3]) == L'w') {
            one_w.erase(i + 1, 1);
            break;
        }
    }

    bool matches = false;
    bool vowel_before = false;
    for (size_t p = 0; p < raw_keys.length() && !matches; ++p) {
        const wchar_t key = rules::ToLower(raw_keys[p]);
        if (key == tone && vowel_before &&
            !(p + 1 < raw_keys.length() &&
              rules::IsVowel(rules::ToLower(raw_keys[p - 1])) &&
              IsTelexShapeKeyFor(raw_keys[p - 1], raw_keys[p + 1]))) {
            std::wstring rest(raw_keys);
            rest.erase(p, 1);
            matches = EqualsCaseInsensitive(rest, keys) ||
                (one_w != keys && EqualsCaseInsensitive(rest, one_w));
            SecureEraseText(rest);
        }
        vowel_before = vowel_before || rules::IsVowel(key);
    }
    SecureEraseText(keys);
    SecureEraseText(one_w);
    return matches;
}

// The marks gathered after the letters, tone first: "there" for thể, "these"
// for thế, "laura" for lẩu, "urw" for ử. The engine's own late spelling puts
// the shape keys first ("theer", "lauar"); the other order is as common.
bool MatchesLateToneFirstTelexRaw(
    std::wstring_view raw_keys,
    std::wstring_view processed_word,
    InputMethod method) {
    if (method != InputMethod::Telex && method != InputMethod::SimpleTelex) {
        return false;
    }
    std::wstring late = rules::ReconstructRawKeys(processed_word, method);
    // One key per letter of the word, then the shape keys, then the tone.
    const size_t letters = processed_word.length();
    bool matches = false;
    if (late.length() > letters + 1 && rules::IsToneKey(late.back(), method)) {
        std::wstring reordered = late.substr(0, letters);
        reordered.push_back(late.back());
        reordered.append(late, letters, late.length() - letters - 1);
        matches = EqualsCaseInsensitive(raw_keys, reordered);
        SecureEraseText(reordered);
    }
    SecureEraseText(late);
    return matches;
}

// Whether keys that an English list claims are a dictionary syllable typed a
// standard Telex way: the marks straight after their vowels with the tone at
// the end or anywhere after its vowel, the marks gathered after the letters
// in either order, or the tone before the final consonant. How common the
// syllable is does not enter into it; see ClassifyEnglishProtection.
bool IsStandardTelexSyllableSpelling(
    std::wstring_view raw_keys,
    std::wstring_view processed_word,
    InputMethod method) {
    if ((method != InputMethod::Telex && method != InputMethod::SimpleTelex) ||
        !IsDictionaryWordCaseInsensitive(processed_word)) {
        return false;
    }
    return MatchesCanonicalVietnameseRaw(raw_keys, processed_word, method) ||
        MatchesMarksInPlaceTelexRaw(raw_keys, processed_word, method) ||
        MatchesToneAfterVowelTelexRaw(raw_keys, processed_word, method) ||
        MatchesLateToneFirstTelexRaw(raw_keys, processed_word, method);
}

bool IsAsciiCodeToken(std::wstring_view token) {
    if (ContainsCaseInsensitive(CERTAIN_CODE_TERMS, token)) {
        return true;
    }

    const wchar_t first = token.empty() ? L'\0' : rules::ToLower(token.front());
    if (token.length() < 2 || first < L'a' || first > L'z') {
        return false;
    }

    const size_t digit_start = token.find_first_of(L"0123456789");
    if (digit_start == std::wstring_view::npos || digit_start == 0) {
        return false;
    }
    for (size_t i = digit_start; i < token.length(); ++i) {
        if (token[i] < L'0' || token[i] > L'9') {
            return false;
        }
    }

    static constexpr std::wstring_view CODE_PREFIXES[] = {
        L"arm", L"ipv", L"sha", L"utf", L"win", L"windows", L"x",
    };
    return ContainsCaseInsensitive(CODE_PREFIXES, token.substr(0, digit_start));
}

// The old check confirmed every phrase held exactly one space. Stored as two
// dictionary positions there is no space to get wrong; what the new shape can
// get wrong is an index whose runs do not tile the table, which would read
// another entry's pairs or run off the end.
constexpr bool BigramIndexTiles(
    const std::array<uint32_t, data::kBigramDictionarySize + 1>& starts,
    size_t flat_size) noexcept {
    if (starts.front() != 0 || starts.back() != flat_size ||
        flat_size != data::kBigramCount) {
        return false;
    }
    for (size_t index = 1; index < starts.size(); ++index) {
        if (starts[index] < starts[index - 1]) {
            return false;
        }
    }
    return true;
}

static_assert(BigramIndexTiles(data::kBigramFirstStarts,
                               data::kBigramSeconds.size()));
static_assert(BigramIndexTiles(data::kBigramSecondStarts,
                               data::kBigramFirsts.size()));
static_assert(data::kBigramDictionarySize == DICTIONARY_SIZE,
              "the bigram table indexes DICTIONARY, so it must be regenerated "
              "whenever the dictionary changes");

// True when value has the shape this key describes, without building the
// key for it. BuildSegmentationShapeKey allocates, and one commit reaches too
// many dictionary syllables for a string each to be worth it; the table of
// 30,716 of them this replaces was built once per process and held for the
// life of it.
bool SegmentationShapeKeyMatches(std::wstring_view shape_key,
                                 std::wstring_view value) {
    if (shape_key.empty()) {
        return false;
    }
    size_t index = 0;
    for (const wchar_t character : value) {
        if (character == L' ') {
            continue;
        }
        wchar_t mapped;
        rules::VowelData vowel{};
        if (rules::GetVowelData(character, vowel)) {
            mapped = vowel.raw;
        } else {
            const wchar_t lower = rules::ToLower(character);
            if (lower == L'\u0111') {
                mapped = L'd';
            } else if (lower >= L'a' && lower <= L'z') {
                mapped = lower;
            } else {
                // BuildSegmentationShapeKey gives up on this character and
                // returns an empty key, which matches nothing.
                return false;
            }
        }
        if (index >= shape_key.length() || shape_key[index] != mapped) {
            return false;
        }
        ++index;
    }
    return index == shape_key.length();
}

std::wstring BuildSegmentationShapeKey(std::wstring_view value) {
    std::wstring key;
    key.reserve(value.length());
    for (const wchar_t character : value) {
        if (character == L' ') {
            continue;
        }
        rules::VowelData vowel{};
        if (rules::GetVowelData(character, vowel)) {
            key.push_back(vowel.raw);
            continue;
        }
        const wchar_t lower = rules::ToLower(character);
        if (lower == L'\u0111') {
            key.push_back(L'd');
        } else if (lower >= L'a' && lower <= L'z') {
            key.push_back(lower);
        } else {
            SecureEraseText(key);
            return {};
        }
    }
    return key;
}

bool TryGetSingleTone(std::wstring_view value, ToneMark& tone) noexcept {
    tone = ToneMark::None;
    for (const wchar_t character : value) {
        rules::VowelData vowel{};
        if (!rules::GetVowelData(character, vowel) ||
            vowel.tone == ToneMark::None) {
            continue;
        }
        if (tone != ToneMark::None && tone != vowel.tone) {
            return false;
        }
        tone = vowel.tone;
    }
    return true;
}

wchar_t ToneKeyForSegmentation(ToneMark tone, InputMethod method) noexcept {
    if (method == InputMethod::VNI) {
        switch (tone) {
            case ToneMark::Sacute: return L'1';
            case ToneMark::Grave: return L'2';
            case ToneMark::Hook: return L'3';
            case ToneMark::Tilde: return L'4';
            case ToneMark::Dot: return L'5';
            default: return L'\0';
        }
    }
    switch (tone) {
        case ToneMark::Sacute: return L's';
        case ToneMark::Grave: return L'f';
        case ToneMark::Hook: return L'r';
        case ToneMark::Tilde: return L'x';
        case ToneMark::Dot: return L'j';
        default: return L'\0';
    }
}

std::optional<ToneMark> ToneFromSegmentationKey(
    wchar_t key,
    InputMethod method) noexcept {
    const wchar_t lower_key = rules::ToLower(key);
    for (const ToneMark tone : {
             ToneMark::Sacute, ToneMark::Grave, ToneMark::Hook,
             ToneMark::Tilde, ToneMark::Dot}) {
        if (ToneKeyForSegmentation(tone, method) == lower_key) {
            return tone;
        }
    }
    return std::nullopt;
}

bool IsBoundedSegmentationRawToken(std::wstring_view raw_token) noexcept {
    if (raw_token.empty() ||
        raw_token.length() > kMaxAutoWordSegmentationRawLength) {
        return false;
    }
    for (const wchar_t character : raw_token) {
        const wchar_t lower = rules::ToLower(character);
        if (!((lower >= L'a' && lower <= L'z') ||
              (lower >= L'0' && lower <= L'9'))) {
            return false;
        }
    }
    return true;
}

inline constexpr size_t kMaxTransposedKeysRawLength = 16;

// Telex gives a doubled key a meaning: aa/ee/oo are circumflexes, dd is d-stroke,
// ww is a literal w, and a doubled tone key escapes it. VNI gives one to a
// doubled digit. Every other doubled key spells nothing in Vietnamese.
bool IsMeaningfulWhenDoubled(wchar_t key, InputMethod method) noexcept {
    if (method == InputMethod::VNI) {
        return key >= L'0' && key <= L'9';
    }
    return key == L'a' || key == L'e' || key == L'o' || key == L'd' ||
           key == L'w' || key == L's' || key == L'f' || key == L'r' ||
           key == L'x' || key == L'j' || key == L'z';
}

bool HasBouncedKey(std::wstring_view raw_lower, InputMethod method) noexcept {
    for (size_t i = 0; i + 1 < raw_lower.length(); ++i) {
        if (raw_lower[i] == raw_lower[i + 1] &&
            !IsMeaningfulWhenDoubled(raw_lower[i], method)) {
            return true;
        }
    }
    return false;
}

// The word as typed still reads as a Vietnamese syllable in progress, so
// nothing is wrong with it yet. Both rules below rewrite the whole composition,
// and without this they do it while the user is still typing: measured over the
// dictionary, the transposition rule rewrote 2883 in-progress words without the
// check and 14 with it.
bool ReadsAsVietnameseInProgress(const std::wstring& lower_word) {
    return rules::IsValidVietnamese(lower_word, /*in_progress=*/true);
}

// Replays one raw variant with correction off and returns its lowercase
// surface, but only when that surface is a dictionary word.
std::optional<std::wstring> DictionarySurfaceForRaw(
    Engine& replay,
    std::wstring_view candidate_raw) {
    replay.SecureClear();
    for (const wchar_t key : candidate_raw) {
        replay.ProcessKey(key);
    }
    std::wstring surface = replay.GetDisplayString();
    std::wstring lower;
    lower.reserve(surface.length());
    for (const wchar_t character : surface) {
        lower.push_back(rules::ToLower(character));
    }
    SecureEraseText(surface);
    if (lower.empty() || !IsInDictionary(lower)) {
        SecureEraseText(lower);
        return std::nullopt;
    }
    return lower;
}

// Drops a bounced key. This is the one new rule cheap and safe enough for
// Normal: it does not choose between spellings, it removes a keystroke that
// could not have been meant, and it only runs when the raw actually holds such
// a double - measured at 0.0% of keystrokes while typing normally, with no
// in-progress rewrites at all.
//
// `trailing_double_counts` false: the word is still being typed, and a double
// that ends on the key just struck is not read as a bounce yet. On its own
// it is as likely the middle of an English word, and dropping it hid the key
// as it was typed: "comm" on its way to comment showed com, the second m
// looked swallowed, and a third m made it commment. Likewise conn, summ, hamm,
// dinn, runn. Once another key follows - "nhha" - or the word is committed -
// "emm" - the double is dropped as before.
std::optional<CorrectionResult> TryBouncedKeyCorrection(
    std::wstring_view word,
    const std::wstring& lower_word,
    std::wstring_view raw_lower,
    CorrectionLevel level,
    InputMethod method,
    bool trailing_double_counts = true) {
    // Doubles are looked for in the keys up to this one.
    const size_t pairs_end = trailing_double_counts || raw_lower.empty()
        ? raw_lower.length()
        : raw_lower.length() - 1;
    // Bounded like the other rules that replay the keys: each double found
    // replays the whole token once more.
    if (level < CorrectionLevel::Normal ||
        raw_lower.length() < kMinCorrectableTokenKeys ||
        raw_lower.length() > kMaxAdjacentKeySweepKeys ||
        !HasBouncedKey(raw_lower.substr(0, pairs_end), method) ||
        ReadsAsVietnameseInProgress(lower_word)) {
        return std::nullopt;
    }

    Engine replay(method);
    replay.SetCorrectionLevel(CorrectionLevel::Off);
    replay.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    replay.SetSmartContextProtection(false);

    std::optional<std::wstring> unique_candidate;
    bool ambiguous = false;
    for (size_t i = 0; i + 1 < pairs_end && !ambiguous; ++i) {
        if (raw_lower[i] != raw_lower[i + 1] ||
            IsMeaningfulWhenDoubled(raw_lower[i], method)) {
            continue;
        }
        std::wstring candidate_raw(raw_lower);
        candidate_raw.erase(i, 1);
        auto candidate = DictionarySurfaceForRaw(replay, candidate_raw);
        SecureEraseText(candidate_raw);
        if (!candidate) {
            continue;
        }
        if (unique_candidate && *unique_candidate != *candidate) {
            ambiguous = true;
            break;
        }
        unique_candidate = std::move(candidate);
    }
    replay.SecureClear();
    if (ambiguous || !unique_candidate) {
        return std::nullopt;
    }

    CorrectionResult result;
    result.word = PreserveCasing(word, *unique_candidate);
    result.kind = CorrectionKind::KeyBounce;
    result.score = 900;
    result.changed = true;
    result.high_confidence = true;
    return result;
}

// Two keys that arrived in the wrong order, at any position. The Advanced rules
// already repair a swap of the first two or the last two letters of the
// DISPLAY word, and Engine::ShouldRepairRolledOnset repairs a rolled onset when
// the keystrokes were close enough in time; this covers the rest of the word,
// on the raw keys, with the same uniqueness gate. Experimental: it explores
// n-1 candidates, so it guesses more than anything at Normal.
std::optional<CorrectionResult> TryTransposedKeysCorrection(
    std::wstring_view word,
    const std::wstring& lower_word,
    std::wstring_view raw_lower,
    CorrectionLevel level,
    InputMethod method) {
    if (level < CorrectionLevel::Experimental ||
        raw_lower.length() < kMinCorrectableTokenKeys ||
        raw_lower.length() > kMaxTransposedKeysRawLength ||
        ReadsAsVietnameseInProgress(lower_word)) {
        return std::nullopt;
    }

    Engine replay(method);
    replay.SetCorrectionLevel(CorrectionLevel::Off);
    replay.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    replay.SetSmartContextProtection(false);

    std::optional<std::wstring> unique_candidate;
    bool ambiguous = false;
    for (size_t i = 0; i + 1 < raw_lower.length() && !ambiguous; ++i) {
        if (raw_lower[i] == raw_lower[i + 1]) {
            continue;
        }
        std::wstring candidate_raw(raw_lower);
        std::swap(candidate_raw[i], candidate_raw[i + 1]);
        auto candidate = DictionarySurfaceForRaw(replay, candidate_raw);
        SecureEraseText(candidate_raw);
        if (!candidate) {
            continue;
        }
        if (unique_candidate && *unique_candidate != *candidate) {
            ambiguous = true;
            break;
        }
        unique_candidate = std::move(candidate);
    }
    replay.SecureClear();
    if (ambiguous || !unique_candidate) {
        return std::nullopt;
    }

    CorrectionResult result;
    result.word = PreserveCasing(word, *unique_candidate);
    result.kind = CorrectionKind::TransposedKeys;
    result.score = 850;
    // Same standing as the edit-distance rule: it reaches a word the keystrokes
    // do not spell.
    result.changed = true;
    result.high_confidence = false;
    return result;
}

// One engine, reset between boundaries. Building a fresh Engine for each of
// the three replays at each split meant 57 constructions for a 20-character
// token; SecureClear() leaves the method and the disabled correction/protection
// settings in place, so reuse is equivalent.
std::wstring ReplaySegmentationEvidence(
    Engine& replay,
    std::wstring_view raw_token) {
    replay.SecureClear();
    for (const wchar_t key : raw_token) {
        replay.ProcessKey(key);
    }
    return replay.GetDisplayString();
}

std::wstring ToLowerCopy(std::wstring_view value) {
    std::wstring lower;
    lower.reserve(value.length());
    for (const wchar_t character : value) {
        lower.push_back(rules::ToLower(character));
    }
    return lower;
}

// The pairs whose second syllable is the one at this dictionary position.
// A subscript and a span: nothing is built, nothing is allocated, and the
// arrays are in .rdata before the DLL finishes mapping. The hand-built
// unordered_map this replaces cost 1.8ms and 30,716 heap strings in every
// process the IME was loaded into.
// Bit 0 when the first syllable of this pair is written with a capital, bit 1
// for the second. Twenty-one pairs out of thirty thousand, so a short sorted
// list rather than a byte per pair.
uint8_t BigramCapitalisation(int first_index, int second_index) noexcept {
    if (first_index < 0 || second_index < 0) {
        return 0;
    }
    const uint32_t key = (static_cast<uint32_t>(first_index) << 16) |
                         static_cast<uint32_t>(second_index);
    const auto begin = data::kBigramCapitalisedPairs.begin();
    const auto end = data::kBigramCapitalisedPairs.end();
    const auto found = std::lower_bound(begin, end, key);
    if (found == end || *found != key) {
        return 0;
    }
    return data::kBigramCapitalisedMasks[found - begin];
}

// Whether the pair at this slot of the reverse index is common enough to be
// allowed to split a token. Segmentation invents a cut with every pair it may
// use, so it reads only the commonest; disambiguation is asked after the
// corrector is already stuck and reads the whole table.
bool SegmentationAllowsBigramSlot(size_t slot) noexcept {
    if (slot >= data::kBigramCount) {
        return false;
    }
    return (data::kBigramSegmentationBits[slot / 64] >> (slot % 64)) & 1ull;
}

std::span<const uint16_t> BigramFirstsWithSecond(int second_index) noexcept {
    if (second_index < 0 ||
        static_cast<size_t>(second_index) >= data::kBigramDictionarySize) {
        return {};
    }
    const size_t from = data::kBigramSecondStarts[second_index];
    const size_t to = data::kBigramSecondStarts[second_index + 1];
    return {data::kBigramFirsts.data() + from, to - from};
}

} // namespace

void WarmUpEditDistanceIndex() noexcept {
    // The flattened dictionary is a function-local static of about 220 KB, so
    // the first Experimental correction used to pay for building it - a visible
    // hitch on the first keystroke after switching to that level. Engine calls
    // this when the level is raised instead. Failure here is not fatal: the
    // table is simply built lazily on first use, as before.
    try {
        (void)FlatDamerauDictionary();
    } catch (...) {
    }
}

std::span<const uint16_t> VietnameseBigramFirstsWithSecond(
    std::wstring_view second) {
    std::wstring key = ToLowerCopy(second);
    const int index = DictionaryIndexOf(key);
    SecureEraseText(key);
    return BigramFirstsWithSecond(index);
}

std::span<const std::wstring_view> CommonEnglishWords() noexcept {
    return COMMON_ENGLISH_WORDS;
}

std::span<const std::wstring_view> StrongEnglishProtectionWords() noexcept {
    return data::STRONG_ENGLISH_PROTECTION_WORDS;
}

bool CommonEnglishWordsAreSorted() noexcept {
    return std::is_sorted(
               std::begin(COMMON_ENGLISH_WORDS),
               std::end(COMMON_ENGLISH_WORDS)) &&
        std::is_sorted(
               std::begin(data::STRONG_ENGLISH_PROTECTION_WORDS),
               std::end(data::STRONG_ENGLISH_PROTECTION_WORDS));
}

bool IsCommonEnglishWord(std::wstring_view word) {
    return ContainsCaseInsensitive(COMMON_ENGLISH_WORDS, word) ||
        ContainsCaseInsensitive(
            data::STRONG_ENGLISH_PROTECTION_WORDS, word);
}

bool IsStrongEnglishProtectionWord(std::wstring_view word) {
    return ContainsCaseInsensitive(
        data::STRONG_ENGLISH_PROTECTION_WORDS, word);
}

// Spellings that are already what the typist meant, even though they sit one
// modifier key away from a Vietnamese word. "nguyen" is the romanised surname:
// the Missing Modifier rule finds "nguyên" in the dictionary and rewrites a
// word that was never wrong. These are not English, so they do not belong in
// the English lists, and they are not misspellings, so no rule should repair
// them.
//
// Sorted: ContainsCaseInsensitive binary-searches this.
inline constexpr std::wstring_view UNCORRECTED_SPELLINGS[] = {
    L"nguyen",
};

// Matched on the raw keys rather than the display string. Someone who wants
// "nguyên" presses the modifier - "nguyeen" in Telex, "nguye6n" in VNI - and so
// never produces this key sequence; nothing they meant is blocked.
bool IsUncorrectedSpelling(std::wstring_view raw_keys) {
    return ContainsCaseInsensitive(UNCORRECTED_SPELLINGS, raw_keys);
}

EnglishLexiconTier LookupBilingualEnglishWord(
    std::wstring_view word) noexcept {
    return LookupGeneratedEnglishLexicon(word);
}

size_t BilingualEnglishWordCount() noexcept {
    return data::kEnglishLexiconWordCount;
}

size_t BilingualEnglishCommonWordCount() noexcept {
    return data::kEnglishLexiconCommonCount;
}

size_t BilingualEnglishExtendedWordCount() noexcept {
    return data::kEnglishLexiconExtendedCount;
}

bool HasProtectedEnglishBigramSplit(std::wstring_view raw_token) {
    for (size_t split = 1; split < raw_token.length(); ++split) {
        if (IsCommonEnglishWord(raw_token.substr(0, split)) &&
            IsCommonEnglishWord(raw_token.substr(split))) {
            return true;
        }
    }
    return false;
}

EnglishProtectionDecision ClassifyEnglishProtection(
    std::wstring_view raw_keys,
    std::wstring_view processed_word,
    InputMethod method,
    EnglishProtectionLevel level) {
    if (level == EnglishProtectionLevel::Off || raw_keys.empty()) {
        return EnglishProtectionDecision::None;
    }

    const bool strong_english = IsStrongEnglishProtectionWord(raw_keys);
    const EnglishLexiconTier lexicon_tier =
        LookupGeneratedEnglishLexicon(raw_keys);
    const bool common_english = strong_english ||
        ContainsCaseInsensitive(COMMON_ENGLISH_WORDS, raw_keys) ||
        lexicon_tier == EnglishLexiconTier::Common;
    const bool extended_english = common_english ||
        lexicon_tier == EnglishLexiconTier::Extended;
    const bool code_token = IsAsciiCodeToken(raw_keys);
    // Every word this would protect gives way, in Telex, to a dictionary
    // syllable its keys spell the standard way - at every level, whichever
    // list the English word is on, and however rare the syllable. The rule is
    // the user's: in Telex Vietnamese comes first, and the English word is
    // one more key - the mark doubled, "orr", "hangss", "rooom" - or Esc,
    // which hands back the keys as typed.
    //
    // It used to depend on the syllable's frequency, and that left words
    // nobody could type in the standard way: háng from hangs, sên from seen,
    // rôm from room, ò from of, tã from tax. Worse, a tone key added to a
    // word already committed goes through reconversion rather than here and
    // always read the word as Vietnamese, so the same keys gave háng or hangs
    // depending on whether the word had been committed before its s. VNI
    // never meets this; its marks are digits, and no English word has one.
    const auto protect = [&]() {
        return IsStandardTelexSyllableSpelling(raw_keys, processed_word, method)
            ? EnglishProtectionDecision::AmbiguousVietnamese
            : EnglishProtectionDecision::PreserveRaw;
    };
    if (strong_english) {
        return protect();
    }
    if (level == EnglishProtectionLevel::EnglishFirst) {
        if (!extended_english && !code_token) {
            return EnglishProtectionDecision::None;
        }
        return protect();
    }

    if (method == InputMethod::VNI) {
        return (common_english || code_token)
            ? EnglishProtectionDecision::PreserveRaw
            : EnglishProtectionDecision::None;
    }

    if (code_token) {
        return protect();
    }

    if (!common_english) {
        return EnglishProtectionDecision::None;
    }
    return protect();
}

std::optional<WordSegmentationCandidate> BuildAutoWordSegmentationCandidate(
    std::wstring_view raw_token,
    std::wstring_view display_token,
    InputMethod method,
    CorrectionLevel level) {
    if (level != CorrectionLevel::Experimental ||
        !IsBoundedSegmentationRawToken(raw_token) || display_token.empty() ||
        display_token.length() > kMaxAutoWordSegmentationRawLength ||
        display_token.find(L' ') != std::wstring_view::npos ||
        HasProtectedEnglishBigramSplit(raw_token)) {
        return std::nullopt;
    }

    // Nor is an English word two Vietnamese ones.
    //
    // HasProtectedEnglishBigramSplit above and the narrow check at the commit
    // layer both consult a short hand-written list, and the bilingual lexicon
    // that everything else in the speller asks - 12,435 words then - was
    // never among them. "cover" is in it, is not in the short list, and was
    // the one English word the splitter still cut in half, into "có vẻ".
    //
    // Asking the lexicon costs nothing measurable: of the 6,259 pairs the
    // table can split on Telex and 6,271 on VNI, not one has keys the lexicon
    // knows as English. Unconditional, like the check above it, rather than
    // gated on the English protection level - that setting reaches the
    // corrector, and segmentation has never read it.
    if (LookupGeneratedEnglishLexicon(raw_token) != EnglishLexiconTier::None) {
        return std::nullopt;
    }

    // A word is not two words.
    //
    // This never asked whether the thing in front of it was already a word. It
    // asked where a boundary could go, and plenty of syllables have one: "học"
    // is also "họ" and "có", "nấm" is also "nam" and "á", "cãi" is also "ca"
    // and "sĩ". So a syllable typed correctly could come back cut in two, and
    // eight of the dictionary's own did.
    //
    // Refusing costs the pairs whose halves run together spell a third word.
    // There are eleven in the table and the splitter reaches ten of them, out
    // of 6,269 it splits - and in every one of the ten the single word is the
    // commoner reading, because typing "hocj" is how you write "học". VNI
    // loses none at all, its tone digits leaving no room for the collision.
    //
    // This closes the whole class rather than the eight instances, which is
    // why it belongs here and not in the scoring below.
    std::wstring lower_display;
    lower_display.reserve(display_token.length());
    for (const wchar_t character : display_token) {
        lower_display.push_back(rules::ToLower(character));
    }
    const bool already_a_word = IsInDictionary(lower_display);
    SecureEraseText(lower_display);
    if (already_a_word) {
        return std::nullopt;
    }

    constexpr int kMinimumScore = 1500;
    constexpr int kMinimumRunnerUpMargin = 150;
    constexpr int kBigramPriorScore = 1000;

    // Only pairs some boundary actually reached can score, and a token of at
    // most 24 keys reaches a few hundred of them. What this replaces was one
    // int per table entry, cleared and then read end to end on every commit:
    // 8 KB of stack at 2,038 pairs, 123 KB at 30,731, and a memset plus a full
    // scan each time whether anything matched or not. Collecting what was
    // touched makes both costs follow the matches instead of the table.
    struct ScoredPair {
        uint16_t first;
        uint16_t second;
        int score;
    };
    std::vector<ScoredPair> touched;
    touched.reserve(64);

    const auto trailing_tone =
        ToneFromSegmentationKey(raw_token.back(), method);

    Engine replay(method);
    replay.SetCorrectionLevel(CorrectionLevel::Off);
    replay.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    replay.SetSmartContextProtection(false);

    // Try every boundary. Direct evidence handles independently marked words;
    // shared-tone evidence also replays the trailing key on the first word,
    // so VNI tut+1/tat1 and Telex tut+s/tats are evaluated like normal input.
    // Only a phrase whose second token matches can score at all, so the index
    // gives exactly the phrases the old full sweep would have scored.
    for (size_t split = 1; split < raw_token.length(); ++split) {
        std::wstring first_surface = ReplaySegmentationEvidence(
            replay, raw_token.substr(0, split));
        std::wstring second_surface = ReplaySegmentationEvidence(
            replay, raw_token.substr(split));
        std::wstring shared_tone_first_surface;
        if (trailing_tone) {
            std::wstring first_raw_with_shared_tone;
            first_raw_with_shared_tone.reserve(split + 1);
            first_raw_with_shared_tone.append(raw_token.substr(0, split));
            first_raw_with_shared_tone.push_back(raw_token.back());
            shared_tone_first_surface = ReplaySegmentationEvidence(
                replay, first_raw_with_shared_tone);
            SecureEraseText(first_raw_with_shared_tone);
        }

        ToneMark first_tone = ToneMark::None;
        const bool can_infer_first_tone =
            TryGetSingleTone(first_surface, first_tone) &&
            first_tone == ToneMark::None;
        std::wstring first_shape_key;
        if (can_infer_first_tone) {
            first_shape_key = BuildSegmentationShapeKey(first_surface);
        }

        std::wstring lower_second = ToLowerCopy(second_surface);
        const int second_index = DictionaryIndexOf(lower_second);
        SecureEraseText(lower_second);

        // Walked by slot rather than by value, because the slot is what says
        // whether this pair is common enough to be allowed to split a token.
        const size_t from = second_index >= 0
            ? data::kBigramSecondStarts[second_index] : 0;
        const size_t to = second_index >= 0
            ? data::kBigramSecondStarts[second_index + 1] : 0;
        for (size_t slot = from; slot < to; ++slot) {
            if (!SegmentationAllowsBigramSlot(slot)) {
                continue;
            }
            const uint16_t first_index = data::kBigramFirsts[slot];
            // The pair is two dictionary positions, so its halves need no
            // parsing: the space this used to search for was only ever there
            // because the pair was stored as one string.
            const std::wstring_view candidate_first = DICTIONARY[first_index];
            int score = -1;
            if (EqualsCaseInsensitive(first_surface, candidate_first)) {
                score = kBigramPriorScore + 700;
            }
            if (trailing_tone &&
                EqualsCaseInsensitive(
                    shared_tone_first_surface, candidate_first)) {
                score = (std::max)(score, kBigramPriorScore + 650);
            }
            if (can_infer_first_tone &&
                SegmentationShapeKeyMatches(first_shape_key, candidate_first)) {
                score = (std::max)(score, kBigramPriorScore + 500);
            }
            if (score < 0) {
                continue;
            }
            const uint16_t second = static_cast<uint16_t>(second_index);
            auto existing = std::find_if(
                touched.begin(), touched.end(),
                [first_index, second](const ScoredPair& entry) {
                    return entry.first == first_index && entry.second == second;
                });
            if (existing == touched.end()) {
                touched.push_back({first_index, second, score});
            } else {
                existing->score = (std::max)(existing->score, score);
            }
        }

        SecureEraseText(first_surface);
        SecureEraseText(second_surface);
        SecureEraseText(shared_tone_first_surface);
        SecureEraseText(first_shape_key);
    }
    replay.SecureClear();

    int best_score = -1;
    int runner_up_score = -1;
    const ScoredPair* best = nullptr;
    for (const ScoredPair& entry : touched) {
        if (entry.score > best_score) {
            runner_up_score = best_score;
            best_score = entry.score;
            best = &entry;
        } else if (entry.score > runner_up_score) {
            runner_up_score = entry.score;
        }
    }

    if (best == nullptr || best_score < kMinimumScore ||
        (runner_up_score >= 0 &&
         best_score - runner_up_score < kMinimumRunnerUpMargin)) {
        return std::nullopt;
    }

    // DICTIONARY is lowercase, so a pair that is a place or a country has to
    // have its capitals put back: "vietnam" has always come out "Việt Nam",
    // and PreserveCasing below cannot supply what the typed token never had.
    const uint8_t capitals = BigramCapitalisation(best->first, best->second);
    std::wstring phrase(DICTIONARY[best->first]);
    if (capitals & 1u) {
        phrase[0] = rules::ToUpper(phrase[0]);
    }
    phrase.push_back(L' ');
    const size_t second_start = phrase.length();
    phrase.append(DICTIONARY[best->second]);
    if (capitals & 2u) {
        phrase[second_start] = rules::ToUpper(phrase[second_start]);
    }

    WordSegmentationCandidate result;
    result.text = PreserveCasing(display_token, phrase);
    SecureEraseText(phrase);
    result.score = best_score;
    result.runner_up_score = (std::max)(0, runner_up_score);
    result.high_confidence = true;
    return result;
}

std::wstring_view DictionarySyllable(int index) noexcept {
    if (index < 0 || static_cast<size_t>(index) >= DICTIONARY_SIZE) {
        return {};
    }
    return DICTIONARY[index];
}

bool HasVietnameseBigram(int first_index, int second_index) noexcept {
    if (first_index < 0 || second_index < 0 ||
        static_cast<size_t>(first_index) >= data::kBigramDictionarySize ||
        second_index > 0xFFFF) {
        return false;
    }
    const size_t from = data::kBigramFirstStarts[first_index];
    const size_t to = data::kBigramFirstStarts[first_index + 1];
    return std::binary_search(data::kBigramSeconds.data() + from,
                              data::kBigramSeconds.data() + to,
                              static_cast<uint16_t>(second_index));
}

namespace {

// A letter as typing builds it: the plain letter, the letter with its shape
// (â, ơ, đ), and its tone.
struct TypedLetter {
    wchar_t plain;
    wchar_t shaped;
    ToneMark tone;
};

TypedLetter ReadTypedLetter(wchar_t ch) {
    rules::VowelData vowel{};
    if (rules::GetVowelData(ch, vowel)) {
        return {rules::ToLower(vowel.base), rules::ToLower(vowel.raw), vowel.tone};
    }
    const wchar_t lower = rules::ToLower(ch);
    return {lower == L'đ' ? L'd' : lower, lower, ToneMark::None};
}

// Whether more keys can turn `typed` into `syllable`. Letters only arrive at
// the end, a shape only goes on a letter still plain, and the tone, once
// typed, is the syllable's. Where in the syllable the tone sits is not
// compared: it moves as letters arrive.
bool CanGrowInto(std::wstring_view typed, std::wstring_view syllable) {
    if (typed.length() > syllable.length()) {
        return false;
    }
    ToneMark typed_tone = ToneMark::None;
    ToneMark syllable_tone = ToneMark::None;
    for (size_t i = 0; i < syllable.length(); ++i) {
        const TypedLetter want = ReadTypedLetter(syllable[i]);
        if (want.tone != ToneMark::None) {
            syllable_tone = want.tone;
        }
        if (i >= typed.length()) {
            continue;
        }
        const TypedLetter have = ReadTypedLetter(typed[i]);
        if (have.tone != ToneMark::None) {
            typed_tone = have.tone;
        }
        const bool still_plain = have.shaped == have.plain;
        if (have.shaped != want.shaped &&
            !(still_plain && have.plain == want.plain)) {
            return false;
        }
    }
    return typed_tone == ToneMark::None || typed_tone == syllable_tone;
}

}  // namespace

bool HasVietnameseBigramGrowingInto(std::wstring_view first,
                                    std::wstring_view second) {
    if (first.empty() || second.empty()) {
        return false;
    }
    std::wstring key = ToLowerCopy(first);
    const int first_index = DictionaryIndexOf(key);
    SecureEraseText(key);
    if (first_index < 0 ||
        static_cast<size_t>(first_index) >= data::kBigramDictionarySize) {
        return false;
    }
    const size_t from = data::kBigramFirstStarts[first_index];
    const size_t to = data::kBigramFirstStarts[first_index + 1];
    for (size_t slot = from; slot < to; ++slot) {
        if (CanGrowInto(second, DictionarySyllable(data::kBigramSeconds[slot]))) {
            return true;
        }
    }
    return false;
}

bool HasCuratedVietnameseBigram(std::wstring_view phrase) noexcept {
    const size_t separator = phrase.find(L' ');
    if (separator == std::wstring_view::npos || separator == 0 ||
        separator + 1 >= phrase.length() ||
        phrase.find(L' ', separator + 1) != std::wstring_view::npos) {
        return false;
    }
    // The table is lowercase throughout, so a phrase that is not already
    // lowercase cannot be in it. Comparing that way would need a copy on
    // every call, and no caller asks about a capitalised phrase.
    return HasVietnameseBigram(
        DictionaryIndexOf(phrase.substr(0, separator)),
        DictionaryIndexOf(phrase.substr(separator + 1)));
}

size_t CuratedVietnameseBigramCount() noexcept {
    return data::kBigramCount;
}

bool HasCuratedWordSegmentationPhrase(std::wstring_view phrase) noexcept {
    return HasCuratedVietnameseBigram(phrase);
}

size_t CuratedWordSegmentationBigramCount() noexcept {
    return CuratedVietnameseBigramCount();
}

std::wstring CorrectWord(std::wstring_view word, std::wstring_view raw_keys) {
    return CorrectWordEx(word, raw_keys, CorrectionLevel::Normal, InputMethod::Telex).word;
}

CorrectionResult CorrectWordEx(
    std::wstring_view word,
    std::wstring_view raw_keys,
    CorrectionLevel level,
    InputMethod method,
    EnglishProtectionLevel english_protection_level,
    bool at_commit,
    std::wstring_view previous_word) {
    CorrectionResult result;
    result.word = std::wstring(word);
    result.kind = CorrectionKind::None;
    result.score = 0;
    result.changed = false;
    result.high_confidence = false;

    if (word.empty()) {
        return result;
    }

    if (std::iswdigit(word[0])) {
        return result;
    }

    if (level == CorrectionLevel::Off) {
        return result;
    }

    // Every rule below repairs a syllable: it moves a tone within one, replaces
    // a key of one, reorders two of its keys. None of them has anything to say
    // about a token longer than a syllable can be, and several walk the word
    // against its own vowels, which is quadratic before the dictionary lookups
    // inside are counted. The display is rebuilt on every keystroke, so that
    // cost is paid again at every length.
    //
    // Telex is where it showed, because its tone and shape modifiers are
    // ordinary letters: a long run of letters keeps looking like a syllable
    // carrying a tone, while the same run on VNI has no digits in it and leaves
    // at the first gate. Measured on one 128-key token, correction at Normal:
    // 44ms on Telex against 0.8ms on VNI.
    //
    // The longest Vietnamese syllable is about nine raw keys, and free typing
    // running names together reaches eleven ("nguyenvanan"). Sixteen is the
    // bound the adjacent-key sweep, the transposition rule and the
    // modifier-before-vowel rule already use.
    //
    // Either one past it is enough. Asked of both, a mark key held down or
    // pressed over and over - a hundred keys for a word of one letter - went
    // on to the rules below, which replay every key of it.
    if (raw_keys.length() > kMaxAdjacentKeySweepKeys ||
        word.length() > kMaxAdjacentKeySweepKeys) {
        return result;
    }

    // 1. Convert word and raw_keys to lowercase
    std::wstring lower_word;
    lower_word.reserve(word.length());
    for (wchar_t c : word) {
        lower_word.push_back(rules::ToLower(c));
    }

    std::wstring raw_lower;
    raw_lower.reserve(raw_keys.length());
    for (wchar_t c : raw_keys) raw_lower.push_back(rules::ToLower(c));
    // Both are the word as typed, and every rule below may return: erased on
    // the way out, whichever one does.
    TextsZeroedOnExit erased_typed(lower_word, raw_lower);

    // Ahead of every rule, including the Normal ones: these spellings are the
    // finished word, not a word to be repaired.
    if (IsUncorrectedSpelling(raw_lower)) {
        return result;
    }

    // Nor is a word that kept its tone-removal key as a letter. z in Telex and
    // 0 in VNI stay in the word only when there was no tone to take off, and
    // then the user typed them as themselves - no Vietnamese syllable has
    // either. Guessing at such a word only found ways to lose the key: "quaz"
    // read its a as a slip for s, let the z take that tone off again, and
    // came back "qu"; "hoaz" came back "ho".
    const wchar_t kept_removal_key =
        method == InputMethod::VNI ? L'0' : L'z';
    if (lower_word.find(kept_removal_key) != std::wstring::npos) {
        return result;
    }

    const auto english_decision = ClassifyEnglishProtection(
        raw_keys, word, method, english_protection_level);
    if (english_decision == EnglishProtectionDecision::PreserveRaw) {
        result.word = std::wstring(raw_keys);
        result.changed = result.word != word;
        return result;
    }
    if (english_decision == EnglishProtectionDecision::AmbiguousVietnamese) {
        return result;
    }

    if (IsEnglishConsonantClusterSuffix(lower_word) || IsEnglishConsonantClusterSuffix(raw_lower)) {
        return result;
    }

    if (IsInDictionary(lower_word)) {
        result.score = 1000;
        result.high_confidence = true;
        return result;
    }

    // Typed without marks, as a real syllable's letters (IsTypedWithoutMarks):
    // no rule may replace, drop or reorder one of its keys, at any level and
    // on any path, because every key in it was meant as the letter it is. The
    // rules that only add a mark and keep every letter - "phuong" offered as
    // phương - are Advanced and above, where guessing marks is what the user
    // asked for, and Normal never reaches them without a typed tone.
    const bool keys_are_all_letters =
        IsTypedWithoutMarks(lower_word, raw_lower);

    // The Advanced and Experimental rules below guess: they replace a key, swap
    // two, or accept a one-edit dictionary neighbour. A raw token the bilingual
    // lexicon already knows as English must not be guessed at. Balanced - the
    // default - only preserves the Common tier, so without this gate the
    // Extended tier reached those rules and came back Vietnamese: bash -> ba,
    // hash -> ha, obj -> bo, arg -> ga, and at Experimental bathroom -> thom.
    // English protection set to Off is an explicit "always prefer Vietnamese",
    // so the gate stands down there.
    const bool raw_is_known_english =
        english_protection_level != EnglishProtectionLevel::Off &&
        (IsCommonEnglishWord(raw_lower) ||
         LookupGeneratedEnglishLexicon(raw_lower) !=
             EnglishLexiconTier::None);

    const bool is_valid_vietnamese = rules::IsValidVietnamese(lower_word, false);

    // 2. Extract tone and flat representation
    ToneMark active_tone = ToneMark::None;
    std::wstring flat_word = StripTone(lower_word, active_tone);
    TextsZeroedOnExit erased_flat(flat_word);

    // These two reorder or drop a keystroke, so the English gate covers them as
    // well even though they run from Normal upward. Reading the leading f or j
    // of an English word as a tone key typed early turned "fly" into "ly",
    // "fun" into "un" and "java" into "ava"; 187 f-/j- tokens were rewritten
    // that way. A Vietnamese typist who really does hit the tone key first
    // still gets "fa" -> "a" with a tone, since no Vietnamese word is in the
    // English lexicon.
    if (!raw_is_known_english && !keys_are_all_letters) {
        // A later shape modifier may express a correction to an earlier one.
        // Keep the latest key, remove at most one older modifier, and accept
        // only one phonotactically valid replay candidate.
        if (auto stale_modifier_result =
                TryStaleModifierOverrideCorrection(word, raw_lower, method)) {
            return *stale_modifier_result;
        }

        // 2.5 Try Modifier/Tone Before Vowel Correction
        if (auto before_vowel_result =
                TryModifierBeforeVowelCorrection(word, raw_lower, method)) {
            return *before_vowel_result;
        }
    }

    // Input-method-specific rules. These must not leak across Telex and VNI.
    //
    // VNI had its own copy of the Telex whitelist called here: "vietn",
    // "thietn" and "tuyetn" came out viền, thiền and tuyền. In Telex the t is
    // the f beside it; in VNI it could only be a digit read off a letter, in
    // a word with no digit in it, and the grave came from nowhere at all. VNI
    // no longer reads a mark into a word typed without one, so it is gone.
    //
    // Neither slip rule reads a word typed all in capitals (TypedInCapitals).
    const bool slips_repaired = !TypedInCapitals(raw_keys);
    if (slips_repaired && !keys_are_all_letters &&
        (method == InputMethod::Telex || method == InputMethod::SimpleTelex)) {
        if (auto telex_result = TryTelexToneKeyAdjacencyCorrection(word, raw_lower, level)) {
            return *telex_result;
        }
    }
    // 2.7 Try Advanced Keyboard Adjacent Tone/Modifier Correction
    if (!raw_is_known_english && slips_repaired && !keys_are_all_letters) {
        if (auto adj_result = TryAdjacentKeyToneCorrection(
                word, raw_lower, level, method, at_commit, previous_word)) {
            return *adj_result;
        }
    }

    // Baseline/common rules. These can run for every input method and enabled correction level.
    // 3. Try Vowel Substitution for uo -> uô / ươ (e.g. dduocj -> đuộc -> được)
    //
    // Held to the same evidence as rule 6: this adds horns the typist never
    // pressed. "đuộc" carries a tone, so "được" repairs a mark on the wrong
    // vowel; bare "phuong" carries nothing and "phương" is a different word
    // from the one that was typed. It caught "duong", "huong" and "truong" the
    // same way, at every level.
    size_t uo_pos = flat_word.find(L"uo");
    if (uo_pos != std::wstring::npos &&
        (level >= CorrectionLevel::Advanced || active_tone != ToneMark::None)) {
        // Specific overrides for common conflicts to prioritize uô/ươ correctly
        if (flat_word == L"muon" && active_tone == ToneMark::Sacute) {
            result.word = PreserveCasing(word, rules::ApplyTone(L"muôn", active_tone));
            result.kind = CorrectionKind::UoVowelSubstitution;
            result.score = 900;
            result.changed = true;
            result.high_confidence = true;
            return result;
        }
        if (flat_word == L"cuoc" && active_tone == ToneMark::Dot) {
            result.word = PreserveCasing(word, rules::ApplyTone(L"cuôc", active_tone));
            result.kind = CorrectionKind::UoVowelSubstitution;
            result.score = 900;
            result.changed = true;
            result.high_confidence = true;
            return result;
        }
        if (flat_word == L"luon" && active_tone == ToneMark::Grave) {
            result.word = PreserveCasing(word, rules::ApplyTone(L"luôn", active_tone));
            result.kind = CorrectionKind::UoVowelSubstitution;
            result.score = 900;
            result.changed = true;
            result.high_confidence = true;
            return result;
        }

        // Try replacing "uo" with "ươ"
        std::wstring flat_uo_replaced = ReplaceAll(flat_word, L"uo", L"ươ");
        std::wstring candidate = rules::ApplyTone(flat_uo_replaced, active_tone);
        TextsZeroedOnExit erased_uo(flat_uo_replaced, candidate);
        if (IsInDictionary(candidate)) {
            result.word = PreserveCasing(word, candidate);
            result.kind = CorrectionKind::UoVowelSubstitution;
            result.score = 900;
            result.changed = true;
            result.high_confidence = true;
            return result;
        }

        // Try replacing "uo" with "uô". Each string is erased before it takes
        // the next reading, so the first is not left in a buffer let go.
        SecureEraseText(flat_uo_replaced);
        flat_uo_replaced = ReplaceAll(flat_word, L"uo", L"uô");
        SecureEraseText(candidate);
        candidate = rules::ApplyTone(flat_uo_replaced, active_tone);
        if (IsInDictionary(candidate)) {
            result.word = PreserveCasing(word, candidate);
            result.kind = CorrectionKind::UoVowelSubstitution;
            result.score = 900;
            result.changed = true;
            result.high_confidence = true;
            return result;
        }
    }

    // Horn-pair glide checks. With a tone, "thưở" is thuở. Without one only
    // at the delimiter: "huow" is hươ while it can still become hương, and
    // once the word is finished it is huơ - uo followed by w horns both
    // vowels, and hươ is no word.
    if (active_tone != ToneMark::None || at_commit) {
        size_t horn_pair_pos = flat_word.find(L"\u01B0\u01A1");
        while (horn_pair_pos != std::wstring::npos) {
            std::wstring candidate = flat_word;
            TextsZeroedOnExit erased_candidate(candidate);
            candidate[horn_pair_pos] = L'u';
            candidate[horn_pair_pos + 1] = rules::MakeVowel(L'\u01A1', active_tone, false);
            if (IsInDictionary(candidate)) {
                result.word = PreserveCasing(word, candidate);
                result.kind = CorrectionKind::UoVowelSubstitution;
                result.score = 900;
                result.changed = true;
                result.high_confidence = true;
                return result;
            }
            horn_pair_pos = flat_word.find(L"\u01B0\u01A1", horn_pair_pos + 1);
        }
    }

    // 4. Try Specific Typo Corrections (e.g. thuyes -> thuyết, vies -> viết)
    if (IsAllowedMissingFinalTRawKeys(raw_lower) &&
        ShouldTryMissingFinalTCorrection(flat_word, active_tone)) {
        std::wstring corrected_flat(flat_word);
        TextsZeroedOnExit erased_corrected(corrected_flat);
        if (EndsWith(corrected_flat, L"uye")) {
            corrected_flat.replace(corrected_flat.length() - 3, 3, L"uyê");
        } else if (EndsWith(corrected_flat, L"ie")) {
            corrected_flat.replace(corrected_flat.length() - 2, 2, L"iê");
        }

        if (!corrected_flat.empty() && rules::IsVowel(corrected_flat.back())) {
            std::wstring flat_appended = corrected_flat + L"t";
            std::wstring candidate = rules::ApplyTone(flat_appended, active_tone);
            TextsZeroedOnExit erased_candidate(flat_appended, candidate);
            if (IsInDictionary(candidate)) {
                result.word = PreserveCasing(word, candidate);
                result.kind = CorrectionKind::MissingFinalT;
                result.score = 900;
                result.changed = true;
                result.high_confidence = true;
                return result;
            }
        }
    }


    // Telex keys: the s is the sắc. In VNI an s is a letter, so "vies" there
    // has no mark at all and was typed as written - it came out viết.
    const bool telex_keys =
        method == InputMethod::Telex || method == InputMethod::SimpleTelex;
    if (telex_keys && raw_lower == L"thuyes") {
        result.word = PreserveCasing(word, L"thuyết");
        result.kind = CorrectionKind::MissingFinalT;
        result.score = 900;
        result.changed = true;
        result.high_confidence = true;
        return result;
    }
    if (telex_keys && raw_lower == L"vies") {
        result.word = PreserveCasing(word, L"vi\u1EBFt");
        result.kind = CorrectionKind::MissingFinalT;
        result.score = 900;
        result.changed = true;
        result.high_confidence = true;
        return result;
    }

    // 5. Try Tone Shifting
    //
    // Deliberately NOT guarded on is_valid_vietnamese the way the rules below
    // it are: this is what puts the tone where the dictionary spells it, and
    // Neokey spells the oa/oe/uy rimes the older way on purpose - "hoà",
    // "khoá", "nhoè". See the hoaf/khoas tests.
    if (active_tone != ToneMark::None) {
        std::vector<size_t> vowel_indices;
        for (size_t i = 0; i < flat_word.length(); ++i) {
            if (rules::IsVowel(flat_word[i])) {
                vowel_indices.push_back(i);
            }
        }

        if (vowel_indices.size() > 1) {
            for (size_t idx : vowel_indices) {
                std::wstring candidate = flat_word;
                TextsZeroedOnExit erased_candidate(candidate);
                rules::VowelData vd;
                if (rules::GetVowelData(flat_word[idx], vd)) {
                    candidate[idx] = rules::MakeVowel(vd.raw, active_tone, vd.is_upper);
                    if (IsInDictionary(candidate)) {
                        result.word = PreserveCasing(word, candidate);
                        result.kind = CorrectionKind::ToneRelocation;
                        result.score = 900;
                        result.changed = true;
                        result.high_confidence = true;
                        return result;
                    }
                }
            }
        }
    }

    // 6. Try Missing Modifier (e.g. kiẻm -> kiểm, kiém -> kiếm, kiẹm -> kiệm)
    //
    // This rule adds a modifier the typist did not press, which is a repair in
    // one case and a guess in another. "kiẻm" already carries a tone: the
    // typist was writing Vietnamese and put the mark on the wrong vowel, so
    // "kiểm" fixes an evident slip. "phuong" carries nothing at all - it is
    // exactly what was typed - and turning it into "phương" chooses a
    // different word rather than repairing one.
    //
    // At the Normal level the tone is the evidence, so require it. Advanced and
    // above keep guessing, which is what those levels are for.
    //
    // raw_is_known_english is the same gate the Advanced block below already
    // carries. This rule never had it, which went unnoticed while Normal
    // rewrote the same English words: with Normal now leaving them alone, the
    // difference is what the level-parity invariant reports.
    const bool has_typed_tone = active_tone != ToneMark::None;
    if (!is_valid_vietnamese && !raw_is_known_english &&
        (level >= CorrectionLevel::Advanced || has_typed_tone)) {
        for (size_t i = 0; i < flat_word.length(); ++i) {
            wchar_t original_char = flat_word[i];
            std::vector<wchar_t> candidates;
            if (original_char == L'e') {
                candidates.push_back(L'ê');
            } else if (original_char == L'o') {
                candidates.push_back(L'ô');
                candidates.push_back(L'ơ');
            } else if (original_char == L'a') {
                candidates.push_back(L'â');
                candidates.push_back(L'ă');
            } else if (original_char == L'u') {
                candidates.push_back(L'ư');
            } else if (original_char == L'd') {
                candidates.push_back(L'đ');
            }

            for (wchar_t modified_char : candidates) {
                std::wstring candidate_flat = flat_word;
                candidate_flat[i] = modified_char;
                std::wstring candidate = rules::ApplyTone(candidate_flat, active_tone);
                TextsZeroedOnExit erased_candidate(candidate_flat, candidate);
                if (IsInDictionary(candidate)) {
                    result.word = PreserveCasing(word, candidate);
                    result.kind = CorrectionKind::MissingModifier;
                    result.score = 900;
                    result.changed = true;
                    result.high_confidence = true;
                    return result;
                }
            }
        }
    }

    // A swap of two letters and a key struck twice can both explain a token:
    // "emm" is mem with its first two letters swapped, or em with the m
    // bounced. The bounce rule runs last on purpose (see 9 below), so the swap
    // rules here won every such tie and Advanced turned em into mem, an into
    // nan, ít into tít and ăn into năn - 74 VNI and 73 Telex repairs that
    // Normal, which has no swap rules, gets right. The commoner word decides;
    // where the bounce reading is not commoner the swap stands, as it did for
    // "onns", which is nón.
    const auto bounce_if_commoner =
        [&](std::wstring_view swap_candidate) -> std::optional<CorrectionResult> {
        auto bounced = TryBouncedKeyCorrection(
            word, lower_word, raw_lower, level, method);
        if (!bounced) {
            return std::nullopt;
        }
        std::wstring lower_bounced;
        lower_bounced.reserve(bounced->word.length());
        for (const wchar_t c : bounced->word) {
            lower_bounced.push_back(rules::ToLower(c));
        }
        const bool commoner =
            static_cast<int>(SyllableFrequencyTier(lower_bounced)) >
            static_cast<int>(SyllableFrequencyTier(swap_candidate));
        SecureEraseText(lower_bounced);
        if (!commoner) {
            SecureEraseText(bounced->word);
            return std::nullopt;
        }
        return bounced;
    };

    // Advanced/Common rules. These run only for CorrectionLevel::Advanced and above.
    // 7. Advanced Correction Level Rules
    if (level >= CorrectionLevel::Advanced && !raw_is_known_english) {
        // A. General Missing Final Consonant
        if (!is_valid_vietnamese && !flat_word.empty() && rules::IsVowel(flat_word.back()) && active_tone != ToneMark::None) {
            const std::wstring common_final_consonants[] = { L"n", L"ng", L"t", L"c", L"p", L"m", L"nh", L"ch" };
            std::vector<std::wstring> matched_candidates;
            matched_candidates.reserve(std::size(common_final_consonants));
            const CandidatesZeroedOnExit erased_matched(matched_candidates);
            for (const auto& cons : common_final_consonants) {
                std::wstring with_final = flat_word + cons;
                std::wstring candidate = rules::ApplyTone(with_final, active_tone);
                TextsZeroedOnExit erased_candidate(with_final, candidate);
                if (IsInDictionary(candidate)) {
                    if (std::find(matched_candidates.begin(), matched_candidates.end(), candidate) == matched_candidates.end()) {
                        matched_candidates.push_back(candidate);
                    }
                }
            }
            if (matched_candidates.size() == 1) {
                result.word = PreserveCasing(word, matched_candidates[0]);
                result.kind = CorrectionKind::MissingFinalT;
                result.score = 900;
                result.changed = true;
                result.high_confidence = true;
                return result;
            }
        }

        // B. General Adjacent Final Key Swap
        //
        // The floor is the same one every guessing rule has. Two letters
        // swapped is almost always a real syllable - ab is ba, el is le, et is
        // te - so at that length this rewrote 64 of the 676 two-letter tokens
        // rather than repairing anything.
        if (!is_valid_vietnamese && !keys_are_all_letters &&
            flat_word.length() >= kMinCorrectableTokenKeys) {
            std::wstring swapped_flat = flat_word;
            std::swap(swapped_flat[swapped_flat.length() - 2], swapped_flat[swapped_flat.length() - 1]);
            
            // Check if swapped flat is a dictionary word with the active tone
            std::wstring candidate = rules::ApplyTone(swapped_flat, active_tone);
            TextsZeroedOnExit erased_candidate(swapped_flat, candidate);
            if (IsInDictionary(candidate)) {
                if (auto bounced = bounce_if_commoner(candidate)) {
                    return *bounced;
                }
                result.word = PreserveCasing(word, candidate);
                result.kind = CorrectionKind::AdjacentKeySwap;
                result.score = 900;
                result.changed = true;
                result.high_confidence = true;
                return result;
            }

        }

        // C. Missing Tone
        if (!is_valid_vietnamese && active_tone == ToneMark::None) {
            const ToneMark tones[] = { ToneMark::Sacute, ToneMark::Grave, ToneMark::Hook, ToneMark::Tilde, ToneMark::Dot };
            std::vector<std::wstring> matched_candidates;
            matched_candidates.reserve(std::size(tones));
            const CandidatesZeroedOnExit erased_matched(matched_candidates);
            for (auto t : tones) {
                std::wstring candidate = rules::ApplyTone(flat_word, t);
                TextsZeroedOnExit erased_candidate(candidate);
                if (IsInDictionary(candidate)) {
                    if (std::find(matched_candidates.begin(), matched_candidates.end(), candidate) == matched_candidates.end()) {
                        matched_candidates.push_back(candidate);
                    }
                }
            }
            if (matched_candidates.size() == 1) {
                result.word = PreserveCasing(word, matched_candidates[0]);
                result.kind = CorrectionKind::MissingTone;
                result.score = 900;
                result.changed = true;
                result.high_confidence = true;
                return result;
            }
        }

        // D. General Adjacent Initial Key Swap (e.g. hcào -> chào, gnon -> ngon, hpong -> phong)
        //
        // Same floor as its sibling above: at two letters the swap is not a
        // repair, it is the other word.
        if (!is_valid_vietnamese && !keys_are_all_letters &&
            flat_word.length() >= kMinCorrectableTokenKeys) {
            std::wstring swapped_flat = flat_word;
            std::swap(swapped_flat[0], swapped_flat[1]);
            std::wstring candidate = rules::ApplyTone(swapped_flat, active_tone);
            TextsZeroedOnExit erased_candidate(swapped_flat, candidate);
            if (IsInDictionary(candidate) && rules::IsValidVietnamese(candidate, false)) {
                if (auto bounced = bounce_if_commoner(candidate)) {
                    return *bounced;
                }
                result.word = PreserveCasing(word, candidate);
                result.kind = CorrectionKind::AdjacentKeySwap;
                result.score = 900;
                result.changed = true;
                result.high_confidence = true;
                return result;
            }
        }
    }

    // 8. Experimental Level Rules
    if (level >= CorrectionLevel::Experimental && !raw_is_known_english &&
        !keys_are_all_letters) {
        // A. Damerau-Levenshtein Typo Distance Correction
        if (auto dl_result = TryDamerauLevenshteinCorrection(word, lower_word, level)) {
            return *dl_result;
        }

        // B. Two raw keys in the wrong order, anywhere in the word. Runs after
        // the edit-distance scan so that rule keeps first refusal.
        if (auto transposed_result = TryTransposedKeysCorrection(
                word, lower_word, raw_lower, level, method)) {
            return *transposed_result;
        }
    }

    // 9. Bounced key. A Normal-level rule, but placed last on purpose: it is
    // the only rule that DROPS a keystroke, and dropping one is a weaker
    // explanation than reordering or retyping one. Ordered before the blocks
    // above it, "onns" collapsed to "ón" instead of being read as the
    // transposition of "nons" -> "nón", and Advanced lost 65 first-pair
    // repairs to it.
    if (!raw_is_known_english && !keys_are_all_letters) {
        if (auto bounced_result = TryBouncedKeyCorrection(
                word, lower_word, raw_lower, level, method,
                /*trailing_double_counts=*/at_commit)) {
            return *bounced_result;
        }
    }

    return result;
}

CorrectionResult CorrectWordEx(
    std::wstring_view word,
    std::wstring_view raw_keys,
    CorrectionLevel level,
    InputMethod method,
    bool enable_english_protection) {
    return CorrectWordEx(
        word,
        raw_keys,
        level,
        method,
        enable_english_protection
            ? EnglishProtectionLevel::Balanced
            : EnglishProtectionLevel::Off);
}

CorrectionResult CorrectWordEx(
    std::wstring_view word,
    std::wstring_view raw_keys,
    CorrectionLevel level) {
    return CorrectWordEx(word, raw_keys, level, InputMethod::Telex);
}

CorrectionResult CorrectCommittedWord(
    std::wstring_view word,
    std::wstring_view raw_keys,
    CorrectionLevel level,
    InputMethod method,
    EnglishProtectionLevel english_protection_level,
    std::wstring_view previous_word) {
    return CorrectWordEx(word, raw_keys, level, method,
                         english_protection_level, /*at_commit=*/true,
                         previous_word);
}

} // namespace vn_ime::core::speller
