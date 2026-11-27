#include "free_typing.hpp"

#include "rules.hpp"
#include "secure_text.hpp"

namespace vn_ime::core::free_typing {

namespace {

// Reads as Vietnamese so far. Not the same as being a finished word, and the
// looser test is the one this needs: "nguyen" is only spelled that way while
// its circumflex is still to come, so the validator does not call it complete -
// and requiring complete refused to close any syllable at all, leaving
// "nguyenvanan" in one piece.
//
// Closing on the looser test cannot strand a fragment, because a syllable is
// only ever closed when the next key has already made it impossible to grow.
bool ReadsAsVietnamese(const std::wstring& text) {
    return !text.empty() && rules::IsValidVietnamese(text, true);
}

// A key may reshape the letter it follows and nothing before it.
//
// Reshaping is how Telex works at all - the second "d" of "dd" turns the first
// into an "đ", the "w" of "duw" puts a horn on the "u" - and every one of those
// acts on the letter just typed. Reaching further back is the other thing Telex
// does, placing a mark late: "tana" for "tân". On a joined run that is
// indistinguishable from the next syllable beginning, and reading it as a late
// mark is what turned "nguyenvanan" into "nguyenvann" with the wrong letter
// marked. So a key that would rewrite settled letters is taken as the start of
// the next syllable instead, which is the reading joined text asks for.
// A settled letter may still take a tone mark, which is a different thing: a
// tone belongs to the syllable and lands on whichever vowel the syllable gives
// it, so "hoang" plus "f" marking the "a" is the mark arriving, not a letter
// being rewritten. The comparison is made with the tones taken off, which
// leaves exactly the distinction that matters - "a" against "â" is a rewrite,
// "a" against "à" is not.
bool KeepsSettledLetters(const std::wstring& before, const std::wstring& after) {
    if (before.empty()) {
        return true;
    }
    std::wstring bare_before = rules::ApplyTone(before, ToneMark::None);
    std::wstring bare_after = rules::ApplyTone(after, ToneMark::None);
    bool keeps = true;
    if (!bare_before.empty()) {
        const size_t settled = bare_before.size() - 1;
        keeps = bare_after.size() >= settled &&
                bare_after.compare(0, settled, bare_before, 0, settled) == 0;
    }
    SecureEraseText(bare_before);
    SecureEraseText(bare_after);
    return keeps;
}

ToneMark ToneOf(std::wstring_view text) {
    for (const wchar_t ch : text) {
        rules::VowelData vowel{};
        if (rules::GetVowelData(ch, vowel) && vowel.tone != ToneMark::None) {
            return vowel.tone;
        }
    }
    return ToneMark::None;
}

// A tone key on a syllable that already has its tone. Telex lets a second
// tone key replace the first - "hocjs" is hóc - and on a joined run that
// reads the same as the next syllable beginning with that letter: "hocjsinh"
// showed hócinh, the s taken from sinh to re-mark học. A tone typed is a
// tone settled, so the key starts the next syllable instead, as a key that
// would rewrite a settled letter does. The first tone still arrives as a
// tone: "hocs" is hóc, and so is the hóc of "hocsinh", whose keys say
// nothing about which was meant.
bool ReplacesSettledTone(const std::wstring& before, const std::wstring& after) {
    const ToneMark settled = ToneOf(before);
    return settled != ToneMark::None && ToneOf(after) != settled;
}

// s, r and x are tone keys and letters a syllable begins with. Where one ends
// a syllable and the next begins with a vowel, the keys read both ways -
// "phaansoos" is phấn ố and it is phân số - and the split, going left to
// right, always took the key as the tone: dân số came out dấnố, danh sách
// dánhách, cho rằng chórằng. The keys cannot say which was meant. Which pair
// the language uses can, so the key moves to the syllable after it when the
// corpus has that pair and not the one the split made, and stays otherwise:
// "tuaansanh" is Tuấn Anh, the pair the corpus has.
//
// The second syllable is matched by what it can still grow into, so the
// reading is taken while it is being typed and holds as it grows - phânso,
// phânsô, phânsố - and a Backspace comes back to the reading it left.
//
// A tone key typed twice is the typist answering: the second one starts the
// next syllable and the tone stays, as it always has - "phaanssoos" is
// phấnsố, "mowrroongj" mởrộng. Nothing is moved there.
//
// A key moves only when taking it away takes away the tone and nothing else,
// which leaves VNI alone - its tone keys are digits, which begin no syllable
// - and leaves alone a syllable whose tone was typed before its last letter.
void MoveToneKeysToRecordedPairs(Composition& result,
                                 const SyllableProcessor& process,
                                 const PairRecorded& recorded) {
    bool moved = false;
    for (size_t i = 0; i + 1 < result.raw_segments.size(); ++i) {
        std::wstring& first_raw = result.raw_segments[i];
        std::wstring& first_text = result.segment_texts[i];
        std::wstring& second_raw = result.raw_segments[i + 1];
        std::wstring& second_text = result.segment_texts[i + 1];
        if (first_raw.length() < 2 || second_raw.empty() ||
            ToneOf(first_text) == ToneMark::None) {
            continue;
        }
        const wchar_t key = first_raw.back();
        if (rules::ToLower(second_raw.front()) == rules::ToLower(key)) {
            continue;
        }
        {
            const std::wstring key_alone(1, key);
            if (!ReadsAsVietnamese(key_alone)) {
                continue;
            }
        }

        std::wstring untoned_raw(first_raw, 0, first_raw.length() - 1);
        std::wstring untoned_text = process(untoned_raw);
        std::wstring bare = rules::ApplyTone(first_text, ToneMark::None);
        const bool only_the_tone =
            untoned_text == bare && ReadsAsVietnamese(untoned_text);
        SecureEraseText(bare);
        std::wstring onset_raw;
        std::wstring onset_text;
        if (only_the_tone) {
            onset_raw.reserve(second_raw.length() + 1);
            onset_raw.push_back(key);
            onset_raw += second_raw;
            onset_text = process(onset_raw);
            if (ReadsAsVietnamese(onset_text) &&
                recorded(untoned_text, onset_text) &&
                !recorded(first_text, second_text)) {
                first_raw.swap(untoned_raw);
                first_text.swap(untoned_text);
                second_raw.swap(onset_raw);
                second_text.swap(onset_text);
                moved = true;
            }
        }
        // Whichever way it went, these now hold the reading not taken.
        SecureEraseText(untoned_raw);
        SecureEraseText(untoned_text);
        SecureEraseText(onset_raw);
        SecureEraseText(onset_text);
    }
    if (moved) {
        // The same letters split differently, so the text keeps its length
        // and fits where it was.
        SecureEraseText(result.text);
        for (const std::wstring& text : result.segment_texts) {
            result.text += text;
        }
    }
}

}  // namespace

Composition Compose(std::wstring_view raw, const SyllableProcessor& process,
                    const PairRecorded& recorded) {
    Composition result;
    if (raw.empty() || !process) {
        return result;
    }

    // Everything here holds keys or text, so it is sized for the whole run up
    // front: a buffer that grows is copied, and the old one freed with the
    // keys still in it. A run has no more syllables than keys, and the
    // engine's processor makes no more letters than it is given keys. A buffer
    // about to hold less is erased first, so nothing is left past its new end.
    result.text.reserve(raw.length());
    result.raw_segments.reserve(raw.length());
    result.segment_texts.reserve(raw.length());
    std::wstring current_raw;
    std::wstring current_text;
    std::wstring trial_raw;
    current_raw.reserve(raw.length());
    trial_raw.reserve(raw.length());

    // The syllable so far is finished: it goes into the result, and `key`
    // opens the next one.
    const auto close_and_open = [&](wchar_t key) {
        result.raw_segments.push_back(current_raw);
        result.segment_texts.push_back(current_text);
        result.text += current_text;
        SecureEraseText(current_raw);
        current_raw.push_back(key);
        SecureEraseText(current_text);
        current_text = process(current_raw);
    };

    // Whether a key could open a syllable depends on the key alone, and the
    // keys of a run are a handful of letters typed over and over: asked once
    // per letter, not once per key.
    signed char could_start[128];
    for (signed char& answer : could_start) {
        answer = -1;
    }
    const auto could_start_syllable = [&](wchar_t key) {
        const auto ask = [key] {
            const std::wstring key_alone(1, key);
            return ReadsAsVietnamese(key_alone);
        };
        if (key >= 128) {
            return ask();
        }
        signed char& answer = could_start[key];
        if (answer < 0) {
            answer = ask() ? 1 : 0;
        }
        return answer == 1;
    };

    // Set when the syllable being built has reached kMaxSyllableKeys without
    // reading as Vietnamese. Nothing more can make it read so - no syllable
    // is spelled with that many letters - and it would otherwise take in every
    // key after it, each one making the processor read the whole of it again:
    // a run of 128 keys spent milliseconds on every key. The keys after it are
    // kept in it as before, and what it makes is asked once, at the end. One
    // that does read as Vietnamese at that length - only tone keys pressed
    // over and over do that - is closed, as a syllable that cannot grow.
    bool text_stale = false;

    for (const wchar_t key : raw) {
        if (current_raw.length() >= kMaxSyllableKeys) {
            if (!text_stale && ReadsAsVietnamese(current_text)) {
                close_and_open(key);
            } else {
                current_raw.push_back(key);
                text_stale = true;
            }
            continue;
        }

        SecureEraseText(trial_raw);
        trial_raw += current_raw;
        trial_raw.push_back(key);
        std::wstring trial_text = process(trial_raw);

        // A key that cannot begin a Vietnamese syllable has nowhere else to
        // go, so there is nothing to disambiguate and the settled-letter rule
        // does not apply to it. Telex's "w" and VNI's digits are the whole of
        // that set. It matters beyond typing: keys reconstructed from text put
        // the modifier at the end of the syllable rather than beside its vowel,
        // and the rule read that as the next syllable starting - one Backspace
        // over "nang" with its marks came back as raw keys.
        const bool key_could_start_syllable = could_start_syllable(key);
        // Swapped rather than moved, here and below: a move frees the buffer
        // it replaces with the syllable so far still in it.
        if (ReadsAsVietnamese(trial_text) &&
            (!key_could_start_syllable ||
             (KeepsSettledLetters(current_text, trial_text) &&
              !ReplacesSettledTone(current_text, trial_text)))) {
            current_raw.swap(trial_raw);
            current_text.swap(trial_text);
            SecureEraseText(trial_text);
            continue;
        }

        // The key does not belong to this syllable, and the syllable can no
        // longer grow. Close it and let the key open the next one.
        if (ReadsAsVietnamese(current_text)) {
            close_and_open(key);
            SecureEraseText(trial_text);
            continue;
        }

        // Nowhere better for it to go. Keeping it in the current syllable is
        // what the ordinary engine would do anyway, and it guarantees that
        // everything typed appears in what is shown.
        current_raw.swap(trial_raw);
        current_text.swap(trial_text);
        SecureEraseText(trial_text);
    }

    if (text_stale) {
        SecureEraseText(current_text);
        current_text = process(current_raw);
    }
    if (!current_raw.empty()) {
        result.raw_segments.push_back(current_raw);
        result.segment_texts.push_back(current_text);
        result.text += current_text;
    }
    SecureEraseText(current_raw);
    SecureEraseText(current_text);
    SecureEraseText(trial_raw);
    if (recorded) {
        MoveToneKeysToRecordedPairs(result, process, recorded);
    }
    return result;
}

void SecureEraseText(std::wstring& text) noexcept {
    ZeroText(text);
}

}  // namespace vn_ime::core::free_typing
