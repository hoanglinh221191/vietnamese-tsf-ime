#pragma once

#include <windows.h>
#include <string>
#include <string_view>
#include "engine.hpp"

namespace vn_ime::fake_backspace {

enum class HostInputDispatch {
    SendToHost,
    SuppressForTesting,
    // As a host that refuses injected input: not one event goes out.
    RefuseForTesting,
};

// What became of a synthetic edit. SendInput counts events, not keystrokes,
// so anything short of all of them may still have reached the host.
enum class EditDispatchOutcome : unsigned char {
    Complete,
    Partial,      // some went: the host has already acted on them
    NothingSent,  // not one: the text is exactly as it was
};

inline constexpr EditDispatchOutcome ClassifyEditDispatch(
    size_t requested_events, size_t sent_events) noexcept {
    if (sent_events >= requested_events) {
        return EditDispatchOutcome::Complete;
    }
    return sent_events == 0 ? EditDispatchOutcome::NothingSent
                            : EditDispatchOutcome::Partial;
}

// Process identification helpers
bool IsCorelDrawProcess(std::wstring_view process_name) noexcept;
bool IsPhotoshopProcess(std::wstring_view process_name) noexcept;
bool IsTerminalProcess(std::wstring_view process_name) noexcept;
bool IsVisualStudioProcess(std::wstring_view process_name) noexcept;
bool IsVsCodeFamilyProcess(std::wstring_view process_name) noexcept;
bool IsJetBrainsIdeProcess(std::wstring_view process_name) noexcept;
bool IsConsoleProcess(std::wstring_view process_name) noexcept;
bool IsExcelProcess(std::wstring_view process_name) noexcept;
bool IsOutlookProcess(std::wstring_view process_name) noexcept;
bool IsLibreOfficeProcess(std::wstring_view process_name) noexcept;
bool IsAndroidEmulatorProcess(std::wstring_view process_name) noexcept;
bool IsPdfXChangeEditor11Process(std::wstring_view process_name) noexcept;
bool LosesInjectedKeyMarker(std::wstring_view process_name) noexcept;
bool PacesRewrites(std::wstring_view process_name) noexcept;

bool IsFakeBackspaceTargetApp(
    std::wstring_view host_process,
    std::wstring_view focused_process) noexcept;

bool IsNativeEnterReplayTargetApp(
    std::wstring_view host_process,
    std::wstring_view focused_process) noexcept;

// Synthetic keystroke and character dispatchers (using 0xDEADC0DE marker)
EditDispatchOutcome SendSyntheticNativeKey(
    WORD vk,
    HWND target_hwnd = nullptr,
    bool is_direct_post = false);

void SendSyntheticUnicodeChar(
    wchar_t ch,
    HWND target_hwnd = nullptr,
    bool is_direct_post = false);

// Upper bound on the INPUT records dispatched by a single SendInput batch.
// Two records (down + up) are emitted per key, so this covers an edit of 128
// keystrokes - far beyond any inline word the engine can hold.
inline constexpr size_t kMaxSyntheticEditInputs = 256;

// Fills `out` with `backspace_count` synthetic Backspace presses followed by
// `chars` typed as Unicode, and returns the number of INPUT records written
// (0 when nothing to send or when `capacity` is too small).
// Exposed so unit tests can assert the exact ordering of a batch.
//
// `prefer_selection_replace` asks for a different shape when the edit both
// deletes and types: Shift+Left over the characters being replaced, then the
// replacement, so the host is never sent a Backspace at all. CorelDRAW loses
// Backspaces it has already accepted - two rewrites in one word can leave
// "thuu" where "thu" was meant - and a replacement made through a selection
// cannot run into that. Pure deletions have no replacement to select over and
// keep using Backspace.
size_t BuildSyntheticEditInputs(
    size_t backspace_count,
    std::wstring_view chars,
    INPUT* out,
    size_t capacity,
    bool prefer_selection_replace = false) noexcept;

// Fills `out` with just the selection half of a selection replacement: Shift
// down, one Left per character being replaced, Shift up. Returns the number of
// INPUT records written (0 when nothing to select or `capacity` is too small).
//
// The two halves exist separately because CorelDRAW loses the deletion when it
// dequeues the caret keys and the replacement text in the same pump iteration.
// Measured over 84 rewrites: every rewrite whose replacement reached the key
// sink 12ms or more after the Left produced correct text, and all four that
// arrived within 6ms produced a doubled vowel ("thu" + horn + hook came out
// "thuu" with both marks). Sending the halves in one SendInput array leaves
// that spacing entirely to the host's scheduling; sending them as two batches a
// timer apart does not.
size_t BuildSelectionPrefixInputs(
    size_t select_count,
    INPUT* out,
    size_t capacity) noexcept;

// A rewrite queued in MuMu while the text of the word's previous rewrite is
// still waiting out its gap. None of that text is on screen yet, so the new
// rewrite's Backspaces take it off first, in the queue, and only the rest of
// them still has to reach the host. The result is the Backspaces still to send
// and the text that replaces the waiting text. The screen ends up exactly as
// sending both rewrites would leave it, with one gap instead of two.
struct WaitingTextMerge {
    size_t backspaces = 0;
    std::wstring text;
};
WaitingTextMerge MergeRewriteIntoWaitingText(
    std::wstring_view waiting,
    size_t backspace_count,
    std::wstring_view chars);

// Esc on a word typed in with Backspaces and characters: the one edit that
// turns what is on screen into the keys as they were typed, keeping what the
// two share at the front. "boi", typed as "bio", is two Backspaces and "io".
struct RevertEdit {
    size_t backspaces = 0;
    std::wstring text;
};
RevertEdit PlanRevertToKeys(std::wstring_view shown, std::wstring_view keys);

// Reads back the characters of a burst made only of unicode packets, as
// BuildSyntheticEditInputs writes them. False for any other burst.
bool ReadUnicodeTextBurst(
    const INPUT* records, size_t count, std::wstring& text);

// A burst of Backspace presses and nothing else.
bool IsBackspaceBurst(const INPUT* records, size_t count) noexcept;

// How a record reaches a game in MuMu, as far as the log can show. A
// Vietnamese letter goes as text; an ASCII letter, a Backspace or a replayed
// key goes as a key. The two do not keep their order. In one burst, "ệt" came
// out "tệ" in a game chat, though Neokey had sent "ệ" first. Nothing crosses
// over within one lane.
enum class EmulatorInputLane : unsigned char {
    None,
    Key,
    Text,
};

EmulatorInputLane EmulatorLaneOf(const INPUT& record) noexcept;
EmulatorInputLane EmulatorLaneOfChar(wchar_t ch) noexcept;

// How many of `records`, from the start, stay in the lane of the first down
// event. A text burst is split there, so a lane change never happens inside
// one SendInput call.
size_t EmulatorSameLaneRunLength(const INPUT* records, size_t count) noexcept;

// What the burst about to go waits after the last one. After Backspaces it
// waits `backspace_gap`, as before (44eee6b). After a change of lane it waits
// `lane_gap`. Otherwise it goes at once.
unsigned EmulatorGapBetween(
    EmulatorInputLane last,
    bool last_had_backspace,
    EmulatorInputLane next,
    unsigned backspace_gap,
    unsigned lane_gap) noexcept;

// Fills `out` with the down/up pair for one virtual key, so a replayed key can
// join the paced queue instead of jumping ahead of it. `extended` sets
// KEYEVENTF_EXTENDEDKEY, which arrows and Home/End need.
size_t BuildSyntheticNativeKeyInputs(
    WORD virtual_key,
    bool extended,
    INPUT* out,
    size_t capacity) noexcept;

// An unassigned virtual key. Pressed while Alt is held it counts as "another
// key" to the host, so the release of Alt that follows opens no menu and
// shows no key tips - the way AutoHotkey masks the Alt of its own hotkeys.
inline constexpr WORD kMenuMaskVirtualKey = 0xE8;

// Fills `out` with what Alt+Backspace sends before it acts, while the user's
// finger is still on Alt: the mask key down and up, then Alt released. Left
// held, Alt would turn every key Neokey sends next into a shortcut - its
// Backspaces into the host's Alt+Backspace (undo), its letters into menu
// accelerators. `right_alt` releases the right Alt, which is an extended
// key. Returns the number of records written (0 if `capacity` is too small).
size_t BuildAltReleaseInputs(
    bool right_alt,
    INPUT* out,
    size_t capacity) noexcept;

// Sends BuildAltReleaseInputs.
void SendAltRelease(bool right_alt);

// The releases owed after SendInput inserted only the first `sent` of
// `records`: one key-up for every key pressed among them and not released
// among them, newest first, each key once. SendInput stops at the first event
// it cannot insert, so a burst can stop between a press and its release - or
// after Shift went down for a selection - and the host then reads every key
// after it with that key still held. The releases are copies of the presses,
// so a unicode release carries its character: the caller zeroes `out`.
size_t BuildReleaseOfHalfSentKeys(
    const INPUT* records,
    size_t sent,
    INPUT* out,
    size_t capacity) noexcept;

// Sends BuildReleaseOfHalfSentKeys. Nothing when every press went out with
// its release.
void ReleaseHalfSentKeys(const INPUT* records, size_t sent) noexcept;

// How much of a synthetic edit reached the host, counted as the echo guard
// counts it: Backspace presses, and presses of the replacement text.
struct EditDelivery {
    size_t backspaces = 0;
    size_t chars = 0;
};

// Dispatches `backspace_count` Backspace presses followed by `chars` in ONE
// SendInput call. Windows inserts the events of a single SendInput array
// serially and never intersperses them with the user's real keystrokes, so a
// host such as CorelDRAW can no longer observe a partially applied edit.
// True when every record went out; false when SendInput sent fewer.
bool SendSyntheticEditBatch(
    size_t backspace_count,
    std::wstring_view chars,
    HWND target_hwnd = nullptr,
    bool is_direct_post = false,
    bool prefer_selection_replace = false);

// The same, saying whether none, part or all of the edit went out. With
// `delivery`, what went out is added to it. A key left pressed by a partial
// send is released before this returns.
EditDispatchOutcome DispatchSyntheticEdit(
    size_t backspace_count,
    std::wstring_view chars,
    HWND target_hwnd = nullptr,
    bool is_direct_post = false,
    bool prefer_selection_replace = false,
    EditDelivery* delivery = nullptr);

// Notified immediately before a synthetic edit reaches the host, so the caller
// can arm its echo guard before any injected key can be routed back into the
// text service. Hosts that hand keys to TSF outside their own message pump make
// GetMessageExtraInfo() unreliable, and without the guard the service eats its
// own Backspace presses.
struct EditDispatchObserver {
    // Return true to take the dispatch over completely - the handler then sends
    // nothing itself. That is how an edit can be paced out over several message
    // pump iterations instead of landing in one burst.
    virtual bool OnBeforeSyntheticEdit(
        size_t backspace_count, std::wstring_view chars) = 0;
    // The edit turned out to be "type this one key", so the key is replayed as
    // itself instead of as a unicode packet. The guard MUST be armed for it:
    // a replay that came back unrecognised would be replayed again forever.
    // Returns true when the observer took the dispatch over, exactly as
    // OnBeforeSyntheticEdit does - a key must join a queue that is still
    // draining rather than overtake it.
    virtual bool OnBeforeSyntheticNativeKey(WORD virtual_key) = 0;
    // Not one event of an edit, or of a replayed key, the handler sent itself
    // went out. Those keys will never come back, so a guard armed for them
    // must let them go - left armed, it took the keys the user pressed next.
    virtual void OnSyntheticEditNotSent(
        [[maybe_unused]] size_t backspace_count,
        [[maybe_unused]] std::wstring_view chars) {}
    virtual void OnSyntheticNativeKeyNotSent(
        [[maybe_unused]] WORD virtual_key) {}

protected:
    ~EditDispatchObserver() = default;
};

// Core execution routines for fake backspace inline typing
// Shape of the edit a key would produce, without its text: counts only, so it
// can be logged without ever writing what the user typed into a log file.
struct PlannedEditShape {
    size_t backspaces = 0;
    size_t appended = 0;
    size_t resulting_length = 0;
    bool valid = false;
};

PlannedEditShape PlanFakeBackspaceEditShape(
    const core::Engine& engine,
    wchar_t ch,
    size_t direct_inline_length);

// Reports whether the edit for `ch` would only append `ch` itself - no
// backspaces, no rewritten characters. Such a keystroke gains nothing from being
// converted into a unicode packet, and losing the original virtual key costs the
// host its single-letter shortcuts.
bool IsIdentityAppendEdit(
    const core::Engine& engine,
    wchar_t ch,
    size_t direct_inline_length);

// `identity_replay_virtual_key`, when non-zero, is the virtual key that produced
// `ch`. If the edit turns out to be a plain append of `ch`, that key is replayed
// as itself so the host still sees a real WM_KEYDOWN and can resolve its own
// accelerators; the character reaches the document exactly as before.
bool ProcessFakeBackspaceChar(
    core::Engine& engine,
    wchar_t ch,
    size_t& direct_inline_length,
    HWND target_hwnd = nullptr,
    bool is_direct_post = false,
    HostInputDispatch dispatch = HostInputDispatch::SendToHost,
    EditDispatchObserver* observer = nullptr,
    WORD identity_replay_virtual_key = 0,
    bool prefer_selection_replace = false);

bool ProcessFakeBackspaceBackspace(
    core::Engine& engine,
    size_t& direct_inline_length,
    HWND target_hwnd = nullptr,
    bool is_direct_post = false,
    HostInputDispatch dispatch = HostInputDispatch::SendToHost,
    EditDispatchObserver* observer = nullptr,
    bool prefer_selection_replace = false);

} // namespace vn_ime::fake_backspace
