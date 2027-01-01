#include "ime_processor.hpp"
#include "logger.hpp"
#include "rules.hpp"
#include "speller.hpp"
#include "commit_transform.hpp"
#include "config.hpp"
#include "tray_ipc.hpp"
#include "key_translation.hpp"
#include "password_context_policy.hpp"
#include "auto_capitalize_context.hpp"
#include "scintilla_text.hpp"
#include "uia_text.hpp"
#include "shorthand_template.hpp"
#include "secure_text.hpp"
#include "key_dispatch_policy.hpp"
#include <inputscope.h>
#include <textstor.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>
#include <memory>
#include <commctrl.h>
#include <richedit.h>
#pragma comment(lib, "comctl32.lib")

extern HINSTANCE g_hInst;

namespace vn_ime {

namespace {

static_assert(
    FUZZY_INPUT_FLAG_L_N ==
        core::ToFuzzyInputFlags(core::FuzzyInputFlag::LAndN) &&
    FUZZY_INPUT_FLAG_TR_CH ==
        core::ToFuzzyInputFlags(core::FuzzyInputFlag::TrAndCh) &&
    FUZZY_INPUT_FLAG_S_X ==
        core::ToFuzzyInputFlags(core::FuzzyInputFlag::SAndX) &&
    FUZZY_INPUT_FLAG_R_D_GI ==
        core::ToFuzzyInputFlags(core::FuzzyInputFlag::RAndDAndGi) &&
    FUZZY_INPUT_FLAG_HOI_NGA ==
        core::ToFuzzyInputFlags(core::FuzzyInputFlag::HookAndTilde));

ULONG AddComRef(std::atomic<ULONG>& ref_count) noexcept {
    return ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG ReleaseComRef(std::atomic<ULONG>& ref_count) noexcept {
    return ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
}

thread_local HHOOK g_msg_hook = nullptr;
thread_local HHOOK g_call_wnd_hook = nullptr;
thread_local HHOOK g_mouse_hook = nullptr;
thread_local VietnameseIME* g_ime_instance = nullptr;
thread_local bool g_in_hook = false;

void RemoveThreadCompositionHooks() noexcept {
    g_ime_instance = nullptr;
    const auto remove_hook = [](HHOOK& hook, const wchar_t* hook_name) {
        if (!hook) return;
        const HHOOK current = hook;
        if (::UnhookWindowsHookEx(current)) {
            hook = nullptr;
            return;
        }

        const DWORD error = ::GetLastError();
        if (error == ERROR_INVALID_HOOK_HANDLE) {
            hook = nullptr;
        }
        logger::LogFormat(
            logger::Level::Warning,
            L"Thread-local composition hook removal failed: hook=%s, error=%u, retained=%d",
            hook_name, error, hook ? 1 : 0);
    };
    remove_hook(g_msg_hook, L"get_message");
    remove_hook(g_call_wnd_hook, L"call_wnd_proc");
    remove_hook(g_mouse_hook, L"mouse");
}

struct TelegramResumeTimerRegistration {
    UINT_PTR timer_id = 0;
    VietnameseIME* owner = nullptr;
};

thread_local TelegramResumeTimerRegistration g_telegram_raw_replay_timer;
thread_local TelegramResumeTimerRegistration g_paced_synthetic_edit_timer;
thread_local TelegramResumeTimerRegistration g_excel_edit_entry_resume_timer;

// Long enough that the synthetic Backspaces are already in the queue ahead of
// it, short enough that the word is composing again before the next keystroke.
// WM_TIMER is delivered only once the queue is otherwise empty, so this is a
// floor rather than the actual wait.
inline constexpr UINT kExcelEditEntryResumeDelayMs = 10;
// A cell edit that has grown past a word is not the entry transition any more.
inline constexpr size_t kMaxExcelEditEntryResumeChars = 64;
// How long a capture may wait for Excel to name the new document. The two
// focus calls land microseconds apart; anything slower is a different event.
inline constexpr ULONGLONG kMaxExcelEditEntryResumeWaitMs = 1000;
// Excel moves the TSF focus to its cell editor two or three milliseconds after
// the keystroke that opened it. A document switch later than this is the user
// leaving the cell, not Excel finishing the one they are in.
inline constexpr ULONGLONG kExcelNativePrefixSwitchGraceMs = 200;

// A host that gives the service a composition also gives it an ITfMouseSink -
// advised inside StartComposition. The direct inline path has no composition, so
// it gets none, and a click that moves the caret (or starts a whole new text
// object) arrives as complete silence: the inline word simply runs on wherever
// the caret landed.
//
// GetAsyncKeyState's "pressed since my last call" bit cannot answer this in
// CorelDRAW - a drawing application polls the mouse continuously and drains the
// bit long before the next keystroke arrives. A WH_MOUSE hook scoped to the
// host's own UI thread - the thread this text service already runs on - does:
// it sees the button press whether or not the host tells TSF anything, touches
// no other process, and costs a switch statement per mouse message.
thread_local bool g_pointer_boundary_seen = false;
// Same mouse presses, read by the hotkey state machine instead - it needs its
// own copy because the inline-word logic consumes and clears the flag above.
thread_local bool g_hotkey_pointer_seen = false;
thread_local HHOOK g_pointer_boundary_hook = nullptr;
thread_local unsigned g_pointer_boundary_hook_refs = 0;

LRESULT CALLBACK PointerBoundaryHookProc(
    int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION) {
        switch (wParam) {
            case WM_LBUTTONDOWN:
            case WM_RBUTTONDOWN:
            case WM_MBUTTONDOWN:
            case WM_NCLBUTTONDOWN:
            case WM_NCRBUTTONDOWN:
            case WM_NCMBUTTONDOWN:
                g_pointer_boundary_seen = true;
                g_hotkey_pointer_seen = true;
                break;
            default:
                break;
        }
    }
    return ::CallNextHookEx(g_pointer_boundary_hook, code, wParam, lParam);
}

// USER_TIMER_MINIMUM. The delay barely matters - WM_TIMER's lowest-priority
// position in the queue is what guarantees the host has already consumed the
// previous key.
inline constexpr UINT kPacedSyntheticEditDelayMs = 10;
// Above this many queued records the timer has stopped keeping up - starved,
// not just behind - and the remainder goes out in one burst rather than
// lagging the caret without end. It was 64, 32 keys: a fast typist in MuMu
// could reach it with a few rewrites in a row, and the burst then had no gap at
// all. Folding a rewrite into the text still waiting
// (FoldRewriteIntoWaitingText) keeps one word to a Backspace run and a text
// run, so this many is several words behind.
inline constexpr size_t kMaxPacedSyntheticEditInputs = 512;
// How close is "close together" for the Backspace drop. Comfortably above the
// gap between two keys of one syllable, far below the pause between words.
inline constexpr ULONGLONG kSyntheticEditCrowdingWindowMs = 40;
// Minimum spacing between two synthetic bursts. Chosen from the CorelDRAW
// measurement described in BuildSelectionPrefixInputs: every correct rewrite
// had at least 12ms of separation, the median was 33ms, and every failure had
// 6ms or less. A timer cannot fire faster than the tick anyway, so this is a
// floor, not a promise - which is the right side to err on.
inline constexpr UINT kSyntheticBurstGapMs = 30;

inline constexpr UINT kTelegramRawReplayDelayMs = 16;

struct EditSessionDispatchResult {
    HRESULT sync_request_hr = E_FAIL;
    HRESULT sync_session_hr = E_FAIL;
    HRESULT async_request_hr = E_FAIL;
    HRESULT async_session_hr = E_FAIL;
    bool retried_async = false;
    bool deferred = false;

    [[nodiscard]] bool Accepted() const noexcept {
        const HRESULT request_hr = retried_async
            ? async_request_hr
            : sync_request_hr;
        const HRESULT session_hr = retried_async
            ? async_session_hr
            : sync_session_hr;
        return SUCCEEDED(request_hr) && SUCCEEDED(session_hr);
    }
};

EditSessionDispatchResult RequestEditSessionWithWordAsyncFallback(
    ITfContext* context,
    TfClientId client_id,
    ITfEditSession* session,
    DWORD sync_flags,
    bool is_word_app) {
    EditSessionDispatchResult result;
    if (!context || !session) {
        return result;
    }

    result.sync_request_hr = context->RequestEditSession(
        client_id, session, sync_flags, &result.sync_session_hr);
    const WordEditSessionDispatch policy = DecideWordEditSessionDispatch(
        is_word_app,
        SUCCEEDED(result.sync_request_hr),
        SUCCEEDED(result.sync_session_hr),
        result.sync_session_hr == TS_E_SYNCHRONOUS);
    if (policy != WordEditSessionDispatch::RetryAsync) {
        return result;
    }

    result.retried_async = true;
    const DWORD async_flags =
        (sync_flags & ~TF_ES_SYNC) | TF_ES_ASYNC;
    result.async_request_hr = context->RequestEditSession(
        client_id, session, async_flags, &result.async_session_hr);
    result.deferred = IsAcceptedWordAsyncEditSession(
        SUCCEEDED(result.async_request_hr),
        SUCCEEDED(result.async_session_hr)) &&
        result.async_session_hr == TF_S_ASYNC;
    return result;
}

void SecureEraseTelegramRawReplayPlan(
    std::vector<TelegramRawReplayKey>& plan) noexcept {
    if (!plan.empty()) {
        SecureZeroMemory(
            plan.data(), plan.size() * sizeof(TelegramRawReplayKey));
        plan.clear();
    }
}

struct HookGuard {
    HookGuard() { g_in_hook = true; }
    ~HookGuard() { g_in_hook = false; }
};

LRESULT CALLBACK MouseHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && g_ime_instance && !g_in_hook) {
        HookGuard guard;
        UINT uMsg = static_cast<UINT>(wParam);

        if (uMsg == WM_LBUTTONDOWN || uMsg == WM_RBUTTONDOWN || uMsg == WM_MBUTTONDOWN ||
            uMsg == 0x0246 || // WM_POINTERDOWN
            uMsg == WM_NCLBUTTONDOWN || uMsg == WM_NCRBUTTONDOWN) {
            logger::LogFormat(logger::Level::Info, L"MouseHookProc: Mouse message %u observed", uMsg);
            g_ime_instance->CommitActiveCompositionFromHook();
        }
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK CallWndProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && g_ime_instance && !g_in_hook) {
        HookGuard guard;
        CWPSTRUCT* msg = reinterpret_cast<CWPSTRUCT*>(lParam);
        UINT uMsg = msg->message;
        if (uMsg == WM_LBUTTONDOWN || uMsg == WM_RBUTTONDOWN || uMsg == WM_MBUTTONDOWN ||
            uMsg == 0x0246 || // WM_POINTERDOWN
            uMsg == WM_NCLBUTTONDOWN || uMsg == WM_NCRBUTTONDOWN ||
            uMsg == WM_LBUTTONUP || uMsg == 0x0247 || uMsg == WM_NCLBUTTONUP ||
            uMsg == WM_KILLFOCUS || uMsg == WM_MOUSEACTIVATE) {
            logger::LogFormat(logger::Level::Info, L"CallWndProc: Message %u observed", uMsg);
            g_ime_instance->CommitActiveCompositionFromHook();
        }
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK GetMessageHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && g_ime_instance && !g_in_hook) {
        HookGuard guard;
        MSG* msg = reinterpret_cast<MSG*>(lParam);
        if (msg) {
            const UINT uMsg = msg->message;
            if (uMsg == WM_LBUTTONDOWN || uMsg == WM_RBUTTONDOWN ||
                uMsg == WM_MBUTTONDOWN || uMsg == 0x0246 ||
                uMsg == WM_NCLBUTTONDOWN || uMsg == WM_NCRBUTTONDOWN ||
                uMsg == WM_LBUTTONUP || uMsg == 0x0247 ||
                uMsg == WM_NCLBUTTONUP) {
                logger::LogFormat(
                    logger::Level::Info,
                    L"GetMessageHookProc: Message %u observed", uMsg);
                g_ime_instance->CommitActiveCompositionFromHook();
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK InkscapeSubclassProc(
    HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
    [[maybe_unused]] UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* ime = reinterpret_cast<VietnameseIME*>(dwRefData);
    if (uMsg == WM_KEYDOWN || uMsg == WM_KEYUP || uMsg == WM_CHAR) {
        if (ime && ime->IsInkscapeKeySuppressed(wParam)) {
            return 0;
        }
    }
    return ::DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

void SecureEraseString(std::wstring& value) {
    if (!value.empty()) {
        SecureZeroMemory(value.data(), value.size() * sizeof(wchar_t));
        value.clear();
    }
}

// `text` with `last` after it, in a buffer sized for both. Grown by one, a
// string that is full moves to a larger buffer and frees the old one with the
// typed text still in it.
std::wstring WithLastChar(const std::wstring& text, wchar_t last) {
    std::wstring result;
    result.reserve(text.length() + 1);
    result.assign(text);
    result.push_back(last);
    return result;
}

class SensitiveWString final {
public:
    SensitiveWString() = default;
    SensitiveWString(const SensitiveWString&) = delete;
    SensitiveWString& operator=(const SensitiveWString&) = delete;

    ~SensitiveWString() {
        SecureEraseString(value);
    }

    std::wstring value;
};

class ClipboardReadScope final {
public:
    ClipboardReadScope() noexcept
        : opened_(::OpenClipboard(nullptr) != FALSE) {}

    ClipboardReadScope(const ClipboardReadScope&) = delete;
    ClipboardReadScope& operator=(const ClipboardReadScope&) = delete;

    ~ClipboardReadScope() {
        if (opened_) {
            ::CloseClipboard();
        }
    }

    [[nodiscard]] bool IsOpen() const noexcept {
        return opened_;
    }

private:
    bool opened_ = false;
};

class ClipboardGlobalLockScope final {
public:
    explicit ClipboardGlobalLockScope(HGLOBAL handle) noexcept
        : handle_(handle), data_(::GlobalLock(handle)) {}

    ClipboardGlobalLockScope(const ClipboardGlobalLockScope&) = delete;
    ClipboardGlobalLockScope& operator=(
        const ClipboardGlobalLockScope&) = delete;

    ~ClipboardGlobalLockScope() {
        if (data_) {
            ::GlobalUnlock(handle_);
        }
    }

    [[nodiscard]] const wchar_t* Data() const noexcept {
        return static_cast<const wchar_t*>(data_);
    }

private:
    HGLOBAL handle_ = nullptr;
    void* data_ = nullptr;
};

bool ReadUnicodeClipboardTextBounded(
    size_t max_chars, std::wstring& destination) {
    SecureEraseString(destination);

    ClipboardReadScope clipboard;
    if (!clipboard.IsOpen()) {
        return false;
    }

    const HANDLE clipboard_data = ::GetClipboardData(CF_UNICODETEXT);
    if (!clipboard_data) {
        return false;
    }

    const HGLOBAL global_data = static_cast<HGLOBAL>(clipboard_data);
    const SIZE_T byte_size = ::GlobalSize(global_data);
    if (byte_size < sizeof(wchar_t) ||
        byte_size % sizeof(wchar_t) != 0) {
        return false;
    }

    ClipboardGlobalLockScope locked(global_data);
    const wchar_t* const text = locked.Data();
    if (!text) {
        return false;
    }

    const size_t available_chars =
        static_cast<size_t>(byte_size / sizeof(wchar_t));
    const size_t scan_limit = available_chars <= max_chars
        ? available_chars
        : max_chars + 1;
    size_t length = 0;
    while (length < scan_limit && text[length] != L'\0') {
        ++length;
    }
    if (length == 0 || length == scan_limit || length > max_chars) {
        return false;
    }

    destination.assign(text, length);
    return true;
}

bool GenerateShorthandUuid(std::wstring& destination) {
    SecureEraseString(destination);
    GUID guid{};
    if (FAILED(::CoCreateGuid(&guid))) {
        return false;
    }

    wchar_t buffer[39] = {};
    const int written = ::StringFromGUID2(
        guid, buffer, static_cast<int>(std::size(buffer)));
    if (written != static_cast<int>(std::size(buffer)) ||
        buffer[0] != L'{' || buffer[37] != L'}') {
        SecureZeroMemory(buffer, sizeof(buffer));
        return false;
    }

    destination.assign(buffer + 1, 36);
    for (wchar_t& ch : destination) {
        ch = core::rules::ToLower(ch);
    }
    SecureZeroMemory(buffer, sizeof(buffer));
    return true;
}

bool MapShorthandTextCaseBounded(
    std::wstring_view source, DWORD map_flag, size_t max_chars,
    std::wstring& destination) {
    SecureEraseString(destination);
    if (source.empty()) {
        return true;
    }
    if (source.length() >
        static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return false;
    }

    const int source_length = static_cast<int>(source.length());
    const int required = ::LCMapStringEx(
        LOCALE_NAME_INVARIANT, map_flag,
        source.data(), source_length, nullptr, 0,
        nullptr, nullptr, 0);
    if (required <= 0 || static_cast<size_t>(required) > max_chars) {
        return false;
    }

    destination.resize(static_cast<size_t>(required));
    const int mapped = ::LCMapStringEx(
        LOCALE_NAME_INVARIANT, map_flag,
        source.data(), source_length, destination.data(), required,
        nullptr, nullptr, 0);
    if (mapped != required) {
        SecureEraseString(destination);
        return false;
    }
    return true;
}

void SecureEraseStringUtf8(std::string& value) {
    if (!value.empty()) {
        SecureZeroMemory(value.data(), value.size() * sizeof(char));
        value.clear();
    }
}

bool ConvertWideToUtf8(const std::wstring& source, std::string& destination) {
    SecureEraseStringUtf8(destination);
    if (source.empty() || source.length() > static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return source.empty();
    }

    const int source_length = static_cast<int>(source.length());
    const int required_length = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, source.data(), source_length,
        nullptr, 0, nullptr, nullptr);
    if (required_length <= 0) {
        return false;
    }

    destination.resize(static_cast<size_t>(required_length));
    const int converted_length = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, source.data(), source_length,
        destination.data(), required_length, nullptr, nullptr);
    if (converted_length != required_length) {
        SecureEraseStringUtf8(destination);
        return false;
    }
    return true;
}

bool ConvertUtf8ToWideBounded(
    std::string_view source, size_t max_chars, std::wstring& destination) {
    SecureEraseString(destination);
    if (source.empty() ||
        source.length() >
            static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return false;
    }
    const int source_length = static_cast<int>(source.length());
    const int required = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        source.data(), source_length, nullptr, 0);
    if (required <= 0 || static_cast<size_t>(required) > max_chars) {
        return false;
    }
    destination.resize(static_cast<size_t>(required));
    const int converted = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        source.data(), source_length, destination.data(), required);
    if (converted != required) {
        SecureEraseString(destination);
        return false;
    }
    return true;
}

bool IsSameComObject(IUnknown* left, IUnknown* right) noexcept {
    if (!left || !right) {
        return false;
    }

    ComPtr<IUnknown> left_identity;
    ComPtr<IUnknown> right_identity;
    if (FAILED(left->QueryInterface(IID_IUnknown,
                                     reinterpret_cast<void**>(left_identity.GetAddressOf()))) ||
        FAILED(right->QueryInterface(IID_IUnknown,
                                      reinterpret_cast<void**>(right_identity.GetAddressOf())))) {
        return false;
    }
    return left_identity.Get() == right_identity.Get();
}

// The host says its document holds only the text near the caret
// (TS_SS_TRANSITORY): Chromium and everything built on it, CorelDRAW.
bool IsTransitoryContext(ITfContext* pic) noexcept {
    if (!pic) {
        return false;
    }
    TF_STATUS status{};
    return SUCCEEDED(pic->GetStatus(&status)) &&
        (status.dwStaticFlags & TS_SS_TRANSITORY) != 0;
}

// The application has turned the keyboard off in this context, or says there is
// no field behind it: text services leave its keys alone.
bool ContextTurnsKeyboardOff(ITfContext* pic) noexcept {
    ComPtr<ITfCompartmentMgr> compartments;
    if (!pic ||
        FAILED(pic->QueryInterface(
            IID_ITfCompartmentMgr,
            reinterpret_cast<void**>(compartments.GetAddressOf()))) ||
        !compartments) {
        return false;
    }
    for (const GUID* id : {&GUID_COMPARTMENT_KEYBOARD_DISABLED,
                           &GUID_COMPARTMENT_EMPTYCONTEXT}) {
        ComPtr<ITfCompartment> compartment;
        if (FAILED(compartments->GetCompartment(
                *id, compartment.GetAddressOf())) || !compartment) {
            continue;
        }
        VARIANT value;
        ::VariantInit(&value);
        // S_FALSE and an empty value where it was never set.
        const bool on = SUCCEEDED(compartment->GetValue(&value)) &&
                        value.vt == VT_I4 && value.lVal != 0;
        ::VariantClear(&value);
        if (on) {
            return true;
        }
    }
    return false;
}

class SelectionUpdateScope {
public:
    explicit SelectionUpdateScope(bool& flag) noexcept
        : flag_(flag), previous_(flag) {
        flag_ = true;
    }

    ~SelectionUpdateScope() noexcept {
        flag_ = previous_;
    }

    SelectionUpdateScope(const SelectionUpdateScope&) = delete;
    SelectionUpdateScope& operator=(const SelectionUpdateScope&) = delete;

private:
    bool& flag_;
    bool previous_;
};

template <typename T>
void SecureEraseVector(std::vector<T>& value) {
    if (!value.empty()) {
        SecureZeroMemory(value.data(), value.size() * sizeof(T));
        value.clear();
    }
}

bool TryGetVerifiedTsfTextImmediatelyBeforeCaret(
    TfEditCookie ec,
    ITfRange* caret_range,
    std::wstring_view expected_display,
    ComPtr<ITfRange>& verified_range) {
    verified_range.Reset();
    if (!caret_range || expected_display.empty() ||
        expected_display.length() > kMaxCommitUndoDisplayChars ||
        expected_display.length() >
            static_cast<size_t>((std::numeric_limits<LONG>::max)())) {
        return false;
    }

    BOOL is_empty = FALSE;
    if (FAILED(caret_range->IsEmpty(ec, &is_empty)) || !is_empty) {
        return false;
    }

    if (FAILED(caret_range->Clone(verified_range.GetAddressOf())) ||
        !verified_range) {
        return false;
    }
    verified_range->Collapse(ec, TF_ANCHOR_END);

    const LONG expected_shift =
        -static_cast<LONG>(expected_display.length());
    LONG shifted = 0;
    if (FAILED(verified_range->ShiftStart(
            ec, expected_shift, &shifted, nullptr)) ||
        shifted != expected_shift) {
        return false;
    }

    std::vector<wchar_t> current_text(
        expected_display.length() + 1, L'\0');
    ULONG fetched = 0;
    const HRESULT hr = verified_range->GetText(
        ec, 0, current_text.data(),
        static_cast<ULONG>(expected_display.length()), &fetched);
    bool matches = false;
    if (SUCCEEDED(hr) && fetched == expected_display.length()) {
        const std::wstring_view current_view(
            current_text.data(), static_cast<size_t>(fetched));
        const auto verified = FindVerifiedTextBeforeCaret(
            current_view, current_view.length(), expected_display);
        matches = verified && verified->start == 0 &&
            verified->end == current_view.length();
    }
    SecureEraseVector(current_text);
    if (!matches) {
        verified_range.Reset();
    }
    return matches;
}

bool VerifyTsfTextImmediatelyBeforeCaret(
    TfEditCookie ec,
    ITfRange* caret_range,
    std::wstring_view expected_display) {
    ComPtr<ITfRange> verified_range;
    return TryGetVerifiedTsfTextImmediatelyBeforeCaret(
        ec, caret_range, expected_display, verified_range);
}

bool ReadBoundedTsfTextBeforeCaret(
    TfEditCookie ec,
    ITfRange* caret_range,
    size_t max_chars,
    std::wstring& text,
    bool& truncated_left) {
    SecureEraseString(text);
    truncated_left = false;
    if (!caret_range || max_chars == 0 ||
        max_chars > kMaxCommitUndoDisplayChars ||
        max_chars > static_cast<size_t>((std::numeric_limits<LONG>::max)())) {
        return false;
    }

    ComPtr<ITfRange> read_range;
    ComPtr<ITfContext> context;
    if (SUCCEEDED(caret_range->GetContext(context.GetAddressOf())) && context) {
        ComPtr<ITfRange> doc_range;
        if (SUCCEEDED(context->GetStart(ec, doc_range.GetAddressOf())) && doc_range) {
            if (SUCCEEDED(doc_range->ShiftEndToRange(ec, caret_range, TF_ANCHOR_END)) &&
                SUCCEEDED(doc_range->Collapse(ec, TF_ANCHOR_END))) {
                read_range = std::move(doc_range);
            }
        }
    }
    if (!read_range) {
        if (FAILED(caret_range->Clone(read_range.GetAddressOf())) || !read_range ||
            FAILED(read_range->Collapse(ec, TF_ANCHOR_END))) {
            return false;
        }
    }

    LONG shifted = 0;
    const LONG requested = -static_cast<LONG>(max_chars);
    if (FAILED(read_range->ShiftStart(
            ec, requested, &shifted, nullptr)) || shifted > 0) {
        return false;
    }
    const size_t available = static_cast<size_t>(-shifted);
    truncated_left = shifted == requested;
    if (available == 0) {
        return false;
    }

    std::vector<wchar_t> buffer(available + 1, L'\0');
    ULONG fetched = 0;
    const HRESULT hr = read_range->GetText(
        ec, 0, buffer.data(), static_cast<ULONG>(available), &fetched);
    const bool success = SUCCEEDED(hr) && fetched > 0;
    if (success) {
        text.assign(buffer.data(), fetched);
    }
    SecureEraseVector(buffer);
    return success;
}

std::wstring ReadImmediatePreviousTokenFromTsf(
    TfEditCookie ec,
    ITfRange* caret_range,
    std::wstring_view current_token) {
    std::wstring suffix;
    bool truncated_left = false;
    constexpr size_t kMaxFuzzyPairChars =
        2 * core::kMaxFuzzyInputTokenLength + 1;
    if (!ReadBoundedTsfTextBeforeCaret(
            ec, caret_range, kMaxFuzzyPairChars, suffix,
            truncated_left)) {
        return {};
    }

    const auto previous = core::ExtractImmediatePreviousToken(
        suffix, current_token, truncated_left);
    std::wstring result = previous
        ? std::wstring(*previous)
        : std::wstring{};
    SecureEraseString(suffix);
    return result;
}

void SecureEraseBuffer(wchar_t* buffer, size_t count) {
    if (buffer && count > 0) {
        SecureZeroMemory(buffer, count * sizeof(wchar_t));
    }
}

// Runs `erase` when the scope ends, whichever return leaves it: for the copies
// of a document's text that a function holds across many early returns, where
// one missed return is one copy freed with the text still in it.
//
//     const ErasedOnExit erase_copies([&] { SecureEraseString(window); });
template <typename Erase>
class ErasedOnExit final {
public:
    explicit ErasedOnExit(Erase erase) noexcept : erase_(std::move(erase)) {}
    ~ErasedOnExit() { erase_(); }
    ErasedOnExit(const ErasedOnExit&) = delete;
    ErasedOnExit& operator=(const ErasedOnExit&) = delete;

private:
    Erase erase_;
};

bool IsValidCompositionChar(wchar_t ch, core::InputMethod method) {
    if (method == core::InputMethod::Telex || method == core::InputMethod::SimpleTelex) {
        return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z');
    } else if (method == core::InputMethod::VNI) {
        return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9');
    }
    return false;
}

bool IsReconversionKey(wchar_t ch, core::InputMethod method) {
    if (core::rules::IsToneKey(ch, method)) return true;
    wchar_t lch = core::rules::ToLower(ch);
    if (method == core::InputMethod::Telex || method == core::InputMethod::SimpleTelex) {
        return (lch == L'w');
    } else if (method == core::InputMethod::VNI) {
        return (lch == L'6' || lch == L'7' || lch == L'8' || lch == L'9');
    }
    return false;
}

bool IsAutoCapWhitespace(wchar_t ch) noexcept {
    return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
}

bool IsSentenceEndPunctuation(wchar_t ch) noexcept {
    return ch == L'.' || ch == L'?' || ch == L'!';
}

bool IsPasswordInputScope(InputScope scope) noexcept {
    return scope == IS_PASSWORD ||
           scope == IS_NUMERIC_PASSWORD ||
           scope == IS_NUMERIC_PIN ||
           scope == IS_ALPHANUMERIC_PIN ||
           scope == IS_ALPHANUMERIC_PIN_SET;
}

bool IsEnterReplayInputScope(InputScope scope) noexcept {
    return scope == IS_SEARCH ||
           scope == IS_SEARCH_INCREMENTAL ||
           scope == IS_URL ||
           scope == IS_FILE_FULLFILEPATH ||
           scope == IS_FILE_FILENAME;
}

bool GetForegroundGuiThreadInfo(GUITHREADINFO* info) noexcept {
    if (!info) return false;
    HWND foreground = ::GetForegroundWindow();
    if (!foreground) return false;

    DWORD thread_id = ::GetWindowThreadProcessId(foreground, nullptr);
    if (thread_id == 0) return false;

    info->cbSize = sizeof(*info);
    return ::GetGUIThreadInfo(thread_id, info) != FALSE;
}

HWND GetBestFocusWindow() noexcept {
    HWND hwnd = ::GetFocus();
    if (hwnd) return hwnd;

    GUITHREADINFO info{};
    if (GetForegroundGuiThreadInfo(&info)) {
        if (info.hwndFocus) return info.hwndFocus;
        if (info.hwndCaret) return info.hwndCaret;
        if (info.hwndActive) return info.hwndActive;
    }

    return ::GetForegroundWindow();
}

// The process of the window that keys sent now would reach. SendInput delivers
// to the focus of the foreground thread, and this thread's own GetFocus() can
// still name the old window while a switch is under way. 0 when the foreground
// cannot be read.
DWORD SendInputTargetProcessId() noexcept {
    GUITHREADINFO info{};
    if (!GetForegroundGuiThreadInfo(&info)) return 0;
    const HWND target = info.hwndFocus ? info.hwndFocus : info.hwndActive;
    if (!target) return 0;
    DWORD process_id = 0;
    ::GetWindowThreadProcessId(target, &process_id);
    return process_id;
}

std::wstring GetClassNameOrEmpty(HWND hwnd) {
    if (!hwnd) return L"";
    wchar_t class_name[128] = {0};
    if (::GetClassNameW(hwnd, class_name, static_cast<int>(std::size(class_name))) == 0) {
        return L"";
    }
    return class_name;
}

bool ClassNameEquals(HWND hwnd, const wchar_t* expected) {
    if (!hwnd || !expected) return false;
    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    return _wcsicmp(class_name.c_str(), expected) == 0;
}

// A window of this process. GetBestFocusWindow falls back to the foreground
// thread's focus when this thread has none, and during a switch that is another
// program's window. Scintilla's messages sit above WM_USER, so Windows passes
// their pointers across unchanged: an SCI_REPLACESEL sent there would have
// Notepad++ read this process's address as one of its own.
bool IsOwnProcessWindow(HWND hwnd) noexcept {
    if (!hwnd) return false;
    DWORD process_id = 0;
    ::GetWindowThreadProcessId(hwnd, &process_id);
    return process_id == ::GetCurrentProcessId();
}

bool IsOwnScintillaWindow(HWND hwnd) {
    return IsOwnProcessWindow(hwnd) && ClassNameEquals(hwnd, L"Scintilla");
}

bool WindowOrAncestorHasClass(HWND hwnd, const wchar_t* expected) {
    for (HWND current = hwnd; current != nullptr; current = ::GetParent(current)) {
        if (ClassNameEquals(current, expected)) {
            return true;
        }
    }
    return false;
}

// The Visual Basic editor is not a spreadsheet, and it is not its own process.
//
// Alt+F11 opens it inside EXCEL.EXE - the same process, a different top-level
// window - so every rule Neokey keys on the process name reaches it. Excel has
// about twenty of those, all written for the grid and the formula bar: the
// formula session state machine, the edit-entry resume, the refusal to read
// surrounding text. None of them describes a code editor, and the report that
// found this was a composition box appearing in the corner of the screen
// instead of the text caret.
//
// The frame class is the same in Word and PowerPoint, so this identifies the
// editor rather than Excel's copy of it. Everything inside belongs to it: the
// code pane is VbaWindow, the Properties value box is a plain Edit, and the
// Immediate window is another child again - walking to the frame catches all
// of them without naming each one.
//
//   VBA editor   VbaWindow < MDIClient < wndclass_desked_gsk
//   spreadsheet  EXCEL7    < XLDESK    < XLMAIN
bool IsVbaEditorWindow(HWND hwnd) {
    return WindowOrAncestorHasClass(hwnd, L"wndclass_desked_gsk");
}

// Office's own command surfaces (the ribbon, task panes) are NetUI, and their
// text boxes sit under NetUIHWND:
//
//   font box     RICHEDIT60W < NetUICtrlNotifySink < NetUIHWND < NUIPane
//                  < MsoWorkPane < MsoCommandBar < EXCEL2 < XLMAIN
//   cell editor  EXCEL6 < XLDESK < XLMAIN
//
// Not a cell either. Excel's font box completes a font name as it is typed:
// "t" became "Times New Roman" with "imes New Roman" selected. The cell-entry
// handshake's Backspace then took the selection rather than the "t", so "tim"
// came out "Ttim".
bool IsOfficeNetUiWindow(HWND hwnd) {
    return WindowOrAncestorHasClass(hwnd, L"NetUIHWND");
}

// Whether a Delete sent ahead of taking a word back from a completing box can
// only remove a suggestion. Either the box has text selected - its suggestion,
// after the caret - or the caret is at the end, where nothing else stands and
// a suggestion still on its way is where it will land. With the caret in the
// middle of text and nothing selected, a Delete would eat a character of the
// user's, so none is sent.
bool DeleteClearsOnlySuggestion(HWND hwnd) {
    if (!hwnd) {
        return false;
    }
    DWORD start = 0;
    DWORD end = 0;
    ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&start),
                   reinterpret_cast<LPARAM>(&end));
    if (start != end) {
        return true;
    }
    const int length = ::GetWindowTextLengthW(hwnd);
    return length >= 0 && end == static_cast<DWORD>(length);
}

bool IsExplorerNativeSurfaceWindow(HWND hwnd) {
    if (!hwnd) return false;

    // The file list lives below SHELLDLL_DefView. Keep it completely native so
    // Explorer's type-to-select handles keys like "d" without a TSF composition.
    if (WindowOrAncestorHasClass(hwnd, L"SHELLDLL_DefView")) {
        return true;
    }

    if (ClassNameEquals(hwnd, L"SysListView32") ||
        ClassNameEquals(hwnd, L"UIItemsView") ||
        ClassNameEquals(hwnd, L"SysTreeView32") ||
        ClassNameEquals(hwnd, L"NamespaceTreeControl")) {
        return true;
    }

    // Everything above is a Windows shell class. These two are not: they are
    // FileSmash, a third-party file manager, and its file list wants the same
    // treatment for the same reason - typing a letter there jumps to a file and
    // must not open a composition.
    //
    // The root window is listed as well because that is what holds the focus
    // before anything has been clicked, and a letter typed then still means
    // "jump to a file". Listing a root window is only safe because the caller
    // drops the native treatment whenever a Win32 Edit has the focus (see
    // ShouldTreatShellSurfaceAsNative), which is what keeps the rename box and
    // the address bar typing Vietnamese.
    //
    // Deliberately the only program named here. Naming every file manager in
    // turn is how this list would rot, so the settings window carries a class
    // list for the next one; see NativeSurfaceClasses.
    if (ClassNameEquals(hwnd, L"FileSmashDetailsView") ||
        ClassNameEquals(hwnd, L"FileSmashWindow")) {
        return true;
    }

    return false;
}

// Outside everything an EDIT control acts on - below 0x20 it handles only
// Backspace, Tab, Line Feed and Return - so it changes no text and moves no
// caret. It exists only to be a WM_CHAR, because that is the single message the
// shell's suggestion list listens to.
constexpr wchar_t kSuggestionRefreshChar = 0x000E;

// The box the user is typing into, if it is one that carries a suggestion list.
HWND FindShellSuggestionSurfaceEdit() {
    HWND focus = GetBestFocusWindow();
    if (!focus) {
        return nullptr;
    }
    const std::wstring focus_class = GetClassNameOrEmpty(focus);
    for (HWND frame = focus; frame != nullptr; frame = ::GetParent(frame)) {
        if (vn_ime::IsShellSuggestionSurfaceClass(
                focus_class, GetClassNameOrEmpty(frame))) {
            return focus;
        }
    }
    return nullptr;
}

// Says "look at the text again" without touching the text. A TSF edit is
// invisible to the suggestion list, so without this the list answers the
// keystroke before last, and the name has to be typed out nearly in full before
// the file it names shows up underneath it.
void RefreshShellSuggestionList() {
    HWND edit = FindShellSuggestionSurfaceEdit();
    if (!edit) {
        return;
    }
    ::PostMessageW(edit, WM_CHAR,
                   static_cast<WPARAM>(kSuggestionRefreshChar),
                   1 | (static_cast<LPARAM>(kSuggestionRefreshChar) << 16));
}

// Keys that leave different text behind them. Enter, Tab and Escape are the
// three that would otherwise qualify by producing a character, and all three
// mean something to an open suggestion list, so they are named out.
bool IsTextChangingKey(WPARAM vk) noexcept {
    if (vk == VK_BACK || vk == VK_DELETE) {
        return true;
    }
    if (vk == VK_RETURN || vk == VK_TAB || vk == VK_ESCAPE) {
        return false;
    }
    return ::MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_CHAR) != 0;
}

// For a raw-key replay: whether a digit goes out with Shift on the keyboard
// Neokey is typing on (AZERTY - see keyboard_layouts.hpp).
bool ReplayDigitsNeedShift(bool caps_lock_on) noexcept {
    return vn_ime::DigitsNeedShift(
        ::GetKeyboardLayout(0), caps_lock_on,
        [](UINT virtual_key, UINT scan, const BYTE* state, LPWSTR buffer,
           int buffer_size, UINT flags, HKL layout) {
            return ::ToUnicodeEx(virtual_key, scan, state, buffer,
                                 buffer_size, flags, layout);
        });
}

// OnKeyDown leaves by a great many returns and the list has to be told on every
// one of them, so the message goes out on the way out rather than at each exit.
struct ShellSuggestionRefreshOnExit {
    bool armed;
    explicit ShellSuggestionRefreshOnExit(bool arm) noexcept : armed(arm) {}
    ShellSuggestionRefreshOnExit(const ShellSuggestionRefreshOnExit&) = delete;
    ShellSuggestionRefreshOnExit& operator=(
        const ShellSuggestionRefreshOnExit&) = delete;
    ~ShellSuggestionRefreshOnExit() {
        if (armed) {
            RefreshShellSuggestionList();
        }
    }
};

// The same arrangement for anything else a key sink does on every way out.
template <typename Fn>
class RunOnExit {
public:
    explicit RunOnExit(Fn fn) noexcept : fn_(std::move(fn)) {}
    RunOnExit(const RunOnExit&) = delete;
    RunOnExit& operator=(const RunOnExit&) = delete;
    ~RunOnExit() { fn_(); }

private:
    Fn fn_;
};

bool IsSingleLineWin32EditWindow(HWND hwnd) {
    if (!ClassNameEquals(hwnd, L"Edit")) {
        return false;
    }

    LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & ES_MULTILINE) != 0 || (style & ES_PASSWORD) != 0) {
        return false;
    }

    DWORD_PTR password_char = 0;
    if (::SendMessageTimeoutW(hwnd,
                              EM_GETPASSWORDCHAR,
                              0,
                              0,
                              SMTO_ABORTIFHUNG | SMTO_BLOCK,
                              50,
                              &password_char) == 0) {
        return false;
    }

    return password_char == 0;
}

bool IsKeyDown(int vk) noexcept {
    return (::GetKeyState(vk) & 0x8000) != 0;
}

bool HasAltOrWinModifier() noexcept {
    return IsKeyDown(VK_MENU) || IsKeyDown(VK_LWIN) || IsKeyDown(VK_RWIN);
}

bool HasTextShortcutModifier() noexcept {
    return IsKeyDown(VK_CONTROL) || HasAltOrWinModifier();
}

HotkeyKey ClassifyHotkeyKey(WPARAM wParam) noexcept {
    if (wParam == VK_CONTROL || wParam == VK_LCONTROL ||
        wParam == VK_RCONTROL) {
        return HotkeyKey::Control;
    }
    if (wParam == VK_SHIFT || wParam == VK_LSHIFT ||
        wParam == VK_RSHIFT) {
        return HotkeyKey::Shift;
    }
    return wParam == 'Z' ? HotkeyKey::Z : HotkeyKey::Other;
}

HotkeyModifiers ReadHotkeyModifiers() noexcept {
    const bool control_down = IsKeyDown(VK_CONTROL);
    const bool shift_down = IsKeyDown(VK_SHIFT);
    // With neither modifier held there is no chord in progress, so whatever the
    // mouse did belongs to the past and must not taint the next one.
    if (!control_down && !shift_down) {
        g_hotkey_pointer_seen = false;
    }
    return {
        IsKeyDown(VK_MENU),
        control_down,
        shift_down,
        g_hotkey_pointer_seen,
    };
}

bool IsHorizontalCaretNavigationKey(WPARAM wParam) noexcept {
    if (wParam != VK_LEFT && wParam != VK_RIGHT) {
        return false;
    }
    return !HasAltOrWinModifier();
}

// Arrows, Home/End, PageUp/PageDown and Insert/Delete live on the extended half
// of the keyboard. Injecting one without KEYEVENTF_EXTENDEDKEY leaves lParam
// claiming the numeric keypad, and a host that tells the two apart reads a
// replayed Left arrow as numpad-4.
bool IsExtendedVirtualKey(WORD vk) noexcept {
    switch (vk) {
        case VK_LEFT:
        case VK_RIGHT:
        case VK_UP:
        case VK_DOWN:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_INSERT:
        case VK_DELETE:
        case VK_RCONTROL:
        case VK_RMENU:
        case VK_NUMLOCK:
        case VK_DIVIDE:
            return true;
        default:
            return false;
    }
}

// Delete is not a caret key, but it acts on the document the same way. Handed
// straight to the host it can reach the text before the characters the service
// is still injecting - and then it deletes the wrong one.
bool IsForwardDeleteKey(WPARAM wParam) noexcept {
    return wParam == VK_DELETE && !HasAltOrWinModifier();
}

// The letter without its marks, in lower case: ì is i, Đ is d.
wchar_t BaseLetterOf(wchar_t c) {
    core::rules::VowelData vowel{};
    if (core::rules::GetVowelData(c, vowel)) {
        return vowel.base;
    }
    const wchar_t lower = core::rules::ToLower(c);
    return lower == L'đ' ? L'd' : lower;
}

bool IsCaretNavigationKey(WPARAM wParam) noexcept {
    if (wParam == VK_LEFT || wParam == VK_RIGHT || wParam == VK_UP || wParam == VK_DOWN ||
        wParam == VK_HOME || wParam == VK_END || wParam == VK_PRIOR || wParam == VK_NEXT) {
        return !HasAltOrWinModifier();
    }
    return false;
}


HWND GetContextViewWindow(ITfContext* pic) {
    if (!pic) return nullptr;

    ComPtr<ITfContextView> view;
    if (FAILED(pic->GetActiveView(view.GetAddressOf())) || !view) {
        return nullptr;
    }

    HWND hwnd = nullptr;
    if (FAILED(view->GetWnd(&hwnd))) {
        return nullptr;
    }
    return hwnd;
}

const wchar_t* ExplorerFocusKindName(int kind) noexcept {
    switch (kind) {
        case 0: return L"NotExplorer";
        case 1: return L"NativeSurface";
        case 2: return L"Win32Edit";
        case 3: return L"TsfTextInput";
        default: return L"Unknown";
    }
}


bool HasSentenceBoundaryBeforeCaret(std::wstring_view preceding_text) {
    if (preceding_text.empty() || !IsAutoCapWhitespace(preceding_text.back())) {
        return false;
    }

    size_t idx = preceding_text.find_last_not_of(L" \t\r\n");
    if (idx == std::wstring_view::npos) {
        return false;
    }

    return IsSentenceEndPunctuation(preceding_text[idx]);
}

// Asks the host what precedes the caret. A host that cannot answer reports
// Unknown rather than "no sentence boundary": applications reached through the
// IMM32 bridge (Qt hosts such as Telegram Desktop and Viber) get a transitory
// document holding only the composition, so every read here comes back empty
// and the answer has to come from somewhere else.
auto_capitalize::HostProbe ProbeAutoCapitalizeAtRange(
    TfEditCookie ec, ITfRange* range) {
    using auto_capitalize::HostProbe;
    if (!range) return HostProbe::Unknown;

    ComPtr<ITfRange> context_range;
    if (FAILED(range->Clone(context_range.GetAddressOf())) || !context_range) {
        return HostProbe::Unknown;
    }

    context_range->Collapse(ec, TF_ANCHOR_START);
    LONG shifted = 0;
    context_range->ShiftStart(ec, -20, &shifted, nullptr);
    if (shifted == 0) {
        return HostProbe::Unknown;
    }

    wchar_t buf[32] = {0};
    ULONG fetched = 0;
    if (FAILED(context_range->GetText(ec, 0, buf, 31, &fetched)) || fetched == 0) {
        SecureEraseBuffer(buf, 32);
        return HostProbe::Unknown;
    }

    std::wstring_view preceding_text(buf, fetched);
    const bool result = HasSentenceBoundaryBeforeCaret(preceding_text);
    SecureEraseBuffer(buf, 32);
    return result ? HostProbe::SentenceStart : HostProbe::NotSentenceStart;
}

bool ShouldAutoCapitalizeAtFocusedControl() {
    HWND hwnd = GetBestFocusWindow();
    if (!hwnd || !IsOwnProcessWindow(hwnd)) return false;

    wchar_t class_name[64] = {0};
    if (::GetClassNameW(hwnd, class_name, 64) == 0) {
        return false;
    }

    // Notepad++ edits text through Scintilla. Some Scintilla/TSF paths do not
    // expose preceding text reliably via ITfRange, so read the byte before caret
    // through Scintilla's native messages. This only checks ASCII punctuation.
    if (_wcsicmp(class_name, L"Scintilla") == 0) {
        constexpr UINT SCI_GETCHARAT = 2007;
        constexpr UINT SCI_GETCURRENTPOS = 2008;

        LRESULT pos = ::SendMessageW(hwnd, SCI_GETCURRENTPOS, 0, 0);
        if (pos <= 0) return false;

        bool saw_trailing_space = false;
        for (LRESULT i = pos - 1; i >= 0 && i >= pos - 32; --i) {
            LRESULT ch = ::SendMessageW(hwnd, SCI_GETCHARAT, static_cast<WPARAM>(i), 0);
            if (ch == 0) break;
            if (IsAutoCapWhitespace(static_cast<wchar_t>(ch))) {
                saw_trailing_space = true;
                continue;
            }
            return saw_trailing_space && IsSentenceEndPunctuation(static_cast<wchar_t>(ch));
        }
    }

    return false;
}

} // namespace


// Maps REG_VAL_COMPOSITION_UNDERLINE to the TSF line style. Vietnamese has
// no conversion step to point at, so the underline is purely cosmetic and
// off by default; TF_LS_NONE is still handed out (rather than no attribute)
// because hosts such as Chromium and Word fall back to their own default
// composition underline when the range carries no display attribute.
inline TF_DA_LINESTYLE CompositionLineStyleFromConfig(DWORD composition_underline) noexcept {
    switch (NormalizeCompositionUnderlineValue(composition_underline)) {
        case kCompositionUnderlineDotted:
            return TF_LS_DOT;
        case kCompositionUnderlineSolid:
            return TF_LS_SOLID;
        default:
            return TF_LS_NONE;
    }
}

class VietnameseDisplayAttributeInfo : public ITfDisplayAttributeInfo {
public:
    explicit VietnameseDisplayAttributeInfo(TF_DA_LINESTYLE line_style) noexcept
        : ref_count_(1), line_style_(line_style) {
        ClassFactory::IncrementActiveObjects();
    }
    virtual ~VietnameseDisplayAttributeInfo() noexcept {
        ClassFactory::DecrementActiveObjects();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfDisplayAttributeInfo) {
            *ppv = static_cast<ITfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return AddComRef(ref_count_); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG count = ReleaseComRef(ref_count_);
        if (count == 0) delete this;
        return count;
    }

    STDMETHODIMP GetGUID(GUID* pguid) override {
        if (!pguid) return E_INVALIDARG;
        *pguid = GUID_VietnameseDisplayAttribute;
        return S_OK;
    }

    STDMETHODIMP GetDescription(BSTR* pbstrDesc) override {
        if (!pbstrDesc) return E_INVALIDARG;
        *pbstrDesc = SysAllocString(L"Vietnamese IME Display Attribute");
        return *pbstrDesc ? S_OK : E_OUTOFMEMORY;
    }

    STDMETHODIMP GetAttributeInfo(TF_DISPLAYATTRIBUTE* pda) override {
        if (!pda) return E_INVALIDARG;
        pda->crText.type = TF_CT_NONE;
        pda->crBk.type = TF_CT_NONE;
        pda->lsStyle = line_style_;
        pda->fBoldLine = FALSE;
        pda->crLine.type = TF_CT_NONE;
        pda->bAttr = TF_ATTR_INPUT;
        logger::LogFormat(logger::Level::Info,
            L"VietnameseDisplayAttributeInfo::GetAttributeInfo: returned lsStyle=%d",
            static_cast<int>(line_style_));
        return S_OK;
    }

    STDMETHODIMP SetAttributeInfo(const TF_DISPLAYATTRIBUTE*) override { return E_NOTIMPL; }
    STDMETHODIMP Reset() override { return S_OK; }

private:
    std::atomic<ULONG> ref_count_;
    TF_DA_LINESTYLE line_style_;
};

class VietnameseEnumDisplayAttributeInfo : public IEnumTfDisplayAttributeInfo {
public:
    explicit VietnameseEnumDisplayAttributeInfo(TF_DA_LINESTYLE line_style) noexcept
        : ref_count_(1), line_style_(line_style) {
        ClassFactory::IncrementActiveObjects();
    }
    virtual ~VietnameseEnumDisplayAttributeInfo() noexcept {
        ClassFactory::DecrementActiveObjects();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IEnumTfDisplayAttributeInfo) {
            *ppv = static_cast<IEnumTfDisplayAttributeInfo*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return AddComRef(ref_count_); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG count = ReleaseComRef(ref_count_);
        if (count == 0) delete this;
        return count;
    }

    STDMETHODIMP Clone(IEnumTfDisplayAttributeInfo** ppEnum) override {
        if (!ppEnum) return E_INVALIDARG;
        auto* const copy =
            new (std::nothrow) VietnameseEnumDisplayAttributeInfo(line_style_);
        if (copy) {
            copy->index_ = index_;
        }
        *ppEnum = copy;
        return copy ? S_OK : E_OUTOFMEMORY;
    }

    STDMETHODIMP Next(ULONG celt, ITfDisplayAttributeInfo** rgelt, ULONG* pceltFetched) override {
        if (!rgelt || (!pceltFetched && celt != 1)) return E_INVALIDARG;
        if (pceltFetched) *pceltFetched = 0;
        
        if (celt > 0 && index_ == 0) {
            rgelt[0] = new (std::nothrow) VietnameseDisplayAttributeInfo(line_style_);
            if (!rgelt[0]) return E_OUTOFMEMORY;
            index_ = 1;
            if (pceltFetched) *pceltFetched = 1;
            return celt == 1 ? S_OK : S_FALSE;
        }
        return celt == 0 ? S_OK : S_FALSE;
    }

    STDMETHODIMP Reset() override {
        index_ = 0;
        return S_OK;
    }

    STDMETHODIMP Skip(ULONG celt) override {
        const ULONG left = 1 - index_;
        index_ += (std::min)(celt, left);
        return celt <= left ? S_OK : S_FALSE;
    }

private:
    std::atomic<ULONG> ref_count_;
    TF_DA_LINESTYLE line_style_;
    ULONG index_ = 0;
};

constexpr size_t kReconversionContextChars = 32;
constexpr size_t kReconversionMaxSelectedChars = 64;

struct ResolvedReconversionTarget {
    ComPtr<ITfRange> range;
    std::wstring word;
    core::rules::ReconversionSpan span;
    // The host handed back nothing at all around the caret - no text to the
    // left, none selected, none to the right. On a host with a real text store
    // that means an empty field; on one whose store is a stub it means the
    // store does not describe what the control is actually showing. Which of
    // the two it is only becomes clear next to the control's own text length,
    // so the finding is reported rather than judged here.
    bool host_reported_no_text = false;
    // All three reads succeeded and at least one of them held text: the store
    // describes what is on screen. Unlike host_reported_no_text this can only
    // be true of a working store, so it settles the question for the host.
    bool host_described_text = false;
    // What was read before the selection, up to kReconversionContextChars, and
    // whether nothing anybody typed was read after it. See
    // vn_ime::NothingTypedIn and TransitoryRewriteAllowed.
    size_t chars_before_caret = 0;
    bool nothing_typed_after = false;
};

struct ResolvedBrowserUrlToken {
    ComPtr<ITfRange> range;
    std::wstring token;
    // The character in front of the word, 0 when there is none in reach. A
    // word after a dot or a slash is the rest of an address; see
    // core::kAddressSeparators.
    wchar_t before_token = 0;
    // The caret follows a dot, and `token` is the word before it with the dot:
    // "dóc." - see core::BuildBrowserUrlDottedWordCandidate.
    bool ends_with_dot = false;
    // The address bar had filled in the rest of an address and selected it.
    // Writing over that span through the text store does not survive in the
    // omnibox - it is the browser's own text, put there and taken away again
    // outside the store - so the word is retyped instead and `range` is left
    // empty.
    bool had_suggestion = false;
};

// The address bar fills in the rest of a likely address after a few letters and
// selects what it added. That selection belongs to the browser, not the user -
// the next keystroke was always going to replace it - so it must not stop a tone
// key from reaching the letters in front of it, which is what left "go" and a
// tone key as "go4" with the suggestion gone.
//
// Read as a suggestion only when it runs to the end of the text. A filled-in one
// always does; a selection the user made rarely does, and one that does cannot
// be told apart from a suggestion anyway.
constexpr size_t kMaxBrowserUrlSuggestionChars = 512;

bool ReadBrowserUrlSuggestion(
    TfEditCookie ec, ITfRange* selection_range, std::wstring* text) {
    ComPtr<ITfRange> probe;
    if (FAILED(selection_range->Clone(probe.GetAddressOf())) || !probe) {
        return false;
    }
    if (FAILED(probe->Collapse(ec, TF_ANCHOR_END))) {
        return false;
    }
    LONG shifted = 0;
    if (FAILED(probe->ShiftEnd(ec, 1, &shifted, nullptr)) || shifted != 0) {
        // Something follows the selection, so it is not a suggestion.
        return false;
    }

    std::array<wchar_t, kMaxBrowserUrlSuggestionChars> buffer{};
    ULONG fetched = 0;
    const HRESULT hr = selection_range->GetText(
        ec, 0, buffer.data(), static_cast<ULONG>(buffer.size()), &fetched);
    if (FAILED(hr) || fetched == 0 || fetched >= buffer.size()) {
        SecureEraseBuffer(buffer.data(), buffer.size());
        return false;
    }
    text->assign(buffer.data(), fetched);
    SecureEraseBuffer(buffer.data(), buffer.size());
    return true;
}

HRESULT ResolveBrowserUrlTokenBeforeCaret(
    TfEditCookie ec,
    ITfRange* selection_range,
    ResolvedBrowserUrlToken* target) {
    if (!selection_range || !target) {
        return E_INVALIDARG;
    }

    BOOL is_empty = FALSE;
    HRESULT hr = selection_range->IsEmpty(ec, &is_empty);
    if (FAILED(hr)) {
        return hr;
    }
    std::wstring suggestion;
    const ErasedOnExit erase_suggestion([&] { SecureEraseString(suggestion); });
    if (!is_empty &&
        !ReadBrowserUrlSuggestion(ec, selection_range, &suggestion)) {
        return S_FALSE;
    }

    ComPtr<ITfRange> scan_range;
    hr = selection_range->Clone(scan_range.GetAddressOf());
    if (FAILED(hr) || !scan_range) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    // The word the user typed ends where the suggestion begins.
    hr = scan_range->Collapse(ec, is_empty ? TF_ANCHOR_END : TF_ANCHOR_START);
    if (FAILED(hr)) {
        return hr;
    }

    constexpr size_t kScanChars =
        core::kMaxRawKeysPerComposition + 1;
    LONG shifted = 0;
    hr = scan_range->ShiftStart(
        ec, -static_cast<LONG>(kScanChars), &shifted, nullptr);
    if (FAILED(hr)) {
        return hr;
    }

    std::array<wchar_t, kScanChars> text_buf{};
    const auto finish = [&](HRESULT result) {
        SecureEraseBuffer(text_buf.data(), text_buf.size());
        return result;
    };
    ULONG fetched = 0;
    hr = scan_range->GetText(
        ec, 0, text_buf.data(), static_cast<ULONG>(text_buf.size()),
        &fetched);
    if (FAILED(hr)) {
        return finish(hr);
    }

    size_t token_start = fetched;
    while (token_start > 0 &&
           core::rules::IsWordChar(text_buf[token_start - 1])) {
        --token_start;
    }
    size_t token_length = fetched - token_start;
    // The caret right after a dot: the word before it, dot included, in case
    // it is the first part of an address the key now being typed continues.
    if (token_length == 0 && fetched >= 2 && text_buf[fetched - 1] == L'.') {
        size_t word_start = fetched - 1;
        while (word_start > 0 &&
               core::rules::IsWordChar(text_buf[word_start - 1])) {
            --word_start;
        }
        if (word_start < fetched - 1) {
            token_start = word_start;
            token_length = fetched - token_start;
            target->ends_with_dot = true;
        }
    }
    if (token_length == 0 ||
        token_length > core::kMaxRawKeysPerComposition) {
        return finish(S_FALSE);
    }
    target->before_token = token_start > 0 ? text_buf[token_start - 1] : 0;

    // With a suggestion showing, stop here and let the caller retype. Every
    // attempt to describe the span through the text store has been wrong in
    // the omnibox in a different way - it shifted the wrong anchor, or the
    // span read back correctly and still came out as the word with the
    // filled-in text wrapped around it. Erasing what is on screen and typing
    // the word again is the one description the address bar cannot
    // misinterpret, and it lets the browser redo its own completion from what
    // the user meant.
    if (!is_empty) {
        target->had_suggestion = true;
        target->token.assign(text_buf.data() + token_start, token_length);
        return finish(S_OK);
    }

    ComPtr<ITfRange> token_range;
    hr = selection_range->Clone(token_range.GetAddressOf());
    if (FAILED(hr) || !token_range) {
        return finish(FAILED(hr) ? hr : E_FAIL);
    }
    // Collapsed to the end of the selection first, so the one shift that
    // follows is made on an empty range. Shifting a range that is already
    // non-empty was tried here and does not do what the contract says: in the
    // address bar it moved the end rather than the start, and "go" came out as
    // "gogoom" with the tone mark in the middle of it.
    //
    // The span therefore covers the word and the suggestion together, which is
    // what has to be replaced - putting the word back on its own would leave
    // the filled-in text behind as real characters the moment the selection
    // went away.
    hr = token_range->Collapse(ec, TF_ANCHOR_END);
    if (FAILED(hr)) {
        return finish(hr);
    }
    shifted = 0;
    const LONG token_shift =
        -static_cast<LONG>(token_length + suggestion.length());
    hr = token_range->ShiftStart(
        ec, token_shift, &shifted, nullptr);
    if (FAILED(hr) || shifted != token_shift) {
        return finish(FAILED(hr) ? hr : S_FALSE);
    }

    // Read back what the span actually covers before anything is written to it.
    // This path cannot be exercised without the host that owns the range, so it
    // checks its own arithmetic rather than trusting it: a span that is not
    // exactly the word and the suggestion claims nothing, and the key reaches
    // the host the way it did before any of this.
    {
        std::array<wchar_t, kScanChars + kMaxBrowserUrlSuggestionChars>
            verify_buf{};
        ULONG verify_fetched = 0;
        const HRESULT verify_hr = token_range->GetText(
            ec, 0, verify_buf.data(),
            static_cast<ULONG>(verify_buf.size()), &verify_fetched);
        std::wstring expected;
        expected.reserve(token_length + suggestion.length());
        expected.assign(text_buf.data() + token_start, token_length);
        expected.append(suggestion);
        const bool span_is_right =
            SUCCEEDED(verify_hr) &&
            verify_fetched == expected.length() &&
            std::wstring_view(verify_buf.data(), verify_fetched) == expected;
        SecureEraseBuffer(verify_buf.data(), verify_buf.size());
        SecureEraseString(expected);
        if (!span_is_right) {
            logger::LogFormat(
                logger::Level::Warning,
                L"Browser URL token span mismatch: fetched=%lu token=%zu suggestion=%zu",
                verify_fetched, token_length, suggestion.length());
            return finish(S_FALSE);
        }
    }

    target->range = std::move(token_range);
    target->token.assign(
        text_buf.data() + token_start, token_length);
    return finish(S_OK);
}

// English letters and digits too: of "swift", f is not a Vietnamese letter, and
// the word would be cut at it while its t was on its way.
constexpr auto kIsCharOfTypedWord = [](wchar_t c) noexcept {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
           (c >= L'0' && c <= L'9') || core::rules::IsWordChar(c);
};

std::uint64_t FingerprintBeforeWord(std::wstring_view before_caret,
                                    bool reached_start) noexcept {
    return vn_ime::FingerprintTextBeforeWord(before_caret, reached_start,
                                             kIsCharOfTypedWord);
}

// What stands before the start of `at`, for vn_ime::TransitoryRewriteAllowed:
// how many characters, up to kReconversionContextChars, and the fingerprint of
// the text in front of the word there.
HRESULT ReadTextBeforeCaret(TfEditCookie ec, ITfRange* at, size_t* chars,
                            std::uint64_t* text_before_word) {
    if (!at || !chars || !text_before_word) {
        return E_INVALIDARG;
    }
    ComPtr<ITfRange> before;
    HRESULT hr = at->Clone(before.GetAddressOf());
    if (FAILED(hr) || !before) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    LONG moved = 0;
    hr = before->Collapse(ec, TF_ANCHOR_START);
    if (SUCCEEDED(hr)) {
        hr = before->ShiftStart(
            ec, -static_cast<LONG>(vn_ime::kTextBeforeWordReadChars), &moved,
            nullptr);
    }
    if (FAILED(hr) || moved > 0) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    std::array<wchar_t, vn_ime::kTextBeforeWordReadChars> text{};
    const ErasedOnExit erase_text(
        [&] { SecureEraseBuffer(text.data(), text.size()); });
    ULONG fetched = 0;
    hr = before->GetText(ec, 0, text.data(), static_cast<ULONG>(text.size()),
                         &fetched);
    if (FAILED(hr)) {
        return hr;
    }
    const size_t shifted = static_cast<size_t>(-moved);
    *chars = (std::min)(shifted, kReconversionContextChars);
    *text_before_word = FingerprintBeforeWord(
        std::wstring_view(text.data(), (std::min)(static_cast<size_t>(fetched),
                                                  text.size())),
        shifted < vn_ime::kTextBeforeWordReadChars);
    return S_OK;
}

std::optional<std::uint64_t> TextBeforeWordAt(TfEditCookie ec, ITfRange* at) {
    size_t chars = 0;
    std::uint64_t text_before_word = 0;
    if (FAILED(ReadTextBeforeCaret(ec, at, &chars, &text_before_word))) {
        return std::nullopt;
    }
    return text_before_word;
}

// See vn_ime::PageComposition. Asked of a window of this thread only: the
// message carries a pointer, which another process could not follow. With
// `learn` given, a page that shows the word says what stands in front of it.
vn_ime::PageComposition AskPageComposition(
    HWND hwnd, std::wstring_view word,
    std::optional<std::uint64_t> text_before_word,
    std::optional<std::uint64_t>* learn = nullptr) {
    using vn_ime::PageComposition;
    if (!hwnd ||
        ::GetWindowThreadProcessId(hwnd, nullptr) != ::GetCurrentThreadId()) {
        return PageComposition::Unknown;
    }
    const auto ask = [hwnd](RECONVERTSTRING* into, DWORD_PTR* answer) {
        return ::SendMessageTimeoutW(
            hwnd, WM_IME_REQUEST, IMR_DOCUMENTFEED,
            reinterpret_cast<LPARAM>(into), SMTO_ABORTIFHUNG, 50, answer) != 0;
    };
    // Chromium gives this many characters on each side of the composition.
    constexpr size_t kExtraChars = 20;
    constexpr size_t kLargestAnswer = 16 * 1024;
    DWORD_PTR size = 0;
    if (!ask(nullptr, &size)) {
        return PageComposition::Unknown;
    }
    if (size == 0) {
        // An empty box has no text to feed.
        return vn_ime::ClassifyPageComposition(
            {}, true, {}, word, text_before_word,
            [](std::wstring_view) { return std::optional<std::uint64_t>(); });
    }
    if (size <= sizeof(RECONVERTSTRING) || size > kLargestAnswer) {
        return PageComposition::Unknown;
    }
    std::vector<BYTE> buffer(size);
    const ErasedOnExit erase_buffer(
        [&] { ::SecureZeroMemory(buffer.data(), buffer.size()); });
    auto* const feed = reinterpret_cast<RECONVERTSTRING*>(buffer.data());
    feed->dwSize = static_cast<DWORD>(size);
    DWORD_PTR filled = 0;
    if (!ask(feed, &filled) || filled == 0) {
        return PageComposition::Unknown;
    }
    const size_t text_at = feed->dwStrOffset;
    const size_t text_chars = feed->dwStrLen;
    const size_t start = feed->dwCompStrOffset / sizeof(wchar_t);
    const size_t composed = feed->dwCompStrLen;
    if (text_at < sizeof(RECONVERTSTRING) || text_at % sizeof(wchar_t) != 0 ||
        feed->dwCompStrOffset % sizeof(wchar_t) != 0 ||
        text_at > buffer.size() ||
        text_chars > (buffer.size() - text_at) / sizeof(wchar_t) ||
        start > text_chars || composed > text_chars - start) {
        return PageComposition::Unknown;
    }
    const std::wstring_view text(
        reinterpret_cast<const wchar_t*>(buffer.data() + text_at), text_chars);
    const bool reached_start = start < kExtraChars;
    // Nothing when a word standing in those characters leaves too few in front
    // of it: where the text starts is then not known either.
    const auto fingerprint = [reached_start](std::wstring_view before)
        -> std::optional<std::uint64_t> {
        if (!reached_start &&
            vn_ime::LengthBeforeWord(before, kIsCharOfTypedWord) <=
                vn_ime::kTextBeforeWordHashedChars) {
            return std::nullopt;
        }
        return FingerprintBeforeWord(before, reached_start);
    };
    if (learn && composed != 0 && text.substr(start, composed) == word) {
        text_before_word = fingerprint(text.substr(0, start));
        *learn = text_before_word;
    }
    return vn_ime::ClassifyPageComposition(
        text.substr(0, start), reached_start, text.substr(start, composed),
        word, text_before_word, fingerprint);
}

HRESULT ResolveReconversionTarget(TfEditCookie ec, ITfRange* source_range, ResolvedReconversionTarget* target) {
    if (!source_range || !target) return E_INVALIDARG;

    ComPtr<ITfRange> left_range;
    ComPtr<ITfRange> right_range;
    ComPtr<ITfRange> selected_range;
    HRESULT hr = source_range->Clone(left_range.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = source_range->Clone(right_range.GetAddressOf());
    if (FAILED(hr)) return hr;
    hr = source_range->Clone(selected_range.GetAddressOf());
    if (FAILED(hr)) return hr;

    left_range->Collapse(ec, TF_ANCHOR_START);
    LONG moved = 0;
    LONG left_moved = 0;
    hr = left_range->ShiftStart(ec, -static_cast<LONG>(kReconversionContextChars), &left_moved, nullptr);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Debug,
                          L"Reconvert target: left ShiftStart failed hr=0x%08X", hr);
        return hr;
    }

    right_range->Collapse(ec, TF_ANCHOR_END);
    hr = right_range->ShiftEnd(ec, static_cast<LONG>(kReconversionContextChars), &moved, nullptr);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Debug,
                          L"Reconvert target: right ShiftEnd failed hr=0x%08X", hr);
        return hr;
    }

    std::array<wchar_t, kReconversionContextChars + 1> left_buf{};
    std::array<wchar_t, kReconversionContextChars + 1> right_buf{};
    std::array<wchar_t, kReconversionMaxSelectedChars + 1> selected_buf{};
    std::wstring context;
    const ErasedOnExit erase_copies([&] {
        SecureEraseBuffer(left_buf.data(), left_buf.size());
        SecureEraseBuffer(right_buf.data(), right_buf.size());
        SecureEraseBuffer(selected_buf.data(), selected_buf.size());
        SecureEraseString(context);
    });
    ULONG left_fetched = 0;
    ULONG right_fetched = 0;
    ULONG selected_fetched = 0;
    hr = left_range->GetText(ec, 0, left_buf.data(), static_cast<ULONG>(kReconversionContextChars), &left_fetched);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Debug,
                          L"Reconvert target: left GetText failed hr=0x%08X", hr);
        return hr;
    }
    hr = right_range->GetText(ec, 0, right_buf.data(), static_cast<ULONG>(kReconversionContextChars), &right_fetched);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Debug,
                          L"Reconvert target: right GetText failed hr=0x%08X", hr);
        return hr;
    }
    hr = selected_range->GetText(ec, 0, selected_buf.data(), static_cast<ULONG>(kReconversionMaxSelectedChars + 1), &selected_fetched);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Debug,
                          L"Reconvert target: selection GetText failed hr=0x%08X", hr);
        return hr;
    }
    // A host that hands back nothing is telling a different story from one that
    // hands back text with no word in it, and the two need different repairs.
    logger::LogFormat(
        logger::Level::Debug,
        L"Reconvert target: left_shift=%d left=%u selected=%u right=%u",
        left_moved, left_fetched, selected_fetched, right_fetched);
    target->host_reported_no_text =
        left_fetched == 0 && selected_fetched == 0 && right_fetched == 0;
    target->host_described_text = !target->host_reported_no_text;
    target->chars_before_caret = left_fetched;
    target->nothing_typed_after = vn_ime::NothingTypedIn(
        std::wstring_view(right_buf.data(), right_fetched));
    if (selected_fetched > kReconversionMaxSelectedChars) return S_FALSE;

    // Sized once: an append that outgrew the buffer would free the old one
    // with the left context still in it.
    context.reserve(static_cast<size_t>(left_fetched) + selected_fetched +
                    right_fetched);
    context.append(left_buf.data(), left_fetched);
    const size_t selection_start = context.length();
    context.append(selected_buf.data(), selected_fetched);
    const size_t selection_end = context.length();
    context.append(right_buf.data(), right_fetched);

    auto span = core::rules::ResolveReconversionSpan(
        context,
        selection_start,
        selection_end,
        left_fetched == kReconversionContextChars,
        right_fetched == kReconversionContextChars);
    if (!span) {
        logger::Log(logger::Level::Debug,
                    L"Reconvert target: no word span around the caret");
        return S_FALSE;
    }

    ComPtr<ITfRange> word_range;
    hr = source_range->Clone(word_range.GetAddressOf());
    if (FAILED(hr)) {
        return hr;
    }
    word_range->Collapse(ec, TF_ANCHOR_START);
    const LONG start_delta = static_cast<LONG>(span->start) - static_cast<LONG>(selection_start);
    const LONG end_delta = static_cast<LONG>(span->end) - static_cast<LONG>(selection_start);
    LONG shifted = 0;
    hr = word_range->ShiftStart(ec, start_delta, &shifted, nullptr);
    if (FAILED(hr) || shifted != start_delta) {
        logger::LogFormat(
            logger::Level::Debug,
            L"Reconvert target: word ShiftStart hr=0x%08X shifted=%d wanted=%d",
            hr, shifted, start_delta);
        return FAILED(hr) ? hr : S_FALSE;
    }
    hr = word_range->ShiftEnd(ec, end_delta, &shifted, nullptr);
    if (FAILED(hr) || shifted != end_delta) {
        logger::LogFormat(
            logger::Level::Debug,
            L"Reconvert target: word ShiftEnd hr=0x%08X shifted=%d wanted=%d",
            hr, shifted, end_delta);
        return FAILED(hr) ? hr : S_FALSE;
    }

    target->range = std::move(word_range);
    target->word.assign(context, span->start, span->end - span->start);
    target->span = *span;
    return S_OK;
}

HRESULT RestoreReconversionSelection(
    TfEditCookie ec,
    ITfContext* context,
    ITfRange* replacement_range,
    const core::rules::ReconversionSpan& span,
    size_t replacement_length,
    bool is_typed_key = false) {
    if (!context || !replacement_range) return E_INVALIDARG;
    ComPtr<ITfRange> restore_range;
    HRESULT hr = replacement_range->Clone(restore_range.GetAddressOf());
    if (FAILED(hr)) return hr;

    size_t relative_start = replacement_length;
    size_t relative_end = replacement_length;
    if (span.selection_start == span.selection_end) {
        const size_t original_offset = span.selection_start - span.start;
        const size_t original_length = span.end - span.start;
        if (original_offset < original_length) {
            const size_t new_offset = original_offset + (is_typed_key ? 1 : 0);
            relative_start = (std::min)(new_offset, replacement_length);
            relative_end = relative_start;
        } else {
            relative_start = replacement_length;
            relative_end = replacement_length;
        }
    } else if (!is_typed_key) {
        relative_start = (std::min)(span.selection_start - span.start, replacement_length);
        relative_end = (std::min)(span.selection_end - span.start, replacement_length);
    }

    restore_range->Collapse(ec, TF_ANCHOR_START);
    LONG shifted = 0;
    hr = restore_range->ShiftStart(ec, static_cast<LONG>(relative_start), &shifted, nullptr);
    if (FAILED(hr) || shifted != static_cast<LONG>(relative_start)) return FAILED(hr) ? hr : E_FAIL;
    hr = restore_range->ShiftEnd(ec, static_cast<LONG>(relative_end - relative_start), &shifted, nullptr);
    if (FAILED(hr) || shifted != static_cast<LONG>(relative_end - relative_start)) return FAILED(hr) ? hr : E_FAIL;

    TF_SELECTION selection;
    selection.range = restore_range.Get();
    selection.style.ase = TF_AE_NONE;
    selection.style.fInterimChar = FALSE;
    return context->SetSelection(ec, 1, &selection);
}

HRESULT RestoreReconversionSelectionAt(
    TfEditCookie ec,
    ITfContext* context,
    ITfRange* replacement_range,
    size_t relative_start,
    size_t relative_end) {
    if (!context || !replacement_range) return E_INVALIDARG;
    if (relative_start > relative_end) return E_INVALIDARG;
    if (relative_end >
        static_cast<size_t>((std::numeric_limits<LONG>::max)())) {
        return E_INVALIDARG;
    }

    ComPtr<ITfRange> restore_range;
    HRESULT hr = replacement_range->Clone(restore_range.GetAddressOf());
    if (FAILED(hr)) return hr;

    hr = restore_range->Collapse(ec, TF_ANCHOR_START);
    if (FAILED(hr)) return hr;
    LONG shifted = 0;
    const LONG start_delta = static_cast<LONG>(relative_start);
    hr = restore_range->ShiftStart(ec, start_delta, &shifted, nullptr);
    if (FAILED(hr) || shifted != start_delta) {
        return FAILED(hr) ? hr : E_FAIL;
    }
    const LONG end_delta =
        static_cast<LONG>(relative_end - relative_start);
    hr = restore_range->ShiftEnd(ec, end_delta, &shifted, nullptr);
    if (FAILED(hr) || shifted != end_delta) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    TF_SELECTION selection;
    selection.range = restore_range.Get();
    selection.style.ase = TF_AE_NONE;
    selection.style.fInterimChar = FALSE;
    return context->SetSelection(ec, 1, &selection);
}

bool IsReconvertableWord(std::wstring_view word, core::InputMethod method) {
    if (word.empty()) return false;
    std::wstring raw = core::rules::ReconstructRawKeys(word, method);
    core::Engine engine(method);
    engine.SetEnglishProtectionLevel(core::EnglishProtectionLevel::Off);
    engine.SetSmartContextProtection(false);
    for (wchar_t ch : raw) engine.ProcessKey(ch);
    std::wstring display = engine.GetDisplayString();
    engine.SecureClear();
    std::wstring lower;
    lower.reserve(word.length());
    for (wchar_t ch : word) lower.push_back(core::rules::ToLower(ch));
    // Text already in the document may be in either tone style - written
    // before the option changed, or pasted - and it is the same word.
    const bool same_word = display == word ||
        core::rules::ToNewStyleTonePlacement(display) ==
            core::rules::ToNewStyleTonePlacement(word);
    const bool valid = same_word &&
        (core::speller::IsInDictionary(lower) || core::rules::IsValidVietnamese(word, true));
    SecureEraseString(raw);
    SecureEraseString(display);
    SecureEraseString(lower);
    return valid;
}

class ReconversionCandidateString final : public ITfCandidateString {
public:
    explicit ReconversionCandidateString(const std::wstring& text) : text_(text) {
        ClassFactory::IncrementActiveObjects();
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfCandidateString) {
            *ppv = static_cast<ITfCandidateString*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return AddComRef(ref_count_); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG count = ReleaseComRef(ref_count_);
        if (count == 0) delete this;
        return count;
    }
    STDMETHODIMP GetString(BSTR* value) override {
        if (!value) return E_INVALIDARG;
        *value = SysAllocStringLen(text_.data(), static_cast<UINT>(text_.length()));
        return *value ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetIndex(ULONG* index) override {
        if (!index) return E_INVALIDARG;
        *index = 0;
        return S_OK;
    }
private:
    ~ReconversionCandidateString() noexcept {
        SecureEraseString(text_);
        ClassFactory::DecrementActiveObjects();
    }
    std::atomic<ULONG> ref_count_{1};
    std::wstring text_;
};

class ReconversionCandidateEnumerator final : public IEnumTfCandidates {
public:
    ReconversionCandidateEnumerator(const std::wstring& text, bool returned = false)
        : text_(text), returned_(returned) {
        ClassFactory::IncrementActiveObjects();
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_IEnumTfCandidates) {
            *ppv = static_cast<IEnumTfCandidates*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return AddComRef(ref_count_); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG count = ReleaseComRef(ref_count_);
        if (count == 0) delete this;
        return count;
    }
    STDMETHODIMP Clone(IEnumTfCandidates** result) override {
        if (!result) return E_INVALIDARG;
        *result = new (std::nothrow) ReconversionCandidateEnumerator(text_, returned_);
        return *result ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP Next(ULONG count, ITfCandidateString** values, ULONG* fetched) override {
        if (!values || (count != 1 && !fetched)) return E_INVALIDARG;
        if (fetched) *fetched = 0;
        if (count == 0 || returned_) return S_FALSE;
        values[0] = new (std::nothrow) ReconversionCandidateString(text_);
        if (!values[0]) return E_OUTOFMEMORY;
        returned_ = true;
        if (fetched) *fetched = 1;
        return count == 1 ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        returned_ = false;
        return S_OK;
    }
    STDMETHODIMP Skip(ULONG count) override {
        if (count == 0) return S_OK;
        const bool available = !returned_;
        returned_ = true;
        return available && count == 1 ? S_OK : S_FALSE;
    }
private:
    ~ReconversionCandidateEnumerator() noexcept {
        SecureEraseString(text_);
        ClassFactory::DecrementActiveObjects();
    }
    std::atomic<ULONG> ref_count_{1};
    std::wstring text_;
    bool returned_ = false;
};

class ReconversionCandidateList final : public ITfCandidateList {
public:
    explicit ReconversionCandidateList(const std::wstring& text) : text_(text) {
        ClassFactory::IncrementActiveObjects();
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfCandidateList) {
            *ppv = static_cast<ITfCandidateList*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return AddComRef(ref_count_); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG count = ReleaseComRef(ref_count_);
        if (count == 0) delete this;
        return count;
    }
    STDMETHODIMP EnumCandidates(IEnumTfCandidates** result) override {
        if (!result) return E_INVALIDARG;
        *result = new (std::nothrow) ReconversionCandidateEnumerator(text_);
        return *result ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetCandidate(ULONG index, ITfCandidateString** result) override {
        if (!result) return E_INVALIDARG;
        *result = nullptr;
        if (index != 0) return E_INVALIDARG;
        *result = new (std::nothrow) ReconversionCandidateString(text_);
        return *result ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP GetCandidateNum(ULONG* count) override {
        if (!count) return E_INVALIDARG;
        *count = 1;
        return S_OK;
    }
    STDMETHODIMP SetResult(ULONG index, TfCandidateResult) override {
        return index == 0 ? S_OK : E_INVALIDARG;
    }
private:
    ~ReconversionCandidateList() noexcept {
        SecureEraseString(text_);
        ClassFactory::DecrementActiveObjects();
    }
    std::atomic<ULONG> ref_count_{1};
    std::wstring text_;
};

enum class EditAction {
    ProcessChar,
    DirectProcessChar,
    DirectBackspace,
    DirectCommit,
    Backspace,
    Commit,
    ReconvertTest,
    Reconvert,
    QueryReconversionRange,
    ReadReconversionText,
    StartReconversion,
    CheckPassword,
    DetectBrowserTextInputMode,
    DetectTextInputScope,
    DetectEnterReplayScope,
    CaptureShorthandSelection,
    SelectionIsNonEmpty,
    MeasureTextBeforeCaret,
    ReadExcelFormulaPrefix,
    // Whether the word committed last, and the space after it, stand right
    // before the caret: CommittedWordStandsBeforeCaret.
    FindCommittedWord,
    RestoreRaw,
    RestoreRawBackspace,
    // The committed word replaced by the keys that typed it, the space after it
    // kept: Alt+Backspace. RestoreRaw reopens the word instead.
    RestoreRawAsTyped,
    SmartUndoCorrection,
    CancelTelegramNativeSelection,
    CommitEscRaw,
    // The composition ends with the text it shows, and nothing at commit
    // rewrites it: no shorthand, no repair.
    FinishCompositionAsShown,
    // One character in place of the word the page has lost:
    // HandleKeyOverLostWord.
    TypeOverLostWord,
    DirectRevertRaw,
    BrowserUrlReconvertTest,
    BrowserUrlReconvertApply,
    StartCompositionWithText,
};

// The actions whose sessions are requested with TF_ES_READ only. Nothing in
// them may write to the document, ending a composition included.
constexpr bool IsReadOnlyEditAction(EditAction action) noexcept {
    switch (action) {
        case EditAction::ReconvertTest:
        case EditAction::QueryReconversionRange:
        case EditAction::ReadReconversionText:
        case EditAction::CheckPassword:
        case EditAction::DetectBrowserTextInputMode:
        case EditAction::DetectTextInputScope:
        case EditAction::DetectEnterReplayScope:
        case EditAction::CaptureShorthandSelection:
        case EditAction::SelectionIsNonEmpty:
        case EditAction::MeasureTextBeforeCaret:
        case EditAction::ReadExcelFormulaPrefix:
        case EditAction::FindCommittedWord:
        case EditAction::BrowserUrlReconvertTest:
            return true;
        default:
            return false;
    }
}

class EditSession : public ITfEditSession {
public:
    EditSession(
        VietnameseIME* ime,
        ITfContext* pic,
        EditAction action,
        wchar_t ch = 0,
        ITfRange* requested_range = nullptr,
        WORD replay_vk = 0,
        wchar_t host_owned_commit_delimiter = L'\0') noexcept
        : ime_(ime),
          pic_(pic),
          action_(action),
          ch_(ch),
          requested_range_(requested_range),
          ref_count_(1),
          replay_vk_(replay_vk),
          host_owned_commit_delimiter_(host_owned_commit_delimiter),
          input_scope_generation_(ime ? ime->input_scope_generation_ : 0),
          composition_(ime ? ime->CurrentComposition() : 0) {
        if (ime_) ime_->AddRef();
        if (pic_) pic_->AddRef();
    }

    EditSession(VietnameseIME* ime, ITfContext* pic, EditAction action, const std::wstring& str) noexcept
        : ime_(ime), pic_(pic), action_(action), ch_(0), requested_range_(nullptr), ref_count_(1), str_(str), replay_vk_(0),
          input_scope_generation_(ime ? ime->input_scope_generation_ : 0),
          composition_(ime ? ime->CurrentComposition() : 0) {
        if (ime_) ime_->AddRef();
        if (pic_) pic_->AddRef();
    }

    // Called when a commit has to be queued: see QueuedCommitInput.
    void SnapshotQueuedCommitInput() {
        if (!ime_ || action_ != EditAction::Commit) {
            return;
        }
        queued_commit_.raw = ime_->engine_.GetRawString();
        queued_commit_.pre_speller =
            ime_->engine_.GetPreCorrectionDisplayString();
        queued_commit_.display = ime_->engine_.GetDisplayString();
        queued_commit_.keeps_typed_spelling =
            ime_->engine_.KeepsTypedSpelling();
    }

    virtual ~EditSession() noexcept {
        SecureEraseString(result_text_);
        SecureEraseString(str_);
        SecureEraseString(retype_text_);
        ch_ = 0;
        host_owned_commit_delimiter_ = 0;
        if (ime_) ime_->Release();
        if (pic_) pic_->Release();
    }

    bool is_convertible() const noexcept { return is_convertible_; }
    bool action_succeeded() const noexcept { return action_succeeded_; }
    bool action_executed() const noexcept { return action_executed_; }
    size_t chars_before_caret() const noexcept { return chars_before_caret_; }
    std::uint64_t text_before_word() const noexcept { return text_before_word_; }
    BrowserTextInputMode browser_text_input_mode() const noexcept {
        return browser_text_input_mode_;
    }
    bool browser_scope_hides_field_type() const noexcept {
        return browser_scope_hides_field_type_;
    }
    const std::wstring& get_result_text() const noexcept { return result_text_; }
    const std::wstring& get_source_text() const noexcept { return str_; }
    const VietnameseIME::QueuedCommitInput& queued_commit_input() const noexcept {
        return queued_commit_;
    }
    ITfRange* detach_result_range() noexcept { return result_range_.Detach(); }

    // The address bar asked to be retyped rather than written to. The keys
    // themselves have to leave after the edit session has ended, so what to
    // send is reported instead of sent.
    bool wants_retype() const noexcept { return retype_requested_; }
    size_t retype_backspaces() const noexcept { return retype_backspaces_; }
    const std::wstring& retype_text() const noexcept { return retype_text_; }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown || riid == IID_ITfEditSession) {
            *ppv = static_cast<ITfEditSession*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return AddComRef(ref_count_); }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG count = ReleaseComRef(ref_count_);
        if (count == 0) delete this;
        return count;
    }

    STDMETHODIMP DoEditSession(TfEditCookie ec) override {
        logger::Log(logger::Level::Info, L"EditSession::DoEditSession started");
        if (!ime_ || !pic_) {
            logger::Log(logger::Level::Error, L"EditSession: ime_ or pic_ is null");
            return E_FAIL;
        }

        // A commit the host had queued, run after its word was closed some
        // other way and another one begun. That word is not its to close, and
        // a key it was to replay would land in it.
        if ((action_ == EditAction::Commit ||
             action_ == EditAction::FinishCompositionAsShown) &&
            composition_ != 0 && ime_->HasActiveComposition() &&
            ime_->CurrentComposition() != composition_) {
            logger::LogFormat(logger::Level::Warning,
                L"EditSession: the word this commit was queued for is closed; "
                L"the one open now is left alone (replay=%d)",
                replay_vk_ != 0 ? 1 : 0);
            return S_OK;
        }

        struct SelectionUpdateGuard {
            VietnameseIME* ime;
            SelectionUpdateGuard(VietnameseIME* i) : ime(i) {
                if (ime) ime->is_updating_selection_ = true;
            }
            ~SelectionUpdateGuard() {
                if (ime) ime->is_updating_selection_ = false;
            }
        } guard(ime_);

        if (action_ == EditAction::CheckPassword) {
            action_executed_ = true;
            if (!ime_->CanApplyInputScopeResult(pic_, input_scope_generation_)) {
                logger::Log(logger::Level::Debug,
                            L"InputScope: discarded a read from an older context or focus generation");
                return S_OK;
            }

            const bool keyboard_off = ime_->IsChromiumFieldWithKeyboardOff(pic_);
            bool password = keyboard_off;
            bool plain_keys = false;
            // Hosts that do not implement input scopes still support ordinary
            // typing. Any other failure leaves the check pending, and the key
            // that finds it so settles the field another way
            // (ResolveInputScopeWithoutRead).
            const auto scope_unavailable = [](HRESULT hr) {
                return hr == E_NOTIMPL || hr == E_NOINTERFACE;
            };
            // Which call a failed read stopped at, for the log: Word's
            // document began failing every read without saying where.
            const wchar_t* failed_step = L"none";
            const auto read_scope = [&]() -> HRESULT {
                ComPtr<ITfReadOnlyProperty> prop;
                HRESULT hr = pic_->GetAppProperty(
                    GUID_PROP_INPUTSCOPE_LOCAL, prop.GetAddressOf());
                if (scope_unavailable(hr)) return S_OK;
                failed_step = L"GetAppProperty";
                if (FAILED(hr)) return hr;
                if (!prop) return S_OK;

                ComPtr<ITfRange> range;
                TF_SELECTION sel{};
                ULONG fetched = 0;
                hr = pic_->GetSelection(
                    ec, TF_DEFAULT_SELECTION, 1, &sel, &fetched);
                failed_step = L"GetSelection";
                // No selection yet: Word's document answers this before its
                // caret is placed. The start of the document carries the
                // same scopes, as when no selection is fetched, so the scope
                // is still read rather than left unknown.
                if (hr == TS_E_NOSELECTION) {
                    if (sel.range) {
                        sel.range->Release();
                        sel.range = nullptr;
                    }
                    hr = S_OK;
                    fetched = 0;
                }
                if (FAILED(hr) && !scope_unavailable(hr)) return hr;
                if (SUCCEEDED(hr) && fetched > 0 && sel.range) {
                    range.Attach(sel.range);
                } else {
                    hr = pic_->GetStart(ec, range.GetAddressOf());
                    failed_step = L"GetStart";
                    if (FAILED(hr)) return hr;
                }
                if (!range) return E_FAIL;

                VARIANT var;
                VariantInit(&var);
                hr = prop->GetValue(ec, range.Get(), &var);
                failed_step = L"GetValue";
                if (SUCCEEDED(hr) && var.vt == VT_UNKNOWN && var.punkVal) {
                    ComPtr<ITfInputScope> input_scope;
                    hr = var.punkVal->QueryInterface(
                        IID_ITfInputScope_LOCAL,
                        reinterpret_cast<void**>(input_scope.GetAddressOf()));
                    failed_step = L"QueryInterface(ITfInputScope)";
                    if (SUCCEEDED(hr) && input_scope) {
                        InputScope* scopes = nullptr;
                        UINT count = 0;
                        hr = input_scope->GetInputScopes(&scopes, &count);
                        failed_step = L"GetInputScopes";
                        if (SUCCEEDED(hr) && (count == 0 || scopes)) {
                            for (UINT i = 0; i < count; ++i) {
                                logger::LogFormat(logger::Level::Info,
                                    L"Found InputScope: %u", static_cast<unsigned>(scopes[i]));
                                password = password || IsPasswordInputScope(scopes[i]);
                            }
                            plain_keys = !password && InputScopesTakePlainKeys(
                                std::span<const InputScope>(scopes, count));
                        } else if (SUCCEEDED(hr)) {
                            hr = E_FAIL;
                        }
                        ::CoTaskMemFree(scopes);
                    }
                }
                VariantClear(&var);
                return scope_unavailable(hr) ? S_OK : hr;
            };
            HRESULT scope_hr = keyboard_off ? S_OK : read_scope();
            if (FAILED(scope_hr)) {
                const std::wstring focus_class =
                    GetClassNameOrEmpty(GetBestFocusWindow());
                if (vn_ime::InputScopeFailureMeansOrdinaryText(focus_class)) {
                    logger::LogFormat(logger::Level::Info,
                        L"InputScope: read failed at %ls hr=0x%08X in %ls; "
                        L"taken as ordinary text",
                        failed_step, scope_hr, focus_class.c_str());
                    password = false;
                    plain_keys = false;
                    scope_hr = S_OK;
                } else if (ime_->CanApplyInputScopeResult(
                               pic_, input_scope_generation_)) {
                    // Kept for the key that settles the field another way
                    // (ResolveInputScopeWithoutRead) and says why in the log.
                    ime_->input_scope_failure_hr_ = scope_hr;
                    ime_->input_scope_failure_step_ = failed_step;
                }
            }
            // Reading a host property can re-enter TSF. Check ownership again
            // before publishing either flag, including an ordinary-text result.
            if (FAILED(scope_hr) ||
                !ime_->CanApplyInputScopeResult(pic_, input_scope_generation_)) {
                logger::LogFormat(logger::Level::Warning,
                    L"InputScope: read not applied hr=0x%08X step=%ls generation=%llu",
                    scope_hr, FAILED(scope_hr) ? failed_step : L"none",
                    input_scope_generation_);
                return S_OK;
            }
            ime_->SetPasswordField(password);
            ime_->SetPlainKeysField(plain_keys);
            ime_->input_scope_check_pending_ = false;
            action_succeeded_ = true;
            logger::LogFormat(logger::Level::Info,
                L"InputScope: applied generation=%llu password=%d plain=%d keyboard_off=%d",
                input_scope_generation_, password ? 1 : 0, plain_keys ? 1 : 0,
                keyboard_off ? 1 : 0);
            if (password && ime_->HasActiveComposition()) {
                logger::Log(logger::Level::Info,
                    L"CheckPassword: queueing the end of the composition in secure context");
                ime_->QueueFinishCompositionAsShown();
            }
            return S_OK;
        }
        if (action_ == EditAction::DetectBrowserTextInputMode) {
            browser_text_input_mode_ =
                BrowserTextInputMode::NativeComposition;
            if (!ime_->IsBrowserProcess() ||
                ime_->IsSecureInputContext()) {
                return S_OK;
            }

            ComPtr<ITfReadOnlyProperty> prop;
            if (FAILED(pic_->GetAppProperty(
                    GUID_PROP_INPUTSCOPE_LOCAL,
                    prop.GetAddressOf())) || !prop) {
                return S_OK;
            }

            ComPtr<ITfRange> scope_range;
            TF_SELECTION scope_sel{};
            ULONG scope_fetched = 0;
            if (SUCCEEDED(pic_->GetSelection(
                    ec, TF_DEFAULT_SELECTION, 1,
                    &scope_sel, &scope_fetched)) &&
                scope_fetched > 0) {
                scope_range.Attach(scope_sel.range);
            } else {
                pic_->GetStart(ec, scope_range.GetAddressOf());
            }
            if (!scope_range) {
                return S_OK;
            }

            VARIANT var;
            VariantInit(&var);
            const HRESULT value_hr = prop->GetValue(
                ec, scope_range.Get(), &var);
            if (SUCCEEDED(value_hr) && var.vt == VT_UNKNOWN &&
                var.punkVal != nullptr) {
                ComPtr<ITfInputScope> input_scope;
                if (SUCCEEDED(var.punkVal->QueryInterface(
                        IID_ITfInputScope_LOCAL,
                        reinterpret_cast<void**>(
                            input_scope.GetAddressOf()))) &&
                    input_scope) {
                    InputScope* scopes = nullptr;
                    UINT count = 0;
                    if (SUCCEEDED(input_scope->GetInputScopes(
                            &scopes, &count)) && scopes) {
                        const std::span<const InputScope> scope_list(
                            scopes, count);
                        browser_text_input_mode_ =
                            SelectBrowserTextInputMode(
                                true, false, scope_list);
                        browser_scope_hides_field_type_ =
                            InputScopesHideFieldType(scope_list);
                        action_succeeded_ = true;
                        ::CoTaskMemFree(scopes);
                    }
                }
            }
            VariantClear(&var);
            logger::LogFormat(
                logger::Level::Debug,
                L"DetectBrowserTextInputMode: success=%d, mode=%d",
                action_succeeded_ ? 1 : 0,
                static_cast<int>(browser_text_input_mode_));
            return S_OK;
        }

        if (action_ == EditAction::DetectTextInputScope || action_ == EditAction::DetectEnterReplayScope) {
            action_succeeded_ = true;
            is_convertible_ = false;

            ComPtr<ITfReadOnlyProperty> prop;
            if (SUCCEEDED(pic_->GetAppProperty(GUID_PROP_INPUTSCOPE_LOCAL, prop.GetAddressOf())) && prop) {
                ComPtr<ITfRange> scope_range;
                TF_SELECTION scope_sel{};
                ULONG scope_fetched = 0;
                if (SUCCEEDED(pic_->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &scope_sel, &scope_fetched)) && scope_fetched > 0) {
                    scope_range.Attach(scope_sel.range);
                } else {
                    ComPtr<ITfRange> start_range;
                    if (SUCCEEDED(pic_->GetStart(ec, start_range.GetAddressOf()))) {
                        scope_range = start_range;
                    }
                }

                if (scope_range) {
                    VARIANT var;
                    VariantInit(&var);
                    if (SUCCEEDED(prop->GetValue(ec, scope_range.Get(), &var))) {
                        if (var.vt == VT_UNKNOWN && var.punkVal != nullptr) {
                            ComPtr<ITfInputScope> input_scope;
                            if (SUCCEEDED(var.punkVal->QueryInterface(IID_ITfInputScope_LOCAL, reinterpret_cast<void**>(input_scope.GetAddressOf())))) {
                                InputScope* scopes = nullptr;
                                UINT count = 0;
                                if (SUCCEEDED(input_scope->GetInputScopes(&scopes, &count)) && scopes) {
                                    bool saw_text_scope = false;
                                    bool saw_password_scope = false;
                                    bool saw_enter_replay_scope = false;
                                    for (UINT i = 0; i < count; ++i) {
                                        saw_text_scope = true;
                                        if (IsPasswordInputScope(scopes[i])) {
                                            saw_password_scope = true;
                                            break;
                                        }
                                        if (IsEnterReplayInputScope(scopes[i])) {
                                            saw_enter_replay_scope = true;
                                        }
                                    }
                                    is_convertible_ = !saw_password_scope &&
                                        (action_ == EditAction::DetectTextInputScope ? saw_text_scope : saw_enter_replay_scope);
                                    ::CoTaskMemFree(scopes);
                                }
                            }
                        }
                        VariantClear(&var);
                    }
                }
            }

            logger::LogFormat(logger::Level::Debug,
                              L"%s: convertible = %s",
                              action_ == EditAction::DetectTextInputScope ? L"DetectTextInputScope" : L"DetectEnterReplayScope",
                              is_convertible_ ? L"TRUE" : L"FALSE");
            return S_OK;
        }

        if (ime_->IsSecureInputContext()) {
            logger::Log(logger::Level::Info, L"EditSession: secure context detected, clearing state and skipping action");
            if (ime_->HasActiveComposition()) {
                // A session asked for with a read lock cannot end the
                // composition; one that can write is queued to do it.
                if (IsReadOnlyEditAction(action_)) {
                    ime_->QueueFinishCompositionAsShown();
                } else {
                    ime_->EndComposition(ec);
                }
            }
            ime_->ClearSensitiveState(false);
            return S_OK;
        }

        if (action_ == EditAction::RestoreRaw ||
            action_ == EditAction::RestoreRawBackspace ||
            action_ == EditAction::RestoreRawAsTyped) {
            action_succeeded_ = ime_->TryRestoreLastCommittedRaw(
                ec, pic_, action_ == EditAction::RestoreRawBackspace,
                action_ == EditAction::RestoreRawAsTyped);
            return S_OK;
        }

        if (action_ == EditAction::SmartUndoCorrection) {
            action_succeeded_ =
                ime_->TrySmartUndoLastCommittedCorrection(ec, pic_);
            return S_OK;
        }

        if (action_ == EditAction::CancelTelegramNativeSelection) {
            action_succeeded_ = ime_->CollapseTelegramNativeSelection(ec, pic_);
            return S_OK;
        }
        
        ComPtr<ITfRange> range;
        TF_SELECTION sel{};
        ULONG fetched = 0;
        HRESULT hr = S_OK;
        if (requested_range_) {
            hr = requested_range_->Clone(range.GetAddressOf());
            if (FAILED(hr) || !range) return FAILED(hr) ? hr : E_FAIL;
        } else {
            hr = pic_->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &sel, &fetched);
            logger::LogFormat(logger::Level::Info, L"GetSelection returned hr = 0x%08X, fetched = %u", hr, fetched);
            if (FAILED(hr) || fetched == 0) {
                logger::Log(logger::Level::Error, L"GetSelection failed or returned fetched = 0");
                return E_FAIL;
            }
            range.Attach(sel.range);
        }

        if (action_ == EditAction::SelectionIsNonEmpty) {
            BOOL selection_empty = TRUE;
            HRESULT hrEmpty = range->IsEmpty(ec, &selection_empty);
            if (FAILED(hrEmpty)) {
                return hrEmpty;
            }
            is_convertible_ = !selection_empty;
            action_succeeded_ = true;
            return S_OK;
        }

        if (action_ == EditAction::MeasureTextBeforeCaret) {
            const HRESULT hrRead = ReadTextBeforeCaret(
                ec, range.Get(), &chars_before_caret_, &text_before_word_);
            if (FAILED(hrRead)) {
                return hrRead;
            }
            action_succeeded_ = true;
            return S_OK;
        }

        if (action_ == EditAction::FindCommittedWord) {
            BOOL selection_empty = FALSE;
            action_succeeded_ =
                SUCCEEDED(range->IsEmpty(ec, &selection_empty)) &&
                selection_empty &&
                ime_->IsCommittedWordBefore(ec, range.Get());
            return S_OK;
        }

        if (action_ == EditAction::CaptureShorthandSelection) {
            action_succeeded_ = ime_->CaptureTsfShorthandSelection(
                ec, range.Get(), ch_);
            return S_OK;
        }

        auto commit_fallback_text = [&](const std::wstring& text) -> HRESULT {
            if (text.empty()) {
                return S_OK;
            }

            ComPtr<ITfRange> fallback_range;
            HRESULT hrFallback = range->Clone(fallback_range.GetAddressOf());
            if (FAILED(hrFallback) || !fallback_range) {
                return FAILED(hrFallback) ? hrFallback : E_FAIL;
            }

            hrFallback = fallback_range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.length()));
            if (FAILED(hrFallback)) {
                return hrFallback;
            }

            fallback_range->Collapse(ec, TF_ANCHOR_END);
            TF_SELECTION fallback_sel;
            fallback_sel.range = fallback_range.Get();
            fallback_sel.style.ase = TF_AE_NONE;
            fallback_sel.style.fInterimChar = FALSE;
            hrFallback = pic_->SetSelection(ec, 1, &fallback_sel);
            ime_->ClearSensitiveState(false);
            return hrFallback;
        };

        if (action_ == EditAction::BrowserUrlReconvertTest ||
            action_ == EditAction::BrowserUrlReconvertApply) {
            const bool apply =
                action_ == EditAction::BrowserUrlReconvertApply;
            if (ime_->HasActiveComposition() ||
                !ime_->IsBrowserUrlNativeModeActiveForContext(pic_)) {
                return S_OK;
            }

            ResolvedBrowserUrlToken target;
            const HRESULT resolve_hr = ResolveBrowserUrlTokenBeforeCaret(
                ec, range.Get(), &target);
            action_executed_ = SUCCEEDED(resolve_hr);
            if (resolve_hr != S_OK) {
                logger::LogFormat(
                    logger::Level::Debug,
                    L"Browser URL typed reconversion resolve: apply=%d, hr=0x%08X",
                    apply ? 1 : 0, resolve_hr);
                return S_OK;
            }

            const core::InputMethod method = apply
                ? ime_->browser_url_pending_method_
                : ime_->GetEngine().GetInputMethod();
            const core::CorrectionLevel correction_level = apply
                ? ime_->browser_url_pending_correction_level_
                : ime_->GetEngine().GetCorrectionLevel();
            const core::EnglishProtectionLevel english_level = apply
                ? ime_->browser_url_pending_english_level_
                : ime_->GetEngine().GetEnglishProtectionLevel();
            const bool smart_context_protection = apply
                ? ime_->browser_url_pending_smart_context_protection_
                : ime_->GetEngine().GetSmartContextProtection();
            // Asked once to test the key and once to act on it. The act is
            // answered from what the test saw, so a key that leaves the word
            // unchanged is not mistaken for a second press - see
            // core::BrowserUrlTypedKeys.
            auto candidate = target.ends_with_dot
                ? core::BuildBrowserUrlDottedWordCandidate(
                      target.token, ch_, &ime_->browser_url_typed_keys_,
                      apply)
                : core::BuildBrowserUrlTypedReconversionCandidate(
                      target.token, ch_, method, correction_level,
                      english_level, smart_context_protection,
                      &ime_->browser_url_typed_keys_, apply,
                      target.before_token);
            // With a suggestion selected the word can only be retyped with
            // real keys, and this host refuses them: the key goes to the box
            // as typed rather than vanish with a retype that never arrives.
            if (candidate && target.had_suggestion &&
                ime_->injected_input_refused_) {
                SecureEraseString(*candidate);
                candidate.reset();
            }

            if (candidate && !apply) {
                str_ = target.token;
                result_text_ = *candidate;
                is_convertible_ = true;
                action_succeeded_ = true;
            } else if (candidate && apply) {
                const bool exact_pending =
                    ime_->browser_url_pending_context_ &&
                    IsSameComObject(
                        pic_, ime_->browser_url_pending_context_.Get()) &&
                    ch_ == ime_->browser_url_pending_key_ &&
                    method == ime_->GetEngine().GetInputMethod() &&
                    target.token == ime_->browser_url_pending_token_ &&
                    *candidate == ime_->browser_url_pending_replacement_;
                if (exact_pending && target.had_suggestion) {
                    // One backspace takes the selected suggestion, then one
                    // per letter of the word, then the word goes back in with
                    // its mark. Reported here rather than sent: injected keys
                    // must not arrive while this edit session still holds the
                    // document.
                    retype_backspaces_ = target.token.length() + 1;
                    retype_text_ = *candidate;
                    retype_requested_ = true;
                    action_succeeded_ = true;
                    is_convertible_ = true;
                    logger::LogFormat(
                        logger::Level::Debug,
                        L"Browser URL typed reconversion retype: backspaces=%zu, text_len=%zu",
                        retype_backspaces_, retype_text_.length());
                } else if (exact_pending) {
                    const HRESULT text_hr = target.range->SetText(
                        ec, 0, candidate->c_str(),
                        static_cast<LONG>(candidate->length()));
                    const auto place_caret_at_range_end = [&]() {
                        ComPtr<ITfRange> caret_range;
                        HRESULT caret_hr = target.range->Clone(
                            caret_range.GetAddressOf());
                        if (SUCCEEDED(caret_hr) && caret_range) {
                            caret_hr = caret_range->Collapse(
                                ec, TF_ANCHOR_END);
                        }
                        if (SUCCEEDED(caret_hr) && caret_range) {
                            TF_SELECTION caret_selection{};
                            caret_selection.range = caret_range.Get();
                            caret_selection.style.ase = TF_AE_NONE;
                            caret_selection.style.fInterimChar = FALSE;
                            caret_hr = pic_->SetSelection(
                                ec, 1, &caret_selection);
                        }
                        return caret_hr;
                    };

                    HRESULT selection_hr = E_FAIL;
                    if (SUCCEEDED(text_hr)) {
                        selection_hr = place_caret_at_range_end();
                    }
                    HRESULT rollback_text_hr = S_FALSE;
                    HRESULT rollback_selection_hr = S_FALSE;
                    bool rollback_succeeded = false;
                    if (SUCCEEDED(text_hr) && FAILED(selection_hr)) {
                        rollback_text_hr = target.range->SetText(
                            ec, 0, target.token.c_str(),
                            static_cast<LONG>(target.token.length()));
                        if (SUCCEEDED(rollback_text_hr)) {
                            rollback_selection_hr =
                                place_caret_at_range_end();
                        }
                        rollback_succeeded =
                            SUCCEEDED(rollback_text_hr) &&
                            SUCCEEDED(rollback_selection_hr);
                    }
                    action_succeeded_ =
                        SUCCEEDED(text_hr) &&
                        (SUCCEEDED(selection_hr) || !rollback_succeeded);
                    is_convertible_ = action_succeeded_;
                    logger::LogFormat(
                        action_succeeded_ ? logger::Level::Debug
                                          : logger::Level::Warning,
                        L"Browser URL typed reconversion apply: text_hr=0x%08X, selection_hr=0x%08X, rollback_text_hr=0x%08X, rollback_selection_hr=0x%08X, rollback_ok=%d, source_len=%zu, replacement_len=%zu",
                        text_hr, selection_hr, rollback_text_hr,
                        rollback_selection_hr,
                        rollback_succeeded ? 1 : 0,
                        target.token.length(), candidate->length());
                }
            }

            logger::LogFormat(
                logger::Level::Debug,
                L"Browser URL typed reconversion: apply=%d, source_len=%zu, candidate_len=%zu, accepted=%d",
                apply ? 1 : 0, target.token.length(),
                candidate ? candidate->length() : 0,
                is_convertible_ ? 1 : 0);
            if (candidate) {
                SecureEraseString(*candidate);
            }
            SecureEraseString(target.token);
            return S_OK;
        }
        if (action_ == EditAction::DirectProcessChar) {
            logger::Log(logger::Level::Info, L"EditAction::DirectProcessChar");
            if (ime_->HasDirectInlineState()) {
                bool inline_state_valid = false;
                // Tells "the host would not let us look" apart from "the text
                // simply changed" - only the former means range editing is
                // unusable in this host.
                bool range_api_refused = false;
                if (ime_->direct_inline_display_length_ > 0) {
                    BOOL selection_empty = TRUE;
                    if (SUCCEEDED(range->IsEmpty(ec, &selection_empty)) && selection_empty) {
                        ComPtr<ITfRange> check_range;
                        if (SUCCEEDED(range->Clone(check_range.GetAddressOf())) && check_range) {
                            if (SUCCEEDED(check_range->Collapse(ec, TF_ANCHOR_START))) {
                                LONG shifted = 0;
                                LONG to_shift = -static_cast<LONG>(ime_->direct_inline_display_length_);
                                if (SUCCEEDED(check_range->ShiftStart(ec, to_shift, &shifted, nullptr)) && (shifted == to_shift || shifted == -to_shift)) {
                                    std::wstring text_buf(ime_->direct_inline_display_length_, L'\0');
                                    ULONG fetched_chars = 0;
                                    if (SUCCEEDED(check_range->GetText(ec, 0, &text_buf[0], static_cast<ULONG>(text_buf.size()), &fetched_chars)) && fetched_chars == ime_->direct_inline_display_length_) {
                                        std::wstring expected_display = ime_->GetEngine().GetDisplayString();
                                        if (text_buf == expected_display) {
                                            inline_state_valid = true;
                                        } else if (ime_->IsWordTsfInlineApp() &&
                                                   ime_->GetEngine().UpdateCasingFromHost(text_buf)) {
                                            inline_state_valid = true;
                                            logger::LogFormat(
                                                logger::Level::Info,
                                                L"Inline validation: accepted host casing update (len: %zu)",
                                                text_buf.length());
                                        } else {
                                            logger::LogFormat(logger::Level::Info, L"Inline validation: text mismatch (len: %zu vs %zu)", text_buf.length(), expected_display.length());
                                        }
                                        SecureEraseString(expected_display);
                                    } else {
                                        range_api_refused = true;
                                        logger::LogFormat(logger::Level::Info, L"Inline validation: GetText failed or fetched incorrect length %u", fetched_chars);
                                    }
                                    SecureEraseString(text_buf);
                                } else {
                                    range_api_refused = true;
                                    logger::LogFormat(logger::Level::Info, L"Inline validation: ShiftStart failed to shift expected characters (shifted %d vs %d)", shifted, to_shift);
                                }
                            }
                        }
                    } else {
                        logger::Log(logger::Level::Info, L"Inline validation: selection is non-empty");
                    }
                } else {
                    inline_state_valid = true;
                }

                // Gate on the HOST, not on UseCorelTsfInline(): that predicate
                // also folds in CorelInlineMode and the sticky "range edit
                // unsupported" flag, so the moment either of those flipped, the
                // bail-out below went silent and every key fell through to the
                // reset - which is what the log shows (ShiftStart refused on
                // every key, and not one "host cannot shift a range" warning).
                if (inline_state_valid) {
                    ime_->NoteCorelTsfInlineValidationOutcome(true, false);
                } else if (ime_->IsCorelDrawApp() &&
                           ime_->NoteCorelTsfInlineValidationOutcome(
                               false, range_api_refused)) {
                    // Bail out without touching the document AND without
                    // touching the inline state: leaving action_succeeded_
                    // false makes the caller retry this very keystroke on the
                    // synthetic path, and that path needs the word accumulated
                    // so far to work out how many characters to rewrite.
                    // Resetting here is what turned a host that cannot read its
                    // own text back into a stream of raw keystrokes ("thu73"):
                    // every key started a fresh word, so no tone key ever had a
                    // vowel to attach to.
                    logger::Log(
                        logger::Level::Info,
                        L"CorelInlineMode: inline validation failed; handing "
                        L"this key to the synthetic path with the word intact");
                    return S_OK;
                } else {
                    logger::LogFormat(
                        logger::Level::Info,
                        L"Invalid inline state detected in DirectProcessChar, "
                        L"resetting inline state (api_refused=%d corel=%d "
                        L"corel_inline=%d pic=%d)",
                        range_api_refused ? 1 : 0,
                        ime_->IsCorelDrawApp() ? 1 : 0,
                        ime_->UseCorelTsfInline(pic_) ? 1 : 0,
                        pic_ ? 1 : 0);
                    ime_->ResetDirectInlineState();
                }
            }

            if (!ime_->HasDirectInlineState()) {
                (void)ime_->CaptureTsfShorthandSelection(
                    ec, range.Get(), ch_);
                if (ime_->enable_auto_capitalize_) {
                    const auto host_probe =
                        ProbeAutoCapitalizeAtRange(ec, range.Get());
                    const bool control_says =
                        ShouldAutoCapitalizeAtFocusedControl();
                    const bool typed_says =
                        ime_->TypedContextStartsSentence();
                    const bool capitalize =
                        auto_capitalize::ShouldAutoCapitalize(
                            host_probe, control_says, typed_says);
                    // One line per word start, and it names every source: a
                    // host that reports mid-sentence text it should not have is
                    // the difference between this working and not.
                    logger::LogFormat(
                        logger::Level::Info,
                        L"Auto-capitalize first direct inline key: host=%s control=%d typed=%d -> %d",
                        auto_capitalize::HostProbeName(host_probe),
                        control_says ? 1 : 0, typed_says ? 1 : 0,
                        capitalize ? 1 : 0);
                    if (capitalize) {
                        ch_ = core::rules::ToUpper(ch_);
                    }
                }
                ime_->GetEngine().Clear();
            }

            std::wstring old_disp = ime_->GetEngine().GetDisplayString();
            ime_->GetEngine().ProcessKey(ch_);
            std::wstring disp = ime_->GetEngine().GetDisplayString();
            logger::LogFormat(logger::Level::Info, L"Direct inline display length: %zu", disp.length());
            bool text_applied = false;
            HRESULT hrDirect = ime_->ReplaceDirectInlineText(
                ec, pic_, range.Get(), disp, old_disp, ch_, &text_applied);
            SecureEraseString(disp);
            SecureEraseString(old_disp);
            action_succeeded_ = ShouldConsumeDirectInlineMutation(
                SUCCEEDED(hrDirect), text_applied);
            if (FAILED(hrDirect) && !text_applied) return hrDirect;
            if (FAILED(hrDirect)) {
                logger::LogFormat(
                    logger::Level::Warning,
                    L"Direct inline caret update failed after text mutation; key remains consumed: hr=0x%08X",
                    hrDirect);
            }
        }
        else if (action_ == EditAction::DirectBackspace) {
            logger::Log(logger::Level::Info, L"EditAction::DirectBackspace");
            if (ime_->HasDirectInlineState()) {
                bool inline_state_valid = false;
                bool range_api_refused = false;
                if (ime_->direct_inline_display_length_ > 0) {
                    BOOL selection_empty = TRUE;
                    if (SUCCEEDED(range->IsEmpty(ec, &selection_empty)) && selection_empty) {
                        ComPtr<ITfRange> check_range;
                        if (SUCCEEDED(range->Clone(check_range.GetAddressOf())) && check_range) {
                            if (SUCCEEDED(check_range->Collapse(ec, TF_ANCHOR_START))) {
                                LONG shifted = 0;
                                LONG to_shift = -static_cast<LONG>(ime_->direct_inline_display_length_);
                                if (SUCCEEDED(check_range->ShiftStart(ec, to_shift, &shifted, nullptr)) && (shifted == to_shift || shifted == -to_shift)) {
                                    std::wstring text_buf(ime_->direct_inline_display_length_, L'\0');
                                    ULONG fetched_chars = 0;
                                    if (SUCCEEDED(check_range->GetText(ec, 0, &text_buf[0], static_cast<ULONG>(text_buf.size()), &fetched_chars)) && fetched_chars == ime_->direct_inline_display_length_) {
                                        std::wstring expected_display = ime_->GetEngine().GetDisplayString();
                                        if (text_buf == expected_display) {
                                            inline_state_valid = true;
                                        } else if (ime_->IsWordTsfInlineApp() &&
                                                   ime_->GetEngine().UpdateCasingFromHost(text_buf)) {
                                            inline_state_valid = true;
                                            logger::LogFormat(
                                                logger::Level::Info,
                                                L"Inline validation: accepted host casing update (len: %zu) (backspace)",
                                                text_buf.length());
                                        } else {
                                            logger::LogFormat(logger::Level::Info, L"Inline validation: text mismatch (len: %zu vs %zu) (backspace)", text_buf.length(), expected_display.length());
                                        }
                                        SecureEraseString(expected_display);
                                    } else {
                                        range_api_refused = true;
                                        logger::LogFormat(logger::Level::Info, L"Inline validation: GetText failed or fetched incorrect length %u (backspace)", fetched_chars);
                                    }
                                    SecureEraseString(text_buf);
                                } else {
                                    range_api_refused = true;
                                    logger::LogFormat(logger::Level::Info, L"Inline validation: ShiftStart failed to shift expected characters (shifted %d vs %d) (backspace)", shifted, to_shift);
                                }
                            }
                        }
                    } else {
                        logger::Log(logger::Level::Info, L"Inline validation: selection is non-empty (backspace)");
                    }
                } else {
                    inline_state_valid = true;
                }

                if (!inline_state_valid) {
                    if (ime_->IsCorelDrawApp() &&
                        ime_->NoteCorelTsfInlineValidationOutcome(
                            false, range_api_refused)) {
                        // Leave the inline state alone: the caller's synthetic
                        // backspace needs it, and it refuses outright when the
                        // state has been cleared - which is how a Backspace
                        // ended up reaching CorelDRAW raw.
                        logger::Log(
                            logger::Level::Info,
                            L"CorelInlineMode: inline validation failed "
                            L"(backspace); handing this key to the synthetic "
                            L"path with the word intact");
                        action_succeeded_ = false;
                        return S_OK;
                    }
                    logger::Log(logger::Level::Info, L"Invalid inline state detected in DirectBackspace, resetting inline state");
                    ime_->ResetDirectInlineState();
                    action_succeeded_ = false;
                    return S_OK;
                }
            }

            if (ime_->HasDirectInlineState()) {
                ime_->GetEngine().BackspaceDisplayChar();
                std::wstring raw = ime_->GetEngine().GetRawString();
                std::wstring disp = ime_->GetEngine().GetDisplayString();
                logger::LogFormat(logger::Level::Info, L"Direct backspace: raw_empty = %s, display_length = %zu", raw.empty() ? L"TRUE" : L"FALSE", disp.length());
                bool text_applied = false;
                HRESULT hrDirect = ime_->ReplaceDirectInlineText(
                    ec, pic_, range.Get(), disp, L"", 0, &text_applied);
                logger::LogFormat(logger::Level::Info, L"Direct backspace replace returned hr = 0x%08X", hrDirect);
                action_succeeded_ = ShouldConsumeDirectInlineMutation(
                    SUCCEEDED(hrDirect), text_applied);
                if (raw.empty()) {
                    ime_->ResetDirectInlineState();
                }
                SecureEraseString(raw);
                SecureEraseString(disp);
                if (FAILED(hrDirect) && !text_applied) return hrDirect;
                if (FAILED(hrDirect)) {
                    logger::LogFormat(
                        logger::Level::Warning,
                        L"Direct inline backspace caret update failed after text mutation; key remains consumed: hr=0x%08X",
                        hrDirect);
                }
            }
        }
        else if (action_ == EditAction::DirectCommit) {
            logger::LogFormat(logger::Level::Info, L"EditAction::DirectCommit: has_delimiter = %s", ch_ != 0 ? L"TRUE" : L"FALSE");
            const wchar_t transform_delimiter =
                core::ResolveCommitTransformDelimiter(
                    ch_, host_owned_commit_delimiter_);
            std::wstring raw = ime_->GetEngine().GetRawString();
            std::wstring pre_speller =
                ime_->GetEngine().GetPreCorrectionDisplayString();
            core::EngineDisplayResult engine_display =
                ime_->GetEngine().GetDisplayResult();
            std::wstring committed_display = engine_display.text;
            CommitUndoEntry::TransformKind transform_kind =
                engine_display.HasSpellerCorrection()
                    ? CommitUndoEntry::TransformKind::SpellerCorrection
                    : CommitUndoEntry::TransformKind::None;

            std::wstring previous_token;
            if (ime_->WantsPreviousToken() && transform_delimiter == L' ' &&
                !ime_->IsExcelApp() && !ime_->IsInkscapeApp() &&
                !ime_->IsFakeBackspaceApp()) {
                previous_token = ReadImmediatePreviousTokenFromTsf(
                    ec, range.Get(), committed_display);
            }
            const bool allow_previous_token_rewrite =
                !previous_token.empty() && !ime_->IsTelegramProcess() &&
                !ime_->IsInkscapeApp() &&
                ime_->GetFocusedProcessName() != L"anydesk.exe";
            auto transform = ime_->BuildDirectCommitTransformDecision(
                raw, committed_display, pre_speller, transform_delimiter,
                previous_token, allow_previous_token_rewrite,
                host_owned_commit_delimiter_ == 0);
            core::CommitTransformDecision& decision = transform.decision;
            const bool rewrite_requested =
                decision.RequiresRewrite() ||
                transform.caret_offset.has_value();
            bool rewrite_succeeded = false;
            ComPtr<ITfRange> applied_range;
            std::wstring original_text_for_undo;
            if (rewrite_requested) {
                bool text_applied = false;
                HRESULT hrTransform = E_FAIL;
                if (decision.rewrite_scope ==
                    core::CommitRewriteScope::PreviousAndCurrent) {
                    if (TryGetVerifiedTsfTextImmediatelyBeforeCaret(
                            ec, range.Get(), decision.expected_source,
                            applied_range)) {
                        SelectionUpdateScope selection_scope(
                            ime_->is_updating_selection_);
                        hrTransform = applied_range->SetText(
                            ec, 0, decision.text.c_str(),
                            static_cast<LONG>(decision.text.length()));
                        text_applied = SUCCEEDED(hrTransform);
                        if (text_applied) {
                            ComPtr<ITfRange> caret_after;
                            HRESULT caret_hr = applied_range->Clone(
                                caret_after.GetAddressOf());
                            if (SUCCEEDED(caret_hr) && caret_after) {
                                caret_hr = caret_after->Collapse(
                                    ec, TF_ANCHOR_END);
                            }
                            if (SUCCEEDED(caret_hr) && caret_after) {
                                TF_SELECTION selection_after{};
                                selection_after.range = caret_after.Get();
                                selection_after.style.ase = TF_AE_NONE;
                                selection_after.style.fInterimChar = FALSE;
                                caret_hr = pic_->SetSelection(
                                    ec, 1, &selection_after);
                            }
                            if (FAILED(caret_hr)) {
                                hrTransform = caret_hr;
                            }
                        }
                    }
                } else if (VerifyTsfTextImmediatelyBeforeCaret(
                               ec, range.Get(),
                               decision.expected_source)) {
                    hrTransform = ime_->ReplaceDirectInlineText(
                        ec, pic_, range.Get(), decision.text, L"", 0,
                        &text_applied,
                        transform.caret_offset
                            ? applied_range.GetAddressOf()
                            : nullptr);
                }
                logger::LogFormat(
                    logger::Level::Info,
                    L"Direct commit transform: hr=0x%08X, kind=%d, scope=%d, display_len=%zu",
                    hrTransform, static_cast<int>(decision.transform_kind),
                    static_cast<int>(decision.rewrite_scope),
                    decision.text.length());
                if (SUCCEEDED(hrTransform) || text_applied) {
                    VietnameseIME::ShorthandCaretTransactionResult prepared =
                        VietnameseIME::ShorthandCaretTransactionResult::Applied;
                    if (transform.caret_offset && SUCCEEDED(hrTransform)) {
                        prepared = ime_->PrepareShorthandCaretTransaction(
                            ec, pic_, applied_range.Get(),
                            committed_display, *transform.caret_offset);
                    }
                    rewrite_succeeded = prepared !=
                        VietnameseIME::ShorthandCaretTransactionResult::RolledBack;
                    if (rewrite_succeeded) {
                        committed_display = decision.text;
                        transform_kind = decision.transform_kind;
                        original_text_for_undo = decision.undo_text;
                    }
                }
            }
            if (rewrite_requested && !rewrite_succeeded) {
                ime_->ClearLastCommitUndo();
            } else if (transform_delimiter == L' ' &&
                       !ime_->HasPendingShorthandCaretTransaction()) {
                ime_->CaptureCommitUndoDirectInlineTsf(
                    ec, pic_, committed_display, transform_kind,
                    original_text_for_undo,
                    original_text_for_undo.empty()
                        ? nullptr
                        : applied_range.Get());
            }
            SecureEraseString(previous_token);
            SecureEraseString(pre_speller);
            SecureEraseString(original_text_for_undo);
            ime_->ResetDirectInlineState();
            if (ch_ != 0) {
                ComPtr<ITfRange> delimiter_range;
                TF_SELECTION delimiter_selection{};
                ULONG delimiter_fetched = 0;
                const HRESULT hrGetSelection = pic_->GetSelection(
                    ec, TF_DEFAULT_SELECTION, 1,
                    &delimiter_selection, &delimiter_fetched);
                if (SUCCEEDED(hrGetSelection) && delimiter_fetched > 0 &&
                    delimiter_selection.range) {
                    delimiter_range.Attach(delimiter_selection.range);
                }
                wchar_t delim[2] = { ch_, L'\0' };
                HRESULT hrText = delimiter_range
                    ? delimiter_range->SetText(ec, 0, delim, 1)
                    : E_FAIL;
                logger::LogFormat(logger::Level::Info, L"Direct commit SetText returned hr = 0x%08X", hrText);

                if (delimiter_range) {
                    delimiter_range->Collapse(ec, TF_ANCHOR_END);
                }
                delimiter_selection.range = delimiter_range.Get();
                delimiter_selection.style.ase = TF_AE_NONE;
                delimiter_selection.style.fInterimChar = FALSE;
                HRESULT hrSetSel = delimiter_range
                    ? pic_->SetSelection(ec, 1, &delimiter_selection)
                    : E_FAIL;
                logger::LogFormat(logger::Level::Info, L"Direct commit SetSelection returned hr = 0x%08X", hrSetSel);
                action_succeeded_ = SUCCEEDED(hrText) && SUCCEEDED(hrSetSel);
                if (ime_->last_commit_undo_ &&
                    ime_->last_commit_undo_->is_tsf &&
                    IsSameComObject(
                        pic_, ime_->last_commit_undo_->expected_context.Get())) {
                    ime_->last_commit_undo_->committed_with_ascii_space =
                        action_succeeded_ && ch_ == L' ';
                }
            } else {
                action_succeeded_ = true;
                if (ime_->last_commit_undo_ &&
                    ime_->last_commit_undo_->is_tsf &&
                    IsSameComObject(
                        pic_, ime_->last_commit_undo_->expected_context.Get())) {
                    ime_->last_commit_undo_->committed_with_ascii_space =
                        host_owned_commit_delimiter_ == L' ';
                }
            }
            if (ime_->HasPendingShorthandCaretTransaction()) {
                const auto result =
                    ime_->FinalizeShorthandCaretTransaction(ec, pic_);
                if (result != VietnameseIME::
                        ShorthandCaretTransactionResult::Applied) {
                    ime_->ClearLastCommitUndo();
                }
            }
            SecureEraseString(decision.text);
            SecureEraseString(decision.expected_source);
            SecureEraseString(decision.undo_text);
            SecureEraseString(committed_display);
            SecureEraseString(engine_display.text);
            SecureEraseString(raw);
        }
        
        else if (action_ == EditAction::ProcessChar) {
            logger::Log(logger::Level::Info, L"EditAction::ProcessChar");
            if (ime_->HasActiveComposition()) {
                bool is_selection_at_composition_end = false;
                ComPtr<ITfRange> comp_range;
                if (SUCCEEDED(ime_->active_composition_->GetRange(comp_range.GetAddressOf())) && comp_range) {
                    BOOL selection_empty = TRUE;
                    if (SUCCEEDED(range->IsEmpty(ec, &selection_empty)) && selection_empty) {
                        LONG comparison = 0;
                        if (SUCCEEDED(range->CompareStart(ec, comp_range.Get(), TF_ANCHOR_END, &comparison)) && comparison == 0) {
                            is_selection_at_composition_end = true;
                        }
                    }
                }
                
                if (!is_selection_at_composition_end && !ime_->IsTelegramProcess()) {
                    logger::Log(logger::Level::Info, L"ProcessChar: Selection is not at composition end, committing active composition first");
                    ime_->EndComposition(ec);
                }
            }

            if (!ime_->HasActiveComposition()) {
                logger::Log(logger::Level::Info, L"No active composition, starting new one");
                ime_->ResetDirectInlineState(true);
                (void)ime_->CaptureTsfShorthandSelection(
                    ec, range.Get(), ch_);
                if (ime_->enable_auto_capitalize_) {
                    const auto host_probe =
                        ProbeAutoCapitalizeAtRange(ec, range.Get());
                    const bool control_says =
                        ShouldAutoCapitalizeAtFocusedControl();
                    const bool typed_says =
                        ime_->TypedContextStartsSentence();
                    const bool capitalize =
                        auto_capitalize::ShouldAutoCapitalize(
                            host_probe, control_says, typed_says);
                    // One line per word start, and it names every source: a
                    // host that reports mid-sentence text it should not have is
                    // the difference between this working and not.
                    logger::LogFormat(
                        logger::Level::Info,
                        L"Auto-capitalize first composition key: host=%s control=%d typed=%d -> %d",
                        auto_capitalize::HostProbeName(host_probe),
                        control_says ? 1 : 0, typed_says ? 1 : 0,
                        capitalize ? 1 : 0);
                    if (capitalize) {
                        ch_ = core::rules::ToUpper(ch_);
                    }
                }

                ime_->GetEngine().Clear();
                ime_->GetEngine().ProcessKey(ch_);
                std::wstring disp = ime_->GetEngine().GetDisplayString();
                logger::LogFormat(logger::Level::Info, L"Engine display length: %zu", disp.length());

                HRESULT hrComp = ime_->StartComposition(ec, pic_, range.Get());
                logger::LogFormat(logger::Level::Info, L"StartComposition returned hr = 0x%08X", hrComp);
                if (SUCCEEDED(hrComp)) {
                    HRESULT hrUpdate = ime_->UpdateCompositionText(ec, pic_, range.Get(), disp);
                    logger::LogFormat(logger::Level::Info, L"UpdateCompositionText returned hr = 0x%08X", hrUpdate);
                    if (SUCCEEDED(hrUpdate)) {
                        action_succeeded_ = true;
                    } else {
                        if (ime_->HasActiveComposition()) {
                            ime_->EndComposition(ec);
                        }
                        HRESULT hrFallback = commit_fallback_text(disp);
                        logger::LogFormat(logger::Level::Warning, L"ProcessChar update fallback returned hr = 0x%08X", hrFallback);
                        action_succeeded_ = SUCCEEDED(hrFallback);
                        if (FAILED(hrFallback)) {
                            SecureEraseString(disp);
                            return hrFallback;
                        }
                    }
                } else {
                    BOOL selection_empty = TRUE;
                    HRESULT hrEmpty = range->IsEmpty(ec, &selection_empty);
                    if (SUCCEEDED(hrEmpty) && !selection_empty) {
                        range->SetText(ec, 0, L"", 0);
                        range->Collapse(ec, TF_ANCHOR_START);
                    }
                    HRESULT hrFallback = commit_fallback_text(disp);
                    logger::LogFormat(logger::Level::Warning, L"ProcessChar start fallback returned hr = 0x%08X", hrFallback);
                    action_succeeded_ = SUCCEEDED(hrFallback);
                    if (FAILED(hrFallback)) {
                        SecureEraseString(disp);
                        return hrFallback;
                    }
                }
                SecureEraseString(disp);
            } else {
                logger::Log(logger::Level::Info, L"Active composition exists, updating");
                ime_->GetEngine().ProcessKey(ch_);
                std::wstring disp = ime_->GetEngine().GetDisplayString();
                logger::LogFormat(logger::Level::Info, L"Engine display length: %zu", disp.length());
                HRESULT hrUpdate = ime_->UpdateCompositionText(ec, pic_, range.Get(), disp);
                logger::LogFormat(logger::Level::Info, L"UpdateCompositionText returned hr = 0x%08X", hrUpdate);
                action_succeeded_ = SUCCEEDED(hrUpdate);
                if (FAILED(hrUpdate)) {
                    logger::Log(logger::Level::Warning, L"ProcessChar active update failed; keeping existing composition state");
                    SecureEraseString(disp);
                    return hrUpdate;
                }
                SecureEraseString(disp);
            }
        }
        else if (action_ == EditAction::Backspace) {
            logger::Log(logger::Level::Info, L"EditAction::Backspace");
            if (ime_->HasActiveComposition()) {
                bool is_selection_at_composition_end = false;
                ComPtr<ITfRange> comp_range;
                if (SUCCEEDED(ime_->active_composition_->GetRange(comp_range.GetAddressOf())) && comp_range) {
                    BOOL selection_empty = TRUE;
                    if (SUCCEEDED(range->IsEmpty(ec, &selection_empty)) && selection_empty) {
                        LONG comparison = 0;
                        if (SUCCEEDED(range->CompareStart(ec, comp_range.Get(), TF_ANCHOR_END, &comparison)) && comparison == 0) {
                            is_selection_at_composition_end = true;
                        }
                    }
                }
                
                if (!is_selection_at_composition_end && !ime_->IsTelegramProcess()) {
                    logger::Log(logger::Level::Info, L"Backspace: Selection is not at composition end, committing active composition");
                    ime_->EndComposition(ec);
                    
                    BOOL selection_empty = TRUE;
                    if (SUCCEEDED(range->IsEmpty(ec, &selection_empty)) && !selection_empty) {
                        HRESULT hrReplace = range->SetText(ec, 0, L"", 0);
                        logger::LogFormat(logger::Level::Info, L"Backspace cleared selected text, hr = 0x%08X", hrReplace);
                        action_succeeded_ = SUCCEEDED(hrReplace);
                    } else {
                        // If selection was empty but just moved, we should let the host handle the Backspace key event
                        action_succeeded_ = false;
                    }
                    return S_OK;
                }

                ime_->GetEngine().BackspaceDisplayChar();
                std::wstring disp = ime_->GetEngine().GetDisplayString();
                std::wstring raw = ime_->GetEngine().GetRawString();
                logger::LogFormat(logger::Level::Info, L"Backspace: raw_empty = %s, display_length = %zu", raw.empty() ? L"TRUE" : L"FALSE", disp.length());
                HRESULT hrUpdate = S_OK;
                if (raw.empty()) {
                    hrUpdate = ime_->UpdateCompositionText(ec, pic_, range.Get(), L"");
                    ime_->EndComposition(ec);
                } else {
                    hrUpdate = ime_->UpdateCompositionText(ec, pic_, range.Get(), disp);
                }
                action_succeeded_ = SUCCEEDED(hrUpdate);
                SecureEraseString(disp);
                SecureEraseString(raw);
            }
        }
        else if (action_ == EditAction::Commit) {
            logger::LogFormat(logger::Level::Info, L"EditAction::Commit: has_delimiter = %s", ch_ != 0 ? L"TRUE" : L"FALSE");
            ime_->shorthand_host_delimiter_consumed_ = false;
            if (ime_->HasActiveComposition()) {
                if (ime_->composition_text_lost_) {
                    // Nothing to commit; EndComposition clears it away.
                } else if (ch_ == L'\xffff') {
                    logger::Log(logger::Level::Info, L"EditAction::Commit: received sentinel L'\\xffff', clearing composition text first to abort");
                    ComPtr<ITfRange> comp_range;
                    if (SUCCEEDED(ime_->active_composition_->GetRange(comp_range.GetAddressOf())) && comp_range) {
                        comp_range->SetText(ec, 0, L"", 0);
                    }
                } else {
                    const wchar_t transform_delimiter =
                        core::ResolveCommitTransformDelimiter(
                            ch_, host_owned_commit_delimiter_);
                    VietnameseIME::AppliedCompositionTransform transform =
                        ime_->ApplyCompositionCommitTransforms(
                            ec, pic_, transform_delimiter,
                            replay_vk_ == 0, &queued_commit_);
                    if (ime_->HasPendingShorthandCaretTransaction()) {
                        // Smart Undo assumes the caret remains after the word.
                        // A CURSOR snippet intentionally violates that contract.
                        ime_->ClearLastCommitUndo();
                    } else {
                        ime_->CaptureCommitUndo(
                            ec, pic_, transform.transform_kind,
                            transform.original_text,
                            transform.display_text,
                            transform.committed_range.Get());
                        if (ime_->last_commit_undo_ &&
                            ime_->last_commit_undo_->is_tsf &&
                            IsSameComObject(
                                pic_, ime_->last_commit_undo_->expected_context.Get())) {
                            ime_->last_commit_undo_->committed_with_ascii_space =
                                host_owned_commit_delimiter_ == L' ';
                        }
                    }
                }
                // What a commit does to the word is done above; one given up
                // has no word left to do it to.
                const HRESULT end_hr = ime_->EndComposition(
                    ec, /*apply_commit_transforms=*/false);
                logger::LogFormat(logger::Level::Info, L"EndComposition returned hr = 0x%08X", end_hr);
            }
            wchar_t inserted_delimiter = ch_;
            const bool owns_host_delimiter =
                inserted_delimiter == 0 &&
                host_owned_commit_delimiter_ != 0 &&
                ime_->HasPendingShorthandCaretTransaction();
            if (owns_host_delimiter) {
                inserted_delimiter = host_owned_commit_delimiter_;
            }
            // Whether the delimiter this commit was asked to type is in the
            // document. OnKeyDown hands the key back to the host when it is
            // not, rather than eat a Space nothing typed.
            bool delimiter_placed = true;
            if (inserted_delimiter != 0 && inserted_delimiter != L'\xffff') {
                delimiter_placed = false;
                ComPtr<ITfRange> current_range;
                TF_SELECTION current_sel;
                ULONG current_fetched = 0;
                HRESULT hrSel = pic_->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &current_sel, &current_fetched);
                logger::LogFormat(logger::Level::Info, L"Commit GetSelection returned hr = 0x%08X, fetched = %u", hrSel, current_fetched);
                if (SUCCEEDED(hrSel) && current_fetched > 0) {
                    current_range.Attach(current_sel.range);
                    wchar_t delim[2] = { inserted_delimiter, L'\0' };
                    HRESULT hrText = current_range->SetText(ec, 0, delim, 1);
                    delimiter_placed = SUCCEEDED(hrText);
                    logger::LogFormat(logger::Level::Info, L"Commit SetText returned hr = 0x%08X", hrText);
                    if (ime_->last_commit_undo_ && ime_->last_commit_undo_->is_tsf &&
                        IsSameComObject(pic_, ime_->last_commit_undo_->expected_context.Get())) {
                        ime_->last_commit_undo_->committed_with_ascii_space =
                            SUCCEEDED(hrText) && inserted_delimiter == L' ';
                        logger::LogFormat(
                            logger::Level::Info,
                            L"Commit boundary metadata: set_text_hr=0x%08X, ascii_space=%d",
                            hrText,
                            ime_->last_commit_undo_->committed_with_ascii_space ? 1 : 0);
                    }
                    
                    current_range->Collapse(ec, TF_ANCHOR_END);
                    current_sel.range = current_range.Get();
                    current_sel.style.ase = TF_AE_NONE;
                    current_sel.style.fInterimChar = FALSE;
                    HRESULT hrSetSel = pic_->SetSelection(ec, 1, &current_sel);
                    logger::LogFormat(logger::Level::Info, L"Commit SetSelection returned hr = 0x%08X", hrSetSel);
                    if (owns_host_delimiter && SUCCEEDED(hrText)) {
                        // OnKeyDown will eat the physical host-owned key so the
                        // boundary is inserted exactly once at the range end.
                        ime_->shorthand_host_delimiter_consumed_ = true;
                    }
                }
            }
            if (ime_->HasPendingShorthandCaretTransaction()) {
                const auto result =
                    ime_->FinalizeShorthandCaretTransaction(ec, pic_);
                if (result != VietnameseIME::
                        ShorthandCaretTransactionResult::Applied) {
                    ime_->ClearLastCommitUndo();
                }
            }
            if (replay_vk_ != 0) {
                logger::LogFormat(logger::Level::Info, L"EditSession: replaying key 0x%04X after commit",
                                  vn_ime::LoggableVirtualKey(replay_vk_));
                ime_->SendSyntheticNativeKey(replay_vk_);
            }
            action_succeeded_ = delimiter_placed;
        }
        else if (action_ == EditAction::ReconvertTest || action_ == EditAction::Reconvert) {
            ResolvedReconversionTarget target;
            hr = ResolveReconversionTarget(ec, range.Get(), &target);
            // This probe already runs at the start of every word, so the
            // verdict costs no extra edit session. It is recorded even when the
            // probe fails to find a word, because "the host described nothing"
            // is exactly the case being watched for.
            ime_->NoteHostTextStoreProbe(
                target.host_reported_no_text, target.host_described_text);
            if (hr == S_OK) {
                const core::InputMethod method = ime_->GetEngine().GetInputMethod();
                if (!core::ShouldAttemptTypedReconversion(target.span, ch_, method)) {
                    logger::LogFormat(logger::Level::Debug,
                                      L"Reconvert key skipped by intent: selection_empty=%s target_length=%zu",
                                      target.span.selection_start == target.span.selection_end ? L"TRUE" : L"FALSE",
                                      target.word.length());
                    SecureEraseString(target.word);
                    return S_OK;
                }
                std::optional<core::ReconversionCandidate> candidate = core::BuildReconversionCandidateWithSelection(
                    target.word,
                    target.span.selection_start - target.span.start,
                    target.span.selection_end - target.span.start,
                    ch_,
                    method);
                logger::LogFormat(logger::Level::Debug, L"Reconvert key target_length=%zu candidate_length=%zu valid=%s",
                                  target.word.length(),
                                  candidate ? candidate->replacement.length() : 0,
                                  candidate ? L"TRUE" : L"FALSE");
                // A word that may be the page's own, in a transitory store:
                // the key goes its ordinary way. See
                // vn_ime::TransitoryRewriteAllowed.
                if (candidate && IsTransitoryContext(pic_) &&
                    target.span.selection_start == target.span.selection_end &&
                    target.span.selection_end == target.span.end &&
                    !ime_->TransitoryRewriteAllowed(
                        pic_, target.chars_before_caret, target.word.back(),
                        TextBeforeWordAt(ec, range.Get()),
                        target.nothing_typed_after,
                        vn_ime::ReconversionOnlyAppendsKey(
                            target.word, candidate->replacement, ch_, true))) {
                    logger::Log(logger::Level::Debug,
                                L"Reconvert skipped: the word before the caret is not known to be typed here");
                    SecureEraseString(candidate->replacement);
                    SecureEraseString(target.word);
                    return S_OK;
                }
                if (candidate) {
                    const std::wstring& new_word = candidate->replacement;
                    result_text_ = new_word;
                    if (action_ == EditAction::ReconvertTest) {
                        is_convertible_ = true;
                    } else {
                        if (ime_->HasActiveComposition()) {
                            logger::Log(
                                logger::Level::Warning,
                                L"Reconvert apply skipped because a composition appeared after the test phase");
                            SecureEraseString(candidate->replacement);
                            SecureEraseString(target.word);
                            return S_OK;
                        }

                        // A transitory store again (see TryRestoreLastCommittedRaw):
                        // Devin kept the committed word and put the composition
                        // beside it, so "vơ" and then i1 came out vơvới. With
                        // the caret at the end of the word, real Backspaces
                        // reach all of it: the host deletes the word, the new
                        // one goes in as characters, and the next keys go on
                        // with it as a passive word (BeginPassiveReconvertedWord).
                        if (IsTransitoryContext(pic_) &&
                            target.span.selection_start == target.span.selection_end &&
                            target.span.selection_end == target.span.end &&
                            candidate->selection_start == new_word.length() &&
                            candidate->selection_end == new_word.length()) {
                            std::wstring raw_keys =
                                core::rules::ReconstructRawKeys(new_word, method);
                            ime_->pending_native_resume_ =
                                ime_->BeginPassiveReconvertedWord(
                                    pic_, raw_keys, new_word,
                                    target.word.length());
                            SecureEraseString(raw_keys);
                            logger::LogFormat(
                                logger::Level::Info,
                                L"Reconvert: transitory store, passive word with "
                                L"%zu native Backspace(s) and %zu character(s)",
                                ime_->pending_native_resume_->backspaces,
                                ime_->pending_native_resume_->literal.length());
                            is_convertible_ = true;
                            SecureEraseString(candidate->replacement);
                            SecureEraseString(target.word);
                            return S_OK;
                        }
                        // The caret inside the word: "vưn" with the caret
                        // after vư, and o, is vươn - and Devin showed vvươn.
                        // Backspaces cannot reach the text to the right of the
                        // caret, so Delete takes that and Backspace the rest;
                        // the new word goes in as text, and Left puts the
                        // caret back where the candidate keeps it. No
                        // composition is left open: the next key reconverts
                        // the word again from its new caret position. A
                        // candidate that left the caret short of the end of
                        // the word, with the caret at the end, comes here too.
                        if (IsTransitoryContext(pic_) &&
                            target.span.selection_start == target.span.selection_end &&
                            target.span.selection_end <= target.span.end &&
                            target.span.selection_start >= target.span.start &&
                            candidate->selection_start == candidate->selection_end &&
                            candidate->selection_end <= new_word.length()) {
                            VietnameseIME::NativeResumePlan resume;
                            resume.deletes =
                                target.span.end - target.span.selection_end;
                            resume.backspaces =
                                target.span.selection_start - target.span.start;
                            resume.literal = new_word;
                            resume.lefts =
                                new_word.length() - candidate->selection_end;
                            ime_->pending_native_resume_ = std::move(resume);
                            logger::LogFormat(
                                logger::Level::Info,
                                L"Reconvert: transitory store, caret inside the word: "
                                L"%zu Delete(s), %zu Backspace(s), %zu character(s), %zu Left(s)",
                                ime_->pending_native_resume_->deletes,
                                ime_->pending_native_resume_->backspaces,
                                ime_->pending_native_resume_->literal.length(),
                                ime_->pending_native_resume_->lefts);
                            ime_->GetEngine().Clear();
                            is_convertible_ = true;
                            SecureEraseString(candidate->replacement);
                            SecureEraseString(target.word);
                            return S_OK;
                        }

                        std::wstring raw_keys = core::rules::ReconstructRawKeys(new_word, method);
                        // new_word is what goes on screen below; the keys
                        // rebuilt for it may read otherwise ("lắ" is "laws").
                        ime_->GetEngine().RestoreWord(raw_keys, new_word);

                        const size_t original_selection_start =
                            target.span.selection_start - target.span.start;
                        const size_t original_selection_end =
                            target.span.selection_end - target.span.start;
                        const bool is_fake_bs = ime_->IsFakeBackspaceApp();
                        const HRESULT hrComp = is_fake_bs ? E_FAIL :
                            ime_->StartComposition(ec, pic_, target.range.Get());
                        const bool started_composition =
                            SUCCEEDED(hrComp) && ime_->HasActiveComposition();

                        HRESULT hrSet = E_FAIL;
                        if (started_composition) {
                            hrSet = ime_->UpdateCompositionText(ec, pic_, target.range.Get(), new_word);
                        } else {
                            // Preserve direct replacement fallback for hosts that
                            // reject TSF compositions or in fake backspace mode.
                            hrSet = target.range->SetText(ec, 0, new_word.c_str(), static_cast<LONG>(new_word.length()));
                        }

                        const HRESULT hrSelection = SUCCEEDED(hrSet)
                            ? RestoreReconversionSelectionAt(
                                  ec, pic_, target.range.Get(),
                                  candidate->selection_start,
                                  candidate->selection_end)
                            : hrSet;
                        is_convertible_ =
                            SUCCEEDED(hrSet) && SUCCEEDED(hrSelection);

                        if (is_convertible_ && is_fake_bs) {
                            ime_->direct_inline_display_length_ = new_word.length();
                            VietnameseIME::FakeBackspaceResumeEntry resume_entry;
                            resume_entry.raw_keys = raw_keys;
                            resume_entry.display_text = new_word;
                            resume_entry.method = method;
                            resume_entry.committed_tick = ::GetTickCount64();
                            resume_entry.hwnd = GetBestFocusWindow();
                            resume_entry.has_trailing_space = false;
                            ime_->ClearFakeBackspaceResume();
                            ime_->fake_backspace_resume_entry_ = std::move(resume_entry);
                        }

                        if (!is_convertible_) {
                            // SetText and SetSelection form one logical edit.
                            // Restore the original word/caret before allowing
                            // the caller to fall back to ordinary key input.
                            const HRESULT hrRollbackText = target.range->SetText(
                                ec, 0, target.word.c_str(),
                                static_cast<LONG>(target.word.length()));
                            HRESULT hrEnd = S_OK;
                            if (started_composition && ime_->HasActiveComposition()) {
                                hrEnd = ime_->EndComposition(ec, false);
                            }
                            const HRESULT hrRollbackSelection =
                                SUCCEEDED(hrRollbackText) && SUCCEEDED(hrEnd)
                                ? RestoreReconversionSelectionAt(
                                      ec, pic_, target.range.Get(),
                                      original_selection_start,
                                      original_selection_end)
                                : E_FAIL;
                            const bool rolled_back =
                                SUCCEEDED(hrRollbackText) &&
                                SUCCEEDED(hrEnd) &&
                                SUCCEEDED(hrRollbackSelection);
                            logger::LogFormat(
                                logger::Level::Warning,
                                L"Reconvert apply failed: start=0x%08X set=0x%08X selection=0x%08X rollback_text=0x%08X rollback_end=0x%08X rollback_selection=0x%08X rolled_back=%d",
                                hrComp, hrSet, hrSelection, hrRollbackText,
                                hrEnd, hrRollbackSelection,
                                rolled_back ? 1 : 0);

                            ime_->GetEngine().Clear();
                            // If rollback itself is incomplete, consume the
                            // key rather than risk applying it twice to text
                            // whose host state is now uncertain.
                            is_convertible_ = !rolled_back;
                        }
                        SecureEraseString(raw_keys);
                    }
                }
                if (candidate) {
                    SecureEraseString(candidate->replacement);
                }
                SecureEraseString(target.word);
            }
        }
        else if (action_ == EditAction::QueryReconversionRange ||
                 action_ == EditAction::ReadReconversionText ||
                 action_ == EditAction::StartReconversion) {
            ResolvedReconversionTarget target;
            hr = ResolveReconversionTarget(ec, range.Get(), &target);
            if (hr == S_OK && IsReconvertableWord(target.word, ime_->GetEngine().GetInputMethod())) {
                if (action_ == EditAction::QueryReconversionRange) {
                    result_range_ = target.range;
                    is_convertible_ = true;
                } else if (action_ == EditAction::ReadReconversionText) {
                    result_text_ = target.word;
                    is_convertible_ = true;
                } else if (!ime_->HasActiveComposition()) {
                    core::rules::ReconversionSpan restore_span = target.span;
                    TF_SELECTION current_selection{};
                    ULONG current_fetched = 0;
                    if (SUCCEEDED(pic_->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &current_selection, &current_fetched)) &&
                        current_fetched > 0) {
                        ComPtr<ITfRange> current_range;
                        current_range.Attach(current_selection.range);
                        ResolvedReconversionTarget current_target;
                        if (ResolveReconversionTarget(ec, current_range.Get(), &current_target) == S_OK) {
                            BOOL equal_start = FALSE;
                            BOOL equal_end = FALSE;
                            if (SUCCEEDED(target.range->IsEqualStart(ec, current_target.range.Get(), TF_ANCHOR_START, &equal_start)) &&
                                SUCCEEDED(target.range->IsEqualEnd(ec, current_target.range.Get(), TF_ANCHOR_END, &equal_end)) &&
                                equal_start && equal_end) {
                                restore_span.selection_start = target.span.start +
                                    (current_target.span.selection_start - current_target.span.start);
                                restore_span.selection_end = target.span.start +
                                    (current_target.span.selection_end - current_target.span.start);
                            }
                            SecureEraseString(current_target.word);
                        }
                    }
                    std::wstring raw = core::rules::ReconstructRawKeys(target.word, ime_->GetEngine().GetInputMethod());
                    ime_->GetEngine().Clear();
                    for (wchar_t key : raw) ime_->GetEngine().ProcessKey(key);
                    std::wstring display = ime_->GetEngine().GetDisplayString();
                    if (display == target.word) {
                        HRESULT hrComp = ime_->StartComposition(ec, pic_, target.range.Get());
                        HRESULT hrUpdate = SUCCEEDED(hrComp)
                            ? ime_->UpdateCompositionText(ec, pic_, target.range.Get(), display)
                            : hrComp;
                        HRESULT hrSelection = SUCCEEDED(hrUpdate)
                            ? RestoreReconversionSelection(ec, pic_, target.range.Get(), restore_span, display.length())
                            : hrUpdate;
                        // Told that it failed, the caller has no word to end.
                        // The text is what it was, and stays that.
                        if (SUCCEEDED(hrComp) && FAILED(hrSelection) && ime_->HasActiveComposition()) {
                            ime_->EndComposition(ec, /*apply_commit_transforms=*/false);
                        }
                        is_convertible_ = SUCCEEDED(hrComp) && SUCCEEDED(hrUpdate) && SUCCEEDED(hrSelection);
                        if (!is_convertible_) {
                            ime_->GetEngine().Clear();
                        }
                    } else {
                        ime_->GetEngine().Clear();
                    }
                    SecureEraseString(raw);
                    SecureEraseString(display);
                }
                SecureEraseString(target.word);
            }
        }
        else if (action_ == EditAction::ReadExcelFormulaPrefix) {
            action_succeeded_ = true;
            is_convertible_ = false;

            ComPtr<ITfRange> check_range;
            if (SUCCEEDED(range->Clone(check_range.GetAddressOf())) && check_range) {
                if (SUCCEEDED(check_range->Collapse(ec, TF_ANCHOR_START))) {
                    LONG shifted = 0;
                    if (SUCCEEDED(check_range->ShiftStart(ec, -1024, &shifted, nullptr))) {
                        LONG num_chars = -shifted;
                        if (num_chars > 0) {
                            std::wstring text_buf(static_cast<size_t>(num_chars), L'\0');
                            ULONG fetched_chars = 0;
                            if (SUCCEEDED(check_range->GetText(ec, 0, &text_buf[0], static_cast<ULONG>(text_buf.size()), &fetched_chars))) {
                                if (fetched_chars < text_buf.size()) {
                                    text_buf.resize(fetched_chars);
                                }
                                result_text_ = std::move(text_buf);
                                is_convertible_ = true;
                            }
                        } else if (num_chars == 0) {
                            result_text_.clear();
                            is_convertible_ = true;
                        }
                    }
                }
            }
        }
        else if (action_ == EditAction::StartCompositionWithText) {
            logger::LogFormat(logger::Level::Info,
                              L"EditAction::StartCompositionWithText: length=%zu",
                              str_.length());
            if (ime_->HasActiveComposition()) {
                ime_->EndComposition(ec);
            }
            // Deliberately no ResetDirectInlineState here: it starts with
            // engine_.SecureClear(), and this session runs with the word the
            // caller has just replayed into the engine. Wiping it dropped the
            // first character of every cell - the next key overwrote it, so
            // "Độc" came out as "9oc65" and "thử" lost its t.

            const HRESULT hrComp = ime_->StartComposition(ec, pic_, range.Get());
            bool composed = false;
            if (SUCCEEDED(hrComp)) {
                const HRESULT hrUpdate =
                    ime_->UpdateCompositionText(ec, pic_, range.Get(), str_);
                composed = SUCCEEDED(hrUpdate);
                if (!composed && ime_->HasActiveComposition()) {
                    ime_->EndComposition(ec);
                }
            }
            if (!composed) {
                // The text was erased to make room for this composition. Put it
                // back as ordinary text rather than losing what was typed; the
                // word simply stops being editable, which is what happened
                // before this path existed.
                const HRESULT hrText = range->SetText(
                    ec, 0, str_.c_str(), static_cast<LONG>(str_.length()));
                logger::LogFormat(
                    logger::Level::Warning,
                    L"StartCompositionWithText fell back to plain text: start=0x%08X set=0x%08X",
                    hrComp, hrText);
                ime_->GetEngine().Clear();
                action_succeeded_ = SUCCEEDED(hrText);
                return S_OK;
            }
            action_succeeded_ = true;
        }
        else if (action_ == EditAction::CommitEscRaw) {
            if (ime_->HasActiveComposition()) {
                ComPtr<ITfRange> commit_range;
                HRESULT update_hr = E_FAIL;
                if (SUCCEEDED(ime_->active_composition_->GetRange(commit_range.GetAddressOf())) && commit_range) {
                    update_hr = ime_->UpdateCompositionText(ec, pic_, commit_range.Get(), str_);
                }
                // The keys as typed are the word Esc asked for, so nothing at
                // commit may rewrite them: not a shorthand that happens to be
                // spelled by them, not a repair.
                ime_->EndComposition(ec, /*apply_commit_transforms=*/false);
                action_succeeded_ = SUCCEEDED(update_hr);
            } else {
                action_succeeded_ = true;
            }
        }
        else if (action_ == EditAction::FinishCompositionAsShown) {
            action_succeeded_ = !ime_->HasActiveComposition() ||
                SUCCEEDED(ime_->EndComposition(
                    ec, /*apply_commit_transforms=*/false));
        }
        else if (action_ == EditAction::TypeOverLostWord) {
            action_succeeded_ = ime_->HasActiveComposition() &&
                SUCCEEDED(ime_->UpdateCompositionText(
                    ec, pic_, range.Get(), std::wstring(1, ch_)));
        }
        else if (action_ == EditAction::DirectRevertRaw) {
            logger::Log(logger::Level::Info, L"EditAction::DirectRevertRaw");
            if (ime_->HasDirectInlineState()) {
                TF_SELECTION direct_selection{};
                ULONG direct_fetched = 0;
                if (SUCCEEDED(pic_->GetSelection(ec, TF_DEFAULT_SELECTION, 1, &direct_selection, &direct_fetched)) && direct_fetched > 0 && direct_selection.range) {
                    HRESULT hrDirect = ime_->ReplaceDirectInlineText(ec, pic_, direct_selection.range, str_);
                    ime_->ResetDirectInlineState();
                    action_succeeded_ = SUCCEEDED(hrDirect);
                    direct_selection.range->Release();
                } else {
                    logger::Log(logger::Level::Warning, L"DirectRevertRaw: GetSelection failed");
                    action_succeeded_ = false;
                }
            } else {
                action_succeeded_ = true;
            }
        }
        
        return S_OK;
    }

private:
    VietnameseIME* ime_;
    ITfContext* pic_;
    EditAction action_;
    wchar_t ch_;
    ComPtr<ITfRange> requested_range_;
    std::atomic<ULONG> ref_count_;
    bool is_convertible_ = false;
    bool action_succeeded_ = false;
    bool action_executed_ = false;
    size_t chars_before_caret_ = 0;
    std::uint64_t text_before_word_ = 0;
    BrowserTextInputMode browser_text_input_mode_ =
        BrowserTextInputMode::NativeComposition;
    bool browser_scope_hides_field_type_ = false;
    std::wstring result_text_;
    ComPtr<ITfRange> result_range_;
    std::wstring str_;
    bool retype_requested_ = false;
    size_t retype_backspaces_ = 0;
    std::wstring retype_text_;
    WORD replay_vk_ = 0;
    wchar_t host_owned_commit_delimiter_ = L'\0';
    ULONGLONG input_scope_generation_ = 0;
    // The composition open when this was asked for, 0 for none.
    ULONGLONG composition_ = 0;
    // Filled only when a commit is queued; zeroed by its own destructor.
    VietnameseIME::QueuedCommitInput queued_commit_;
};


// Creator function used by ClassFactory
HRESULT CreateInstance_VietnameseIME(IUnknown* outer, REFIID riid, void** ppv) {
    if (outer) return CLASS_E_NOAGGREGATION;
    
    VietnameseIME* ime = new (std::nothrow) VietnameseIME();
    if (!ime) return E_OUTOFMEMORY;
    
    HRESULT hr = ime->QueryInterface(riid, ppv);
    ime->Release(); // Balance the constructor ref count (starts at 1)
    return hr;
}

VietnameseIME::VietnameseIME() noexcept
    : registry_thread_(nullptr),
      registry_shutdown_event_(nullptr),
      registry_watch_event_(nullptr),
      config_changed_(false) {
    ClassFactory::IncrementActiveObjects();
    browser_url_pending_token_.reserve(
        core::kMaxRawKeysPerComposition + 1);
    browser_url_pending_replacement_.reserve(
        core::kMaxRawKeysPerComposition + 1);
    wchar_t path[MAX_PATH] = {0};
    if (::GetModuleFileNameW(nullptr, path, MAX_PATH) != 0) {
        host_process_name_ = NormalizeProcessName(path);
        // Kept whole as well, so a rule this service records can say where the
        // app actually lives. Advisory only - see REG_VAL_APP_PROFILE_PATHS.
        host_process_path_.assign(path);
    }
    if (host_process_name_ == L"msedgewebview2.exe") {
        const wchar_t* cmdline = ::GetCommandLineW();
        if (cmdline) {
            std::wstring_view cmd(cmdline);
            if (cmd.find(L"olk.exe") != std::wstring_view::npos ||
                cmd.find(L"\\Microsoft\\Olk\\") != std::wstring_view::npos ||
                cmd.find(L"Microsoft.OutlookForWindows") != std::wstring_view::npos) {
                host_process_name_ = L"olk.exe";
            }
        }
    }
    // See LogUnreliableMarkerEcho.
    synthetic_edit_echo_.marker_unreliable =
        vn_ime::fake_backspace::LosesInjectedKeyMarker(host_process_name_);
}

VietnameseIME::~VietnameseIME() noexcept {
    ClearShorthandCaretTransaction();
    ClearPendingShorthandSelection();
    ClearBrowserUrlPendingReconversion();
    ClearLastCommitUndo();
    ClearTelegramRawReplay();
    ClassFactory::DecrementActiveObjects();
}

// IUnknown Implementation
STDMETHODIMP VietnameseIME::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;

    if (riid == IID_IUnknown || riid == IID_ITfTextInputProcessor) {
        *ppv = static_cast<ITfTextInputProcessor*>(this);
    } else if (riid == IID_ITfTextInputProcessorEx) {
        *ppv = static_cast<ITfTextInputProcessorEx*>(this);
    } else if (riid == IID_ITfKeyEventSink) {
        *ppv = static_cast<ITfKeyEventSink*>(this);
    } else if (riid == IID_ITfThreadFocusSink) {
        *ppv = static_cast<ITfThreadFocusSink*>(this);
    } else if (riid == IID_ITfThreadMgrEventSink) {
        *ppv = static_cast<ITfThreadMgrEventSink*>(this);
    } else if (riid == IID_ITfDisplayAttributeProvider) {
        *ppv = static_cast<ITfDisplayAttributeProvider*>(this);
    } else if (riid == IID_ITfCompositionSink) {
        *ppv = static_cast<ITfCompositionSink*>(this);
    } else if (riid == IID_ITfFunctionProvider) {
        *ppv = static_cast<ITfFunctionProvider*>(this);
    } else if (riid == IID_ITfFnReconversion || riid == IID_ITfFunction) {
        *ppv = static_cast<ITfFnReconversion*>(this);
    } else if (riid == IID_ITfMouseSink) {
        *ppv = static_cast<ITfMouseSink*>(this);
    } else if (riid == IID_ITfTextEditSink) {
        *ppv = static_cast<ITfTextEditSink*>(this);
    } else {
        return E_NOINTERFACE;
    }

    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) VietnameseIME::AddRef() {
    return AddComRef(ref_count_);
}

STDMETHODIMP_(ULONG) VietnameseIME::Release() {
    const ULONG count = ReleaseComRef(ref_count_);
    if (count == 0) {
        delete this;
    }
    return count;
}

// ITfTextInputProcessor Implementation
STDMETHODIMP VietnameseIME::Activate(ITfThreadMgr* ptm, TfClientId tid) {
    return ActivateEx(ptm, tid, 0);
}

STDMETHODIMP VietnameseIME::Deactivate() {
    logger::Log(logger::Level::Info, L"VietnameseIME::Deactivate called.");
    automatic_profile_restore_.Cancel();
    if (HasPendingExcelEditEntryResume()) {
        SettleExcelEditEntryResume(excel_edit_entry_resume_context_.Get());
    }
    ClearExcelEditEntryResume();
    // Finish any user-visible edit while this instance still owns the host
    // thread, and release the timer-held COM reference before deactivation.
    // Leaving the timer armed can replay stale keys after focus has moved.
    FlushPacedSyntheticEdit();
    synthetic_edit_echo_.Clear();
    hotkey_toggle_state_.Reset();
    const bool activation_ready = activation_ready_for_auto_exclude_;
    activation_ready_for_auto_exclude_ = false;
    current_app_explicitly_disabled_ = false;
    ResetInputScopeCheck();
    ResetDirectInlineState();
    browser_not_address_bar_context_.Reset();
    ClearShorthandCaretTransaction();
    ClearLastCommitUndo();
    ClearTelegramRawReplay();
    vn_ime::uia::ReleaseThreadAutomation();
    if (!is_active_) return S_OK;
    // After the is_active_ gate: an instance that never activated never
    // installed, and must not decrement someone else's reference.
    RemovePointerBoundaryHook();
    
    HWND fg_hwnd = ::GetForegroundWindow();
    DWORD fg_pid = 0;
    const DWORD fg_tid = fg_hwnd
        ? ::GetWindowThreadProcessId(fg_hwnd, &fg_pid)
        : 0;
    const std::wstring process_name = host_process_name_.empty()
        ? GetFocusedProcessName()
        : host_process_name_;
    if (ShouldLearnAutomaticOffOnDeactivate(
            enable_app_input_profiles_,
            enable_auto_app_input_profiles_,
            activation_ready,
            IsValidAppProfileProcessName(process_name),
            fg_pid == ::GetCurrentProcessId(),
            fg_tid == ::GetCurrentThreadId())) {
        // Named, because the profile decided here settles whether an
        // application types Vietnamese for the rest of its life, and without
        // the name there is no way afterwards to tell which one was decided
        // for.
        if (AskTrayToRemember(
                vn_ime::tray_ipc::RequestKind::LearnAutomaticOff,
                process_name)) {
            logger::LogFormat(
                logger::Level::Info,
                L"Deactivate asked the tray to learn an Automatic Off profile "
                L"for %ls",
                process_name.c_str());
        } else if (vn_ime::tray_ipc::IsPackagedProcess()) {
            // Writing from here would not reach the registry at all - see
            // tray_ipc.hpp - it would create a private copy that shadows the
            // real settings for this application alone. Losing the rule is the
            // lesser harm, and the next deactivation asks again.
            logger::LogFormat(
                logger::Level::Warning,
                L"Deactivate could not reach the tray for %ls, and this process "
                L"is packaged, so nothing was written",
                process_name.c_str());
        } else {
            IMEConfig deactivate_config = LoadConfigFromRegistry();
            UpsertAppProfilePath(
                deactivate_config.app_profile_paths, process_name,
                host_process_path_);
            if (IsAppInputProfileListFull(
                    deactivate_config.app_input_profiles, process_name)) {
                logger::LogFormat(
                    logger::Level::Warning,
                    L"Deactivate could not remember this app - the per-app list "
                    L"is full at %zu entries",
                    MAX_APP_INPUT_PROFILE_RULES);
            }
            if (LearnAutomaticOffOnDeactivate(
                    deactivate_config, process_name)) {
                if (SaveConfigToRegistry(deactivate_config)) {
                    logger::LogFormat(
                        logger::Level::Info,
                        L"Deactivate learned an Automatic Off profile for %ls",
                        process_name.c_str());
                } else {
                    logger::Log(
                        logger::Level::Warning,
                        L"Deactivate could not persist an Automatic Off "
                        L"profile");
                }
            }
        }
    }
    
    // Shut down registry watcher thread
    if (registry_thread_) {
        if (registry_shutdown_event_) {
            SetEvent(registry_shutdown_event_);
        }
        // The worker owns an IME reference until it exits. Wait for that
        // handoff before closing its events; timing out and freeing this object
        // would leave the worker with a dangling pointer.
        WaitForSingleObject(registry_thread_, INFINITE);
        CloseHandle(registry_thread_);
        registry_thread_ = nullptr;
    }
    if (registry_shutdown_event_) {
        CloseHandle(registry_shutdown_event_);
        registry_shutdown_event_ = nullptr;
    }
    if (registry_watch_event_) {
        CloseHandle(registry_watch_event_);
        registry_watch_event_ = nullptr;
    }
    
    // The word being composed stays in the document as it reads, and its
    // composition is ended rather than let go of open.
    if (active_composition_) {
        ComPtr<ITfRange> word;
        ComPtr<ITfContext> owner;
        if (SUCCEEDED(active_composition_->GetRange(word.GetAddressOf())) && word &&
            SUCCEEDED(word->GetContext(owner.GetAddressOf())) && owner) {
            (void)FinishCompositionAsShown(owner.Get());
        }
    }

    if (mouse_cookie_ != 0 && active_composition_) {
        ComPtr<ITfRange> comp_range;
        if (SUCCEEDED(active_composition_->GetRange(comp_range.GetAddressOf())) && comp_range) {
            ComPtr<ITfContext> context;
            if (SUCCEEDED(comp_range->GetContext(context.GetAddressOf())) && context) {
                ComPtr<ITfMouseTracker> mouse_tracker;
                if (SUCCEEDED(context->QueryInterface(IID_ITfMouseTracker, reinterpret_cast<void**>(mouse_tracker.GetAddressOf())))) {
                    mouse_tracker->UnadviseMouseSink(mouse_cookie_);
                }
            }
        }
        mouse_cookie_ = 0;
    }
    
    ClearSensitiveState(true);
    display_attribute_atom_ = 0;

    for (HWND hwnd : subclassed_hwnds_) {
        if (::IsWindow(hwnd)) {
            ::RemoveWindowSubclass(hwnd, InkscapeSubclassProc, 0x1991);
            logger::LogFormat(logger::Level::Info, L"Removed subclass from Inkscape window 0x%p", hwnd);
        }
    }
    subclassed_hwnds_.clear();

    if (active_subclassed_hwnd_ != nullptr) {
        if (::IsWindow(active_subclassed_hwnd_)) {
            ::RemoveWindowSubclass(active_subclassed_hwnd_, MouseHookSubclassProc, 0x2026);
            logger::LogFormat(logger::Level::Info, L"Deactivate: Removed MouseHookSubclassProc subclass from HWND 0x%p", active_subclassed_hwnd_);
        }
        active_subclassed_hwnd_ = nullptr;
    }
    if (active_subclassed_root_hwnd_ != nullptr) {
        if (::IsWindow(active_subclassed_root_hwnd_)) {
            ::RemoveWindowSubclass(active_subclassed_root_hwnd_, MouseHookSubclassProc, 0x2027);
            logger::LogFormat(logger::Level::Info, L"Deactivate: Removed MouseHookSubclassProc subclass from Root HWND 0x%p", active_subclassed_root_hwnd_);
        }
        active_subclassed_root_hwnd_ = nullptr;
    }

    RemoveThreadCompositionHooks();

    UnadviseSelectionSink();

    UninitThreadMgrEventSink();
    UninitKeySink();
    
    ComPtr<ITfSourceSingle> source_single;
    if (SUCCEEDED(thread_mgr_.As(source_single))) {
        source_single->UnadviseSingleSink(client_id_, IID_ITfFunctionProvider);
    }

    thread_mgr_.Reset();
    client_id_ = 0;
    is_active_ = false;
    
    logger::Log(logger::Level::Info, L"VietnameseIME::Deactivate succeeded.");
    return S_OK;
}

// ITfTextInputProcessorEx Implementation
// Tells TSF the keyboard is open, as the Windows sample IME does when it is
// activated. Neokey registers TIPCAP_SYSTRAYSUPPORT, and the taskbar's input
// indicator reads this compartment. Never set, it showed the crossed circle
// after a reboot until the user switched input methods once.
void VietnameseIME::OpenKeyboardCompartment() noexcept {
    ComPtr<ITfCompartmentMgr> compartment_mgr;
    if (!thread_mgr_ || FAILED(thread_mgr_.As(compartment_mgr)) ||
        !compartment_mgr) {
        return;
    }
    ComPtr<ITfCompartment> compartment;
    if (FAILED(compartment_mgr->GetCompartment(
            GUID_COMPARTMENT_KEYBOARD_OPENCLOSE,
            compartment.GetAddressOf())) ||
        !compartment) {
        return;
    }
    VARIANT current;
    ::VariantInit(&current);
    const bool already_open =
        SUCCEEDED(compartment->GetValue(&current)) &&
        current.vt == VT_I4 && current.lVal != 0;
    ::VariantClear(&current);
    if (already_open) {
        return;
    }
    VARIANT open;
    ::VariantInit(&open);
    open.vt = VT_I4;
    open.lVal = 1;
    const HRESULT hr = compartment->SetValue(client_id_, &open);
    logger::LogFormat(logger::Level::Info,
                      L"Keyboard open compartment set: hr = 0x%08X", hr);
}

STDMETHODIMP VietnameseIME::ActivateEx(ITfThreadMgr* ptm, TfClientId tid, [[maybe_unused]] DWORD dwFlags) {
    logger::LogFormat(logger::Level::Info, L"VietnameseIME::ActivateEx called. tid = %d, dwFlags = %u", tid, dwFlags);
    if (is_active_) return S_OK;
    if (!ptm) return E_INVALIDARG;
    activation_ready_for_auto_exclude_ = false;

    thread_mgr_ = ComPtr<ITfThreadMgr>(ptm);
    client_id_ = tid;
    is_active_ = true;

    InstallPointerBoundaryHook();

    HRESULT hr = InitKeySink();
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Error, L"InitKeySink failed. hr = 0x%08X", hr);
        Deactivate();
        return hr;
    }

    hr = InitThreadMgrEventSink();
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Error, L"InitThreadMgrEventSink failed. hr = 0x%08X", hr);
        Deactivate();
        return hr;
    }

    OpenKeyboardCompartment();

    ComPtr<ITfSourceSingle> source_single;
    if (SUCCEEDED(thread_mgr_.As(source_single))) {
        source_single->AdviseSingleSink(client_id_, IID_ITfFunctionProvider, static_cast<ITfFunctionProvider*>(this));
    }

    // Register Display Attribute GUID to get an atom
    ComPtr<ITfCategoryMgr> category_mgr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfCategoryMgr, reinterpret_cast<void**>(category_mgr.GetAddressOf())))) {
        category_mgr->RegisterGUID(GUID_VietnameseDisplayAttribute, &display_attribute_atom_);
    }

    // Activation can happen in the background, before this thread owns input
    // or before the tray is ready. Keep the request until it is acknowledged.
    automatic_profile_restore_.Begin();
    RetryAutomaticProfileRestore();

    // Load initial config
    ReloadConfig();

    // Set up registry monitoring (skip on Secure Desktop)
    if (!logger::IsSecureDesktop()) {
        registry_shutdown_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        registry_watch_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (registry_shutdown_event_ && registry_watch_event_) {
            // Hold the IME alive for the raw Win32 worker thread. The worker
            // releases this reference on every exit path.
            AddRef();
            registry_thread_ = CreateThread(nullptr, 0, RegistryWatchThreadProc, this, 0, nullptr);
            if (!registry_thread_) {
                Release();
                logger::Log(logger::Level::Error, L"ActivateEx: Failed to create Registry watch thread");
            }
        } else {
            logger::Log(logger::Level::Error, L"ActivateEx: Failed to create Registry watch events");
        }
    }

    logger::Log(logger::Level::Info, L"VietnameseIME::ActivateEx succeeded.");
    activation_ready_for_auto_exclude_ = true;
    EnsureInkscapeSubclassed();
    return S_OK;
}

// ITfKeyEventSink Implementation
STDMETHODIMP VietnameseIME::OnSetFocus(BOOL fForeground) {
    // inline= is how many characters of a word typed without a composition
    // were open when the focus moved; queued= the bursts still waiting to go.
    logger::LogFormat(
        logger::Level::Info,
        L"OnSetFocus called: fForeground = %s, inline=%zu, queued=%zu",
        fForeground ? L"TRUE" : L"FALSE", direct_inline_display_length_,
        paced_edit_groups_.size() - (std::min)(paced_group_next_, paced_edit_groups_.size()));
    if (fForeground) {
        EnsureInkscapeSubclassed();
        // Losing focus invalidates the scope for every host. A repeated gain
        // notification must not clear a word still being composed here.
    }
    if (!fForeground && telegram_boundary_resume_state_.IsPending()) {
        ClearLastCommitUndo();
    }
    if (!fForeground && telegram_raw_replay_state_.IsPending()) {
        ClearTelegramRawReplay();
    }
    FlushPacedSyntheticEdit();
    synthetic_edit_echo_.Clear();
    if (!fForeground) {
        if (IsExcelApp()) {
            ResetExcelFormulaSession(L"foreground_lost");
        }
    }
    if (!fForeground) {
        // The resume entry means "the user just finished this word and may hit
        // Backspace to carry on with it". Leaving the application ends that
        // situation: ClearSensitiveState(false) drops the inline word but keeps
        // the entry, and its own guards do not catch a return to the same edit
        // box within ten seconds - the word would then be resurrected onto text
        // that has moved on.
        ClearFakeBackspaceResume();
    }
    if (!fForeground && thread_mgr_) {
        if (!IsBrowserProcess()) {
            ComPtr<ITfDocumentMgr> doc_mgr;
            if (SUCCEEDED(thread_mgr_->GetFocus(doc_mgr.GetAddressOf())) && doc_mgr) {
                ComPtr<ITfContext> context;
                if (SUCCEEDED(doc_mgr->GetTop(context.GetAddressOf())) && context) {
                    CommitCompositionSync(context.Get());
                }
            }
        }
        ClearSensitiveState(false);
    }
    if (!fForeground) {
        ResetInputScopeCheck();
    }
    return S_OK;
}

STDMETHODIMP VietnameseIME::OnTestKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    ClearBrowserUrlPendingReconversion();
    input_scope_test_gate_attempted_ = false;

    const ULONG_PTR extra_info = static_cast<ULONG_PTR>(::GetMessageExtraInfo());
    const bool lost_marker_selection_key =
        telegram_synthetic_selection_suppression_.ShouldPassThrough(
            telegram_boundary_resume_state_.phase,
            GetTickCount64(), wParam);
    // A host only calls OnKeyDown after OnTestKeyDown reports the key eaten, and
    // an injected key is reported NOT eaten - so this sink is the only one that
    // reliably sees the echo. Consume() de-duplicates the keystroke if both
    // sinks do fire.
    if (extra_info == static_cast<ULONG_PTR>(0xDEADC0DEu)) {
        synthetic_edit_echo_.NoteMarkerSeen(wParam);
        NoteExcelEditEntryBackspaceEcho(wParam);
        if (IsCorelDrawApp()) {
            // Confirms the host really does hand our injected keys back to TSF.
            // If a Backspace we sent never shows up here, it was dropped before
            // reaching the document - which is the whole question.
            logger::LogFormat(
                logger::Level::Warning,
                L"CorelSyntheticEcho vk=0x%02X repeat=%u",
                vn_ime::LoggableVirtualKey(static_cast<UINT>(wParam)),
                static_cast<unsigned>(lParam & 0xFFFF));
        }
    }
    const bool synthetic_edit_echo_key = synthetic_edit_echo_.Consume(
        wParam, lParam, GetTickCount64(), vn_ime::EchoSink::TestKeyDown);
    const bool lost_marker_raw_replay_key =
        !IsTelegramRawReplayMarker(extra_info) &&
        telegram_raw_replay_state_.phase ==
            TelegramRawReplayPhase::Dispatching &&
        IsTelegramRawReplayVirtualKey(
            wParam, telegram_raw_replay_plan_);
    if (IsTelegramNativeTransactionMarker(extra_info) ||
        lost_marker_selection_key ||
        synthetic_edit_echo_key ||
        extra_info == static_cast<ULONG_PTR>(0xDEADC0DEu)) {
        if (lost_marker_selection_key &&
            !IsTelegramNativeTransactionMarker(extra_info)) {
            logger::Log(logger::Level::Info,
                        L"Telegram synthetic selection key passed through without marker");
        }
        LogUnreliableMarkerEcho(wParam, extra_info, synthetic_edit_echo_key);
        *pfEaten = FALSE;
        return S_OK;
    }

    // A real key declined here goes to the host without OnKeyDown; one claimed
    // here is settled there.
    const RunOnExit note_key_left_to_host([&] {
        if (!*pfEaten) {
            NoteKeyOutcome(pic, wParam, lParam, false);
        }
    });

    // A real key after an Alt+Backspace that went back to the host: that key
    // has long been delivered, so the registration can come back. In both
    // sinks, whichever the host calls; the flag makes the second a no-op.
    if (english_restore_key_handed_back_) {
        english_restore_key_handed_back_ = false;
        SetEnglishRestoreKeyPreserved(enable_english_restore_hotkey_);
    }

    // Sampled past the synthetic pass-through, so only a key the user really
    // pressed asks the question - and asked on every one of them, so the
    // "pressed since last call" bit can never go stale and fire late. Both key
    // sinks call it; whichever runs first drains the bit and the other is a
    // no-op, which keeps it working on a host that skips OnTestKeyDown.
    DropDirectInlineOnPointerBoundary();
    // Same sampling point, same reason: only a key the user really pressed
    // tells auto-capitalisation where the sentence starts, and this is the last
    // place every such key is still visible. See NoteTypedContextKey.
    if (!EnsureInputScopeForKey(pic, wParam, true)) {
        *pfEaten = FALSE;
        return S_OK;
    }
    NoteTypedContextKey(wParam, lParam, true);
    // A key arriving before the timer means the host has already drained the
    // synthetic Backspaces that were sent ahead of it, so the word can be put
    // back right now and this key simply carries on with it.
    if (HasPendingExcelEditEntryResume() &&
        excel_edit_entry_pending_backspaces_ == 0) {
        SettleExcelEditEntryResume(pic);
    }
    // A letter that overtook the Backspaces still erasing the host's first
    // characters joins the word they will put back; OnKeyDown adds it. See
    // HoldKeyBehindExcelEditEntryErase.
    if (ExcelEditEntryKeyToHold(wParam, lParam) != 0) {
        *pfEaten = TRUE;
        return S_OK;
    }

    LogKeyboardLayoutIfChanged();
    CheckAndReloadConfig();
    const bool hotkey_claimed =
        ShouldClaimHotkeyTestEvent(wParam, true);
    if (!hotkey_claimed &&
        hotkey_mode_ <= static_cast<DWORD>(HotkeyMode::AltZ)) {
        hotkey_toggle_state_.ObservePassThroughEvent(
            static_cast<HotkeyMode>(hotkey_mode_),
            ClassifyHotkeyKey(wParam), true);
    }
    if ((lParam & (1 << 28)) != 0 && !hotkey_claimed) {
        *pfEaten = FALSE;
        return S_OK;
    }
    // No document has the focus - TSF does not promise one. Nothing below has
    // anywhere to read or write, so the key goes to the host as typed; only a
    // hotkey is still Neokey's.
    if (!pic && !hotkey_claimed) {
        *pfEaten = FALSE;
        return S_OK;
    }

    if (telegram_raw_replay_state_.IsPending() &&
        !IsTelegramRawReplayMarker(extra_info) &&
        !lost_marker_raw_replay_key) {
        logger::Log(
            logger::Level::Info,
            L"Telegram raw replay canceled by an intervening real key");
        ClearTelegramRawReplay();
    }

    if (last_commit_undo_ && ShouldCaptureSmartUndo(*last_commit_undo_) &&
        ShouldInvalidateCommitUndoOnTestKeyDown(
            wParam, IsModifierKey(wParam),
            telegram_boundary_resume_state_.IsPending(),
            IsTelegramRawReplayMarker(extra_info) ||
                lost_marker_raw_replay_key)) {
        logger::Log(logger::Level::Info,
                    L"Smart Undo invalidated by an intervening key");
        ClearLastCommitUndo();
    }

    if (last_commit_undo_ && last_commit_undo_->is_tsf &&
        IsTelegramProcess() &&
        ShouldInvalidateCommitUndoOnTestKeyDown(
            wParam, IsModifierKey(wParam),
            telegram_boundary_resume_state_.IsPending(),
            IsTelegramRawReplayMarker(extra_info) ||
                lost_marker_raw_replay_key)) {
        logger::Log(logger::Level::Info,
                    L"Telegram commit undo invalidated by an intervening key");
        ClearLastCommitUndo();
    }

    if (telegram_boundary_resume_state_.IsPending()) {
        const bool canceled_safely =
            CancelTelegramNativeSelectionForRealKey(pic);
        // A key that types is held back when the word is still selected,
        // since it would replace the whole word. A modifier types nothing and
        // replaces nothing, so it always goes on: Shift held back here was
        // the capital of the next letter lost.
        const bool hold_back = !canceled_safely && !IsModifierKey(wParam);
        telegram_swallow_real_keydown_ = hold_back;
        logger::Log(logger::Level::Warning,
                    canceled_safely
                        ? L"Telegram boundary resume canceled safely by a real key"
                        : hold_back
                            ? L"Telegram boundary resume cancellation failed; real key consumed"
                            : L"Telegram boundary resume cancellation failed; modifier passed on");
        *pfEaten = hold_back ? TRUE : FALSE;
        return S_OK;
    }

    // Before anything below can end the word by writing it into the box.
    NoticeWordThePageLost(pic);

    if (hotkey_claimed) {
        *pfEaten = TRUE;
        return S_OK;
    }

    if (HandleKeyOverLostWord(pic, wParam, lParam, true, pfEaten)) {
        return S_OK;
    }

    // Alt+Backspace gives back a word Telex made Vietnamese; see
    // IsEnglishRestoreHotkey. Asked before the shortcut rule below, which
    // would commit the word and hand the key to the host.
    if (IsEnglishRestoreHotkey(wParam) && HasEnglishRestoreTarget(pic)) {
        *pfEaten = TRUE;
        return S_OK;
    }

    if (HasTextShortcutModifier()) {
        if (active_composition_) {
            logger::Log(logger::Level::Info, L"OnTestKeyDown: Shortcut modifier detected, committing active composition");
            CommitCompositionSync(pic);
        } else {
            EndDirectInlineWordForShortcut(wParam, L"OnTestKeyDown");
        }
        *pfEaten = FALSE;
        return S_OK;
    }

    EnsureInkscapeSubclassed();

    if (PassKeyToPlainKeysField(pic)) {
        *pfEaten = FALSE;
        return S_OK;
    }

    if (HandleBrowserUrlTestKeyDown(
            pic, wParam, lParam, pfEaten)) {
        return S_OK;
    }

    const bool no_modifier = !HasTextShortcutModifier() && !IsKeyDown(VK_SHIFT);
    if (wParam == VK_BACK && !HasActiveComposition() && last_commit_undo_ && no_modifier &&
        !(IsExcelApp() && excel_formula_state_ != core::ExcelFormulaSessionState::Idle)) {
        const HWND focus_hwnd = GetBestFocusWindow();
        const bool focus_matches = focus_hwnd != nullptr && focus_hwnd == last_commit_undo_->hwnd;
        const bool same_entry_context = !last_commit_undo_->is_tsf ||
            IsSameComObject(pic, last_commit_undo_->expected_context.Get());
        const bool telegram_tsf = last_commit_undo_->is_tsf && IsTelegramProcess();
        const bool same_tsf_context = telegram_tsf &&
                                      IsSameComObject(pic, last_commit_undo_->expected_context.Get());
        const bool safe_context = typing_mode_ == 0 &&
                                   !IsSecureInputContext() &&
                                   !IsCurrentAppBlocked(pic) &&
                                   !IsBuiltInNativeBypassProcess(GetFocusedProcessName());
        const bool smart_undo_host_supported = last_commit_undo_->is_tsf ||
            ClassNameEquals(last_commit_undo_->hwnd, L"Edit") ||
            ClassNameEquals(last_commit_undo_->hwnd, L"Scintilla");
        if (ShouldRouteSmartUndoBackspace(
                *last_commit_undo_, enable_smart_undo_, GetTickCount64(),
                false, no_modifier, focus_matches, same_entry_context,
                true, IsSecureInputContext(),
                safe_context && smart_undo_host_supported)) {
            *pfEaten = TRUE;
            return S_OK;
        }
        if (ShouldRouteTelegramNativeBoundaryBackspace(
                *last_commit_undo_, GetTickCount64(), false, no_modifier,
                telegram_tsf, same_tsf_context, safe_context,
                static_cast<bool>(last_commit_undo_->committed_text_range))) {
            *pfEaten = TRUE;
            return S_OK;
        }

        // Seen to be there first, as below: Notepad++ loses a Backspace that
        // is claimed here and then declined.
        const bool host_supported = safe_context &&
            !last_commit_undo_->is_tsf &&
            IsNotepadPlusPlusDirectInlineFocused() &&
            CommittedWordStandsBeforeDirectCaret();
        if (ShouldRouteCommitUndoBackspace(*last_commit_undo_, GetTickCount64(), false, no_modifier,
                                           focus_matches, host_supported,
                                           CommitUndoFocusMode::ExactWindow, false)) {
            *pfEaten = TRUE;
            return S_OK;
        }
        // An ordinary application that asks here first, as WPF does:
        // OnKeyDown reopens the word with the keys that typed it, as it does
        // in Chromium and in RichEdit (Notepad), which call only that sink.
        // The host used to take the space off by itself, and the next key had
        // only the text to go by: "coff", Space, Backspace, "ee" was coefe.
        // A corrected word is left to Smart Undo, or alone with that off:
        // its keys would show it without the correction.
        if (safe_context && same_entry_context &&
            last_commit_undo_->transform_kind ==
                CommitUndoEntry::TransformKind::None &&
            ShouldRouteCommitUndoBackspace(
                *last_commit_undo_, GetTickCount64(), false, no_modifier,
                focus_matches, last_commit_undo_->is_tsf,
                CommitUndoFocusMode::ExactWindow, false) &&
            BackspaceReopensWordInHost(pic) &&
            CommittedWordStandsBeforeCaret(pic)) {
            *pfEaten = TRUE;
            return S_OK;
        }
    }

    if (wParam == VK_ESCAPE) {
        if (IsConsoleProcess()) {
            std::wstring raw_keys = engine_.GetRawString();
            std::wstring display_text = engine_.GetDisplayString();
            // Zeroed on whichever return leaves, like every copy of the word.
            const core::TextsZeroedOnExit erased_copies(raw_keys, display_text);
            size_t inline_len = direct_inline_display_length_;
            bool has_comp = (active_composition_.Get() != nullptr);
            
            if (has_comp || inline_len > 0) {
                bool needs_revert = (raw_keys != display_text);
                bool is_vim_or_ssh = false;
                HWND hwnd = GetBestFocusWindow();
                if (hwnd) {
                    wchar_t title[512] = {0};
                    if (::GetWindowTextW(hwnd, title, 511) > 0) {
                        is_vim_or_ssh = ConsoleTitleNamesEscapeProgram(title);
                    }
                }
                
                if (has_comp) {
                    *pfEaten = TRUE;
                    logger::Log(logger::Level::Info, L"OnTestKeyDown: Esc in console, has_comp=true -> eating");
                    return S_OK;
                } else {
                    if (needs_revert) {
                        *pfEaten = TRUE;
                        logger::Log(logger::Level::Info, L"OnTestKeyDown: Esc in console, needs_revert=true -> eating");
                        return S_OK;
                    } else {
                        if (is_vim_or_ssh) {
                            *pfEaten = TRUE;
                            logger::Log(logger::Level::Info, L"OnTestKeyDown: Esc in console (Vim/SSH), needs_revert=false -> eating");
                            return S_OK;
                        } else {
                            *pfEaten = FALSE;
                            logger::Log(logger::Level::Info, L"OnTestKeyDown: Esc in console, needs_revert=false -> passing through");
                            return S_OK;
                        }
                    }
                }
            } else {
                *pfEaten = FALSE;
                logger::Log(logger::Level::Info, L"OnTestKeyDown: Esc in console, no active inline state -> passing through");
                return S_OK;
            }
        } else {
            if (!IsDirectCommitApp() && EscapeGivesBackKeys(pic)) {
                *pfEaten = TRUE;
                logger::Log(logger::Level::Info, L"OnTestKeyDown: Esc in GUI app has keys to give back -> eating");
                return S_OK;
            }
            // Nothing to give back: the word is finished as it stands, here
            // and now, and Esc is the application's. Committed in this sink
            // rather than claimed for OnKeyDown, because a host that acts on
            // the first answer (Firefox) drops a key claimed and then
            // declined.
            if (!IsDirectCommitApp() && active_composition_) {
                FinishCompositionAsShown(pic);
                logger::Log(logger::Level::Info, L"OnTestKeyDown: Esc with nothing to give back -> composition committed, key to host");
                *pfEaten = FALSE;
                return S_OK;
            }
        }
    }

    if (IsInkscapeApp()) {
        if (wParam == VK_SPACE || wParam == VK_RETURN) {
            if (active_composition_) {
                last_inkscape_commit_vk_ = wParam;
                last_inkscape_commit_time_ = ::GetTickCount64();
            }
        }
    }

    if (!HasActiveComposition() && !HasDirectInlineState() &&
        enable_shorthand_ && !IsExcelApp() &&
        !HasTextShortcutModifier() &&
        IsValidCompositionKey(wParam, engine_.GetInputMethod())) {
        const wchar_t first_char = TranslateKey(wParam, lParam);
        RefreshShorthandRulesIfChanged();
        const bool starts_selection_shorthand =
            first_char != 0 &&
            HasSelectionShorthandStartingWith(first_char);
        const ShorthandSelectionCapturePlan capture_plan =
            PlanShorthandSelectionCapture(
                starts_selection_shorthand,
                pending_shorthand_selection_.has_value());
        if (capture_plan == ShorthandSelectionCapturePlan::Clear) {
            ClearPendingShorthandSelection();
        } else if (capture_plan ==
                   ShorthandSelectionCapturePlan::Capture) {
            ComPtr<EditSession> selection_session;
            selection_session.Attach(new (std::nothrow) EditSession(
                this, pic, EditAction::CaptureShorthandSelection,
                first_char));
            HRESULT session_hr = E_FAIL;
            const HRESULT request_hr = selection_session
                ? pic->RequestEditSession(
                      client_id_, selection_session.Get(),
                      TF_ES_SYNC | TF_ES_READ, &session_hr)
                : E_OUTOFMEMORY;
            bool captured =
                SUCCEEDED(request_hr) && SUCCEEDED(session_hr) &&
                selection_session &&
                selection_session->action_succeeded();
            if (!captured) {
                captured = CaptureFocusedWin32ShorthandSelection(
                    pic, first_char);
            }
            if (!captured) {
                ClearPendingShorthandSelection();
                logger::LogFormat(
                    logger::Level::Warning,
                    L"Shorthand selection pre-capture failed: request=0x%08X, session=0x%08X",
                    request_hr, session_hr);
            }
        }
    }

    if (IsExcelApp()) {
        logger::LogFormat(logger::Level::Info, L"OnTestKeyDown (Excel): vk=0x%02X, state=%d, has_comp=%s",
                          vn_ime::LoggableVirtualKey(static_cast<UINT>(wParam)), static_cast<int>(excel_formula_state_),
                          HasActiveComposition() ? L"TRUE" : L"FALSE");
    }

    PrepareExcelFormulaSession(pic, wParam, lParam, true);
    KeyDecision decision = MakeKeyDecision(pic, wParam, lParam);
    if (decision.action == KeyAction::Reconvert) {
        // Scintilla second, and only if TSF found nothing. A host editing
        // through Scintilla but not listed as a direct application arrives
        // here, and this file already records that some Scintilla/TSF paths do
        // not expose preceding text - so the range answer is tried first and
        // Scintilla is asked when it comes back empty. The call costs nothing
        // anywhere else: it checks the focused window's class first.
        // UI Automation last, and only once the host has been measured as
        // describing no text at all. That probe is what TryReconversion just
        // did, so the answer is a keystroke old at most. Gating on the
        // measurement rather than on a list of program names reaches the next
        // host with a stub store without waiting for a build. A store that
        // describes nothing is also what an empty field looks like, so a host
        // whose store has described text even once is taken at its word and
        // never asked again (UiaReconversionMayHelp): otherwise every chat box
        // in Chrome paid for a UI Automation read after each message sent.
        // None of them right behind a Space or a full stop the host is still
        // typing: the key then starts a word of its own.
        decision.eat = !HostBoundaryStillInFlight(pic) &&
                       (TryReconversion(pic, decision.ch, false) ||
                        TryScintillaReconversion(decision.ch, false) ||
                        (UiaReconversionMayHelp() &&
                         TryUiaReconversion(pic, decision.ch, false)));
        if (!decision.eat) {
            if (DigitGoesStraightToApp(pic, decision.ch)) {
                decision.action = KeyAction::PassThrough;
            } else if (decision.fallback_to_direct_process_char) {
                decision.eat = true;
                decision.action = KeyAction::DirectProcessChar;
            } else if (decision.fallback_to_process_char) {
                decision.eat = true;
                decision.action = KeyAction::ProcessChar;
            }
        }
    } else if (decision.action == KeyAction::ExplorerEditReconvert) {
        // A direct application in Commit mode reaches this action whatever its
        // control is, and the Explorer path can only read a Win32 Edit. The two
        // are mutually exclusive - each checks the window class - so trying
        // both covers a Scintilla control here without changing anything for an
        // Edit.
        decision.eat = TryScintillaReconversion(decision.ch, false) ||
                       TryExplorerEditReconversion(decision.ch, false);
        if (!decision.eat && DigitGoesStraightToApp(pic, decision.ch)) {
            decision.action = KeyAction::PassThrough;
        } else if (!decision.eat && decision.fallback_to_direct_process_char) {
            decision.eat = true;
            decision.action = KeyAction::DirectProcessChar;
        }
    } else if (decision.action == KeyAction::ScintillaReconvert) {
        decision.eat = TryScintillaReconversion(decision.ch, false);
        if (!decision.eat && DigitGoesStraightToApp(pic, decision.ch)) {
            decision.action = KeyAction::PassThrough;
        } else if (!decision.eat && decision.fallback_to_direct_process_char) {
            decision.eat = true;
            decision.action = KeyAction::DirectProcessChar;
        }
    }

    if (!decision.eat && decision.clear_sensitive_before_host && !decision.commit_existing_before_host) {
        ClearSensitiveState(false);
    }

    // Firefox acts on this first answer: a key claimed here so that OnKeyDown
    // can commit the word and then decline it never reaches the page - Delete,
    // F5, Insert pressed with a word composing did nothing. So for Firefox the
    // word is committed here, now, and the key declined at once, as a key with
    // a shortcut modifier already is above.
    if (!decision.eat && decision.commit_existing_before_host &&
        active_composition_ &&
        (vn_ime::IsFirefoxProcessName(GetFocusedProcessName()) ||
         vn_ime::IsFirefoxProcessName(host_process_name_))) {
        CommitCompositionSync(pic, 0, decision.host_owned_commit_delimiter);
        if (decision.clear_sensitive_before_host) {
            ClearSensitiveState(false);
        }
        logger::Log(logger::Level::Info,
                    L"OnTestKeyDown: Firefox, word committed in the test sink, key to host");
        *pfEaten = FALSE;
        return S_OK;
    }

    // For native keys such as Enter/Tab with an active composition, return TRUE
    // here so TSF will call OnKeyDown and let us finalize the composition first.
    // OnKeyDown can still return pfEaten=FALSE so the host receives the key.
    *pfEaten = (decision.eat || decision.commit_existing_before_host) ? TRUE : FALSE;

    if (IsExcelApp() || IsCompletingTextBox()) {
        // Only this sink runs for a key the host is given, so the hand-over is
        // recorded here rather than in OnKeyDown.
        NoteExcelNativePrefixKey(decision, *pfEaten != FALSE);
    }

    if (!*pfEaten && IsExcelApp()) {
        ObserveExcelNativeChar(pic, wParam, lParam, L"test_key_observation");
    }

    logger::LogFormat(logger::Level::Debug, L"OnTestKeyDown: action = %d, eaten = %s",
                      static_cast<int>(decision.action), *pfEaten ? L"TRUE" : L"FALSE");

    return S_OK;
}

STDMETHODIMP VietnameseIME::OnKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;

    const ULONG_PTR extra_info = static_cast<ULONG_PTR>(::GetMessageExtraInfo());
    const bool lost_marker_selection_key =
        telegram_synthetic_selection_suppression_.ShouldPassThrough(
            telegram_boundary_resume_state_.phase,
            GetTickCount64(), wParam);
    // Drain the inline-edit echo whether or not the marker survived. Hosts that
    // hand keys to TSF outside their own message pump make GetMessageExtraInfo()
    // report an unrelated message; without this the service treats its own
    // Backspace as a real one and eats the delete. The guard disables itself as
    // soon as one injected key proves the marker works in this host.
    if (extra_info == static_cast<ULONG_PTR>(0xDEADC0DEu)) {
        synthetic_edit_echo_.NoteMarkerSeen(wParam);
    }
    const bool synthetic_edit_echo_key = synthetic_edit_echo_.Consume(
        wParam, lParam, GetTickCount64(), vn_ime::EchoSink::KeyDown);
    const bool lost_marker_raw_replay_key =
        !IsTelegramRawReplayMarker(extra_info) &&
        telegram_raw_replay_state_.phase ==
            TelegramRawReplayPhase::Dispatching &&
        IsTelegramRawReplayVirtualKey(
            wParam, telegram_raw_replay_plan_);
    if (IsTelegramNativeTransactionMarker(extra_info) ||
        lost_marker_selection_key ||
        synthetic_edit_echo_key ||
        extra_info == static_cast<ULONG_PTR>(0xDEADC0DEu)) {
        LogUnreliableMarkerEcho(wParam, extra_info, synthetic_edit_echo_key);
        if (synthetic_edit_echo_key &&
            extra_info != static_cast<ULONG_PTR>(0xDEADC0DEu) &&
            !IsTelegramNativeTransactionMarker(extra_info)) {
            logger::LogFormat(
                logger::Level::Warning,
                L"Synthetic inline edit key 0x%02X passed through without marker "
                L"(host lost GetMessageExtraInfo); remaining bs=%zu, chars=%zu",
                vn_ime::LoggableVirtualKey(static_cast<UINT>(wParam)),
                synthetic_edit_echo_.pending_backspaces,
                synthetic_edit_echo_.pending_chars);
        }
        if (lost_marker_selection_key &&
            !IsTelegramNativeTransactionMarker(extra_info)) {
            logger::Log(logger::Level::Info,
                        L"Telegram synthetic selection keydown passed through without marker");
        }
        *pfEaten = FALSE;
        return S_OK;
    }

    // Placed past the pass-through above, so the service's own injected keys
    // never ask for a refresh - those are WM_CHARs already and refresh the list
    // by arriving. This is for the keys it answers itself, where the text
    // reaches the box through TSF and the suggestion list hears nothing.
    const ShellSuggestionRefreshOnExit refresh_suggestions(
        IsTextChangingKey(wParam));
    const RunOnExit note_key_outcome([&] {
        NoteKeyOutcome(pic, wParam, lParam, *pfEaten != FALSE);
    });

    // A real key after an Alt+Backspace that went back to the host: that key
    // has long been delivered, so the registration can come back. In both
    // sinks, whichever the host calls; the flag makes the second a no-op.
    if (english_restore_key_handed_back_) {
        english_restore_key_handed_back_ = false;
        SetEnglishRestoreKeyPreserved(enable_english_restore_hotkey_);
    }

    // Sampled past the synthetic pass-through, so only a key the user really
    // pressed asks the question - and asked on every one of them, so the
    // "pressed since last call" bit can never go stale and fire late. Both key
    // sinks call it; whichever runs first drains the bit and the other is a
    // no-op, which keeps it working on a host that skips OnTestKeyDown.
    DropDirectInlineOnPointerBoundary();
    if (!EnsureInputScopeForKey(pic, wParam, false)) {
        *pfEaten = FALSE;
        return S_OK;
    }
    NoteTypedContextKey(wParam, lParam, false);
    // A key arriving before the timer means the host has already drained the
    // synthetic Backspaces that were sent ahead of it, so the word can be put
    // back right now and this key simply carries on with it.
    if (HasPendingExcelEditEntryResume() &&
        excel_edit_entry_pending_backspaces_ == 0) {
        SettleExcelEditEntryResume(pic);
    }
    // See OnTestKeyDown.
    if (const wchar_t held = ExcelEditEntryKeyToHold(wParam, lParam)) {
        HoldKeyBehindExcelEditEntryErase(held);
        *pfEaten = TRUE;
        return S_OK;
    }

    LogKeyboardLayoutIfChanged();
    CheckAndReloadConfig();
    const bool hotkey_claimed =
        ShouldClaimHotkeyTestEvent(wParam, true);
    // Mirrors OnTestKeyDown. Some hosts never call that sink, and the Alt-held
    // early return below skips DispatchHotkeyEvent, so without this a key
    // pressed inside a chord could go unnoticed and the release would toggle.
    if (!hotkey_claimed &&
        hotkey_mode_ <= static_cast<DWORD>(HotkeyMode::AltZ)) {
        hotkey_toggle_state_.ObservePassThroughEvent(
            static_cast<HotkeyMode>(hotkey_mode_),
            ClassifyHotkeyKey(wParam), true);
    }
    if ((lParam & (1 << 28)) != 0 && !hotkey_claimed) {
        *pfEaten = FALSE;
        return S_OK;
    }

    if (telegram_raw_replay_state_.IsPending() &&
        !IsTelegramRawReplayMarker(extra_info) &&
        !lost_marker_raw_replay_key) {
        logger::Log(
            logger::Level::Info,
            L"Telegram raw replay canceled by an OnKeyDown race");
        ClearTelegramRawReplay();
    }

    if (telegram_swallow_real_keydown_) {
        telegram_swallow_real_keydown_ = false;
        logger::Log(logger::Level::Warning,
                    L"Telegram unsafe cancellation keydown consumed once");
        *pfEaten = TRUE;
        return S_OK;
    }

    if (telegram_boundary_resume_state_.IsPending()) {
        const bool canceled_safely =
            CancelTelegramNativeSelectionForRealKey(pic);
        // As in OnTestKeyDown: a modifier replaces nothing and goes on.
        const bool hold_back = !canceled_safely && !IsModifierKey(wParam);
        logger::Log(logger::Level::Warning,
                    canceled_safely
                        ? L"Telegram boundary resume canceled safely by OnKeyDown race"
                        : hold_back
                            ? L"Telegram boundary resume OnKeyDown cancellation failed; key consumed"
                            : L"Telegram boundary resume OnKeyDown cancellation failed; modifier passed on");
        *pfEaten = hold_back ? TRUE : FALSE;
        return S_OK;
    }

    // Before anything below can end the word by writing it into the box.
    NoticeWordThePageLost(pic);

    BOOL hotkeyEaten = FALSE;
    if (DispatchHotkeyEvent(wParam, lParam, true, &hotkeyEaten)) {
        *pfEaten = hotkeyEaten;
        return S_OK;
    }
    // As in OnTestKeyDown: with no document focused, the key is the host's.
    if (!pic) {
        *pfEaten = FALSE;
        return S_OK;
    }

    if (HandleKeyOverLostWord(pic, wParam, lParam, false, pfEaten)) {
        return S_OK;
    }

    if (IsEnglishRestoreHotkey(wParam) && HasEnglishRestoreTarget(pic)) {
        const bool restored = RestoreEnglishForHotkey(pic);
        logger::LogFormat(logger::Level::Info,
                          L"Alt+Backspace: restored=%d", restored ? 1 : 0);
        // Eaten either way: Alt has already been let go of, and a Backspace
        // passed on now would reach the host as its Alt+Backspace.
        *pfEaten = TRUE;
        return S_OK;
    }

    if (HasTextShortcutModifier()) {
        if (active_composition_) {
            logger::Log(logger::Level::Info, L"OnKeyDown: Shortcut modifier detected, committing active composition");
            CommitCompositionSync(pic);
        } else {
            EndDirectInlineWordForShortcut(wParam, L"OnKeyDown");
        }
        *pfEaten = FALSE;
        return S_OK;
    }

    is_updating_selection_ = false;

    if (wParam == VK_ESCAPE) {
        if (IsConsoleProcess()) {
            logger::Log(logger::Level::Info, L"OnKeyDown: Esc detected in console process");
            
            std::wstring raw_keys = engine_.GetRawString();
            std::wstring display_text = engine_.GetDisplayString();
            // Zeroed on whichever return leaves, like every copy of the word.
            const core::TextsZeroedOnExit erased_copies(raw_keys, display_text);
            size_t inline_len = direct_inline_display_length_;
            bool has_comp = (active_composition_.Get() != nullptr);
            
            engine_.Clear();
            direct_inline_display_length_ = 0;
            ClearLastCommitUndo();
            
            if (has_comp || inline_len > 0) {
                // Determine if we need to revert by comparing raw and display
                bool needs_revert = (raw_keys != display_text);
                
                // Check if this is a Vim or SSH session to determine if ESC is needed
                bool is_vim_or_ssh = false;
                HWND hwnd = GetBestFocusWindow();
                if (hwnd) {
                    wchar_t title[512] = {0};
                    if (::GetWindowTextW(hwnd, title, 511) > 0) {
                        is_vim_or_ssh = ConsoleTitleNamesEscapeProgram(title);
                    }
                }
                
                if (has_comp) {
                    if (needs_revert) {
                        ComPtr<EditSession> session;
                        session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::Commit, L'\xffff'));
                        if (session) {
                            HRESULT hr = 0;
                            pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
                        }
                        SendSyntheticEditBatch(0, raw_keys);
                    } else {
                        CommitCompositionSync(pic);
                    }
                    
                    if (is_vim_or_ssh) {
                        SendSyntheticNativeKey(VK_ESCAPE);
                    }
                    *pfEaten = TRUE;
                } else {
                    if (needs_revert) {
                        SendSyntheticEditBatch(inline_len, raw_keys);
                        if (is_vim_or_ssh) {
                            SendSyntheticNativeKey(VK_ESCAPE);
                        }
                        *pfEaten = TRUE;
                    } else {
                        if (is_vim_or_ssh) {
                            SendSyntheticNativeKey(VK_ESCAPE);
                            *pfEaten = TRUE;
                        } else {
                            *pfEaten = FALSE;
                        }
                    }
                }
            } else {
                *pfEaten = FALSE;
            }
            return S_OK;
        }

        // Neokey's only when there are keys to give back; otherwise Esc goes
        // on below like any other key the application is to have - a word
        // being composed is committed first and the key passed on.
        const bool esc_gives_back_keys = EscapeGivesBackKeys(pic);
        if (active_composition_ && esc_gives_back_keys) {
            logger::Log(logger::Level::Info, L"OnKeyDown: Esc detected with active composition, committing raw keys");
            std::wstring raw_keys = engine_.GetRawString();

            // The engine is cleared by EndComposition, once the edit has
            // happened. Cleared here first, a refused session left the
            // composition open over an empty engine, and the next key replaced
            // the whole word with itself.
            ComPtr<EditSession> session;
            session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::CommitEscRaw, raw_keys));
            SecureEraseString(raw_keys);
            bool committed = false;
            if (session) {
                HRESULT hr = E_FAIL;
                const HRESULT hr_req = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
                committed = SUCCEEDED(hr_req) && SUCCEEDED(hr) &&
                    session->action_succeeded();
                if (!committed) {
                    logger::LogFormat(logger::Level::Warning,
                        L"OnKeyDown: Esc raw commit refused (hrReq = 0x%08X, hr = 0x%08X); Esc goes to the host",
                        hr_req, hr);
                }
            }

            *pfEaten = committed ? TRUE : FALSE;
            return S_OK;
        } else if (HasDirectInlineState() && esc_gives_back_keys) {
            if (IsDirectCommitApp()) {
                *pfEaten = FALSE;
            } else {
                logger::Log(logger::Level::Info, L"OnKeyDown: Esc detected with direct inline state, committing raw keys");
                TryProcessDirectCommitEsc(pic);
                *pfEaten = TRUE;
                return S_OK;
            }
        } else if (active_composition_ && !IsDirectCommitApp()) {
            // Nothing to give back: finished as it stands, Esc to the host -
            // as OnTestKeyDown does, for a host that calls only this sink.
            FinishCompositionAsShown(pic);
            *pfEaten = FALSE;
            return S_OK;
        } else if (last_commit_undo_ && !esc_gives_back_keys) {
            // Nothing to give back - the word committed as its keys, or a page
            // that keeps Esc for itself. The chance to reopen it ends here.
            ClearLastCommitUndo();
        } else if (last_commit_undo_) {
            if (!last_commit_undo_->original_text.empty()) {
                // A two-token fuzzy transform has literal source text rather
                // than replayable Telex/VNI keys. Esc must not feed that span
                // through the legacy raw-key reconstruction path.
                ClearLastCommitUndo();
                *pfEaten = FALSE;
            } else if (IsDirectCommitApp()) {
                ClearLastCommitUndo();
                *pfEaten = FALSE;
            } else {
                logger::Log(logger::Level::Info, L"OnKeyDown: Esc detected, attempting to restore raw keys");
                bool restored = false;
                if (last_commit_undo_->is_tsf) {
                    ComPtr<EditSession> session;
                    session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::RestoreRaw));
                    if (session) {
                        HRESULT hr = 0;
                        HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
                        if (SUCCEEDED(hrReq) && SUCCEEDED(hr) && session->action_succeeded()) {
                            restored = true;
                        }
                    }
                    // Nothing reached the page: Esc is the host's after all.
                    if (pending_native_resume_ &&
                        ShouldTypeKeyAfterNativeResume(DispatchNativeResume())) {
                        restored = false;
                    }
                } else {
                    restored = TryRestoreLastCommittedRawDirectInline(last_commit_undo_->hwnd, false);
                }

                if (restored) {
                    *pfEaten = TRUE;
                    return S_OK;
                } else {
                    ClearLastCommitUndo();
                }
            }
        }
    } else {
        const bool no_modifier = !HasTextShortcutModifier() && !IsKeyDown(VK_SHIFT);
        if (wParam == VK_BACK && !active_composition_ && last_commit_undo_ && no_modifier &&
            !(IsExcelApp() && excel_formula_state_ != core::ExcelFormulaSessionState::Idle)) {
            const HWND focus_hwnd = GetBestFocusWindow();
            const bool focus_matches = focus_hwnd != nullptr &&
                focus_hwnd == last_commit_undo_->hwnd;
            const bool same_entry_context = !last_commit_undo_->is_tsf ||
                IsSameComObject(pic, last_commit_undo_->expected_context.Get());
            const bool telegram_tsf = last_commit_undo_->is_tsf && IsTelegramProcess();
            const bool same_tsf_context = telegram_tsf &&
                IsSameComObject(pic, last_commit_undo_->expected_context.Get());
            const bool safe_context = typing_mode_ == 0 &&
                !IsSecureInputContext() &&
                !IsCurrentAppBlocked(pic) &&
                !IsBuiltInNativeBypassProcess(GetFocusedProcessName());
            const bool smart_undo_host_supported =
                last_commit_undo_->is_tsf ||
                ClassNameEquals(last_commit_undo_->hwnd, L"Edit") ||
                ClassNameEquals(last_commit_undo_->hwnd, L"Scintilla");
            if (ShouldRouteSmartUndoBackspace(
                    *last_commit_undo_, enable_smart_undo_,
                    GetTickCount64(), false, no_modifier, focus_matches,
                    same_entry_context, true, IsSecureInputContext(),
                    safe_context && smart_undo_host_supported)) {
                bool restored = false;
                if (last_commit_undo_->is_tsf) {
                    ComPtr<EditSession> session;
                    session.Attach(new (std::nothrow) EditSession(
                        this, pic, EditAction::SmartUndoCorrection));
                    if (session) {
                        HRESULT hr = 0;
                        const HRESULT hr_req = pic->RequestEditSession(
                            client_id_, session.Get(),
                            TF_ES_SYNC | TF_ES_READWRITE, &hr);
                        restored = SUCCEEDED(hr_req) && SUCCEEDED(hr) &&
                            session->action_succeeded();
                    }
                    // Nothing reached the page: the Backspace is the host's.
                    if (pending_native_resume_ &&
                        ShouldTypeKeyAfterNativeResume(DispatchNativeResume())) {
                        restored = false;
                    }
                } else {
                    restored =
                        TrySmartUndoLastCommittedCorrectionDirectInline(
                            last_commit_undo_->hwnd);
                }

                if (!restored) {
                    ClearLastCommitUndo();
                }
                *pfEaten = restored ? TRUE : FALSE;
                return S_OK;
            }
            if (ShouldRouteTelegramNativeBoundaryBackspace(
                    *last_commit_undo_, GetTickCount64(), false, no_modifier,
                    telegram_tsf, same_tsf_context, safe_context,
                    static_cast<bool>(last_commit_undo_->committed_text_range))) {
                const ULONGLONG transaction_tick = GetTickCount64();
                const bool transaction_started =
                    telegram_boundary_resume_state_.Begin(transaction_tick);
                if (transaction_started) {
                    telegram_boundary_resume_context_ =
                        ComPtr<ITfContext>(pic);
                    telegram_synthetic_selection_suppression_.Begin(
                        transaction_tick);
                }
                const UINT sent_count = transaction_started
                    ? SendTelegramBoundarySelectionSequence()
                    : 0;
                const auto send_decision =
                    DecideTelegramNativeSelectionSend(sent_count);
                const bool caps_lock_on =
                    (::GetKeyState(VK_CAPITAL) & 0x0001) != 0;
                auto replay_plan = send_decision.selection_complete
                    ? BuildTelegramRawReplayPlan(
                          last_commit_undo_->raw_keys, caps_lock_on,
                          core::kMaxRawKeysPerComposition,
                          ReplayDigitsNeedShift(caps_lock_on))
                    : std::nullopt;
                const bool scheduled = transaction_started && replay_plan &&
                    ScheduleTelegramRawReplay(
                        pic, std::move(*replay_plan), caps_lock_on);
                logger::LogFormat(
                    scheduled ? logger::Level::Info : logger::Level::Warning,
                    L"Telegram native boundary replay scheduled: state_started=%d, sent_count=%u, consume=%d, selection_complete=%d, scheduled=%d, raw_len=%zu, display_len=%zu",
                    transaction_started ? 1 : 0,
                    sent_count,
                    send_decision.consume_physical_backspace ? 1 : 0,
                    send_decision.selection_complete ? 1 : 0,
                    scheduled ? 1 : 0,
                    last_commit_undo_->raw_keys.length(),
                    last_commit_undo_->display_text.length());
                if (send_decision.consume_physical_backspace) {
                    if (!scheduled) {
                        if (send_decision.selection_complete) {
                            SendTelegramSelectionCollapseRight();
                        }
                        engine_.SecureClear();
                        ClearLastCommitUndo();
                    }
                    *pfEaten = TRUE;
                    return S_OK;
                }
                engine_.SecureClear();
                ClearLastCommitUndo();
                *pfEaten = FALSE;
                return S_OK;
            }
        }

        // The same conditions as the Smart Undo route above and OnTestKeyDown's
        // own gate: a host that calls only this sink reaches here directly,
        // and Shift+Backspace, English mode or a blocked app must not reopen
        // the word. Ctrl, Alt and Win have already returned.
        const bool resume_allowed =
            !HasTextShortcutModifier() && !IsKeyDown(VK_SHIFT) &&
            typing_mode_ == 0 && !IsCurrentAppBlocked(pic) &&
            !IsBuiltInNativeBypassProcess(GetFocusedProcessName());
        if (wParam == VK_BACK && !active_composition_ && last_commit_undo_ &&
            resume_allowed &&
            !(last_commit_undo_->is_tsf && IsTelegramProcess())) {
            if (IsCommitUndoRestoreWindowValid(
                    GetTickCount64(), last_commit_undo_->committed_tick)) {
                bool restored = false;
                if (last_commit_undo_->is_tsf) {
                    ComPtr<EditSession> session;
                    session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::RestoreRawBackspace));
                    if (session) {
                        HRESULT hr = 0;
                        HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
                        if (SUCCEEDED(hrReq) && SUCCEEDED(hr) && session->action_succeeded()) {
                            restored = true;
                        }
                    }
                    // Nothing reached the page: the Backspace is the host's,
                    // and takes the space off as it would have anyway.
                    if (pending_native_resume_ &&
                        ShouldTypeKeyAfterNativeResume(DispatchNativeResume())) {
                        restored = false;
                    }
                } else {
                    restored = TryRestoreLastCommittedRawDirectInline(last_commit_undo_->hwnd, true);
                }

                if (restored) {
                    *pfEaten = TRUE;
                    return S_OK;
                }
            }
        }

        if (!IsModifierKey(wParam)) {
            ClearLastCommitUndo();
        }
    }

    EnsureInkscapeSubclassed();

    if (PassKeyToPlainKeysField(pic)) {
        *pfEaten = FALSE;
        return S_OK;
    }

    if (HandleBrowserUrlKeyDown(
            pic, wParam, lParam, pfEaten)) {
        return S_OK;
    }

    if (composition_commit_pending_ && active_composition_) {
        logger::Log(logger::Level::Info, L"OnKeyDown: Pending selection commit detected, committing composition synchronously first");
        pending_commit_caret_policy_ = CommitCaretPolicy::PreserveHostSelection;
        CommitCompositionSync(pic);
        composition_commit_pending_ = false;
    }

    if (IsInkscapeApp()) {
        if (wParam == VK_SPACE || wParam == VK_RETURN) {
            if (active_composition_) {
                last_inkscape_commit_vk_ = wParam;
                last_inkscape_commit_time_ = ::GetTickCount64();
            }
        }
    }

    if (IsExcelApp()) {
        logger::LogFormat(logger::Level::Info, L"OnKeyDown (Excel): vk=0x%02X, state=%d, has_comp=%s",
                          vn_ime::LoggableVirtualKey(static_cast<UINT>(wParam)), static_cast<int>(excel_formula_state_),
                          HasActiveComposition() ? L"TRUE" : L"FALSE");
    }

    PrepareExcelFormulaSession(pic, wParam, lParam, false);
    KeyDecision decision = MakeKeyDecision(pic, wParam, lParam);
    if (decision.action == KeyAction::Reconvert) {
        // Same order as the test phase, so whichever one answered there is the
        // one that writes here.
        if (!HostBoundaryStillInFlight(pic) &&
            (TryReconversion(pic, decision.ch, true) ||
             TryScintillaReconversion(decision.ch, true) ||
             (UiaReconversionMayHelp() &&
              TryUiaReconversion(pic, decision.ch, true)))) {
            *pfEaten = TRUE;
            return S_OK;
        }
        if (DigitGoesStraightToApp(pic, decision.ch)) {
            decision.eat = false;
            decision.action = KeyAction::PassThrough;
        } else if (decision.fallback_to_direct_process_char) {
            decision.eat = true;
            decision.action = KeyAction::DirectProcessChar;
        } else if (decision.fallback_to_process_char) {
            decision.eat = true;
            decision.action = KeyAction::ProcessChar;
        } else {
            decision.eat = false;
            decision.action = KeyAction::PassThrough;
        }
    } else if (decision.action == KeyAction::ExplorerEditReconvert) {
        if (TryScintillaReconversion(decision.ch, true) ||
            TryExplorerEditReconversion(decision.ch, true)) {
            *pfEaten = TRUE;
            return S_OK;
        }
        if (decision.fallback_to_direct_process_char &&
            !DigitGoesStraightToApp(pic, decision.ch)) {
            decision.eat = true;
            decision.action = KeyAction::DirectProcessChar;
        } else {
            decision.eat = false;
            decision.action = KeyAction::PassThrough;
        }
    } else if (decision.action == KeyAction::ScintillaReconvert) {
        if (TryScintillaReconversion(decision.ch, true)) {
            *pfEaten = TRUE;
            return S_OK;
        }
        if (decision.fallback_to_direct_process_char &&
            !DigitGoesStraightToApp(pic, decision.ch)) {
            decision.eat = true;
            decision.action = KeyAction::DirectProcessChar;
        } else {
            decision.eat = false;
            decision.action = KeyAction::PassThrough;
        }
    }

    if (decision.commit_existing_before_host && active_composition_) {
        const bool host_owned_native_space =
            decision.host_owned_commit_delimiter == L' ';
        shorthand_host_delimiter_consumed_ = false;
        bool committed = false;
        if (decision.replay_native_after_commit) {
            pending_commit_caret_policy_ = CommitCaretPolicy::MoveToCompositionEnd;
            committed = CommitCompositionSync(
                pic, decision.replay_vk,
                decision.host_owned_commit_delimiter);
        } else {
            committed = CommitCompositionSync(
                pic, 0, decision.host_owned_commit_delimiter);
        }
        if (!vn_ime::EatsKeyHeldForCommitReplay(
                decision.eat, decision.replay_native_after_commit,
                committed)) {
            logger::Log(logger::Level::Warning,
                        L"OnKeyDown: the commit that was to replay the key was refused; the key goes to the host");
            decision.eat = false;
        }
        if (shorthand_host_delimiter_consumed_) {
            decision.eat = true;
        }
        if (host_owned_native_space && !active_composition_ &&
            last_commit_undo_ && last_commit_undo_->is_tsf &&
            IsSameComObject(
                pic, last_commit_undo_->expected_context.Get())) {
            // The host inserts Space immediately after OnKeyDown returns. Mark
            // it optimistically; Smart Undo still verifies the actual span.
            last_commit_undo_->committed_with_ascii_space = true;
        }
    }

    if (decision.clear_sensitive_before_host) {
        ClearSensitiveState(false);
    }

    // Any key but the one that takes them over ends the life of the characters
    // Excel was left to type; they simply stay in the cell as plain text.
    if ((IsExcelApp() || IsCompletingTextBox()) &&
        decision.action != KeyAction::ExcelAdoptNativePrefix &&
        decision.action != KeyAction::ExcelHostTypesFirstChar) {
        ClearExcelNativePrefix(L"next key");
    }

    *pfEaten = decision.eat ? TRUE : FALSE;

    if (decision.eat) {
        logger::LogFormat(logger::Level::Info, L"OnKeyDown (EATEN): action = %d", static_cast<int>(decision.action));
        
        if (decision.action == KeyAction::ExcelAdoptNativePrefix) {
            if (!AdoptExcelNativePrefix(pic, decision.ch)) {
                // Nothing was erased on this path unless the whole sequence was
                // armed, so handing the key back leaves the cell consistent.
                *pfEaten = FALSE;
            }
        } else if (decision.action == KeyAction::InkscapePostKey) {
            if (!ProcessInkscapeNonCompositionKey(wParam, lParam)) {
                *pfEaten = FALSE;
            }
        } else if (decision.action == KeyAction::Backspace) {
            ComPtr<EditSession> session;
            session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::Backspace));
            if (session) {
                HRESULT hr = 0;
                HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
                logger::LogFormat(logger::Level::Info, L"RequestEditSession (Backspace) returned hrReq = 0x%08X, hr = 0x%08X", hrReq, hr);
                if (FAILED(hrReq) || FAILED(hr) || !session->action_succeeded()) {
                    *pfEaten = FALSE;
                }
            }
        } else if (decision.action == KeyAction::CommitSpace ||
                   decision.action == KeyAction::CommitChar) {
            const wchar_t delimiter =
                decision.action == KeyAction::CommitSpace ? L' ' : decision.ch;
            ComPtr<EditSession> session;
            session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::Commit, delimiter));
            bool typed = false;
            if (session) {
                HRESULT hr = E_FAIL;
                HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
                logger::LogFormat(logger::Level::Info, L"RequestEditSession (Commit, delimiter 0x%04X) returned hrReq = 0x%08X, hr = 0x%08X", static_cast<unsigned>(delimiter), hrReq, hr);
                typed = SUCCEEDED(hrReq) && SUCCEEDED(hr) &&
                    session->action_succeeded();
            }
            if (!typed) {
                // Nothing typed the delimiter, so the host must: eating it
                // here lost the Space and left the word composing. A word
                // still open is finished as it shows, first.
                logger::Log(logger::Level::Warning, L"Commit edit-session failed; finishing the word as shown and returning the key to the host");
                if (active_composition_) {
                    FinishCompositionAsShown(pic);
                }
                *pfEaten = FALSE;
            }
        } else if (decision.action == KeyAction::DirectBackspace) {
            if (IsNotepadPlusPlusDirectInlineFocused()) {
                if (!ProcessNotepadPlusPlusDirectBackspace()) {
                    ResetDirectInlineState();
                    *pfEaten = FALSE;
                }
            } else if (IsDirectCommitApp()) {
                if (!ProcessExplorerEditBackspace()) {
                    ResetDirectInlineState();
                    *pfEaten = FALSE;
                }
            } else if (IsFakeBackspaceApp() && !UseCorelTsfInline(pic)) {
                if (!ProcessFakeBackspaceEditBackspace()) {
                    ResetDirectInlineState();
                    *pfEaten = FALSE;
                }
            } else {
                ComPtr<EditSession> session;
                session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::DirectBackspace));
                if (session) {
                    const EditSessionDispatchResult dispatch =
                        RequestEditSessionWithWordAsyncFallback(
                            pic, client_id_, session.Get(),
                            TF_ES_SYNC | TF_ES_READWRITE,
                            IsWordTsfInlineApp());
                    logger::LogFormat(
                        logger::Level::Info,
                        L"RequestEditSession (Direct Backspace): sync_req=0x%08X, sync_hr=0x%08X, async_retry=%d, async_req=0x%08X, async_hr=0x%08X, deferred=%d",
                        dispatch.sync_request_hr, dispatch.sync_session_hr,
                        dispatch.retried_async ? 1 : 0,
                        dispatch.async_request_hr, dispatch.async_session_hr,
                        dispatch.deferred ? 1 : 0);
                    if (!dispatch.Accepted() ||
                        (!dispatch.deferred &&
                         !session->action_succeeded())) {
                        // Same fallback as DirectProcessChar: a host that
                        // refuses the range edit must not lose the keystroke.
                        if (UseCorelTsfInline(pic)) {
                            logger::Log(
                                logger::Level::Warning,
                                L"CorelInlineMode: TSF range backspace refused, falling back to synthetic backspaces");
                        }
                        // Gated on the app class, not on UseCorelTsfInline():
                        // the sticky "range edit unsupported" flag can flip
                        // inside the session above, and gating on it means the
                        // one key that flips it is the key that escapes raw.
                        if (!IsFakeBackspaceApp() ||
                            !ProcessFakeBackspaceEditBackspace()) {
                            ResetDirectInlineState();
                            *pfEaten = FALSE;
                        }
                    }
                }
            }
        } else if (decision.action == KeyAction::DirectCommitSpace) {
            if (IsNotepadPlusPlusDirectInlineFocused()) {
                if (!ProcessNotepadPlusPlusDirectCommitChar(L' ')) {
                    *pfEaten = FALSE;
                }
            } else {
                ComPtr<EditSession> session;
                session.Attach(new (std::nothrow) EditSession(
                    this, pic, EditAction::DirectCommit, decision.ch,
                    nullptr, 0,
                    decision.host_owned_commit_delimiter));
                if (session) {
                    const EditSessionDispatchResult dispatch =
                        RequestEditSessionWithWordAsyncFallback(
                            pic, client_id_, session.Get(),
                            TF_ES_SYNC | TF_ES_READWRITE,
                            IsWordTsfInlineApp());
                    logger::LogFormat(
                        logger::Level::Info,
                        L"RequestEditSession (Direct Commit Space): sync_req=0x%08X, sync_hr=0x%08X, async_retry=%d, async_req=0x%08X, async_hr=0x%08X, deferred=%d",
                        dispatch.sync_request_hr, dispatch.sync_session_hr,
                        dispatch.retried_async ? 1 : 0,
                        dispatch.async_request_hr, dispatch.async_session_hr,
                        dispatch.deferred ? 1 : 0);
                    if (!dispatch.Accepted() ||
                        (!dispatch.deferred &&
                         !session->action_succeeded())) {
                        ResetDirectInlineState();
                        *pfEaten = FALSE;
                    }
                }
            }
        } else if (decision.action == KeyAction::DirectCommitChar) {
            if (IsNotepadPlusPlusDirectInlineFocused()) {
                if (!ProcessNotepadPlusPlusDirectCommitChar(decision.ch)) {
                    *pfEaten = FALSE;
                }
            } else {
                ComPtr<EditSession> session;
                session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::DirectCommit, decision.ch));
                if (session) {
                    HRESULT hr = E_FAIL;
                    HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
                    logger::LogFormat(logger::Level::Info, L"RequestEditSession (Direct Commit Char) returned hrReq = 0x%08X, hr = 0x%08X", hrReq, hr);
                    // As Direct Commit Space: a refused edit gives the key to
                    // the host rather than lose it.
                    if (FAILED(hrReq) || FAILED(hr) || !session->action_succeeded()) {
                        ResetDirectInlineState();
                        *pfEaten = FALSE;
                    }
                }
            }
        } else if (decision.action == KeyAction::DirectProcessChar) {
            logger::Log(logger::Level::Info, L"DirectProcessChar requested");
            if (decision.ch != 0) {
                if (IsNotepadPlusPlusDirectInlineFocused()) {
                    if (!ProcessNotepadPlusPlusDirectChar(decision.ch)) {
                        ResetDirectInlineState();
                        *pfEaten = FALSE;
                    }
                } else if (IsDirectCommitApp()) {
                    if (!ProcessExplorerEditChar(decision.ch)) {
                        ResetDirectInlineState();
                        *pfEaten = FALSE;
                    }
                } else if (IsFakeBackspaceApp() && !UseCorelTsfInline(pic)) {
                    if (!ProcessFakeBackspaceEditChar(
                            decision.ch, IdentityReplayVirtualKey(wParam))) {
                        ResetDirectInlineState();
                        *pfEaten = FALSE;
                    }
                } else {
                    // CorelDRAW opts in to this path through CorelInlineMode: a
                    // range edit needs no backspaces at all and validates itself
                    // against the document's real text, but the host may simply
                    // refuse it - hence the fallback below rather than a dropped
                    // keystroke.
                    const bool corel_tsf_inline = UseCorelTsfInline(pic);
                    bool tsf_edit_applied = false;
                    ComPtr<EditSession> session;
                    session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::DirectProcessChar, decision.ch));
                    if (session) {
                        const EditSessionDispatchResult dispatch =
                            RequestEditSessionWithWordAsyncFallback(
                                pic, client_id_, session.Get(),
                                TF_ES_SYNC | TF_ES_READWRITE,
                                IsWordTsfInlineApp());
                        logger::LogFormat(
                            logger::Level::Info,
                            L"RequestEditSession (Direct Process Char): sync_req=0x%08X, sync_hr=0x%08X, async_retry=%d, async_req=0x%08X, async_hr=0x%08X, deferred=%d",
                            dispatch.sync_request_hr,
                            dispatch.sync_session_hr,
                            dispatch.retried_async ? 1 : 0,
                            dispatch.async_request_hr,
                            dispatch.async_session_hr,
                            dispatch.deferred ? 1 : 0);
                        tsf_edit_applied =
                            dispatch.Accepted() &&
                            (dispatch.deferred || session->action_succeeded());
                    }
                    if (!tsf_edit_applied) {
                        if (corel_tsf_inline) {
                            logger::Log(
                                logger::Level::Warning,
                                L"CorelInlineMode: TSF range edit refused, falling back to synthetic backspaces");
                        }
                        // Try the fallback BEFORE resetting anything: it
                        // rebuilds the word from the inline state, and clearing
                        // that state first left it with a single character to
                        // append - which is exactly a plain append, so the key
                        // went to the host as itself and the word never
                        // composed.
                        const bool synthetic_handled =
                            IsFakeBackspaceApp() &&
                            ProcessFakeBackspaceEditChar(
                                decision.ch, IdentityReplayVirtualKey(wParam));
                        if (!synthetic_handled) {
                            ResetDirectInlineState();
                            *pfEaten = FALSE;
                        }
                    }
                }
            }
        } else if (decision.action ==
                   KeyAction::FakeBackspaceBoundaryChar) {
            if (!ProcessFakeBackspaceBoundaryChar(decision.ch)) {
                // Nothing was emitted, so the host must still get the key.
                *pfEaten = FALSE;
            }
        } else if (decision.action ==
                   KeyAction::FakeBackspaceBoundaryKey) {
            if (!ProcessFakeBackspaceBoundaryKey(decision.replay_vk)) {
                *pfEaten = FALSE;
            }
        } else if (decision.action == KeyAction::ProcessChar) {
            logger::Log(logger::Level::Info, L"ProcessChar requested");
            if (decision.ch != 0) {
                ComPtr<EditSession> session;
                session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::ProcessChar, decision.ch));
                if (session) {
                    HRESULT hr = 0;
                    HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
                    logger::LogFormat(logger::Level::Info, L"RequestEditSession (ProcessChar) returned hrReq = 0x%08X, hr = 0x%08X", hrReq, hr);
                    if (FAILED(hrReq) || FAILED(hr) || !session->action_succeeded()) {
                        logger::Log(logger::Level::Warning, L"ProcessChar edit-session failed; returning key to host to avoid swallowing input");
                        // A word still composing is finished as it shows
                        // before the engine lets go of it. Cleared under an
                        // open composition, the next key replaced the whole
                        // word on screen with itself.
                        if (active_composition_) {
                            FinishCompositionAsShown(pic);
                        }
                        ClearSensitiveState(false);
                        *pfEaten = FALSE;
                    }
                }
            } else {
                logger::Log(logger::Level::Warning, L"Char is 0, skipping EditSession request");
            }
        }
    } else {
        logger::LogFormat(logger::Level::Debug, L"OnKeyDown (PASSED): commit_existing = %s",
                          decision.commit_existing_before_host ? L"TRUE" : L"FALSE");
    }

    if (decision.pass_to_host_after_action) {
        *pfEaten = FALSE;
    }

    return S_OK;
}

STDMETHODIMP VietnameseIME::OnTestKeyUp([[maybe_unused]] ITfContext* pic, [[maybe_unused]] WPARAM wParam, [[maybe_unused]] LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    // Settings are reloaded only for a key the user pressed, below: a key-up
    // Neokey sent itself arrives in the middle of a rewrite, and a reload then
    // clears the replay and undo state that rewrite is still using. Key-down
    // reloads after the same filter.
    const ULONG_PTR extra_info = static_cast<ULONG_PTR>(::GetMessageExtraInfo());
    const bool lost_marker_selection_key =
        telegram_synthetic_selection_suppression_.ShouldPassThrough(
            telegram_boundary_resume_state_.phase,
            GetTickCount64(), wParam);
    if (IsTelegramNativeTransactionMarker(extra_info) ||
        lost_marker_selection_key) {
        if (lost_marker_selection_key &&
            !IsTelegramNativeTransactionMarker(extra_info)) {
            logger::Log(logger::Level::Info,
                        L"Telegram synthetic selection keyup passed through without marker");
        }
        *pfEaten = FALSE;
        return S_OK;
    }
    if (extra_info == static_cast<ULONG_PTR>(0xDEADC0DEu) ||
        (lParam & (1 << 28)) != 0) {
        *pfEaten = FALSE;
        return S_OK;
    }
    CheckAndReloadConfig();
    *pfEaten = ShouldClaimHotkeyTestEvent(wParam, false) ? TRUE : FALSE;
    return S_OK;
}

STDMETHODIMP VietnameseIME::OnKeyUp([[maybe_unused]] ITfContext* pic, [[maybe_unused]] WPARAM wParam, [[maybe_unused]] LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    // Reloaded after the filter, as in OnTestKeyUp.
    const ULONG_PTR extra_info = static_cast<ULONG_PTR>(::GetMessageExtraInfo());
    const bool lost_marker_selection_key =
        telegram_synthetic_selection_suppression_.ShouldPassThrough(
            telegram_boundary_resume_state_.phase,
            GetTickCount64(), wParam);
    if (IsTelegramNativeTransactionMarker(extra_info) ||
        lost_marker_selection_key) {
        if (lost_marker_selection_key &&
            !IsTelegramNativeTransactionMarker(extra_info)) {
            logger::Log(logger::Level::Info,
                        L"Telegram synthetic selection keyup dispatch passed through without marker");
        }
        *pfEaten = FALSE;
        return S_OK;
    }
    if (extra_info == static_cast<ULONG_PTR>(0xDEADC0DEu) ||
        (lParam & (1 << 28)) != 0) {
        *pfEaten = FALSE;
        return S_OK;
    }
    CheckAndReloadConfig();
    BOOL hotkeyEaten = FALSE;
    DispatchHotkeyEvent(wParam, lParam, false, &hotkeyEaten);
    *pfEaten = hotkeyEaten;
    return S_OK;
}

STDMETHODIMP VietnameseIME::OnPreservedKey(ITfContext* pic, REFGUID rguid, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    *pfEaten = FALSE;
    if (!IsEqualGUID(rguid, GUID_NeokeyEnglishRestoreKey)) {
        return S_OK;
    }
    CheckAndReloadConfig();
    const bool hotkey = IsEnglishRestoreHotkey(VK_BACK);
    const bool target = hotkey && HasEnglishRestoreTarget(pic);
    logger::LogFormat(logger::Level::Info,
                      L"OnPreservedKey(Alt+Backspace): hotkey=%d target=%d",
                      hotkey ? 1 : 0, target ? 1 : 0);
    if (!target) {
        // Nothing of ours to give back: the host's own Alt+Backspace. Declining
        // is not enough - TSF swallows a declined preserved key - so it goes
        // back by hand. See HandEnglishRestoreKeyToHost.
        //
        // Settle the word first, as every other shortcut does: commit a
        // composition, let go of an inline word. Handed on over a live
        // composition, Excel wiped what it showed while the engine kept the
        // word - "an" vanished, came back on Enter, and s made it án.
        if (active_composition_) {
            logger::Log(logger::Level::Info,
                        L"OnPreservedKey(Alt+Backspace): committing before handing the key back");
            CommitCompositionSync(pic);
        } else if (HasDirectInlineState()) {
            ResetDirectInlineState();
        }
        HandEnglishRestoreKeyToHost();
        *pfEaten = TRUE;
        return S_OK;
    }
    const bool restored = RestoreEnglishForHotkey(pic);
    logger::LogFormat(logger::Level::Info,
                      L"Alt+Backspace: restored=%d", restored ? 1 : 0);
    // Eaten either way: Alt has already been let go of, and the key passed on
    // now would reach the host as its Alt+Backspace.
    *pfEaten = TRUE;
    return S_OK;
}

bool VietnameseIME::IsModifierKey(WPARAM wParam) const noexcept {
    return (wParam == VK_SHIFT || wParam == VK_CONTROL || wParam == VK_MENU ||
            wParam == VK_LWIN || wParam == VK_RWIN || wParam == VK_CAPITAL ||
            wParam == VK_NUMLOCK || wParam == VK_SCROLL ||
            wParam == VK_LSHIFT || wParam == VK_RSHIFT ||
            wParam == VK_LCONTROL || wParam == VK_RCONTROL ||
            wParam == VK_LMENU || wParam == VK_RMENU);
}

// Both key sinks run for one physical keystroke, in the same millisecond, so
// the second call must not report a zero-length interval. The keystroke's own
// identity - virtual key plus lParam, which carries the scan code and the
// repeat count - is what tells the two calls apart from a real repeat.
void VietnameseIME::NoteRealKeyInterval(WPARAM wParam, LPARAM lParam) {
    const ULONGLONG now = ::GetTickCount64();
    const bool same_keystroke =
        last_real_key_tick_ != 0 && wParam == last_real_key_vk_ &&
        lParam == last_real_key_lparam_ && now - last_real_key_tick_ <= 2;
    if (!same_keystroke) {
        last_real_key_interval_ms_ =
            last_real_key_tick_ == 0 || now < last_real_key_tick_
                ? core::Engine::kUnknownKeyInterval
                : static_cast<unsigned>(
                      (std::min)(now - last_real_key_tick_, 100000ull));
        last_real_key_vk_ = wParam;
        last_real_key_lparam_ = lParam;
        last_real_key_tick_ = now;
    }
    engine_.SetLastKeyIntervalMs(last_real_key_interval_ms_);
}

VietnameseIME::KeyDecision VietnameseIME::MakeKeyDecision(ITfContext* pic, WPARAM wParam, LPARAM lParam) {
    KeyDecision decision;
    decision.is_modifier = IsModifierKey(wParam);
    if (decision.is_modifier) {
        return decision;
    }
    NoteRealKeyInterval(wParam, lParam);

    if (passive_word_active_ && !PassiveWordContinues(pic, wParam)) {
        EndPassiveWord();
    }

    const bool has_composition = HasActiveComposition();

    if (typing_mode_ == 1) {
        if (has_composition) {
            decision.commit_existing_before_host = true;
        }
        decision.clear_sensitive_before_host = true;
        decision.action = KeyAction::PassThrough;
        return decision;
    }

    if (IsSecureInputContext()) {
        if (has_composition) {
            decision.commit_existing_before_host = true;
        }
        decision.clear_sensitive_before_host = true;
        // Nor does the last word typed elsewhere stay in memory while the
        // user types a password: the copies kept to undo or reopen it go.
        ClearLastCommitUndo();
        ClearFakeBackspaceResume();
        return decision;
    }

    if (IsBuiltInNativeBypassProcess(GetFocusedProcessName())) {
        if (has_composition) {
            decision.commit_existing_before_host = true;
        }
        decision.clear_sensitive_before_host = true;
        return decision;
    }

    if (IsCurrentAppBlocked(pic)) {
        if (has_composition) {
            decision.commit_existing_before_host = true;
        }
        decision.clear_sensitive_before_host = true;
        return decision;
    }

    // A drop-down list answers a letter by jumping to the entry that starts
    // with it, and that is true of the control wherever it appears - it is not
    // a property of the program the dialog belongs to.
    //
    // Which is why it is asked here, with the other keys that were never ours,
    // rather than down with the surface checks. Those come after the per-app
    // routing, and an app that types through synthetic keys has already decided
    // by then: CorelDRAW took "a" in its "Save as type" box into a composition
    // and the .ai entry was never reached.
    if (vn_ime::IsTypeToSelectControlClass(
            GetClassNameOrEmpty(GetBestFocusWindow()))) {
        if (has_composition) {
            decision.commit_existing_before_host = true;
        }
        decision.clear_sensitive_before_host = true;
        return decision;
    }

    if (IsExcelApp()) {
        const core::ExcelFormulaSessionState state = GetExcelFormulaSessionState(pic);
        if (state == core::ExcelFormulaSessionState::PendingFormulaStart) {
            if (IsValidCompositionKey(wParam, engine_.GetInputMethod())) {
                TryAdoptPendingExcelFormulaContext(pic);
            }
            if (has_composition) {
                decision.commit_existing_before_host = true;
            }
            return decision;
        }
        if (state == core::ExcelFormulaSessionState::FormulaSyntax) {
            if (has_composition) {
                decision.commit_existing_before_host = true;
            }
            return decision;
        }
    }

    const bool is_fake_backspace = IsFakeBackspaceApp();
    if (is_fake_backspace) {
        if (IsInkscapeApp()) {
            const bool has_inline = HasDirectInlineState();
            if (has_inline && wParam == VK_BACK) {
                decision.eat = true;
                decision.action = KeyAction::DirectBackspace;
                return decision;
            }
            if (has_inline && IsCaretNavigationKey(wParam)) {
                decision.clear_sensitive_before_host = true;
                return decision;
            }
            if (!HasTextShortcutModifier()) {
                if (IsValidCompositionKey(wParam, engine_.GetInputMethod()) ||
                    IsSmartContextContinuationKey(wParam, lParam)) {
                    decision.ch = TranslateKey(wParam, lParam);
                    if (decision.ch != 0) {
                        decision.eat = true;
                        decision.action = KeyAction::DirectProcessChar;
                        return decision;
                    }
                }
                if (has_inline) {
                    decision.eat = true;
                    decision.action = KeyAction::InkscapePostKey;
                    return decision;
                }
            }
            return decision;
        }

        const bool has_inline = HasDirectInlineState();
        if (has_composition) {
            decision.commit_existing_before_host = true;
            decision.clear_sensitive_before_host = true;
            return decision;
        }
        if (has_inline && wParam == VK_BACK) {
            decision.eat = true;
            decision.action = KeyAction::DirectBackspace;
            return decision;
        }
        if (has_inline &&
            (IsCaretNavigationKey(wParam) || IsForwardDeleteKey(wParam))) {
            ClearFakeBackspaceResume();
            decision.clear_sensitive_before_host = true;
            // Ctrl-combinations are left alone: replaying one could land on a
            // host accelerator instead of a caret move, and Ctrl+Delete would
            // eat a whole word rather than a character. Shift is fine - it is
            // still physically down, so the replay still extends the selection.
            if (ReplaysBoundaryBehindEdits() && !HasTextShortcutModifier()) {
                decision.eat = true;
                decision.action = KeyAction::FakeBackspaceBoundaryKey;
                decision.replay_vk = static_cast<WORD>(wParam);
            }
            return decision;
        }
        if (has_inline && wParam == VK_SPACE && !HasTextShortcutModifier()) {
            CaptureFakeBackspaceResume(true);
            decision.clear_sensitive_before_host = true;
            const wchar_t boundary =
                FakeBackspaceBoundaryCharFor(wParam, lParam);
            if (boundary != 0) {
                decision.eat = true;
                decision.action = KeyAction::FakeBackspaceBoundaryChar;
                decision.ch = boundary;
            }
            return decision;
        }
        if (!has_inline) {
            if (wParam == VK_BACK && !HasTextShortcutModifier()) {
                if (TryResumeFakeBackspaceOnBackspace()) {
                    decision.eat = false;
                    return decision;
                }
            } else {
                ClearFakeBackspaceResume();
            }
        }
        if (!HasTextShortcutModifier()) {
            if (IsValidCompositionKey(wParam, engine_.GetInputMethod()) ||
                IsSmartContextContinuationKey(wParam, lParam)) {
                decision.ch = TranslateKey(wParam, lParam);
                if (decision.ch != 0) {
                    if (IsCorelDrawApp()) {
                        LogCorelDrawKeyContext(
                            pic, wParam, decision.ch, has_inline);
                    }
                    if (!has_inline && pic && !IsCorelDrawApp() &&
                        (core::rules::IsToneKey(decision.ch, engine_.GetInputMethod()) ||
                         core::rules::IsModificationKey(decision.ch, engine_.GetInputMethod()))) {
                        decision.action = KeyAction::Reconvert;
                        decision.fallback_to_direct_process_char = true;
                        return decision;
                    }
                    decision.eat = true;
                    decision.action = KeyAction::DirectProcessChar;
                    return decision;
                }
            }
            if (has_inline) {
                ClearFakeBackspaceResume();
                decision.clear_sensitive_before_host = true;
                const wchar_t boundary =
                    FakeBackspaceBoundaryCharFor(wParam, lParam);
                if (boundary != 0) {
                    decision.eat = true;
                    decision.action = KeyAction::FakeBackspaceBoundaryChar;
                    decision.ch = boundary;
                } else if ((wParam == VK_RETURN || wParam == VK_TAB) &&
                           (IsBehindPacedEmulatorEdit() ||
                            passive_word_active_) &&
                           !HasTextShortcutModifier()) {
                    // Enter sends a game's chat line. Pressed while the last
                    // word is still waiting in the queue, it would send the
                    // line without that word's tone. A chat in a page sends
                    // the same way, behind a passive word's rewrite.
                    decision.eat = true;
                    decision.action = KeyAction::FakeBackspaceBoundaryKey;
                    decision.replay_vk = static_cast<WORD>(wParam);
                }
                return decision;
            }
        } else {
            if (has_inline) {
                ClearFakeBackspaceResume();
                decision.clear_sensitive_before_host = true;
                return decision;
            }
        }
        return decision;
    }

    // Enter and Tab should keep native host behavior. If a composition exists,
    // finalize it on OnKeyDown before returning the key to the host.
    if (has_composition && (wParam == VK_RETURN || wParam == VK_TAB)) {
        if (GetNativeKeyReplayKind(pic, wParam) == NativeKeyReplayKind::ReplayNativeKey) {
            decision.eat = true;
            decision.commit_existing_before_host = true;
            decision.replay_native_after_commit = true;
            decision.replay_vk = static_cast<WORD>(wParam);
            return decision;
        }
        decision.commit_existing_before_host = true;
        return decision;
    }

    if (has_composition && IsCaretNavigationKey(wParam)) {
        decision.eat = true;
        decision.commit_existing_before_host = true;
        decision.replay_native_after_commit = true;
        decision.replay_vk = static_cast<WORD>(wParam);
        return decision;
    }

    const ExplorerFocusKind explorer_focus = GetExplorerFocusKind(pic);
    if (explorer_focus == ExplorerFocusKind::NativeSurface) {
        if (has_composition) {
            decision.commit_existing_before_host = true;
        }
        if (HasDirectInlineState()) {
            decision.clear_sensitive_before_host = true;
        }
        return decision;
    }

    const bool word_inline = IsWordTsfInlineApp();
    const bool has_word_inline = word_inline && IsWordTsfInlineActive();
    if (word_inline) {
        if (!HasTextShortcutModifier() && wParam == VK_SPACE) {
            const auto plan = core::DecideHostOwnedSpaceCommit(
                true, false, true, has_composition, has_word_inline);
            if (plan.target ==
                core::HostOwnedSpaceCommitTarget::Composition) {
                decision.commit_existing_before_host = true;
                decision.host_owned_commit_delimiter =
                    plan.host_owned_commit_delimiter;
                return decision;
            }
            if (plan.target ==
                core::HostOwnedSpaceCommitTarget::DirectInline) {
                decision.eat = true;
                decision.pass_to_host_after_action = plan.pass_key_to_host;
                decision.action = KeyAction::DirectCommitSpace;
                decision.ch = plan.ime_insertion_character;
                decision.host_owned_commit_delimiter =
                    plan.host_owned_commit_delimiter;
                return decision;
            }
        }

        if (has_composition) {
            const bool has_shortcut_modifier = HasTextShortcutModifier();
            const bool valid_text_key =
                !has_shortcut_modifier &&
                (IsValidCompositionKey(wParam, engine_.GetInputMethod()) ||
                 IsSmartContextContinuationKey(wParam, lParam));
            const WordReconversionContinuation continuation =
                DecideWordReconversionContinuation(
                    word_reconversion_composition_active_,
                    has_shortcut_modifier, wParam == VK_BACK,
                    valid_text_key);
            if (continuation ==
                WordReconversionContinuation::Backspace) {
                decision.eat = true;
                decision.action = KeyAction::Backspace;
                return decision;
            }
            if (continuation ==
                WordReconversionContinuation::ProcessChar) {
                decision.ch = TranslateKey(wParam, lParam);
                if (decision.ch != 0) {
                    decision.eat = true;
                    decision.action = KeyAction::ProcessChar;
                    return decision;
                }
            }
            decision.commit_existing_before_host = true;
            decision.clear_sensitive_before_host = true;
            return decision;
        }

        if (has_word_inline && wParam == VK_BACK) {
            decision.eat = true;
            decision.action = KeyAction::DirectBackspace;
            return decision;
        }

        if (has_word_inline && IsHorizontalCaretNavigationKey(wParam)) {
            decision.clear_sensitive_before_host = true;
            return decision;
        }

        if (!HasTextShortcutModifier()) {
            const bool valid_text_key =
                IsValidCompositionKey(wParam, engine_.GetInputMethod()) ||
                IsSmartContextContinuationKey(wParam, lParam);
            if (valid_text_key) {
                decision.ch = TranslateKey(wParam, lParam);
                if (decision.ch != 0) {
                    if (!has_word_inline) {
                        if (pending_shorthand_selection_) {
                            decision.eat = true;
                            decision.action = KeyAction::DirectProcessChar;
                        } else {
                            decision.action = KeyAction::Reconvert;
                            decision.fallback_to_direct_process_char = true;
                        }
                        return decision;
                    }
                    decision.eat = true;
                    decision.action = KeyAction::DirectProcessChar;
                    return decision;
                }
            }

            if (has_word_inline) {
                decision.clear_sensitive_before_host = true;
                return decision;
            }
        }

        return decision;
    }

    const bool notepad_plus_plus_direct = IsNotepadPlusPlusDirectInlineFocused();
    if (notepad_plus_plus_direct) {
        if (has_composition) {
            decision.commit_existing_before_host = true;
            decision.clear_sensitive_before_host = true;
            return decision;
        }

        const wchar_t translated = TranslateKey(wParam, lParam);
        if (HasDirectInlineState() &&
            ShouldCommitNotepadPlusPlusDirectInlineBoundary(GetFocusedProcessName(), GetClassNameOrEmpty(GetBestFocusWindow()), translated)) {
            decision.eat = true;
            decision.action = KeyAction::DirectCommitSpace;
            return decision;
        }

        if (HasDirectInlineState() && wParam == VK_BACK) {
            decision.eat = true;
            decision.action = KeyAction::DirectBackspace;
            return decision;
        }

        if (HasDirectInlineState() && IsHorizontalCaretNavigationKey(wParam)) {
            decision.clear_sensitive_before_host = true;
            return decision;
        }

        if (!HasTextShortcutModifier() &&
            (IsValidCompositionKey(wParam, engine_.GetInputMethod()) ||
             IsSmartContextContinuationKey(wParam, lParam))) {
            decision.ch = TranslateKey(wParam, lParam);
            if (decision.ch != 0) {
                // Nothing being typed means the key is aimed at a word that is
                // already there - the one the caret sits in. Ask Scintilla for
                // it before falling back to typing the key as a letter, which
                // is all this branch used to do and is why only the word being
                // typed could ever take a mark.
                if (!HasDirectInlineState() && !pending_shorthand_selection_) {
                    decision.action = KeyAction::ScintillaReconvert;
                    decision.fallback_to_direct_process_char = true;
                    return decision;
                }
                decision.eat = true;
                decision.action = KeyAction::DirectProcessChar;
                return decision;
            }
        }

        if (HasDirectInlineState()) {
            decision.clear_sensitive_before_host = true;
        }
        return decision;
    }

    const bool direct_commit = IsDirectCommitApp();
    const bool has_direct_inline = direct_commit && HasDirectInlineState();
    if (direct_commit) {
        if (has_composition) {
            decision.commit_existing_before_host = true;
            decision.clear_sensitive_before_host = true;
            return decision;
        }

        if (has_direct_inline && wParam == VK_BACK) {
            decision.eat = true;
            decision.action = KeyAction::DirectBackspace;
            return decision;
        }

        if (has_direct_inline && IsHorizontalCaretNavigationKey(wParam)) {
            decision.clear_sensitive_before_host = true;
            return decision;
        }

        if (!HasTextShortcutModifier()) {
            if (IsValidCompositionKey(wParam, engine_.GetInputMethod()) ||
                IsSmartContextContinuationKey(wParam, lParam)) {
                decision.ch = TranslateKey(wParam, lParam);
                if (decision.ch != 0) {
                    if (!has_direct_inline) {
                        if (pending_shorthand_selection_) {
                            decision.eat = true;
                            decision.action = KeyAction::DirectProcessChar;
                        } else {
                            decision.action = KeyAction::ExplorerEditReconvert;
                            decision.fallback_to_direct_process_char = true;
                        }
                        return decision;
                    }
                    decision.eat = true;
                    decision.action = KeyAction::DirectProcessChar;
                    return decision;
                }
            }

            if (has_direct_inline) {
                decision.clear_sensitive_before_host = true;
                return decision;
            }
        }

        return decision;
    }

    // Handing the boundary key to the page is what this branch is for: a
    // rich-text editor would rather place its own space or bracket than have one
    // inserted under it. The whole arrangement rests on the host taking a key
    // back after being told it was eaten, and Firefox does not - it acts on the
    // first answer and drops the key. A space at the end of a word did nothing
    // until it was typed again, and so did a bracket.
    //
    // Replaying the key instead was tried and only half works: the replay sends
    // a virtual key with no modifier state, so Enter, Tab and Space come back
    // correctly and Shift-anything comes back as the unshifted character - ")"
    // arriving as "0". So Firefox does not take this branch at all, and the
    // ordinary path puts the character in, which is what every other host does
    // when it declines the boundary.
    const bool host_gives_keys_back =
        !vn_ime::IsFirefoxProcessName(GetFocusedProcessName()) &&
        !vn_ime::IsFirefoxProcessName(host_process_name_);
    if (has_composition && IsWebRichTextHostProcess() && host_gives_keys_back) {
        const bool valid_composition_key =
            IsValidCompositionKey(wParam, engine_.GetInputMethod());
        const bool smart_context_continuation =
            IsSmartContextContinuationKey(wParam, lParam);
        const wchar_t translated_boundary = TranslateKey(wParam, lParam);
        if (ShouldPassWebRichTextBoundaryToHost(
                true, true, wParam == VK_SPACE, wParam == VK_BACK,
                valid_composition_key, smart_context_continuation,
                translated_boundary)) {
            decision.commit_existing_before_host = true;
            if (wParam == VK_SPACE) {
                const auto plan = core::DecideHostOwnedSpaceCommit(
                    true, true, false, true, false);
                decision.host_owned_commit_delimiter =
                    plan.host_owned_commit_delimiter;
            }
            decision.action = KeyAction::PassThrough;
            return decision;
        }
    }

    const bool filtered = IsKeyFiltered(wParam, lParam);
    if (!filtered) {
        if (has_composition) {
            if (!HasTextShortcutModifier()) {
                decision.ch = TranslateKey(wParam, lParam);
                if (decision.ch != 0 && decision.ch >= L' ') {
                    decision.eat = true;
                    decision.action = KeyAction::CommitChar;
                    return decision;
                }
            }
            decision.commit_existing_before_host = true;
        }
        return decision;
    }

    if (has_composition) {
        decision.eat = true;
        if (wParam == VK_BACK) {
            decision.action = KeyAction::Backspace;
        } else if (wParam == VK_SPACE) {
            decision.action = KeyAction::CommitSpace;
        } else {
            decision.ch = TranslateKey(wParam, lParam);
            if (decision.ch != 0) {
                decision.action = KeyAction::ProcessChar;
            } else {
                decision.eat = false;
                decision.action = KeyAction::PassThrough;
                decision.commit_existing_before_host = true;
            }
        }
        return decision;
    }

    decision.ch = TranslateKey(wParam, lParam);
    if (decision.ch == 0) {
        return decision;
    }

    const bool is_composition_key =
        IsValidCompositionKey(wParam, engine_.GetInputMethod());

    // Office's font box suggests a font as it is typed into, but only from
    // text it holds: a word composed here showed no suggestion until it was
    // committed. Keys still spelled as typed go to the box itself; the first
    // one that changes the word takes it back with the Excel hand-over below
    // (AdoptExcelNativePrefix), which clears the suggestion first.
    if (is_composition_key && IsCompletingTextBox() &&
        !HasPendingExcelEditEntryResume() && !HasDirectInlineState()) {
        std::wstring keys = excel_native_prefix_keys_;
        keys.push_back(decision.ch);
        const bool spelled = SpelledByItsKeys(keys);
        SecureEraseString(keys);
        switch (core::DecideCompletingBoxKey(
                    is_composition_key, has_composition,
                    excel_native_prefix_keys_.length(),
                    kMaxExcelEditEntryResumeChars, spelled)) {
            case core::CompletingBoxKey::HostTypes:
                decision.action = KeyAction::ExcelHostTypesFirstChar;
                return decision;
            case core::CompletingBoxKey::TakeOver:
                decision.eat = true;
                decision.action = KeyAction::ExcelAdoptNativePrefix;
                return decision;
            case core::CompletingBoxKey::Ordinary:
                break;
        }
    }

    // Excel builds its in-cell editor around the first character of a cell and
    // moves that character into it on its own schedule, which no message this
    // service can see announces. A composition started for that character is
    // therefore committed by the document switch and has to be erased and put
    // back, and the erase lands either side of Excel's transfer at random -
    // the doubled first letter. Handing Excel the keystroke instead removes the
    // transfer: Excel inserts the character the ordinary way, and the next key
    // takes it back off the screen, which is ordered by the message queue
    // rather than by guesswork.
    if (IsExcelApp() && !HasPendingExcelEditEntryResume()) {
        if (is_composition_key && !excel_native_prefix_keys_.empty()) {
            decision.eat = true;
            decision.action = KeyAction::ExcelAdoptNativePrefix;
            return decision;
        }
        const bool cell_editor_open =
            excel_cell_editor_hwnd_ != nullptr &&
            GetBestFocusWindow() == excel_cell_editor_hwnd_;
        if (core::ShouldExcelHostTypeFirstChar(
                is_composition_key, has_composition,
                excel_formula_state_ != core::ExcelFormulaSessionState::Idle,
                !excel_native_prefix_keys_.empty(), cell_editor_open,
                excel_cell_chars_)) {
            decision.action = KeyAction::ExcelHostTypesFirstChar;
            return decision;
        }
    }

    if (is_composition_key) {
        if (pending_shorthand_selection_) {
            decision.eat = true;
            decision.action = KeyAction::ProcessChar;
        } else {
            decision.action = KeyAction::Reconvert;
            decision.fallback_to_process_char = true;
        }
        return decision;
    }

    decision.eat = true;
    decision.action = KeyAction::ProcessChar;
    return decision;
}

void VietnameseIME::NoteKeyOutcome(
    ITfContext* pic, WPARAM wParam, LPARAM lParam, bool eaten) {
    // Shift for the next capital, or for the "?" itself, changes no text.
    if (IsModifierKey(wParam)) {
        return;
    }
    if (!std::exchange(reconversion_repeat_is_this_key_, false)) {
        reconversion_repeat_.Clear();
    }
    const wchar_t translated = TranslateKey(wParam, lParam);
    NoteLastKeyInDocument(pic, wParam, translated, eaten);
    // A VNI digit the host types (DigitGoesStraightToApp) is a mark key no
    // longer: it is a digit on the page, after the word, like any other.
    const bool composes =
        IsValidCompositionKey(wParam, engine_.GetInputMethod()) &&
        !(translated >= L'0' && translated <= L'9');
    const bool ends_word = !eaten &&
        vn_ime::EndsWordWhenHostTypesIt(
            translated, composes, wParam == VK_RETURN || wParam == VK_TAB);
    if (ends_word) {
        host_boundary_handed_on_ =
            HostBoundaryHandedOn{pic, ::GetTickCount64()};
    } else {
        host_boundary_handed_on_.reset();
    }
}

void VietnameseIME::NoteLastKeyInDocument(
    ITfContext* pic, WPARAM wParam, wchar_t translated, bool eaten) {
    using vn_ime::LastKeyInText;
    const bool deletes = wParam == VK_BACK || wParam == VK_DELETE;
    const bool composes =
        IsValidCompositionKey(wParam, engine_.GetInputMethod());
    LastKeyInDocument key;
    key.context = pic;

    // The word the key went into, whichever way it is being typed. A Backspace
    // that leaves some of it is still typing it.
    if ((deletes || composes) && !IsSecureInputContext()) {
        std::wstring word = engine_.GetDisplayString();
        if (!word.empty()) {
            key.word_end = BaseLetterOf(word.back());
        }
        SecureEraseString(word);
    }

    if (key.word_end != 0 || (eaten && composes)) {
        key.kind = LastKeyInText::TypedWord;
        // Read only where TransitoryRewriteAllowed will ask for it, and not in
        // the apps typed with injected keys, which never come to it.
        if (active_composition_ && text_before_word_from_page_) {
            key.text_before_word = page_text_before_word_;
        } else if (IsTransitoryContext(pic) && !IsFakeBackspaceApp()) {
            if (const auto before = MeasureTextBeforeCaret(pic)) {
                key.text_before_word = before->text_before_word;
            }
        }
    } else if (wParam == VK_BACK && IsKeyDown(VK_CONTROL)) {
        // A whole word at a time: how much went is not known, and what is left
        // before the caret is a space.
        key.kind = LastKeyInText::Other;
    } else if (deletes) {
        key.kind = LastKeyInText::EditedBack;
        if (IsTransitoryContext(pic) && !IsFakeBackspaceApp()) {
            if (const auto before = MeasureTextBeforeCaret(pic)) {
                key.chars_before_caret = before->chars;
            }
        }
    } else if (IsCaretNavigationKey(wParam) ||
               (wParam == VK_TAB && !HasTextShortcutModifier()) ||
               (wParam == 'V' && IsKeyDown(VK_CONTROL))) {
        key.kind = LastKeyInText::MovedOrPasted;
    } else if (translated < L' ' && wParam != VK_RETURN) {
        // Escape, a function key, Ctrl+C: the word before the caret is as much
        // the user's as it was.
        return;
    }
    last_key_in_document_ = key;
}

void VietnameseIME::NoticeWordThePageLost(ITfContext* pic) {
    if (!active_composition_ || composition_text_lost_ || !pic ||
        IsSecureInputContext() || IsFakeBackspaceApp() || !FocusIsChromium() ||
        !IsTransitoryContext(pic) || !last_key_in_document_ ||
        last_key_in_document_->context != pic) {
        return;
    }
    std::wstring word = engine_.GetDisplayString();
    const vn_ime::PageComposition now = AskPageComposition(
        GetBestFocusWindow(), word,
        text_before_word_from_page_ ? page_text_before_word_
                                    : last_key_in_document_->text_before_word,
        text_before_word_from_page_ && !page_text_before_word_
            ? &page_text_before_word_
            : nullptr);
    const size_t length = word.length();
    SecureEraseString(word);
    if (!page_composition_.Lost(now)) {
        return;
    }
    logger::LogFormat(logger::Level::Info,
                      L"The page emptied the box under a word of %zu", length);
    composition_text_lost_ = true;
    engine_.SecureClear();
    // Neither the key that wrote that word nor the way back to the one before
    // it says anything about what is in the box now.
    last_key_in_document_.reset();
    ClearLastCommitUndo();
}

bool VietnameseIME::HandleKeyOverLostWord(
    ITfContext* pic, WPARAM wParam, LPARAM lParam, bool test_only,
    BOOL* pfEaten) {
    if (!composition_text_lost_ || !active_composition_ || !pic) {
        return false;
    }
    // Where Neokey types nothing - English mode, a password - the key is the
    // page's, and the composition still waits for one that is not. So does a
    // modifier: Ctrl on its own would have ended it.
    const bool types_here = typing_mode_ == 0 && !IsSecureInputContext() &&
        !is_plain_keys_field_ && !IsCurrentAppBlocked(pic) &&
        !IsBuiltInNativeBypassProcess(GetFocusedProcessName());
    wchar_t ch = 0;
    if (types_here && !IsModifierKey(wParam) && !HasTextShortcutModifier()) {
        ch = wParam == VK_SPACE ? L' ' : TranslateKey(wParam, lParam);
    }
    if (ch < L' ' || ch == L'\x7f') {
        // Enter, Backspace, an arrow, a shortcut: the page's, as the box is.
        *pfEaten = FALSE;
        return true;
    }
    if (test_only) {
        *pfEaten = TRUE;
        return true;
    }
    // A letter starts the next word. Anything else is typed and done with; a
    // digit is only a mark after a letter, and so is a Telex bracket.
    const bool starts_word = wParam >= L'A' && wParam <= L'Z';
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic,
        starts_word ? EditAction::ProcessChar : EditAction::TypeOverLostWord,
        ch));
    HRESULT hr = E_FAIL;
    const HRESULT hr_req = session
        ? pic->RequestEditSession(client_id_, session.Get(),
                                  TF_ES_SYNC | TF_ES_READWRITE, &hr)
        : E_OUTOFMEMORY;
    const bool typed = SUCCEEDED(hr_req) && SUCCEEDED(hr) &&
        session->action_succeeded();
    logger::LogFormat(
        logger::Level::Info,
        L"Typed over the lost word: starts_word=%d, typed=%d, hrReq = 0x%08X, hr = 0x%08X",
        starts_word ? 1 : 0, typed ? 1 : 0, hr_req, hr);
    if (typed && !starts_word) {
        // In a session of its own: written and ended in one, the page would
        // be given the text without a composition to put it in.
        FinishCompositionAsShown(pic);
    }
    *pfEaten = typed ? TRUE : FALSE;
    return true;
}

bool VietnameseIME::FocusIsChromium() {
    return vn_ime::IsChromiumWindowClassName(
        GetClassNameOrEmpty(GetBestFocusWindow()));
}

std::optional<VietnameseIME::TextBeforeCaret>
VietnameseIME::MeasureTextBeforeCaret(ITfContext* pic) {
    if (!pic || IsSecureInputContext() || !FocusIsChromium()) {
        return std::nullopt;
    }
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic, EditAction::MeasureTextBeforeCaret));
    if (!session) {
        return std::nullopt;
    }
    HRESULT hr = E_FAIL;
    const HRESULT hrReq = pic->RequestEditSession(
        client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &hr);
    if (FAILED(hrReq) || FAILED(hr) || !session->action_succeeded()) {
        return std::nullopt;
    }
    return TextBeforeCaret{session->chars_before_caret(),
                           session->text_before_word()};
}

bool VietnameseIME::TransitoryRewriteAllowed(
    ITfContext* pic, size_t chars_before_caret, wchar_t word_end,
    std::optional<std::uint64_t> text_before_word,
    bool nothing_typed_after, bool only_appends_key) const {
    const LastKeyInDocument key =
        last_key_in_document_ && last_key_in_document_->context == pic
            ? *last_key_in_document_
            : LastKeyInDocument{};
    return vn_ime::TransitoryRewriteAllowed(
        vn_ime::LastKeyWroteWordBeforeCaret(
            key.kind, key.chars_before_caret, chars_before_caret,
            key.word_end, BaseLetterOf(word_end), key.text_before_word,
            text_before_word),
        only_appends_key,
        nothing_typed_after && FocusIsChromium(), key.kind);
}

bool VietnameseIME::HostBoundaryStillInFlight(
    ITfContext* pic) const noexcept {
    const bool in_flight = vn_ime::IsHostBoundaryInFlight(
        host_boundary_handed_on_.has_value(),
        host_boundary_handed_on_ && host_boundary_handed_on_->context == pic,
        host_boundary_handed_on_ ? host_boundary_handed_on_->tick : 0,
        ::GetTickCount64());
    if (in_flight) {
        logger::Log(logger::Level::Debug,
                    L"Reconvert skipped: the key that ended the word may not "
                    L"have reached the host's text yet");
    }
    return in_flight;
}

bool VietnameseIME::TryReconversion(ITfContext* pic, wchar_t ch, bool apply) {
    if (!pic || ch == 0 || IsSecureInputContext()) {
        return false;
    }
    // In a transitory store a committed word is reconverted only by taking it
    // out and typing it back with real keys. A host that has refused those
    // (NoteInjectedInputRefused) is not asked again, and the key composes on
    // its own instead: "nh" committed, then e and 1, is still nhé on screen.
    if (SkipsRealKeyRewrite(IsTransitoryContext(pic), injected_input_refused_)) {
        return false;
    }
    // The first key typed again after real Backspaces (DispatchNativeResume)
    // is not reconversion, whatever the store still reports: Chromium's copy
    // of the text had not yet caught up with the deletions, so it showed the
    // word being retyped right before the caret again ("vơ" and then its own
    // v). Read as reconversion, a word like "a" retyped with s would meet its
    // own a and become â.
    const bool replayed_key =
        static_cast<ULONG_PTR>(::GetMessageExtraInfo()) ==
            kTelegramRawReplayMarker ||
        (native_replay_skip_reconversion_ &&
         ::GetTickCount64() - native_replay_dispatched_tick_ <
             kNativeReplayReconversionWindowMs);
    // The test phase (OnTestKeyDown) asks first for the same key; only the
    // apply that follows uses the flag up.
    if (apply) {
        native_replay_skip_reconversion_ = false;
    }
    if (replayed_key) {
        logger::Log(logger::Level::Debug,
                    L"Reconvert skipped: key typed again by a native resume");
        return false;
    }

    // The test sink read the document for this very key a moment ago and
    // found no word to reconvert - the case at the start of nearly every
    // word. The act that follows reads it again only when that answer is
    // missing: a session refused, another key, another document.
    const ULONGLONG now = ::GetTickCount64();
    if (apply) {
        const std::optional<ReconversionProbeMemo> memo =
            std::exchange(reconversion_probe_found_nothing_, std::nullopt);
        if (memo && memo->context == pic && memo->ch == ch &&
            now - memo->tick <= kReconversionProbeMemoMs) {
            return false;
        }
    } else {
        reconversion_probe_found_nothing_.reset();
    }

    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(this, pic, apply ? EditAction::Reconvert : EditAction::ReconvertTest, ch));
    if (!session) {
        return false;
    }

    HRESULT hr = S_OK;
    HRESULT hrReq = pic->RequestEditSession(
        client_id_,
        session.Get(),
        apply ? (TF_ES_SYNC | TF_ES_READWRITE) : (TF_ES_SYNC | TF_ES_READ),
        &hr
    );

    logger::LogFormat(logger::Level::Info,
                      L"TryReconversion(apply=%s) returned hrReq = 0x%08X, hr = 0x%08X, convertible = %s",
                      apply ? L"TRUE" : L"FALSE",
                      hrReq,
                      hr,
                      session->is_convertible() ? L"TRUE" : L"FALSE");

    const bool converted =
        SUCCEEDED(hrReq) && SUCCEEDED(hr) && session->is_convertible();
    if (!apply && SUCCEEDED(hrReq) && SUCCEEDED(hr) && !converted) {
        reconversion_probe_found_nothing_ =
            ReconversionProbeMemo{pic, ch, now};
    }
    // Nothing of the rewrite reached the page, so the key did nothing yet: it
    // goes the ordinary way instead, into a composition (OnKeyDown's fallback
    // for a Reconvert decision). Eaten here, it was lost - in an Opera that
    // refused SendInput, every h after a committed "n" vanished.
    if (pending_native_resume_ &&
        ShouldTypeKeyAfterNativeResume(DispatchNativeResume())) {
        logger::Log(logger::Level::Warning,
                    L"TryReconversion: the rewrite did not reach the host; the key composes instead");
        return false;
    }
    if (apply && converted && IsWordTsfInlineApp() &&
        HasActiveComposition()) {
        word_reconversion_composition_active_ = true;
    }
    return converted;
}

bool VietnameseIME::IsTelexBracketKey(
    WPARAM wParam, core::InputMethod method) const {
    // vn_ime::IsBracketKeyForLayout says whether the key is a bracket at all,
    // on the sanitized layout; never with Ctrl or Alt held.
    return method == core::InputMethod::Telex &&
        (GetKeyState(VK_CONTROL) & 0x8000) == 0 &&
        (GetKeyState(VK_MENU) & 0x8000) == 0 &&
        vn_ime::IsBracketKeyForLayout(
            static_cast<UINT>(wParam), ::GetKeyboardLayout(0));
}

bool VietnameseIME::IsValidCompositionKey(WPARAM wParam, core::InputMethod method) const {
    if (wParam >= 0x41 && wParam <= 0x5A) {
        return true;
    }
    // Telex [ and ] for ơ and ư, only where they can be - after an onset in a
    // word being typed; see core::Engine::AcceptsTelexBracket.
    if (IsTelexBracketKey(wParam, method) && engine_.AcceptsTelexBracket()) {
        return true;
    }
    if (method == core::InputMethod::VNI) {
        if (wParam >= 0x30 && wParam <= 0x39) {
            if ((GetKeyState(VK_SHIFT) & 0x8000) == 0) {
                return true;
            }
        }
        // The numeric keypad, only when it has been asked for.
        //
        // A keypad digit reaches every later stage as the same character as the
        // one above the letters, so this is the last place the two can be told
        // apart. Refusing it here is not the same as swallowing it: a key that
        // is not a composition key commits what is being typed and goes to the
        // application, which is how the keypad ends up producing the figure
        // printed on it.
        if (enable_vni_numpad_ && IsNumericKeypadDigit(
                                      static_cast<UINT>(wParam))) {
            return true;
        }
    }
    return false;
}

bool VietnameseIME::IsSmartContextContinuationKey(
    WPARAM wParam,
    LPARAM lParam) const noexcept {
    if (HasTextShortcutModifier() || !engine_.HasPendingRaw() ||
        !engine_.GetSmartContextProtection()) {
        return false;
    }

    const wchar_t ch = TranslateKey(wParam, lParam);
    return ch != 0 && engine_.ShouldContinueSmartContext(ch);
}

std::wstring VietnameseIME::GetFocusedProcessName() const {
    HWND hwnd = GetBestFocusWindow();
    if (!hwnd) {
        return L"";
    }

    DWORD process_id = 0;
    ::GetWindowThreadProcessId(hwnd, &process_id);
    if (process_id == 0) {
        return L"";
    }

    if (process_id == cached_process_id_) {
        return cached_process_name_;
    }

    std::wstring process_name;
    if (process_id == ::GetCurrentProcessId() && !host_process_name_.empty()) {
        process_name = host_process_name_;
    } else {
        HANDLE hProcess = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
        if (hProcess) {
            std::wstring path(32768, L'\0');
            DWORD size = static_cast<DWORD>(path.size());
            if (::QueryFullProcessImageNameW(hProcess, 0, &path[0], &size) && size > 0) {
                path.resize(size);
                process_name = NormalizeProcessName(std::move(path));
            }
            ::CloseHandle(hProcess);
        }
    }

    cached_process_id_ = process_id;
    cached_process_name_ = std::move(process_name);
    return cached_process_name_;
}

bool VietnameseIME::IsCurrentAppBlocked([[maybe_unused]] ITfContext* pic) const {
    return current_app_explicitly_disabled_;
}

bool VietnameseIME::IsDirectCommitApp() const {
    if (IsExplorerWin32EditFocused()) {
        return true;
    }
    DirectAppMode mode = DirectAppMode::Inline;
    if (IsCustomDirectApp(&mode)) {
        if (mode == DirectAppMode::Commit) {
            HWND hwnd = GetBestFocusWindow();
            if (!hwnd) return false;
            std::wstring class_name = GetClassNameOrEmpty(hwnd);
            return _wcsicmp(class_name.c_str(), L"Edit") == 0;
        }
    }
    return false;
}

bool VietnameseIME::IsFakeBackspaceApp() const {
    // For the one word reopened by Space and Backspace in a transitory store;
    // see BeginPassiveWord.
    if (passive_word_active_) {
        return true;
    }
    DirectAppMode mode = DirectAppMode::Inline;
    if (IsCustomDirectApp(&mode)) {
        if (mode == DirectAppMode::SendKey) {
            return true;
        }
        // The user's word against every rule below, the built-in names
        // included: see DirectAppMode::Composition.
        if (mode == DirectAppMode::Composition) {
            return false;
        }
    }
    // The VBA editor draws its own text and offers no text store, so a
    // composition has nowhere to live and Windows puts it in a box in the
    // corner of the screen - which is what the report described: a small frame
    // to type into, away from the caret, committing only afterwards. The same
    // shape of problem as Photoshop's type tool, and the same answer: no
    // composition at all, work the edit out here and replay it.
    //
    // Not expressible as a direct-app entry, because those are keyed by process
    // name and this shares EXCEL.EXE with the spreadsheet, which needs the
    // opposite treatment.
    if (IsVbaEditorWindow(GetBestFocusWindow())) {
        return true;
    }
    // Measured rather than listed: this surface was asked where its
    // composition was and could not say, twice running. See
    // NoteCompositionPlacement. From the next word: the one being composed
    // is finished as a composition.
    if (ShouldTypeUnplaceableSurfaceSynthetically(
            host_cannot_place_composition_, HasActiveComposition())) {
        return true;
    }
    return IsConsoleProcess() ||
           vn_ime::fake_backspace::IsFakeBackspaceTargetApp(
               host_process_name_, GetFocusedProcessName());
}

bool VietnameseIME::IsCorelDrawApp() const {
    return vn_ime::fake_backspace::IsCorelDrawProcess(host_process_name_) ||
           vn_ime::fake_backspace::IsCorelDrawProcess(GetFocusedProcessName());
}

// CorelInlineMode 1 asks TSF to perform a range edit without synthetic
// backspaces. The default remains 0 because current CorelDRAW transitory stores
// refuse the required backward range shift; either way a refused edit session
// falls back rather than losing a key.
bool VietnameseIME::UseCorelTsfInline(ITfContext* pic) const {
    return corel_inline_mode_ != 0 && !corel_tsf_range_edit_unsupported_ &&
           pic != nullptr && IsCorelDrawApp();
}

// CorelDRAW grants the edit session and applies SetText, but its document is
// transitory (TS_SS_TRANSITORY): a range cannot be shifted back over text this
// service just inserted, so the inline state fails validation on every key, the
// word never accumulates, and the user sees raw keystrokes ("loi64"). The
// session-refused fallback cannot catch that - nothing was refused.
// Validation failing once is ordinary: the caret moved, the host rewrote the
// line, an autocorrect fired. Failing on consecutive keystrokes is not - it
// means this host never shows back the text the service just wrote, so the word
// can never accumulate and every key escapes to the document as a raw
// keystroke. Returns true when the caller should hand the key to the synthetic
// path instead of editing the document.
bool VietnameseIME::NoteCorelTsfInlineValidationOutcome(
    bool valid, bool range_api_refused) {
    if (valid) {
        corel_tsf_inline_validation_failures_ = 0;
        return false;
    }
    ++corel_tsf_inline_validation_failures_;
    if (range_api_refused ||
        corel_tsf_inline_validation_failures_ >=
            kMaxCorelTsfInlineValidationFailures) {
        NoteCorelTsfRangeEditUnsupported();
    } else {
        logger::LogFormat(
            logger::Level::Info,
            L"CorelInlineMode: inline validation failed %u time(s) in a row",
            static_cast<unsigned>(corel_tsf_inline_validation_failures_));
    }
    return true;
}

void VietnameseIME::NoteCorelTsfRangeEditUnsupported() {
    if (corel_tsf_range_edit_unsupported_ || !IsCorelDrawApp()) {
        return;
    }
    corel_tsf_range_edit_unsupported_ = true;
    logger::Log(
        logger::Level::Warning,
        L"CorelInlineMode: host cannot shift a range over inserted text; "
        L"disabling the TSF range edit and using synthetic backspaces");
}

// Arms the click detector described at PointerBoundaryHookProc. Paired with
// RemovePointerBoundaryHook and reference counted, because several text service
// instances can share one host UI thread and only the last one out may unhook.
void VietnameseIME::InstallPointerBoundaryHook() noexcept {
    if (g_pointer_boundary_hook != nullptr) {
        ++g_pointer_boundary_hook_refs;
        return;
    }
    // NULL module with a thread id installs an in-process, thread-scoped hook:
    // no other application is touched and no DLL is injected anywhere.
    g_pointer_boundary_hook = ::SetWindowsHookExW(
        WH_MOUSE, PointerBoundaryHookProc, nullptr, ::GetCurrentThreadId());
    if (g_pointer_boundary_hook != nullptr) {
        g_pointer_boundary_hook_refs = 1;
        g_pointer_boundary_seen = false;
        logger::Log(logger::Level::Info,
                    L"Pointer boundary hook installed on the host UI thread");
    } else {
        logger::LogFormat(
            logger::Level::Warning,
            L"Pointer boundary hook could not be installed (err=%lu); falling "
            L"back to GetAsyncKeyState, which a host that polls the mouse can "
            L"drain before the next keystroke",
            ::GetLastError());
    }
}

void VietnameseIME::RemovePointerBoundaryHook() noexcept {
    if (g_pointer_boundary_hook == nullptr) {
        return;
    }
    if (g_pointer_boundary_hook_refs > 1) {
        --g_pointer_boundary_hook_refs;
        return;
    }
    ::UnhookWindowsHookEx(g_pointer_boundary_hook);
    g_pointer_boundary_hook = nullptr;
    g_pointer_boundary_hook_refs = 0;
    g_pointer_boundary_seen = false;
}

// Records one real keystroke so auto-capitalisation still knows where the
// sentence starts in a host that will not read its own document back.
//
// This runs before the host applies the key, while the decision for that same
// key is taken later inside the edit session, so the tracker keeps the state as
// it stood before this keystroke and answers from that.
void VietnameseIME::ClearExcelNativePrefix(const wchar_t* reason) noexcept {
    if (excel_native_prefix_keys_.empty()) {
        return;
    }
    if (reason) {
        logger::LogFormat(
            logger::Level::Info,
            L"Excel cell entry: releasing the host's %zu character(s) as plain text (%s)",
            excel_native_prefix_keys_.length(), reason);
    }
    SecureEraseString(excel_native_prefix_keys_);
    excel_native_prefix_keys_.clear();
    excel_native_prefix_tick_ = 0;
    excel_native_prefix_opened_editor_ = false;
}

void VietnameseIME::NoteExcelNativePrefixKey(const KeyDecision& decision,
                                             bool eaten) {
    if (decision.action == KeyAction::ExcelHostTypesFirstChar) {
        // A cell hands over one character, a completing box every key of a
        // word still spelled as typed (IsCompletingTextBox).
        excel_native_prefix_keys_.push_back(decision.ch);
        excel_native_prefix_tick_ = ::GetTickCount64();
        excel_native_prefix_opened_editor_ = false;
        if (IsExcelApp()) {
            // The host puts exactly one character in the cell, and until the
            // next key takes it into a composition it is ordinary cell text -
            // which is what decides whether '=' still opens a formula.
            ++excel_cell_chars_;
            logger::Log(
                logger::Level::Info,
                L"Excel cell entry: the host types the first character itself");
        } else {
            logger::LogFormat(
                logger::Level::Info,
                L"Completing box: the host types the word's key %zu",
                excel_native_prefix_keys_.length());
        }
        return;
    }
    if (!eaten && !decision.is_modifier) {
        // The host is about to act on this key; whatever it does to the
        // characters it typed, they are no longer this word's to erase. Shift
        // and friends are exempt - they are how the next letter gets its case,
        // not a key that touches the cell.
        ClearExcelNativePrefix(L"host key");
    }
}

bool VietnameseIME::AdoptExcelNativePrefix(ITfContext* pic, wchar_t ch) {
    if (!pic || ch == 0 || excel_native_prefix_keys_.empty()) {
        ClearExcelNativePrefix(L"nothing to adopt");
        return false;
    }
    const size_t erase_chars = excel_native_prefix_keys_.length();
    if (erase_chars > kMaxExcelEditEntryResumeChars) {
        ClearExcelNativePrefix(L"prefix too long");
        return false;
    }

    // Excel will not say whether it is showing a suggestion - its document
    // reports an empty selection whatever the cell holds, the same way it
    // reports empty text. What it does show is that it opened the cell editor
    // for the handed-over character, and that says the cell was empty a
    // keystroke ago: whatever now sits after the caret came from Excel. A
    // completing box is a rich edit control and can simply be asked.
    const bool completing_box = IsCompletingTextBox();
    const bool host_selection = completing_box
        ? DeleteClearsOnlySuggestion(GetBestFocusWindow())
        : excel_native_prefix_opened_editor_;

    std::wstring raw = WithLastChar(excel_native_prefix_keys_, ch);
    // Those characters are about to leave the cell and become the composition,
    // so they stop counting as text the caret sits behind.
    if (!completing_box) {
        excel_cell_chars_ = excel_cell_chars_ > erase_chars
            ? excel_cell_chars_ - erase_chars
            : 0;
    }
    ClearExcelNativePrefix(nullptr);

    // The word so far, as the host's characters plus this key would spell it.
    // The engine is cleared again straight away: the composition is written by
    // the edit session at the end of the sequence, and that session resets the
    // engine on its way through.
    engine_.Clear();
    for (const wchar_t key : raw) {
        engine_.ProcessKey(key);
    }
    std::wstring display = engine_.GetDisplayString();
    engine_.Clear();
    if (display.empty()) {
        SecureEraseString(raw);
        return false;
    }

    ClearExcelEditEntryResume();
    ExcelEditEntryResume entry;
    entry.raw_keys = std::move(raw);
    entry.display_text = std::move(display);
    entry.erase_chars = erase_chars;
    entry.clear_selection_first = host_selection;
    entry.captured_tick = ::GetTickCount64();
    logger::LogFormat(
        logger::Level::Info,
        L"Excel cell entry: taking over %zu host character(s) as a %zu character word (suggestion=%d)",
        entry.erase_chars, entry.display_text.length(),
        host_selection ? 1 : 0);
    excel_edit_entry_resume_ = std::move(entry);
    BeginExcelEditEntryResume(pic, true);
    return HasPendingExcelEditEntryResume();
}

void VietnameseIME::CaptureExcelEditEntryResume() {
    ClearExcelEditEntryResume();
    std::wstring raw = engine_.GetRawString();
    std::wstring display = engine_.GetDisplayString();
    if (raw.empty() || display.empty()) {
        SecureEraseString(raw);
        SecureEraseString(display);
        return;
    }
    ExcelEditEntryResume entry;
    entry.raw_keys = std::move(raw);
    entry.display_text = std::move(display);
    // With a composition, the commit on the way out puts the whole word in the
    // cell, so the whole word comes off. On the direct path the characters went
    // in as they were typed and what is on screen is counted separately - the
    // display string can be ahead of it, and erasing by the string would take
    // characters that belong to the cell.
    entry.erase_chars = HasActiveComposition()
        ? entry.display_text.length()
        : direct_inline_display_length_;
    if (entry.erase_chars == 0) {
        SecureEraseString(entry.raw_keys);
        SecureEraseString(entry.display_text);
        return;
    }
    entry.captured_tick = ::GetTickCount64();
    logger::LogFormat(
        logger::Level::Info,
        L"Excel edit-entry: carrying %zu raw keys across the document switch",
        entry.raw_keys.length());
    excel_edit_entry_resume_ = std::move(entry);
}

void VietnameseIME::BeginExcelEditEntryResume(ITfContext* pic,
                                              bool host_settled) {
    if (!pic || !excel_edit_entry_resume_) {
        ClearExcelEditEntryResume();
        return;
    }
    const size_t erase_count = excel_edit_entry_resume_->erase_chars;
    if (erase_count == 0 || erase_count > kMaxExcelEditEntryResumeChars) {
        ClearExcelEditEntryResume();
        return;
    }
    // Excel drops the focus first and only hands over the cell editor on a
    // later call, so a capture waits for a document to aim at. If that never
    // arrives promptly, it was not this transition.
    const ULONGLONG now = ::GetTickCount64();
    if (now < excel_edit_entry_resume_->captured_tick ||
        now - excel_edit_entry_resume_->captured_tick >
            kMaxExcelEditEntryResumeWaitMs) {
        logger::Log(logger::Level::Info,
                    L"Excel edit-entry resume: capture went stale, dropped");
        ClearExcelEditEntryResume();
        return;
    }

    // Armed before a single Backspace goes out: a timer that cannot be created
    // must leave the cell exactly as it is.
    if (excel_edit_entry_resume_timer_id_ != 0 ||
        g_excel_edit_entry_resume_timer.owner != nullptr) {
        ClearExcelEditEntryResume();
        return;
    }
    AddRef();
    excel_edit_entry_ref_held_ = true;
    excel_edit_entry_resume_context_ = ComPtr<ITfContext>(pic);
    excel_edit_entry_resume_thread_id_ = ::GetCurrentThreadId();

    if (host_settled) {
        // The characters came from a keystroke the host finished handling
        // before this one was delivered, so there is nothing to wait out.
        SendExcelEditEntryErase();
        return;
    }
    if (!RearmExcelEditEntryTimer()) {
        logger::Log(logger::Level::Warning,
                    L"Excel edit-entry resume: timer refused, leaving the commit alone");
        ClearExcelEditEntryResume();
        return;
    }
    logger::LogFormat(
        logger::Level::Info,
        L"Excel edit-entry resume armed: pending_erase=%zu", erase_count);
}

void VietnameseIME::ClearExcelEditEntryResume() noexcept {
    if (excel_edit_entry_resume_timer_id_ != 0 &&
        excel_edit_entry_resume_thread_id_ == ::GetCurrentThreadId()) {
        const UINT_PTR timer_id = excel_edit_entry_resume_timer_id_;
        ::KillTimer(nullptr, timer_id);
        excel_edit_entry_resume_timer_id_ = 0;
        excel_edit_entry_resume_thread_id_ = 0;
        if (g_excel_edit_entry_resume_timer.timer_id == timer_id &&
            g_excel_edit_entry_resume_timer.owner == this) {
            g_excel_edit_entry_resume_timer = {};
        }
    }
    excel_edit_entry_pending_backspaces_ = 0;
    if (excel_edit_entry_resume_) {
        SecureEraseString(excel_edit_entry_resume_->raw_keys);
        SecureEraseString(excel_edit_entry_resume_->display_text);
        excel_edit_entry_resume_.reset();
    }
    excel_edit_entry_resume_context_.Reset();
    // One reference covers the whole sequence, however many ticks it took. It
    // can be the last one, so nothing of this object is touched after it.
    if (excel_edit_entry_ref_held_) {
        excel_edit_entry_ref_held_ = false;
        Release();
    }
}

bool VietnameseIME::RequestExcelEditEntryResume(ITfContext* pic) {
    if (!excel_edit_entry_resume_) {
        return false;
    }
    // Callers reach this through excel_edit_entry_resume_context_, and the
    // clear below drops that reference - which can be the last one. Take a
    // reference of this own before letting go of it.
    ComPtr<ITfContext> context(pic);
    // One attempt: whatever happens below, the Backspaces are already gone and
    // this state must not be replayed against a document that moved on.
    std::wstring raw = excel_edit_entry_resume_->raw_keys;
    std::wstring display = excel_edit_entry_resume_->display_text;
    std::wstring restored;
    const core::TextsZeroedOnExit erased_copies(raw, display, restored);
    // The clear below lets go of the reference the sequence held, and there is
    // work for this object after it.
    const ComPtr<VietnameseIME> keep_alive(this);
    ClearExcelEditEntryResume();

    if (!context) {
        return false;
    }

    const auto replay_into_engine = [this, &raw]() {
        engine_.Clear();
        for (const wchar_t key : raw) {
            engine_.ProcessKey(key);
        }
        return engine_.GetDisplayString();
    };
    restored = replay_into_engine();
    // The engine has to land back on the text the user is looking at. A commit
    // can have transformed it - a speller correction, say - and replaying the
    // raw keys would then put different characters on screen. Restore what was
    // erased instead and let the word carry on as plain text.
    const bool engine_matches = restored == display;
    if (!engine_matches) {
        logger::LogFormat(
            logger::Level::Warning,
            L"Excel edit-entry resume: engine replay differs from the committed text (%zu vs %zu chars)",
            restored.length(), display.length());
    }
    const std::wstring& text = engine_matches ? restored : display;
    engine_.Clear();

    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, context.Get(), EditAction::StartCompositionWithText, text));
    if (!session) {
        return false;
    }
    HRESULT hr = S_OK;
    const HRESULT hrReq = context->RequestEditSession(
        client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
    const bool restored_ok =
        SUCCEEDED(hrReq) && SUCCEEDED(hr) && session->action_succeeded();
    logger::LogFormat(
        restored_ok ? logger::Level::Info : logger::Level::Warning,
        L"Excel edit-entry resume: hrReq=0x%08X, hr=0x%08X, restored=%d, composing=%d",
        hrReq, hr, restored_ok ? 1 : 0, engine_matches ? 1 : 0);
    // Only now is it safe to leave the word in the engine. Starting a
    // composition runs host callbacks and internal resets that clear it, so an
    // engine primed beforehand does not survive the session.
    if (restored_ok && engine_matches) {
        std::wstring replayed = replay_into_engine();
        SecureEraseString(replayed);
    } else {
        engine_.Clear();
    }
    return restored_ok;
}

bool VietnameseIME::RearmExcelEditEntryTimer() noexcept {
    if (excel_edit_entry_resume_thread_id_ != ::GetCurrentThreadId() &&
        excel_edit_entry_resume_thread_id_ != 0) {
        return false;
    }
    if (excel_edit_entry_resume_timer_id_ != 0) {
        ::KillTimer(nullptr, excel_edit_entry_resume_timer_id_);
        excel_edit_entry_resume_timer_id_ = 0;
    }
    const UINT_PTR timer_id = ::SetTimer(
        nullptr, 0, kExcelEditEntryResumeDelayMs,
        ExcelEditEntryResumeTimerProc);
    if (timer_id == 0) {
        g_excel_edit_entry_resume_timer = {};
        excel_edit_entry_resume_thread_id_ = 0;
        return false;
    }
    excel_edit_entry_resume_timer_id_ = timer_id;
    excel_edit_entry_resume_thread_id_ = ::GetCurrentThreadId();
    g_excel_edit_entry_resume_timer = {timer_id, this};
    return true;
}

void VietnameseIME::SendExcelEditEntryErase() {
    if (!excel_edit_entry_resume_ ||
        excel_edit_entry_resume_->phase !=
            ExcelEditEntryPhase::WaitingToErase) {
        return;
    }
    const size_t erase_count = excel_edit_entry_resume_->erase_chars;

    // The tick that brought us here means the host has drained everything it
    // had, so the committed characters are on screen and a Backspace has
    // something to remove. Arm the next wait before sending, so the word is
    // never erased with no timer left to put it back.
    excel_edit_entry_resume_->phase = ExcelEditEntryPhase::Erasing;
    excel_edit_entry_pending_backspaces_ = erase_count;
    if (!RearmExcelEditEntryTimer()) {
        logger::Log(logger::Level::Warning,
                    L"Excel edit-entry resume: no timer for the erase; dropping the carry");
        excel_edit_entry_resume_->phase = ExcelEditEntryPhase::WaitingToErase;
        excel_edit_entry_pending_backspaces_ = 0;
        ClearExcelEditEntryResume();
        return;
    }
    // Delete first when the host is showing a suggestion: it takes the
    // selection and nothing else, so the Backspaces that follow still remove
    // exactly the characters the user typed. Sent only on a probed selection,
    // never on a bare caret, where it would eat the text to the right instead.
    const bool clear_selection = excel_edit_entry_resume_->clear_selection_first;
    if (clear_selection) {
        SendSyntheticNativeKey(VK_DELETE);
    }
    for (size_t i = 0; i < erase_count; ++i) {
        SendSyntheticNativeKey(VK_BACK);
    }
    logger::LogFormat(logger::Level::Info,
                      L"Excel edit-entry resume: erased=%zu (suggestion=%d)",
                      erase_count, clear_selection ? 1 : 0);
}

void VietnameseIME::NoteExcelEditEntryBackspaceEcho(WPARAM wParam) noexcept {
    if (excel_edit_entry_pending_backspaces_ == 0 || wParam != VK_BACK) {
        return;
    }
    if (--excel_edit_entry_pending_backspaces_ != 0) {
        return;
    }
    if (!excel_edit_entry_resume_) {
        return;
    }

    // Restart the wait from here: this sink sees the echo of the last
    // Backspace, so from now on the only thing left in the queue is the host's
    // own handling of it, and one more tick waits for exactly that.
    excel_edit_entry_resume_->phase = ExcelEditEntryPhase::WaitingToCompose;
    if (!RearmExcelEditEntryTimer()) {
        logger::Log(logger::Level::Warning,
                    L"Excel edit-entry resume: timer restart refused; waiting for the next key");
        return;
    }
    logger::Log(logger::Level::Info,
                L"Excel edit-entry resume: last Backspace echoed, timer restarted");
}

// The Backspaces that take the host's characters off go out through
// SendInput, so they queue behind any key the user has already pressed. Typed
// fast at the start of a cell - "thuwr" while Excel was still opening its cell
// editor - the third key arrived before them, found no word to join (the
// sequence keeps the usual cell logic out of the way) and was composed on its
// own; the Backspace then erased that composition instead of Excel's "t", and
// the word put back went in after the "t": tthử, the u lost. A letter that
// overtakes the erase is held instead and joins the word the sequence puts
// back. Only letters - anything else goes to the host as before - and only a
// word's worth of them.
inline constexpr size_t kMaxExcelEditEntryHeldKeys = 32;

wchar_t VietnameseIME::ExcelEditEntryKeyToHold(WPARAM wParam, LPARAM lParam) {
    if (!excel_edit_entry_resume_ ||
        excel_edit_entry_resume_->phase != ExcelEditEntryPhase::Erasing ||
        excel_edit_entry_pending_backspaces_ == 0 ||
        excel_edit_entry_resume_->raw_keys.length() >=
            kMaxExcelEditEntryHeldKeys ||
        typing_mode_ != 0 || IsSecureInputContext() ||
        HasTextShortcutModifier() ||
        !IsValidCompositionKey(wParam, engine_.GetInputMethod())) {
        return 0;
    }
    return TranslateKey(wParam, lParam);
}

void VietnameseIME::HoldKeyBehindExcelEditEntryErase(wchar_t ch) {
    if (ch == 0 || !excel_edit_entry_resume_) {
        return;
    }
    ExcelEditEntryResume& entry = *excel_edit_entry_resume_;
    std::wstring raw = WithLastChar(entry.raw_keys, ch);
    // The engine holds nothing while the sequence runs: the edit session at
    // its end writes the word, and resets the engine on its way through.
    engine_.Clear();
    for (const wchar_t key : raw) {
        engine_.ProcessKey(key);
    }
    std::wstring display = engine_.GetDisplayString();
    engine_.Clear();
    // Copied, not moved: a short string moved from keeps its characters.
    SecureEraseString(entry.raw_keys);
    entry.raw_keys.assign(raw);
    if (!display.empty()) {
        SecureEraseString(entry.display_text);
        entry.display_text.assign(display);
    }
    SecureEraseString(raw);
    SecureEraseString(display);
    logger::LogFormat(
        logger::Level::Info,
        L"Excel edit-entry: a key overtook the erase and joins the word (%zu keys)",
        entry.raw_keys.length());
}

void VietnameseIME::SettleExcelEditEntryResume(ITfContext* pic) {
    if (!excel_edit_entry_resume_) {
        return;
    }
    if (!HasErasedExcelEditEntryResume()) {
        // Nothing was taken off the screen, so there is nothing to give back.
        ClearExcelEditEntryResume();
        return;
    }
    RequestExcelEditEntryResume(pic);
}

VOID CALLBACK VietnameseIME::ExcelEditEntryResumeTimerProc(
    [[maybe_unused]] HWND hwnd,
    [[maybe_unused]] UINT message,
    UINT_PTR timer_id,
    [[maybe_unused]] DWORD time) {
    ::KillTimer(nullptr, timer_id);

    const TelegramResumeTimerRegistration registration =
        g_excel_edit_entry_resume_timer;
    if (registration.timer_id != timer_id || !registration.owner) {
        return;
    }
    g_excel_edit_entry_resume_timer = {};

    // The reference the sequence holds goes while it is being finished below.
    const ComPtr<VietnameseIME> ime(registration.owner);
    ime->excel_edit_entry_resume_timer_id_ = 0;
    ime->excel_edit_entry_resume_thread_id_ = 0;

    if (ime->excel_edit_entry_resume_ &&
        ime->excel_edit_entry_resume_->phase ==
            ExcelEditEntryPhase::WaitingToErase) {
        // First tick: the host has settled, so now the characters can go.
        ime->SendExcelEditEntryErase();
        return;
    }

    ComPtr<ITfContext> context = ime->excel_edit_entry_resume_context_;
    ime->RequestExcelEditEntryResume(context.Get());
}

void VietnameseIME::NoteTypedContextKey(WPARAM wParam, LPARAM lParam,
                                       bool from_test_sink) {
    // Both key sinks fire for one physical keystroke and the character must be
    // counted once: a second observation moves the state on by one key, and the
    // edit session then asks about the wrong one - the sentence start is read
    // as ordinary text and nothing is capitalised.
    //
    // Identity cannot arbitrate this. The two sinks do not agree on lParam, and
    // matching on the virtual key plus a tick window would come apart whenever
    // the pair straddles a GetTickCount64 boundary. Which sink already spoke
    // for this keystroke is the only thing that is actually known.
    if (!typed_context_sinks_.ShouldObserve(
            static_cast<unsigned>(wParam), from_test_sink)) {
        return;
    }
    // Nothing typed into a password field is looked at, or logged. What
    // follows it is not the sentence it was in, either.
    if (IsSecureInputContext()) {
        typed_context_.ObserveCaretJump();
        return;
    }

    // Focus events cannot carry this: on the IMM32 bridge a transitory document
    // manager is created and torn down around every single composition, so both
    // focus sinks fire between one word and the next and would reset the
    // tracker on every key. The window that owns the caret is the thing that
    // actually has to stay the same.
    const HWND focus_window = GetBestFocusWindow();
    if (focus_window != typed_context_window_) {
        typed_context_window_ = focus_window;
        typed_context_.ObserveCaretJump();
    }

    if (IsModifierKey(wParam)) {
        // Shift on its own decides the case of the next key, not the sentence.
        return;
    }
    if (HasTextShortcutModifier()) {
        // Paste, undo, word-wise deletion: the document moved somewhere this
        // service cannot follow.
        typed_context_.ObserveCaretJump();
        return;
    }
    if (wParam == VK_BACK || IsForwardDeleteKey(wParam) ||
        IsCaretNavigationKey(wParam) || wParam == VK_RETURN ||
        wParam == VK_TAB || wParam == VK_ESCAPE) {
        typed_context_.ObserveCaretJump();
        return;
    }

    const wchar_t ch = TranslateKey(wParam, lParam);
    if (ch == 0) {
        // A key that produces no character (a function key, for instance) may
        // still have done something to the document.
        typed_context_.ObserveCaretJump();
        return;
    }
    typed_context_.ObserveCharacter(ch);
    logger::LogFormat(
        logger::Level::Debug,
        L"Typed sentence context: vk=0x%02X sink=%s before=%s now=%s",
        vn_ime::LoggableVirtualKey(static_cast<UINT>(wParam)),
        from_test_sink ? L"test" : L"key",
        auto_capitalize::TypedContextName(
            typed_context_.state_before_current_key()),
        auto_capitalize::TypedContextName(typed_context_.state()));
}

bool VietnameseIME::TypedContextStartsSentence() const noexcept {
    return typed_context_.StartsSentence();
}

void VietnameseIME::DropDirectInlineOnPointerBoundary() noexcept {
    bool clicked = false;
    if (g_pointer_boundary_hook != nullptr) {
        clicked = g_pointer_boundary_seen;
        g_pointer_boundary_seen = false;
    } else {
        // Fallback only. All three are sampled unconditionally: short-circuiting
        // would leave an unread bit behind to fire on some later, innocent key.
        const bool left = (::GetAsyncKeyState(VK_LBUTTON) & 0x0001) != 0;
        const bool right = (::GetAsyncKeyState(VK_RBUTTON) & 0x0001) != 0;
        const bool middle = (::GetAsyncKeyState(VK_MBUTTON) & 0x0001) != 0;
        clicked = left || right || middle;
    }
    if (!clicked) {
        return;
    }
    // The caret is wherever the click put it, which the typed-key history
    // cannot describe. This runs for composition hosts too, so it sits ahead of
    // the inline-only bail-out below.
    typed_context_.ObserveCaretJump();
    // Characters left for the host to type are no longer right behind the
    // caret, so taking them back would erase whatever is there now.
    ClearExcelNativePrefix(L"pointer click");
    // A word kept for Space-then-Backspace sits behind the caret no more, and
    // a passive word (BeginPassiveWord) is over: either one reopened after a
    // click would rewrite text wherever the click put the caret.
    ClearFakeBackspaceResume();
    EndPassiveWord();
    if (active_composition_.Get() != nullptr || !HasDirectInlineState()) {
        // Composition hosts already get the real mouse sink, and there is
        // nothing to drop when no inline word is open.
        return;
    }
    logger::Log(
        logger::Level::Info,
        L"Pointer click since the previous key: dropping the inline word");
    ResetDirectInlineState();
}

// Two or more Backspaces in one edit are always paced. A single Backspace was
// assumed safe - but only when it stands alone. Two rewrites in a row is the
// fastest pair Vietnamese typing produces (a modifier key answered immediately
// by a tone key), and there CorelDRAW dropped the second Backspace: "the" + 6
// + 1 landed as "thêế" instead of "thế", the new character appended to the one
// it was supposed to replace. So a lone Backspace is paced too when it arrives
// right behind the previous edit, and only then - an isolated rewrite keeps its
// original latency.
// CorelDRAW accepts a Backspace, echoes it back to this service, and then does
// not apply it - roughly one rewrite in twenty during fast typing, which is how
// "thu" + 7 + 3 lands as "thuu" instead of "thu". The timing evidence does not
// support any crowding threshold (a failure at 32 ms sat next to a success at
// 19 ms, one clock tick apart), so the answer is not to space the Backspaces
// out but to stop sending them: a rewrite selects what it is replacing and
// types over it.
bool VietnameseIME::ShouldReplaceBySelection() const noexcept {
    return IsCorelDrawApp();
}

// MuMu Player's emulator window. A game running there applies an injected
// Backspace later than the text sent right behind it. The log of "gõ thử xem
// có được" typed in a game chat shows every rewrite sent and every key back in
// order. On screen, "gõ" was "go" and "được" was "dược": the new letter
// reached the game first and the Backspace then deleted it, not the letter it
// replaced. The same rewrites came out right in MuMu's own text boxes. So a
// rewrite there is paced (ShouldPaceSyntheticEdit): its Backspaces go as one
// burst, and its text follows emulator_backspace_gap_ms_ later.
bool VietnameseIME::IsAndroidEmulatorHost() const {
    return vn_ime::fake_backspace::IsAndroidEmulatorProcess(host_process_name_) ||
           vn_ime::fake_backspace::IsAndroidEmulatorProcess(
               GetFocusedProcessName());
}

// While a rewrite's text is waiting out its gap, a Space, punctuation, Enter or
// caret key the user presses would reach the game ahead of it: "có" then Space
// inside the gap would be "co" + " " + "ó". Those keys are eaten and replayed
// behind the queue, as CorelDRAW's always are. With nothing queued they stay
// the host's own.
bool VietnameseIME::IsBehindPacedEmulatorEdit() const {
    return HasQueuedSyntheticBurst() && IsPacedRewriteHost();
}

// IntelliJ, VNI: "kiểm tra gõ thử" came out "kiểm tra g thử", now and then.
// The log has "go4" sending its Backspace and "õ" in one burst and both coming
// back to the key sink in order; the Backspace took the o off and the õ never
// appeared. A Backspace there is an action the IDE runs, and the letter right
// behind it can go missing while it does. So its rewrites are paced as MuMu's
// are: the Backspaces go first, the text RewriteBackspaceGapMs() later.
// Only that gap: nothing showed IntelliJ putting Vietnamese letters and ASCII
// ones out of order, which is what MuMu's lane gap is for.
bool VietnameseIME::IsPacedRewriteHost() const {
    return vn_ime::fake_backspace::PacesRewrites(host_process_name_) ||
           vn_ime::fake_backspace::PacesRewrites(GetFocusedProcessName());
}

// MuMu's 60 ms, or the JetBrains 30: IntelliJ kept every letter at 30 and
// typed noticeably slower at 60.
DWORD VietnameseIME::RewriteBackspaceGapMs() const noexcept {
    return IsAndroidEmulatorHost() ? emulator_backspace_gap_ms_
                                   : jetbrains_backspace_gap_ms_;
}

// MuMu Player, two reports from a second machine: a Backspace this service had
// just injected for a tone ("go4", "thu7") came back 1-2ms later without the
// 0xDEADC0DE marker, once in each session. MuMu hands most injected keys back
// marked, so the echo guard had long since handed Backspace over to the
// marker; the unmarked one was taken for the user's own, eaten, and answered
// with another Backspace. The tone's Backspace never reached Android and the
// word came out wrong - the "gõo" of the first report, the broken game chat of
// the second. There the guard never trusts the marker and counts every
// injected key off as it returns. Every returning echo is logged, so the next
// report shows whether they all do.
void VietnameseIME::LogUnreliableMarkerEcho(
    WPARAM wParam, ULONG_PTR extra_info, bool counted) const {
    if (!synthetic_edit_echo_.marker_unreliable) {
        return;
    }
    logger::LogFormat(
        logger::Level::Debug,
        L"Injected key echo vk=0x%02X marker=%d counted=%d pending_bs=%zu pending_chars=%zu",
        vn_ime::LoggableVirtualKey(static_cast<UINT>(wParam)),
        extra_info == static_cast<ULONG_PTR>(0xDEADC0DEu) ||
                IsTelegramNativeTransactionMarker(extra_info) ? 1 : 0,
        counted ? 1 : 0,
        synthetic_edit_echo_.pending_backspaces,
        synthetic_edit_echo_.pending_chars);
}

bool VietnameseIME::ShouldPaceSyntheticEdit(
    size_t backspace_count) const noexcept {
    if (backspace_count > 0 && IsPacedRewriteHost() &&
        RewriteBackspaceGapMs() > 0) {
        return true;
    }
    if (corel_paced_edit_ == 0 || backspace_count == 0 || !IsCorelDrawApp()) {
        return false;
    }
    if (backspace_count >= 2) {
        return true;
    }
    if (last_synthetic_edit_tick_ == 0) {
        return false;
    }
    const ULONGLONG now = ::GetTickCount64();
    return now >= last_synthetic_edit_tick_ &&
           now - last_synthetic_edit_tick_ < kSyntheticEditCrowdingWindowMs;
}

// Every burst this service injects into CorelDRAW is separated from the
// previous one by at least this long. The measurement, over 84 rewrites in one
// session: a rewrite came out wrong exactly when the host dequeued its keys in
// the same pump iteration as the burst before it - the four corrupted rewrites
// are the four whose replacement text reached the key sink within 6ms of their
// own Left, and three of those were second rewrites fired 31, 35 and 53ms after
// the first (the median for a correct second rewrite is 113ms). Everything at
// 12ms or more came out right. The gap makes that overlap impossible instead of
// leaving it to the host's scheduling.
UINT VietnameseIME::SyntheticBurstGapMs(
    vn_ime::fake_backspace::EmulatorInputLane next) const noexcept {
    // After Backspaces, and between Vietnamese letters and keys, in either
    // direction. Within one lane things arrive in order.
    if (IsPacedRewriteHost()) {
        return vn_ime::fake_backspace::EmulatorGapBetween(
            last_burst_lane_, last_burst_had_backspace_, next,
            RewriteBackspaceGapMs(),
            IsAndroidEmulatorHost() ? emulator_text_gap_ms_ : 0);
    }
    return ShouldReplaceBySelection() ? kSyntheticBurstGapMs : 0;
}

// The lane of the burst at the head of the queue, from its first down event.
vn_ime::fake_backspace::EmulatorInputLane
VietnameseIME::NextQueuedBurstLane() const noexcept {
    if (!HasQueuedSyntheticBurst() ||
        paced_edit_next_ >= paced_edit_inputs_.size()) {
        return vn_ime::fake_backspace::EmulatorInputLane::None;
    }
    return vn_ime::fake_backspace::EmulatorLaneOf(
        paced_edit_inputs_[paced_edit_next_]);
}

// Records what went out last, for the gap in front of the next burst: its
// time, whether it held a Backspace, and the lane of its last down event.
void VietnameseIME::NoteBurstSent(const INPUT* records, size_t count) noexcept {
    last_burst_tick_ = ::GetTickCount64();
    last_burst_had_backspace_ = false;
    for (size_t i = 0; records && i < count; ++i) {
        if ((records[i].ki.dwFlags & KEYEVENTF_KEYUP) != 0) {
            continue;
        }
        if (records[i].ki.wVk == VK_BACK) {
            last_burst_had_backspace_ = true;
        }
        last_burst_lane_ = vn_ime::fake_backspace::EmulatorLaneOf(records[i]);
    }
}

bool VietnameseIME::SyntheticBurstDue(
    vn_ime::fake_backspace::EmulatorInputLane next) const noexcept {
    const UINT gap = SyntheticBurstGapMs(next);
    if (gap == 0 || last_burst_tick_ == 0) {
        return true;
    }
    const ULONGLONG now = ::GetTickCount64();
    return now < last_burst_tick_ || now - last_burst_tick_ >= gap;
}

UINT VietnameseIME::SyntheticBurstWaitMs(
    vn_ime::fake_backspace::EmulatorInputLane next) const noexcept {
    const UINT gap = SyntheticBurstGapMs(next);
    if (gap == 0 || last_burst_tick_ == 0) {
        return kPacedSyntheticEditDelayMs;
    }
    const ULONGLONG now = ::GetTickCount64();
    if (now < last_burst_tick_) {
        return gap;
    }
    const ULONGLONG elapsed = now - last_burst_tick_;
    if (elapsed >= gap) {
        return kPacedSyntheticEditDelayMs;
    }
    const UINT remaining = static_cast<UINT>(gap - elapsed);
    return remaining < kPacedSyntheticEditDelayMs
        ? kPacedSyntheticEditDelayMs
        : remaining;
}

// True when the queue still holds a burst nobody has sent yet. Anything the
// service wants to inject while this is true has to join the queue behind it,
// or it would reach the host ahead of keys the host has not seen.
bool VietnameseIME::HasQueuedSyntheticBurst() const noexcept {
    return paced_group_next_ < paced_edit_groups_.size();
}

// Appends one burst - the records of a single SendInput call - to the queue and
// pumps whatever is now due.
bool VietnameseIME::QueueSyntheticBurst(const INPUT* records, size_t count) {
    if (!records || count == 0) {
        return false;
    }
    // Drop the part already emitted, so the buffer cannot grow without bound
    // and the limit below counts only what is still to go. Dropped only once
    // the queue had emptied, sent records piled up under steady typing that
    // never let it empty, and they alone could reach the limit.
    if (paced_group_next_ > 0) {
        SecureZeroMemory(
            paced_edit_inputs_.data(), paced_edit_next_ * sizeof(INPUT));
        paced_edit_inputs_.erase(
            paced_edit_inputs_.begin(),
            paced_edit_inputs_.begin() +
                static_cast<std::ptrdiff_t>(paced_edit_next_));
        paced_edit_groups_.erase(
            paced_edit_groups_.begin(),
            paced_edit_groups_.begin() +
                static_cast<std::ptrdiff_t>(paced_group_next_));
        paced_group_next_ = 0;
        paced_edit_next_ = 0;
    }
    // The window this queue types into is the one that has the keyboard when
    // its first burst is queued. Every send checks it again
    // (PacedEditTargetHasFocus).
    if (!HasQueuedSyntheticBurst()) {
        paced_edit_target_process_id_ = SendInputTargetProcessId();
    }
    paced_edit_inputs_.insert(paced_edit_inputs_.end(), records, records + count);
    paced_edit_groups_.push_back(count);
    if (paced_edit_inputs_.size() > kMaxPacedSyntheticEditInputs) {
        logger::LogFormat(
            logger::Level::Warning,
            L"Paced synthetic edit queue exceeded %zu inputs; flushing in one burst",
            kMaxPacedSyntheticEditInputs);
        FlushPacedSyntheticEdit();
        return true;
    }
    PumpSyntheticBursts();
    return true;
}

// Sends every burst that is already due, then arms the timer for the next one.
// WM_TIMER is the lowest-priority message in a thread queue, so the host has
// drained and processed everything queued before it fires.
void VietnameseIME::PumpSyntheticBursts() noexcept {
    while (HasQueuedSyntheticBurst()) {
        const auto next_lane = NextQueuedBurstLane();
        if (!SyntheticBurstDue(next_lane)) {
            if (!ArmPacedSyntheticEditTimer(SyntheticBurstWaitMs(next_lane))) {
                // No timer means no spacing is possible; the edit still has to
                // reach the document, so send it rather than losing it.
                FlushPacedSyntheticEdit();
            }
            return;
        }
        EmitNextPacedSyntheticKey();
    }
    CancelPacedSyntheticEditTimer();
    ClearPacedEditInputs();
    paced_edit_groups_.clear();
    paced_group_next_ = 0;
    paced_edit_next_ = 0;
}

bool VietnameseIME::EnqueuePacedNativeKey(WORD vk) {
    if (vk == 0) {
        return false;
    }
    // Sending it now keeps typing latency where it was - but only when nothing
    // is queued ahead of it and the host has had its gap since the last burst.
    INPUT staging[2]{};
    const size_t count = vn_ime::fake_backspace::BuildSyntheticNativeKeyInputs(
        vk, IsExtendedVirtualKey(vk), staging, std::size(staging));
    if (count == 0) {
        return false;
    }
    if (!HasQueuedSyntheticBurst() &&
        SyntheticBurstDue(vn_ime::fake_backspace::EmulatorInputLane::Key)) {
        last_synthetic_edit_tick_ = ::GetTickCount64();
        NoteBurstSent(staging, count);
        return false;
    }
    last_synthetic_edit_tick_ = ::GetTickCount64();
    return QueueSyntheticBurst(staging, count);
}

bool VietnameseIME::EnqueuePacedSyntheticEdit(
    size_t backspace_count, std::wstring_view chars) {
    const bool selection_replace =
        ShouldReplaceBySelection() && backspace_count > 0 && !chars.empty();
    // Stamped for every dispatch, paced or not, since the next edit measures
    // its distance from this one.
    last_synthetic_edit_tick_ = ::GetTickCount64();
    if (selection_replace) {
        return DispatchSplitSelectionReplace(backspace_count, chars);
    }
    // A queue that is still draining takes everything that follows, whatever
    // its shape: the alternative is sending this edit past keys the host has
    // not seen yet.
    namespace fb = vn_ime::fake_backspace;
    // MuMu and the JetBrains IDEs: the Backspaces go first and the text after
    // a gap (IsPacedRewriteHost). Only MuMu also waits between lanes.
    const bool emulator = IsPacedRewriteHost();
    const bool lane_gaps = IsAndroidEmulatorHost();
    // The lane the edit starts in, and whether its text changes lane on the
    // way: then it goes through the queue, which splits it there.
    const fb::EmulatorInputLane first_lane = backspace_count > 0
        ? fb::EmulatorInputLane::Key
        : (chars.empty() ? fb::EmulatorInputLane::None
                         : fb::EmulatorLaneOfChar(chars.front()));
    bool text_changes_lane = false;
    for (size_t i = 1; lane_gaps && i < chars.size(); ++i) {
        if (fb::EmulatorLaneOfChar(chars[i]) !=
            fb::EmulatorLaneOfChar(chars[i - 1])) {
            text_changes_lane = true;
            break;
        }
    }
    const bool queued_before = HasQueuedSyntheticBurst();
    const bool pace = queued_before ||
                      !SyntheticBurstDue(first_lane) ||
                      ShouldPaceSyntheticEdit(backspace_count) ||
                      text_changes_lane;
    std::wstring folded_text;
    size_t folded_bursts = 0;
    if (queued_before && emulator) {
        folded_bursts =
            FoldRewriteIntoWaitingText(backspace_count, chars, folded_text);
        if (folded_bursts > 0) {
            chars = folded_text;
        }
    }
    if (emulator) {
        // Counts only, and whether it waited. What was sent, and in what
        // order, is what the next report from MuMu has to be read against.
        logger::LogFormat(
            logger::Level::Info,
            L"Emulator synthetic edit: backspaces=%zu chars=%zu paced=%d queued_before=%d folded=%zu lanes=%d gap_ms=%u/%u",
            backspace_count, chars.length(), pace ? 1 : 0,
            queued_before ? 1 : 0, folded_bursts, text_changes_lane ? 2 : 1,
            static_cast<unsigned>(RewriteBackspaceGapMs()),
            static_cast<unsigned>(lane_gaps ? emulator_text_gap_ms_ : 0));
    }
    if (!pace) {
        // The caller sends it now, in one go.
        last_burst_tick_ = last_synthetic_edit_tick_;
        last_burst_had_backspace_ = backspace_count > 0;
        last_burst_lane_ = chars.empty()
            ? (backspace_count > 0 ? fb::EmulatorInputLane::Key
                                   : last_burst_lane_)
            : fb::EmulatorLaneOfChar(chars.back());
        return false;
    }
    const size_t required = (backspace_count + chars.length()) * 2;
    if (required == 0 ||
        required > vn_ime::fake_backspace::kMaxSyntheticEditInputs) {
        // A rewrite that took back exactly the text still waiting leaves
        // nothing to send, and the queue already holds the result.
        SecureEraseString(folded_text);
        return folded_bursts > 0;
    }

    INPUT staging[vn_ime::fake_backspace::kMaxSyntheticEditInputs]{};
    const size_t count = vn_ime::fake_backspace::BuildSyntheticEditInputs(
        backspace_count, chars, staging,
        vn_ime::fake_backspace::kMaxSyntheticEditInputs);
    SecureEraseString(folded_text);
    if (count == 0) {
        SecureZeroMemory(staging, sizeof(staging));
        return false;
    }
    // In the emulator: every Backspace in one burst, then the text, split
    // wherever it changes lane ("ệt" goes as "ệ", then "t"), so the gap
    // between lanes falls between bursts. BuildSyntheticEditInputs puts the
    // Backspaces first.
    if (emulator) {
        const size_t backspace_records = backspace_count * 2;
        bool queued = false;
        if (backspace_records > 0) {
            queued = QueueSyntheticBurst(staging, backspace_records) || queued;
        }
        const INPUT* text = staging + backspace_records;
        size_t left = count > backspace_records ? count - backspace_records : 0;
        while (left > 0) {
            const size_t run = fb::EmulatorSameLaneRunLength(text, left);
            if (run == 0) {
                break;
            }
            queued = QueueSyntheticBurst(text, run) || queued;
            text += run;
            left -= run;
        }
        SecureZeroMemory(staging, sizeof(staging));
        return queued || folded_bursts > 0;
    }
    // The old shape emitted one key pair per tick. Keeping that here means a
    // multi-Backspace edit is still spread out for the hosts that need it.
    bool queued = false;
    for (size_t i = 0; i + 1 < count; i += 2) {
        queued = QueueSyntheticBurst(staging + i, 2) || queued;
    }
    SecureZeroMemory(staging, sizeof(staging));
    return queued;
}

// In MuMu a rewrite's text waits out a gap behind its Backspaces. A quick next
// rewrite of the same word used to queue a second Backspace run and a second
// gap behind it, and a long enough backlog overflowed the queue, which then
// went out in one burst with no gap at all - the very thing the gap is there to
// prevent (an external review, P2). Text still in the queue is not on screen,
// so this rewrite's Backspaces take it off there instead
// (MergeRewriteIntoWaitingText), and any left over join a Backspace run that
// is itself still waiting right before it. Returns how many text bursts were
// folded in; `backspace_count` and `text` are then what is left to queue.
size_t VietnameseIME::FoldRewriteIntoWaitingText(
    size_t& backspace_count, std::wstring_view chars, std::wstring& text) {
    namespace fb = vn_ime::fake_backspace;
    size_t folded = 0;
    text.assign(chars);
    std::wstring waiting;
    while (paced_edit_groups_.size() > paced_group_next_) {
        const size_t count = paced_edit_groups_.back();
        const size_t offset = paced_edit_inputs_.size() - count;
        if (!fb::ReadUnicodeTextBurst(
                paced_edit_inputs_.data() + offset, count, waiting)) {
            break;
        }
        fb::WaitingTextMerge merge =
            fb::MergeRewriteIntoWaitingText(waiting, backspace_count, text);
        SecureEraseString(waiting);
        if ((merge.backspaces + merge.text.size()) * 2 >
            fb::kMaxSyntheticEditInputs) {
            SecureEraseString(merge.text);
            break;
        }
        SecureZeroMemory(
            paced_edit_inputs_.data() + offset, count * sizeof(INPUT));
        paced_edit_inputs_.resize(offset);
        paced_edit_groups_.pop_back();
        SecureEraseString(text);
        text = std::move(merge.text);
        backspace_count = merge.backspaces;
        ++folded;
    }
    if (folded == 0) {
        SecureEraseString(text);
        return 0;
    }
    if (backspace_count > 0 && paced_edit_groups_.size() > paced_group_next_) {
        const size_t count = paced_edit_groups_.back();
        const size_t offset = paced_edit_inputs_.size() - count;
        if (fb::IsBackspaceBurst(paced_edit_inputs_.data() + offset, count) &&
            count + backspace_count * 2 <= fb::kMaxSyntheticEditInputs) {
            INPUT staging[fb::kMaxSyntheticEditInputs]{};
            const size_t added = fb::BuildSyntheticEditInputs(
                backspace_count, std::wstring_view{}, staging,
                std::size(staging));
            if (added > 0) {
                paced_edit_inputs_.insert(
                    paced_edit_inputs_.end(), staging, staging + added);
                paced_edit_groups_.back() += added;
                backspace_count = 0;
            }
        }
    }
    return folded;
}

// A rewrite in CorelDRAW travels as two bursts, not one. The first carries the
// Shift+Left run that selects what is being replaced; the second carries the
// replacement text. One SendInput array holding both leaves it to the host when
// to act on each half, and CorelDRAW sometimes dequeues them together and types
// the replacement without ever having applied the selection - which is how
// "thu" plus horn plus hook reached the page as "thuu" carrying both marks.
// Queueing them as two bursts puts SyntheticBurstGapMs between them, and puts
// the same gap between this rewrite and whatever the user types next.
bool VietnameseIME::DispatchSplitSelectionReplace(
    size_t select_count, std::wstring_view chars) {
    if (select_count == 0 || chars.empty()) {
        return false;
    }
    INPUT staging[vn_ime::fake_backspace::kMaxSyntheticEditInputs]{};
    const size_t prefix = vn_ime::fake_backspace::BuildSelectionPrefixInputs(
        select_count, staging, std::size(staging));
    if (prefix == 0) {
        // Too many characters to select in one burst: let the caller fall back
        // to the single atomic form rather than leaving the word unedited.
        return false;
    }
    bool queued = QueueSyntheticBurst(staging, prefix);
    SecureZeroMemory(staging, sizeof(staging));

    const size_t replacement = vn_ime::fake_backspace::BuildSyntheticEditInputs(
        0, chars, staging, std::size(staging));
    if (replacement > 0) {
        queued = QueueSyntheticBurst(staging, replacement) || queued;
    }
    SecureZeroMemory(staging, sizeof(staging));
    return queued;
}

// The queue holds the characters of words as INPUT records. Emptied, every
// slot it ever used is zeroed - its capacity, not only its size, since sent
// records erased off the front leave copies of the rest in the slack behind
// it. Growing to the capacity value-initialises the slack and cannot allocate.
void VietnameseIME::ClearPacedEditInputs() noexcept {
    paced_edit_inputs_.resize(paced_edit_inputs_.capacity());
    SecureZeroMemory(paced_edit_inputs_.data(),
                     paced_edit_inputs_.size() * sizeof(INPUT));
    paced_edit_inputs_.clear();
}

// Sends everything still queued at once. Used when pacing cannot continue:
// the input method is switched away, the queue grew too long, or no timer
// could be created. A queued key is not dropped - unless the keyboard has
// gone to another application, where it would be typed into the wrong window
// (PacedEditTargetHasFocus).
void VietnameseIME::FlushPacedSyntheticEdit() noexcept {
    CancelPacedSyntheticEditTimer();
    if (paced_edit_next_ >= paced_edit_inputs_.size()) {
        ClearPacedEditInputs();
        paced_edit_groups_.clear();
        paced_group_next_ = 0;
        paced_edit_next_ = 0;
        paced_edit_target_process_id_ = 0;
        return;
    }
    if (!PacedEditTargetHasFocus()) {
        DropPacedSyntheticEdit(L"the keyboard went to another application");
        return;
    }
    const size_t remaining = paced_edit_inputs_.size() - paced_edit_next_;
    size_t backspaces = 0;
    size_t chars = 0;
    for (size_t i = paced_edit_next_; i < paced_edit_inputs_.size(); i += 2) {
        if (paced_edit_inputs_[i].ki.wVk == VK_BACK) {
            ++backspaces;
        } else {
            ++chars;
        }
    }
    synthetic_edit_echo_.Begin(backspaces, chars, ::GetTickCount64());
    const UINT sent = ::SendInput(
        static_cast<UINT>(remaining),
        paced_edit_inputs_.data() + paced_edit_next_,
        sizeof(INPUT));
    if (sent != remaining) {
        logger::LogFormat(
            logger::Level::Warning,
            L"Paced synthetic edit flush sent %u of %zu inputs", sent, remaining);
        // Counted the way the Begin() above counted them.
        size_t lost_backspaces = 0;
        size_t lost_chars = 0;
        for (size_t i = paced_edit_next_ + sent; i < paced_edit_inputs_.size(); ++i) {
            if ((paced_edit_inputs_[i].ki.dwFlags & KEYEVENTF_KEYUP) != 0) {
                continue;
            }
            if (paced_edit_inputs_[i].ki.wVk == VK_BACK) {
                ++lost_backspaces;
            } else {
                ++lost_chars;
            }
        }
        synthetic_edit_echo_.Forget(lost_backspaces, lost_chars);
        ReleaseUndeliveredKeyUp(
            paced_edit_inputs_.data() + paced_edit_next_, remaining, sent);
    }
    NoteBurstSent(paced_edit_inputs_.data() + paced_edit_next_, remaining);
    ClearPacedEditInputs();
    paced_edit_groups_.clear();
    paced_group_next_ = 0;
    paced_edit_next_ = 0;
    paced_edit_target_process_id_ = 0;
    if (sent != remaining) {
        EndWordAfterUndeliveredEdit();
    }
}

// Whether keys sent now still reach the application this queue was typing
// into. A queue whose target could not be read when it began, and a moment
// when the foreground cannot be read, are sent as before.
bool VietnameseIME::PacedEditTargetHasFocus() const noexcept {
    if (paced_edit_target_process_id_ == 0) {
        return true;
    }
    const DWORD now = SendInputTargetProcessId();
    return now == 0 || now == paced_edit_target_process_id_;
}

// Throws away everything still queued, unsent. Sending it would type it into
// whatever has the keyboard now: an external review of the MuMu paths found
// that leaving the window inside the gap put a rewrite's Backspaces in the box
// the user left and its text in the window they went to. The box keeps the
// word as far as it got, so the word is ended here and the next key starts a
// new one rather than rewriting text that is not what the engine holds.
void VietnameseIME::DropPacedSyntheticEdit(const wchar_t* reason) noexcept {
    CancelPacedSyntheticEditTimer();
    const size_t unsent_inputs = paced_edit_next_ < paced_edit_inputs_.size()
        ? paced_edit_inputs_.size() - paced_edit_next_
        : 0;
    const size_t unsent_bursts = paced_group_next_ < paced_edit_groups_.size()
        ? paced_edit_groups_.size() - paced_group_next_
        : 0;
    ClearPacedEditInputs();
    paced_edit_groups_.clear();
    paced_group_next_ = 0;
    paced_edit_next_ = 0;
    paced_edit_target_process_id_ = 0;
    if (unsent_inputs == 0) {
        return;
    }
    logger::LogFormat(
        logger::Level::Warning,
        L"Paced synthetic edit dropped: %zu input(s) in %zu burst(s) not sent (%ls)",
        unsent_inputs, unsent_bursts, reason ? reason : L"");
    EndWordAfterUndeliveredEdit();
}

// The host has less of the word than the engine: part of a rewrite never went
// out. Nothing that was typed is wrong on screen, but the next rewrite would be
// worked out from text that is not there.
void VietnameseIME::EndWordAfterUndeliveredEdit() noexcept {
    ClearFakeBackspaceResume();
    EndPassiveWord();
    ResetDirectInlineState();
}

// SendInput stops at the first event it cannot insert. Whatever it pressed
// and did not release - the key of a half-sent pair, the Shift that wraps a
// burst - goes back up, so the host does not read the next keys with it held.
void VietnameseIME::ReleaseUndeliveredKeyUp(
    const INPUT* records, size_t count, UINT sent) noexcept {
    if (!records || sent == 0 || sent >= count) {
        return;
    }
    vn_ime::fake_backspace::ReleaseHalfSentKeys(records, sent);
}

// Emits exactly one burst: the records of one SendInput call, arming the echo
// guard for what that burst will send back.
void VietnameseIME::EmitNextPacedSyntheticKey() noexcept {
    if (!HasQueuedSyntheticBurst()) {
        return;
    }
    const size_t take = paced_edit_groups_[paced_group_next_];
    if (take == 0 || paced_edit_next_ + take > paced_edit_inputs_.size()) {
        FlushPacedSyntheticEdit();
        return;
    }
    // The gap is long enough for the user to leave the window: a timer that
    // fires after that must not type the rest of the word into the next one.
    if (!PacedEditTargetHasFocus()) {
        DropPacedSyntheticEdit(L"the keyboard went to another application");
        return;
    }
    const INPUT* group = paced_edit_inputs_.data() + paced_edit_next_;

    // wVk == 0 marks a unicode packet (KEYEVENTF_UNICODE); anything else is a
    // real virtual key. A lone key pair is a replay and arms the guard as one;
    // a longer burst is a Backspace run, a Shift+Left run or a packet run, and
    // its down events are counted.
    // Counts the downs among group[from..take), for the echo guard.
    const auto count_downs = [group, take](size_t from, size_t& keys, size_t& packets) {
        keys = 0;
        packets = 0;
        for (size_t i = from; i < take; ++i) {
            if ((group[i].ki.dwFlags & KEYEVENTF_KEYUP) != 0) {
                continue;
            }
            if (group[i].ki.wVk == 0) {
                ++packets;
            } else {
                ++keys;
            }
        }
    };
    const bool native_key_replay =
        take == 2 && group[0].ki.wVk != 0 && group[0].ki.wVk != VK_BACK;
    if (native_key_replay) {
        synthetic_edit_echo_.BeginNativeKey(group[0].ki.wVk, ::GetTickCount64());
    } else {
        size_t keys = 0;
        size_t packets = 0;
        count_downs(0, keys, packets);
        synthetic_edit_echo_.Begin(keys, packets, ::GetTickCount64());
    }

    const UINT sent = ::SendInput(
        static_cast<UINT>(take), paced_edit_inputs_.data() + paced_edit_next_,
        sizeof(INPUT));
    const bool delivered = sent == take;
    if (!delivered) {
        logger::LogFormat(
            logger::Level::Warning,
            L"Paced synthetic edit sent %u of %zu inputs", sent, take);
        if (native_key_replay) {
            if (sent == 0) {
                synthetic_edit_echo_.ForgetNativeKey(group[0].ki.wVk);
            }
        } else {
            size_t lost_keys = 0;
            size_t lost_packets = 0;
            count_downs(sent, lost_keys, lost_packets);
            synthetic_edit_echo_.Forget(lost_keys, lost_packets);
        }
        ReleaseUndeliveredKeyUp(group, take, sent);
    }
    NoteBurstSent(group, take);
    paced_edit_next_ += take;
    ++paced_group_next_;

    // Every burst after this one was worked out from text this one was to
    // leave on screen. It did not, so they go too, and the word ends.
    if (!delivered) {
        DropPacedSyntheticEdit(L"SendInput delivered part of a burst");
        EndWordAfterUndeliveredEdit();
        return;
    }

    if (!HasQueuedSyntheticBurst()) {
        ClearPacedEditInputs();
        paced_edit_groups_.clear();
        paced_group_next_ = 0;
        paced_edit_next_ = 0;
    }
}

bool VietnameseIME::ArmPacedSyntheticEditTimer(UINT delay_ms) noexcept {
    if (paced_edit_timer_id_ != 0) {
        return true;
    }
    if (g_paced_synthetic_edit_timer.owner != nullptr) {
        return false;
    }
    const UINT_PTR timer_id = ::SetTimer(
        nullptr, 0, delay_ms, PacedSyntheticEditTimerProc);
    if (timer_id == 0) {
        return false;
    }
    AddRef();
    paced_edit_timer_id_ = timer_id;
    paced_edit_thread_id_ = ::GetCurrentThreadId();
    g_paced_synthetic_edit_timer = {timer_id, this};
    return true;
}

void VietnameseIME::CancelPacedSyntheticEditTimer() noexcept {
    if (paced_edit_timer_id_ == 0) {
        return;
    }
    if (paced_edit_thread_id_ != ::GetCurrentThreadId()) {
        logger::Log(logger::Level::Warning,
                    L"Paced synthetic edit timer cancel deferred: thread mismatch");
        return;
    }
    const UINT_PTR timer_id = paced_edit_timer_id_;
    ::KillTimer(nullptr, timer_id);
    paced_edit_timer_id_ = 0;
    paced_edit_thread_id_ = 0;
    if (g_paced_synthetic_edit_timer.timer_id == timer_id &&
        g_paced_synthetic_edit_timer.owner == this) {
        g_paced_synthetic_edit_timer = {};
        Release();
    }
}

VOID CALLBACK VietnameseIME::PacedSyntheticEditTimerProc(
    [[maybe_unused]] HWND hwnd,
    [[maybe_unused]] UINT message,
    UINT_PTR timer_id,
    [[maybe_unused]] DWORD time) {
    ::KillTimer(nullptr, timer_id);

    const TelegramResumeTimerRegistration registration =
        g_paced_synthetic_edit_timer;
    if (registration.timer_id != timer_id || !registration.owner) {
        return;
    }
    g_paced_synthetic_edit_timer = {};

    VietnameseIME* const ime = registration.owner;
    ime->paced_edit_timer_id_ = 0;
    ime->paced_edit_thread_id_ = 0;
    ime->PumpSyntheticBursts();
    ime->Release();
}

void VietnameseIME::LogCorelDrawKeyContext(
    ITfContext* pic, WPARAM wParam, wchar_t ch, bool has_inline) {
    if (!logger::IsEnabled()) {
        return;
    }

    // Counts only - never the text itself.
    const vn_ime::fake_backspace::PlannedEditShape plan =
        vn_ime::fake_backspace::PlanFakeBackspaceEditShape(
            engine_, ch, direct_inline_display_length_);

    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    const bool gui_ok =
        ::GetGUIThreadInfo(::GetCurrentThreadId(), &gui) != FALSE;

    const HWND focus_hwnd = gui_ok && gui.hwndFocus ? gui.hwndFocus : ::GetFocus();
    wchar_t focus_class[96]{};
    if (focus_hwnd) {
        ::GetClassNameW(focus_hwnd, focus_class, 95);
    }
    const HWND caret_hwnd = gui_ok ? gui.hwndCaret : nullptr;
    wchar_t caret_class[96]{};
    if (caret_hwnd) {
        ::GetClassNameW(caret_hwnd, caret_class, 95);
    }

    DWORD status_static = 0;
    DWORD status_dynamic = 0;
    if (pic) {
        TF_STATUS status{};
        if (SUCCEEDED(pic->GetStatus(&status))) {
            status_static = status.dwStaticFlags;
            status_dynamic = status.dwDynamicFlags;
        }
    }

    int docmgr = 0;
    int docmgr_top = 0;
    if (thread_mgr_) {
        ComPtr<ITfDocumentMgr> doc_mgr;
        if (SUCCEEDED(thread_mgr_->GetFocus(doc_mgr.GetAddressOf())) && doc_mgr) {
            docmgr = 1;
            ComPtr<ITfContext> context;
            if (SUCCEEDED(doc_mgr->GetTop(context.GetAddressOf())) && context) {
                docmgr_top = 1;
            }
        }
    }

    // imm32 is resolved lazily so the DLL's link libraries stay unchanged.
    HANDLE imm_context = nullptr;
    if (focus_hwnd) {
        using ImmGetContextFn = HANDLE(WINAPI*)(HWND);
        using ImmReleaseContextFn = BOOL(WINAPI*)(HWND, HANDLE);
        static const HMODULE imm32 = ::GetModuleHandleW(L"imm32.dll");
        static const ImmGetContextFn imm_get =
            imm32 ? reinterpret_cast<ImmGetContextFn>(reinterpret_cast<void*>(
                        ::GetProcAddress(imm32, "ImmGetContext")))
                  : nullptr;
        static const ImmReleaseContextFn imm_release =
            imm32 ? reinterpret_cast<ImmReleaseContextFn>(reinterpret_cast<void*>(
                        ::GetProcAddress(imm32, "ImmReleaseContext")))
                  : nullptr;
        if (imm_get) {
            imm_context = imm_get(focus_hwnd);
            if (imm_context && imm_release) {
                imm_release(focus_hwnd, imm_context);
            }
        }
    }

    logger::LogFormat(
        logger::Level::Warning,
        L"CorelKeyProbe vk=0x%02X inline_len=%zu plan_bs=%zu "
        L"plan_add=%zu plan_len=%zu plan_ok=%d inline=%d pic=%d "
        L"pic_static=0x%08lX pic_dynamic=0x%08lX docmgr=%d docmgr_top=%d "
        L"caret_blinking=%d focus=%p focus_class=[%s] caret=%p caret_class=[%s] "
        L"imc=%p",
        vn_ime::LoggableVirtualKey(static_cast<UINT>(wParam)),
        direct_inline_display_length_,
        plan.backspaces,
        plan.appended,
        plan.resulting_length,
        plan.valid ? 1 : 0,
        has_inline ? 1 : 0,
        pic ? 1 : 0,
        static_cast<unsigned long>(status_static),
        static_cast<unsigned long>(status_dynamic),
        docmgr,
        docmgr_top,
        (gui_ok && (gui.flags & GUI_CARETBLINKING) != 0) ? 1 : 0,
        focus_hwnd,
        focus_class,
        caret_hwnd,
        caret_class,
        imm_context);
}


bool VietnameseIME::IsNativeEnterReplayApp() const {
    const std::wstring focused = GetFocusedProcessName();
    if (vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(
            host_process_name_, focused)) {
        return true;
    }
    // The user's own list is checked second, so it can only add. A host that
    // drops the key cannot be asked whether it does, and until now finding one
    // cost a release; this way it costs a line in the settings window.
    return vn_ime::ContainsProcessName(native_enter_apps_, host_process_name_) ||
           vn_ime::ContainsProcessName(native_enter_apps_, focused);
}

bool IsShellNativeSurfaceWindow(HWND hwnd) {
    if (!hwnd) return false;
    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    if (class_name.find(L"wcfTextViewHost") != std::wstring::npos) {
        return true;
    }
    if (class_name.find(L"HwndWrapper[devenv.exe") != std::wstring::npos) {
        return true;
    }
    return false;
}

const wchar_t* VisualStudioFocusKindName(int kind) {
    switch (static_cast<VietnameseIME::VisualStudioFocusKind>(kind)) {
        case VietnameseIME::VisualStudioFocusKind::NotVisualStudio: return L"NotVisualStudio";
        case VietnameseIME::VisualStudioFocusKind::ShellNativeSurface: return L"ShellNativeSurface";
        case VietnameseIME::VisualStudioFocusKind::TsfTextInput: return L"TsfTextInput";
        default: return L"Unknown";
    }
}

const wchar_t* NativeKeyReplayKindName(int kind) {
    switch (static_cast<VietnameseIME::NativeKeyReplayKind>(kind)) {
        case VietnameseIME::NativeKeyReplayKind::CommitOnly: return L"CommitOnly";
        case VietnameseIME::NativeKeyReplayKind::ReplayNativeKey: return L"ReplayNativeKey";
        default: return L"Unknown";
    }
}

bool VietnameseIME::IsTelegramProcess() const {
    return host_process_name_ == L"telegram.exe" || GetFocusedProcessName() == L"telegram.exe";
}

bool VietnameseIME::IsBrowserProcess() const {
    if (IsOutlookApp()) {
        return false;
    }
    if (IsBrowserExecutableName(host_process_name_)) {
        return true;
    }
    return IsBrowserExecutableName(GetFocusedProcessName());
}

bool VietnameseIME::IsWebRichTextHostProcess() const {
    if (IsOutlookApp()) {
        return false;
    }
    if (IsWebRichTextHostExecutableName(host_process_name_)) {
        return true;
    }
    return IsWebRichTextHostExecutableName(GetFocusedProcessName());
}

bool VietnameseIME::IsBrowserUrlNativeModeActiveForContext(
    ITfContext* pic) const noexcept {
    return browser_url_native_mode_active_ && pic &&
        browser_url_native_mode_context_ &&
        IsSameComObject(
            pic, browser_url_native_mode_context_.Get());
}

void VietnameseIME::ClearBrowserUrlPendingReconversion() noexcept {
    if (!browser_url_pending_token_.empty()) {
        SecureZeroMemory(
            browser_url_pending_token_.data(),
            browser_url_pending_token_.size() * sizeof(wchar_t));
        browser_url_pending_token_.clear();
    }
    if (!browser_url_pending_replacement_.empty()) {
        SecureZeroMemory(
            browser_url_pending_replacement_.data(),
            browser_url_pending_replacement_.size() * sizeof(wchar_t));
        browser_url_pending_replacement_.clear();
    }
    browser_url_pending_context_.Reset();
    browser_url_pending_key_ = 0;
    browser_url_pending_method_ = core::InputMethod::Telex;
    browser_url_pending_correction_level_ =
        core::CorrectionLevel::Normal;
    browser_url_pending_english_level_ =
        core::EnglishProtectionLevel::Balanced;
    browser_url_pending_smart_context_protection_ = true;
}

void VietnameseIME::ResetBrowserUrlNativeMode() noexcept {
    ClearBrowserUrlPendingReconversion();
    browser_url_typed_keys_.Clear();
    browser_url_native_mode_active_ = false;
    browser_url_native_mode_context_.Reset();
}

void VietnameseIME::MarkInputScopeCheckPending(
    ITfContext* pic) noexcept {
    ++input_scope_generation_;
    input_scope_check_pending_ = true;
    input_scope_test_gate_attempted_ = false;
    input_scope_failure_hr_ = S_OK;
    input_scope_failure_step_ = L"not read";
    is_password_field_ = false;
    is_plain_keys_field_ = false;
    // AddRef the incoming context before releasing the previous one: callers
    // may be invalidating the very context already held by this cache.
    input_scope_context_ = ComPtr<ITfContext>(pic);
}

void VietnameseIME::ResetInputScopeCheck() noexcept {
    MarkInputScopeCheckPending(nullptr);
}

bool VietnameseIME::ActiveCompositionIsIn(ITfContext* pic) const noexcept {
    if (!pic || !active_composition_) {
        return false;
    }
    ComPtr<ITfRange> range;
    if (FAILED(active_composition_->GetRange(range.GetAddressOf())) || !range) {
        return false;
    }
    ComPtr<ITfContext> context;
    if (FAILED(range->GetContext(context.GetAddressOf())) || !context) {
        return false;
    }
    return IsSameComObject(context.Get(), pic);
}

bool VietnameseIME::IsInputScopeContextCurrent(
    ITfContext* pic) const noexcept {
    return pic && input_scope_context_ &&
        (pic == input_scope_context_.Get() ||
         IsSameComObject(pic, input_scope_context_.Get()));
}

bool VietnameseIME::CanApplyInputScopeResult(
    ITfContext* pic, ULONGLONG generation) const noexcept {
    if (generation != input_scope_generation_) {
        return false;
    }
    const bool same_context = IsInputScopeContextCurrent(pic);
    // A COM identity query can reenter a host too, not only its property read.
    return same_context && generation == input_scope_generation_;
}

bool VietnameseIME::EnsureInputScopeForKey(
    ITfContext* pic, WPARAM key, bool test_sink) {
    const bool attempted = !test_sink &&
        std::exchange(input_scope_test_gate_attempted_, false);
    if (HasTextShortcutModifier() ||
        !IsValidCompositionKey(key, engine_.GetInputMethod())) {
        return true;
    }
    const bool same_context = IsInputScopeContextCurrent(pic);
    if (!input_scope_check_pending_ && same_context) {
        return true;
    }
    if (attempted && same_context) {
        return false;
    }
    if (test_sink) {
        input_scope_test_gate_attempted_ = true;
    }
    return EnsureInputScopeCheckedForTextKey(pic);
}

// Where an application or Windows may ask, through ITfFnReconversion, for a
// word to be reopened as a composition: only where Neokey types with an
// ordinary TSF composition, so the next key carries on with it as it would
// with a word typed there. Elsewhere a composition is not how the word goes
// on: Neokey types with synthetic keys (CorelDRAW, Photoshop, MuMu and the
// other emulators, IntelliJ, VS Code, consoles), writes into the control
// itself (Notepad++, Explorer's rename box, a direct app in the list), goes
// inline through Word's and PowerPoint's own ranges, or keeps state of its own
// for the host that a word opened from outside would not match (Excel,
// Inkscape, Telegram). The request is declined there.
bool VietnameseIME::ExternalReconversionAllowedInHost() {
    if (typing_mode_ != 0 ||
        IsBuiltInNativeBypassProcess(GetFocusedProcessName())) {
        return false;
    }
    DirectAppMode mode = DirectAppMode::Inline;
    if (IsCustomDirectApp(&mode) && mode != DirectAppMode::Composition) {
        return false;
    }
    return !IsFakeBackspaceApp() && !IsInkscapeApp() && !IsExcelApp() &&
           !IsWordTsfInlineApp() && !IsTelegramProcess();
}

// The same question for one document of such an application.
bool VietnameseIME::TypesWithOrdinaryComposition(ITfContext* pic) {
    return pic && ExternalReconversionAllowedInHost() &&
           !IsCurrentAppBlocked(pic) && !IsTransitoryContext(pic) &&
           !IsNotepadPlusPlusDirectInlineFocused() && !IsDirectCommitApp();
}

// Where Backspace after "word " reopens the word although the host asks
// OnTestKeyDown first. Not in Explorer, whose rename box is written into
// directly, nor in a browser that asks first (Firefox), where the text belongs
// to the page's own editor: neither has been tried.
bool VietnameseIME::BackspaceReopensWordInHost(ITfContext* pic) {
    return !IsBrowserProcess() && TypesWithOrdinaryComposition(pic) &&
           GetExplorerFocusKind(pic) == ExplorerFocusKind::NotExplorer;
}

// Asked before the Backspace is claimed. Keys and clicks the service never saw
// may have come since the commit, and a key claimed in the test phase and then
// declined is lost in a host that acts on the first answer.
bool VietnameseIME::CommittedWordStandsBeforeCaret(ITfContext* pic) {
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic, EditAction::FindCommittedWord));
    if (!session) return false;
    HRESULT hr = E_FAIL;
    const HRESULT hrReq = pic->RequestEditSession(
        client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &hr);
    return SUCCEEDED(hrReq) && SUCCEEDED(hr) && session->action_succeeded();
}

// The space is asked for as well: with the caret right after the word, this
// Backspace takes a letter off, not the space, and reopening would eat it.
bool VietnameseIME::IsCommittedWordBefore(TfEditCookie ec, ITfRange* caret) {
    if (!caret || !last_commit_undo_ ||
        last_commit_undo_->display_text.empty()) {
        return false;
    }
    const std::wstring& word = last_commit_undo_->display_text;
    const LONG length = static_cast<LONG>(word.length() + 1);
    ComPtr<ITfRange> before;
    LONG moved = 0;
    if (FAILED(caret->Clone(before.GetAddressOf())) || !before ||
        FAILED(before->ShiftStart(ec, -length, &moved, nullptr)) ||
        moved != -length) {
        return false;
    }
    std::wstring text(static_cast<size_t>(length), L'\0');
    ULONG fetched = 0;
    const HRESULT hr = before->GetText(
        ec, 0, text.data(), static_cast<ULONG>(length), &fetched);
    const bool found = SUCCEEDED(hr) &&
                       fetched == static_cast<ULONG>(length) &&
                       text.back() == L' ' &&
                       text.compare(0, word.length(), word) == 0;
    SecureEraseString(text);
    return found;
}

// The same for a field written into directly (Notepad++), which keeps no text
// store to ask: the word stands where it was typed, and the caret after its
// space.
bool VietnameseIME::CommittedWordStandsBeforeDirectCaret() const {
    if (!last_commit_undo_ || last_commit_undo_->is_tsf ||
        last_commit_undo_->display_text.empty()) {
        return false;
    }
    const HWND hwnd = last_commit_undo_->hwnd;
    const std::wstring& word = last_commit_undo_->display_text;
    const size_t caret = last_commit_undo_->expected_caret_offset + 1;

    if (IsOwnScintillaWindow(hwnd)) {
        constexpr UINT SCI_GETCHARAT = 2007;
        constexpr UINT SCI_GETSELECTIONSTART = 2143;
        constexpr UINT SCI_GETSELECTIONEND = 2145;
        const auto ask = [hwnd](UINT message, size_t at = 0) {
            return ::SendMessageW(hwnd, message, at, 0);
        };
        if (ask(SCI_GETSELECTIONSTART) != static_cast<LRESULT>(caret) ||
            ask(SCI_GETSELECTIONEND) != static_cast<LRESULT>(caret)) {
            return false;
        }
        std::string expected;
        if (!ConvertWideToUtf8(word, expected)) {
            SecureEraseStringUtf8(expected);
            return false;
        }
        bool stands = caret > expected.length() &&
                      static_cast<char>(ask(SCI_GETCHARAT, caret - 1)) == ' ';
        for (size_t i = 0; stands && i < expected.length(); ++i) {
            stands = static_cast<char>(ask(
                         SCI_GETCHARAT, caret - 1 - expected.length() + i)) ==
                     expected[i];
        }
        SecureEraseStringUtf8(expected);
        return stands;
    }

    if (!ClassNameEquals(hwnd, L"Edit")) return false;
    DWORD start = 0;
    DWORD end = 0;
    ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&start),
                   reinterpret_cast<LPARAM>(&end));
    const int length = ::GetWindowTextLengthW(hwnd);
    if (start != end || end != caret || length < 0) return false;
    std::vector<wchar_t> text(static_cast<size_t>(length) + 1, L'\0');
    const int copied = ::GetWindowTextW(hwnd, text.data(), static_cast<int>(text.size()));
    const auto span = FindVerifiedTextBeforeCaretWithOptionalTrailingSpace(
        std::wstring_view(text.data(), static_cast<size_t>((std::max)(copied, 0))),
        caret, word);
    SecureEraseVector(text);
    return span && span->has_trailing_space;
}

bool VietnameseIME::ExternalReconversionAllowed(ITfContext* pic) {
    if (!TypesWithOrdinaryComposition(pic)) {
        logger::Log(logger::Level::Info,
                    L"External reconversion declined: this host is not typed "
                    L"with an ordinary composition");
        return false;
    }
    return GetExplorerFocusKind(pic) != ExplorerFocusKind::NativeSurface;
}

bool VietnameseIME::EnsureInputScopeForReconversion(ITfContext* pic) {
    if (!pic) return false;
    // A function-provider caller can retain a range from another document.
    // Do not let checking that range change the current typing field's flags.
    if (thread_mgr_) {
        ComPtr<ITfDocumentMgr> focused_document;
        ComPtr<ITfContext> focused_context;
        if (FAILED(thread_mgr_->GetFocus(focused_document.GetAddressOf())) ||
            !focused_document ||
            FAILED(focused_document->GetTop(focused_context.GetAddressOf())) ||
            !focused_context || !IsSameComObject(pic, focused_context.Get())) {
            return false;
        }
    } else if (!IsInputScopeContextCurrent(pic)) {
        return false;
    }
    // A field that takes its keys as typed gives none of its text back either.
    return EnsureInputScopeCheckedForTextKey(pic) && !IsSecureInputContext() &&
           !is_plain_keys_field_;
}

bool VietnameseIME::EnsureInputScopeCheckedForTextKey(
    ITfContext* pic) {
    const bool test_gate_attempted =
        input_scope_test_gate_attempted_;
    if (!pic) {
        ResetInputScopeCheck();
        input_scope_test_gate_attempted_ = test_gate_attempted;
        return false;
    }

    if (!IsInputScopeContextCurrent(pic)) {
        MarkInputScopeCheckPending(pic);
        input_scope_test_gate_attempted_ = test_gate_attempted;
    }
    if (!input_scope_check_pending_) {
        return true;
    }

    const ULONGLONG generation = input_scope_generation_;
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic, EditAction::CheckPassword));
    HRESULT session_hr = E_OUTOFMEMORY;
    HRESULT request_hr = E_OUTOFMEMORY;
    if (session) {
        session_hr = E_FAIL;
        request_hr = pic->RequestEditSession(
            client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ,
            &session_hr);
    }

    // The host would not let the scope be read at once. Opera, the new
    // Outlook and WhatsApp did that now and then while focus was moving, and
    // nothing asked again until a later key: four keys in a row reached Opera
    // unmarked. The read is asked for again without insisting on now, so the
    // TSF answer still comes; it is bound to this generation like every read,
    // and a focus change before it runs discards it.
    const bool refused_now = session && !session->action_executed() &&
        (FAILED(request_hr) || FAILED(session_hr));
    HRESULT retry_request_hr = S_FALSE;
    HRESULT retry_session_hr = S_FALSE;
    if (refused_now) {
        retry_session_hr = E_FAIL;
        retry_request_hr = pic->RequestEditSession(
            client_id_, session.Get(), TF_ES_READ, &retry_session_hr);
    }
    const bool accepted =
        (SUCCEEDED(request_hr) && SUCCEEDED(session_hr)) ||
        (refused_now && SUCCEEDED(retry_request_hr) &&
         SUCCEEDED(retry_session_hr));
    bool continue_key = accepted &&
        session && session->action_succeeded() &&
        IsInputScopeContextCurrent(pic) && !input_scope_check_pending_;

    // No TSF answer for this field: refused, only queued, or run and failed.
    // The field is settled another way rather than every key going to the
    // host as typed (ResolveInputScopeWithoutRead). Only for this same
    // generation: one that changed while the host was asked is read afresh.
    bool settled_without_read = false;
    if (!continue_key && session && input_scope_check_pending_ &&
        input_scope_generation_ == generation &&
        IsInputScopeContextCurrent(pic)) {
        if (!session->action_executed()) {
            input_scope_failure_step_ = refused_now ? L"refused" : L"queued";
            input_scope_failure_hr_ = FAILED(request_hr) ? request_hr : session_hr;
        }
        continue_key = ResolveInputScopeWithoutRead(pic);
        settled_without_read = continue_key;
    }

    logger::LogFormat(
        continue_key ? logger::Level::Debug : logger::Level::Warning,
        L"InputScope key gate: request_hr=0x%08X, session_hr=0x%08X, executed=%d, continue=%d, pending=%d, "
        L"retry_request_hr=0x%08X, retry_session_hr=0x%08X, settled_without_read=%d",
        request_hr, session_hr,
        session && session->action_succeeded() ? 1 : 0,
        continue_key ? 1 : 0,
        input_scope_check_pending_ ? 1 : 0,
        retry_request_hr, retry_session_hr,
        settled_without_read ? 1 : 0);
    return continue_key;
}

// A password field on a Chromium page. Chromium gives it the scope IS_PRIVATE
// and nothing else, as it does every field that opts out of learning, so the
// scope does not say what it is: "ma1" typed into one went in as "má". What
// does say it is the context, where Chromium turns the keyboard off for
// password fields and where no field has the focus.
//
// Only in Chromium's windows. An emulator or a game may turn it off in a window
// Neokey types into with synthetic keys.
bool VietnameseIME::IsChromiumFieldWithKeyboardOff(ITfContext* pic) {
    return FocusIsChromium() && ContextTurnsKeyboardOff(pic);
}

// A field whose input scope TSF could not give. In order:
//
// - A Chromium field with the keyboard turned off is a password field.
// - Word's document, or a window that answers for itself whether it is a
//   password field (Edit, RichEdit): typed as ordinary text, and
//   IsSecureInputContext still asks the window (ES_PASSWORD,
//   EM_GETPASSWORDCHAR) before any key is typed.
// - Anything else is asked through UI Automation whether it is a password
//   field, once per field: it is slow, and Chromium builds its accessibility
//   tree for whoever asks. Its answer is used as the input scope would be.
// - If nothing answers, the field is typed as ordinary text and the log says
//   so in a warning - the choice made for these fields, rather than every key
//   going to the host unmarked as it did, in Word and Notepad, after the
//   unanswered read began to block typing (22940e3).
//
// A TSF read still queued for this field settles it again when it runs.
bool VietnameseIME::ResolveInputScopeWithoutRead(ITfContext* pic) {
    if (!pic || !IsInputScopeContextCurrent(pic)) {
        return false;
    }
    if (!input_scope_check_pending_) {
        return true;
    }
    const ULONGLONG generation = input_scope_generation_;
    const std::wstring focus_class = GetClassNameOrEmpty(GetBestFocusWindow());
    bool password = false;
    const wchar_t* source = nullptr;
    if (IsChromiumFieldWithKeyboardOff(pic)) {
        password = true;
        source = L"the keyboard turned off there";
    } else if (vn_ime::InputScopeFailureMeansOrdinaryText(focus_class)) {
        source = L"the window itself";
    } else {
        if (uia_password_generation_ != generation) {
            uia_password_answer_ = focused_is_password_probe_
                ? focused_is_password_probe_()
                : uia::FocusedIsPassword();
            uia_password_generation_ = generation;
        }
        // UI Automation can pump messages. A focus change while it ran makes
        // its answer another field's; that field is read on its own key.
        if (input_scope_generation_ != generation ||
            !IsInputScopeContextCurrent(pic)) {
            return false;
        }
        // So can the read the host had queued. What it found stands: an answer
        // from UI Automation, or none, took the mark off a password field TSF
        // had just reported.
        if (!input_scope_check_pending_) {
            return true;
        }
        if (uia_password_answer_.has_value()) {
            password = *uia_password_answer_;
            source = L"UI Automation";
        }
    }

    SetPasswordField(password);
    SetPlainKeysField(false);
    input_scope_check_pending_ = false;
    if (source) {
        logger::LogFormat(logger::Level::Info,
            L"InputScope: not read (%ls, hr=0x%08X) in %ls; %ls says password=%d",
            input_scope_failure_step_, input_scope_failure_hr_,
            focus_class.empty() ? L"<no class>" : focus_class.c_str(),
            source, password ? 1 : 0);
    } else {
        logger::LogFormat(logger::Level::Warning,
            L"InputScope: not read (%ls, hr=0x%08X) in %ls, and UI Automation "
            L"did not answer: nothing could say whether this field takes a "
            L"password. Typed as ordinary text.",
            input_scope_failure_step_, input_scope_failure_hr_,
            focus_class.empty() ? L"<no class>" : focus_class.c_str());
    }
    if (password && HasActiveComposition()) {
        QueueFinishCompositionAsShown();
    }
    return true;
}

// The keyboard layout under Neokey, logged each time it changes. Neokey's own
// profile types on the US layout. On the legacy Windows Vietnamese one
// (KBDVNTC), every key Neokey hands to the application is typed as that layout
// has it: the number row is ă â ê ô and the tone marks, 0 is đ, Shift+0 Đ,
// Shift+9 a bare dot below, [ and ] ư and ơ. A report of "Shift+0 types Đ" is
// read off this line.
void VietnameseIME::LogKeyboardLayoutIfChanged() noexcept {
    const HKL layout = ::GetKeyboardLayout(0);
    if (layout == last_logged_keyboard_layout_) {
        return;
    }
    last_logged_keyboard_layout_ = layout;
    const bool legacy = vn_ime::IsLegacyVietnameseLayout(layout);
    logger::LogFormat(
        legacy ? logger::Level::Warning : logger::Level::Info,
        legacy
            ? L"Keyboard layout under Neokey: 0x%08llX, the legacy Vietnamese layout - keys passed to the application type its letters (Shift+0 is Đ). Run install.bat again to put the US layout back under Vietnamese."
            : L"Keyboard layout under Neokey: 0x%08llX",
        static_cast<unsigned long long>(
            reinterpret_cast<ULONG_PTR>(layout)));
}

// An email, phone or number field - see vn_ime::InputScopesTakePlainKeys -
// gets every key as typed, the way a password field does, without the rest of
// what a password field means. Asked past the hotkeys, so Neokey can still be
// switched there, and past the browser's check of the field it is now in.
bool VietnameseIME::PassKeyToPlainKeysField(ITfContext* pic) {
    if (!is_plain_keys_field_) {
        return false;
    }
    if (active_composition_) {
        CommitCompositionSync(pic);
    }
    if (HasDirectInlineState()) {
        ResetDirectInlineState();
    }
    return true;
}

std::optional<BrowserTextInputMode>
VietnameseIME::DetectBrowserTextInputMode(
    ITfContext* pic) {
    ResetBrowserUrlNativeMode();
    if (!pic || !IsBrowserProcess() || IsSecureInputContext()) {
        return std::nullopt;
    }

    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic, EditAction::DetectBrowserTextInputMode));
    if (!session) {
        return std::nullopt;
    }

    HRESULT session_hr = E_FAIL;
    const HRESULT request_hr = pic->RequestEditSession(
        client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ,
        &session_hr);
    const bool detected = SUCCEEDED(request_hr) &&
        SUCCEEDED(session_hr) && session->action_succeeded();
    if (!detected) {
        logger::LogFormat(
            logger::Level::Warning,
            L"DetectBrowserTextInputMode failed: request=0x%08X, session=0x%08X, executed=%d",
            request_hr, session_hr,
            session->action_executed() ? 1 : 0);
        return std::nullopt;
    }

    BrowserTextInputMode mode = session->browser_text_input_mode();
    // The scope said nothing about the field, so ask what the focused control
    // is. Opera's address bar reports this way, and without this it was typed
    // into with a composition, under a dashed line its text field draws for
    // itself whatever the attribute says. Asked once per focus: a field found
    // not to be an address bar is remembered until the focus moves, so a page
    // typed into in a private window does not go through UI Automation at the
    // start of every word.
    if (mode == BrowserTextInputMode::NativeComposition &&
        session->browser_scope_hides_field_type() &&
        !IsSameComObject(pic, browser_not_address_bar_context_.Get())) {
        const std::optional<std::wstring> class_name =
            uia::FocusedClassName();
        const bool address_bar = class_name.has_value() &&
            IsBrowserAddressBarClassName(*class_name);
        logger::LogFormat(
            logger::Level::Debug,
            L"DetectBrowserTextInputMode: scope hides the field type, "
            L"focused class=%ls address_bar=%d",
            class_name.has_value() ? class_name->c_str() : L"(no answer)",
            address_bar ? 1 : 0);
        if (address_bar) {
            mode = BrowserTextInputMode::UrlNativeReconversion;
        } else {
            browser_not_address_bar_context_ = ComPtr<ITfContext>(pic);
        }
    }
    if (mode == BrowserTextInputMode::UrlNativeReconversion) {
        browser_url_native_mode_context_ = ComPtr<ITfContext>(pic);
        browser_url_native_mode_active_ = true;
    }
    logger::LogFormat(
        logger::Level::Debug,
        L"DetectBrowserTextInputMode request=0x%08X session=0x%08X mode=%d",
        request_hr, session_hr, static_cast<int>(mode));
    return mode;
}

bool VietnameseIME::TryBrowserUrlTypedReconversion(
    ITfContext* pic, wchar_t ch, bool apply) {
    if (!pic || ch == 0 || !IsBrowserProcess() ||
        IsSecureInputContext() || HasActiveComposition() ||
        !IsBrowserUrlNativeModeActiveForContext(pic)) {
        return false;
    }
    // The box retypes the word with real keys too, so the same race: the key
    // goes to the box as typed instead.
    if (HostBoundaryStillInFlight(pic)) {
        return false;
    }

    if (apply) {
        const bool pending_matches =
            browser_url_pending_context_ &&
            IsSameComObject(
                pic, browser_url_pending_context_.Get()) &&
            browser_url_pending_key_ == ch &&
            browser_url_pending_method_ == engine_.GetInputMethod() &&
            browser_url_pending_correction_level_ ==
                engine_.GetCorrectionLevel() &&
            browser_url_pending_english_level_ ==
                engine_.GetEnglishProtectionLevel() &&
            browser_url_pending_smart_context_protection_ ==
                engine_.GetSmartContextProtection() &&
            !browser_url_pending_token_.empty() &&
            !browser_url_pending_replacement_.empty();
        if (!pending_matches) {
            ClearBrowserUrlPendingReconversion();
            return false;
        }
    } else {
        ClearBrowserUrlPendingReconversion();
    }

    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic,
        apply ? EditAction::BrowserUrlReconvertApply
              : EditAction::BrowserUrlReconvertTest,
        ch));
    HRESULT session_hr = E_OUTOFMEMORY;
    HRESULT request_hr = E_OUTOFMEMORY;
    if (session) {
        session_hr = E_FAIL;
        request_hr = pic->RequestEditSession(
            client_id_, session.Get(),
            apply ? (TF_ES_SYNC | TF_ES_READWRITE)
                  : (TF_ES_SYNC | TF_ES_READ),
            &session_hr);
    }

    const bool request_succeeded = SUCCEEDED(request_hr) &&
        SUCCEEDED(session_hr) && session && session->action_executed();
    bool converted = request_succeeded &&
        session->is_convertible();
    if (!apply && converted) {
        browser_url_pending_context_ = ComPtr<ITfContext>(pic);
        browser_url_pending_token_.assign(session->get_source_text());
        browser_url_pending_replacement_.assign(
            session->get_result_text());
        browser_url_pending_key_ = ch;
        browser_url_pending_method_ = engine_.GetInputMethod();
        browser_url_pending_correction_level_ =
            engine_.GetCorrectionLevel();
        browser_url_pending_english_level_ =
            engine_.GetEnglishProtectionLevel();
        browser_url_pending_smart_context_protection_ =
            engine_.GetSmartContextProtection();
    }

    const size_t source_length = apply
        ? browser_url_pending_token_.length()
        : session ? session->get_source_text().length() : 0;
    const size_t replacement_length = apply
        ? browser_url_pending_replacement_.length()
        : session ? session->get_result_text().length() : 0;
    logger::LogFormat(
        converted ? logger::Level::Debug : logger::Level::Info,
        L"Browser URL typed reconversion request: apply=%d, request_hr=0x%08X, session_hr=0x%08X, executed=%d, converted=%d, source_len=%zu, replacement_len=%zu",
        apply ? 1 : 0, request_hr, session_hr,
        session && session->action_executed() ? 1 : 0,
        converted ? 1 : 0, source_length, replacement_length);

    // Taken before the session goes, sent after it has. The edit session still
    // owns the document while it runs, and keys pushed into the host from
    // inside it would arrive against a document the host has not finished
    // handing back.
    size_t retype_backspaces = 0;
    std::wstring retype_text;
    if (apply && converted && session && session->wants_retype()) {
        retype_backspaces = session->retype_backspaces();
        retype_text = session->retype_text();
    }

    if (apply) {
        ClearBrowserUrlPendingReconversion();
    } else if (!request_succeeded) {
        ClearSensitiveState(false);
    }

    if (!retype_text.empty() && retype_backspaces > 0) {
        // Nothing was written by the session; the retype is the whole edit.
        // Refused, the key did nothing and goes to the box as typed.
        if (!SendSyntheticEditBatch(retype_backspaces, retype_text)) {
            converted = false;
        }
        SecureEraseString(retype_text);
    }
    return converted;
}

// A key pressed in the address bar before the retype of the last word reached
// it. The retype goes as real Backspaces and characters, after the key that
// asked for it; a key pressed quickly after that one is already queued ahead
// of them, and lands first. With a suggestion showing, "gox" and then i put
// the i over the suggestion, the retype's three Backspaces took it off with
// the word, and gõ came back without it; Enter went to the suggestion.
//
// Such a key is replayed behind the retype, as itself, and handled when it
// comes back, with the box as the retype leaves it. Its own marker lets it
// through then, so it cannot be replayed twice.
inline constexpr ULONG_PTR kUrlKeyReplayMarker =
    static_cast<ULONG_PTR>(0x4E4B5552u);  // 'NKUR'

bool VietnameseIME::KeyWouldOvertakeUrlRetype(WPARAM wParam) const noexcept {
    return !IsModifierKey(wParam) &&
        static_cast<ULONG_PTR>(::GetMessageExtraInfo()) != kUrlKeyReplayMarker &&
        synthetic_edit_echo_.pending_chars > 0 &&
        synthetic_edit_echo_.IsPending(::GetTickCount64());
}

bool VietnameseIME::ReplayKeyBehindUrlRetype(WORD vk) noexcept {
    const DWORD extended = IsExtendedVirtualKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0u;
    INPUT inputs[2]{};
    for (INPUT& input : inputs) {
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = vk;
        input.ki.wScan = static_cast<WORD>(::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        input.ki.dwFlags = extended;
        input.ki.dwExtraInfo = kUrlKeyReplayMarker;
    }
    inputs[1].ki.dwFlags |= KEYEVENTF_KEYUP;
    const UINT sent = ::SendInput(2, inputs, sizeof(INPUT));
    const DWORD error = ::GetLastError();
    if (sent == 1) {
        ::SendInput(1, &inputs[1], sizeof(INPUT));
    }
    logger::LogFormat(logger::Level::Info,
        L"Browser URL: key 0x%02X replayed behind the retype still in flight (sent %u)",
        vn_ime::LoggableVirtualKey(vk), sent);
    if (IsInjectedInputRefused(2, sent)) {
        NoteInjectedInputRefused(L"address bar key replay", error);
    }
    return PairPressReachedHost(sent);
}

bool VietnameseIME::HandleBrowserUrlTestKeyDown(
    ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten || !pic || !IsBrowserProcess() ||
        typing_mode_ != 0 || IsSecureInputContext() ||
        IsCurrentAppBlocked(pic) ||
        IsBuiltInNativeBypassProcess(GetFocusedProcessName()) ||
        HasActiveComposition() || WordInFlightIn(pic)) {
        return false;
    }

    const bool valid_key =
        IsValidCompositionKey(wParam, engine_.GetInputMethod());
    // A Telex bracket finds the address bar the way a letter does, in case the
    // mode was dropped since the last key; the word in the box then decides.
    const bool bracket_key =
        IsTelexBracketKey(wParam, engine_.GetInputMethod());
    std::optional<BrowserTextInputMode> mode;
    if (IsBrowserUrlNativeModeActiveForContext(pic)) {
        mode = BrowserTextInputMode::UrlNativeReconversion;
    } else if (valid_key || bracket_key) {
        mode = DetectBrowserTextInputMode(pic);
        if (!mode) {
            // The question was refused - Chromium answers busy while it
            // refocuses - and says nothing about the field, password least of
            // all: that has its own check. So the key takes the ordinary path
            // and composes. Handed raw to the page, the first key of the word
            // was lost to it: dd stayed dd.
            return false;
        }
    } else {
        return false;
    }

    if (*mode != BrowserTextInputMode::UrlNativeReconversion) {
        return false;
    }

    // Replayed in OnKeyDown; see KeyWouldOvertakeUrlRetype.
    if (KeyWouldOvertakeUrlRetype(wParam)) {
        *pfEaten = TRUE;
        return true;
    }

    ClearBrowserUrlPendingReconversion();
    engine_.SecureClear();
    direct_inline_display_length_ = 0;
    scintilla_direct_inline_byte_length_ = 0;
    scintilla_direct_inline_start_ = 0;

    // A Telex bracket is a candidate here too. IsValidCompositionKey asks the
    // engine whether a bracket can be a letter, and this path keeps nothing in
    // the engine, so it always said no and "t[" stayed t[ in the address bar
    // alone. The word in the box decides instead: t and [ make tơ and are
    // taken; arr and [ make nothing Vietnamese and the bracket is typed.
    const bool url_key = valid_key || bracket_key;
    // Esc hands back the keys as typed where the box holds a word we changed,
    // as it does in every composing host; otherwise it is the browser's.
    const bool restore_key = wParam == VK_ESCAPE;
    wchar_t ch = url_key ? TranslateKey(wParam, lParam)
               : restore_key ? core::kBrowserUrlRestoreKeysKey
                             : 0;
    const bool has_candidate = ch != 0 &&
        TryBrowserUrlTypedReconversion(pic, ch, false);
    const BrowserUrlKeyAction action = DecideBrowserUrlKeyAction(
        *mode, false, url_key || restore_key, has_candidate);
    *pfEaten = action == BrowserUrlKeyAction::ApplyTypedReconversion
        ? TRUE : FALSE;
    return true;
}

bool VietnameseIME::HandleBrowserUrlKeyDown(
    ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) {
    if (!pfEaten || !pic || !IsBrowserProcess() ||
        typing_mode_ != 0 || IsSecureInputContext() ||
        IsCurrentAppBlocked(pic) ||
        IsBuiltInNativeBypassProcess(GetFocusedProcessName()) ||
        HasActiveComposition() || WordInFlightIn(pic)) {
        return false;
    }

    const bool valid_key =
        IsValidCompositionKey(wParam, engine_.GetInputMethod());
    // A Telex bracket finds the address bar the way a letter does, in case the
    // mode was dropped since the last key; the word in the box then decides.
    const bool bracket_key =
        IsTelexBracketKey(wParam, engine_.GetInputMethod());
    std::optional<BrowserTextInputMode> mode;
    if (IsBrowserUrlNativeModeActiveForContext(pic)) {
        mode = BrowserTextInputMode::UrlNativeReconversion;
    } else if (valid_key || bracket_key) {
        mode = DetectBrowserTextInputMode(pic);
        if (!mode) {
            // The question was refused - Chromium answers busy while it
            // refocuses - and says nothing about the field, password least of
            // all: that has its own check. So the key takes the ordinary path
            // and composes. Handed raw to the page, the first key of the word
            // was lost to it: dd stayed dd.
            return false;
        }
    } else {
        return false;
    }

    if (*mode != BrowserTextInputMode::UrlNativeReconversion) {
        return false;
    }

    if (KeyWouldOvertakeUrlRetype(wParam)) {
        // A replay that never went out leaves the key to the box as typed:
        // eaten, it was lost.
        *pfEaten = ReplayKeyBehindUrlRetype(static_cast<WORD>(wParam))
            ? TRUE : FALSE;
        return true;
    }

    engine_.SecureClear();
    direct_inline_display_length_ = 0;
    scintilla_direct_inline_byte_length_ = 0;
    scintilla_direct_inline_start_ = 0;
    // As in HandleBrowserUrlTestKeyDown: a bracket is decided by the word,
    // and Esc hands back the keys when the box holds a word we changed.
    const bool url_key = valid_key || bracket_key;
    const bool restore_key = wParam == VK_ESCAPE;
    if (!url_key && !restore_key) {
        ClearBrowserUrlPendingReconversion();
        *pfEaten = FALSE;
        return true;
    }

    const wchar_t ch = restore_key ? core::kBrowserUrlRestoreKeysKey
                                   : TranslateKey(wParam, lParam);
    if (ch == 0) {
        ClearBrowserUrlPendingReconversion();
        *pfEaten = FALSE;
        return true;
    }

    bool applied = false;
    const bool pending_matches = browser_url_pending_context_ &&
        IsSameComObject(pic, browser_url_pending_context_.Get()) &&
        browser_url_pending_key_ == ch;
    if (pending_matches) {
        applied = TryBrowserUrlTypedReconversion(pic, ch, true);
    } else {
        ClearBrowserUrlPendingReconversion();
        if (TryBrowserUrlTypedReconversion(pic, ch, false)) {
            applied = TryBrowserUrlTypedReconversion(pic, ch, true);
        }
    }

    if (!applied) {
        ClearSensitiveState(false);
    }
    *pfEaten = applied ? TRUE : FALSE;
    return true;
}

bool VietnameseIME::IsConsoleProcess() const {
    HWND hwnd = GetBestFocusWindow();
    if (hwnd) {
        std::wstring class_name = GetClassNameOrEmpty(hwnd);
        if (class_name == L"ConsoleWindowClass" ||
            class_name == L"MinTTY" ||
            class_name == L"CASCADIA_HOSTING_WINDOW_CLASS") {
            return true;
        }
    }
    std::wstring process_name = host_process_name_.empty() ? GetFocusedProcessName() : host_process_name_;
    return (process_name == L"powershell.exe" ||
            process_name == L"pwsh.exe" ||
            process_name == L"cmd.exe" ||
            process_name == L"conhost.exe" ||
            process_name == L"wt.exe" ||
            process_name == L"windowsterminal.exe" ||
            process_name == L"openconsole.exe" ||
            process_name == L"wsl.exe" ||
            process_name == L"wslhost.exe" ||
            process_name == L"bash.exe" ||
            process_name == L"ssh.exe" ||
            process_name == L"mintty.exe");
}

bool VietnameseIME::IsVisualStudioProcess() const {
    return host_process_name_ == L"devenv.exe" || GetFocusedProcessName() == L"devenv.exe";
}

bool VietnameseIME::IsExcelApp() const {
    if (!vn_ime::fake_backspace::IsExcelProcess(host_process_name_) &&
        !vn_ime::fake_backspace::IsExcelProcess(GetFocusedProcessName())) {
        return false;
    }
    // In the process, but not in the spreadsheet: see IsVbaEditorWindow and
    // IsOfficeNetUiWindow. Every caller of this asks it to decide how to type
    // into a cell, so those have to answer no rather than have each caller
    // learn about them.
    const HWND focus = GetBestFocusWindow();
    return !IsVbaEditorWindow(focus) && !IsOfficeNetUiWindow(focus);
}

bool VietnameseIME::IsCompletingTextBox() const {
    return IsOfficeNetUiWindow(GetBestFocusWindow());
}

bool VietnameseIME::SpelledByItsKeys(std::wstring_view keys) {
    // Only asked with no word in flight, so the engine is free to borrow.
    engine_.Clear();
    for (const wchar_t key : keys) {
        engine_.ProcessKey(key);
    }
    std::wstring display = engine_.GetDisplayString();
    engine_.Clear();
    const bool spelled = display == keys;
    SecureEraseString(display);
    return spelled;
}

bool VietnameseIME::IsOutlookApp() const {
    return vn_ime::fake_backspace::IsOutlookProcess(host_process_name_) ||
           vn_ime::fake_backspace::IsOutlookProcess(GetFocusedProcessName());
}

bool VietnameseIME::IsLibreOfficeApp() const {
    return vn_ime::fake_backspace::IsLibreOfficeProcess(host_process_name_) ||
           vn_ime::fake_backspace::IsLibreOfficeProcess(GetFocusedProcessName());
}

bool VietnameseIME::IsVisualStudioShellNativeSurfaceFocused(ITfContext* pic) const {
    if (!IsVisualStudioProcess()) {
        return false;
    }
    HWND focus = GetBestFocusWindow();
    if (IsShellNativeSurfaceWindow(focus)) {
        return true;
    }
    return IsShellNativeSurfaceWindow(GetContextViewWindow(pic));
}

VietnameseIME::VisualStudioFocusKind VietnameseIME::GetVisualStudioFocusKind(ITfContext* pic) {
    if (!IsVisualStudioProcess()) {
        return VisualStudioFocusKind::NotVisualStudio;
    }
    const bool native_surface = IsVisualStudioShellNativeSurfaceFocused(pic);
    const VisualStudioFocusKind kind = native_surface
        ? VisualStudioFocusKind::ShellNativeSurface
        : VisualStudioFocusKind::TsfTextInput;
    HWND focus = GetBestFocusWindow();
    HWND context_hwnd = GetContextViewWindow(pic);
    const std::wstring focus_class = GetClassNameOrEmpty(focus);
    const std::wstring context_class = GetClassNameOrEmpty(context_hwnd);
    logger::LogFormat(logger::Level::Debug,
                      L"VisualStudioFocusKind=%s native_surface=%s focus_class=%s context_class=%s",
                      VisualStudioFocusKindName(static_cast<int>(kind)),
                      native_surface ? L"TRUE" : L"FALSE",
                      focus_class.empty() ? L"<empty>" : focus_class.c_str(),
                      context_class.empty() ? L"<empty>" : context_class.c_str());
    return kind;
}

VietnameseIME::NativeKeyReplayKind VietnameseIME::GetNativeKeyReplayKind(ITfContext* pic, WPARAM wParam) {
    if (wParam != VK_RETURN && wParam != VK_TAB) {
        return NativeKeyReplayKind::CommitOnly;
    }
    HWND focus = GetBestFocusWindow();
    HWND context_hwnd = GetContextViewWindow(pic);
    const bool native_app = (wParam == VK_RETURN) && IsNativeEnterReplayApp();
    const bool focus_single_line_edit = IsSingleLineWin32EditWindow(focus);
    const bool context_single_line_edit = IsSingleLineWin32EditWindow(context_hwnd);
    const bool replay_scope = (!focus_single_line_edit && !context_single_line_edit)
        ? ContextHasNativeKeyReplayInputScope(pic)
        : false;
    // Reported, not used for the decision: a replay under a modifier was tried
    // and made Shift+Enter take two presses.
    const bool modifier_held =
        IsKeyDown(VK_SHIFT) || HasTextShortcutModifier();

    NativeKeyReplayKind kind = NativeKeyReplayKind::CommitOnly;
    if (ShouldReplayNativeKeyAfterCommit(
            wParam == VK_TAB, native_app, focus_single_line_edit,
            context_single_line_edit, replay_scope)) {
        kind = NativeKeyReplayKind::ReplayNativeKey;
    }

    if (!logger::IsEnabled()) {
        return kind;
    }
    std::wstring focus_class = GetClassNameOrEmpty(focus);
    std::wstring context_class = GetClassNameOrEmpty(context_hwnd);
    // The process is on the line because every report of a swallowed key needs
    // it, and without it a log says which window class was in front and leaves
    // the reader guessing which of a hundred programs uses that class.
    const std::wstring focused_process = GetFocusedProcessName();
    logger::LogFormat(logger::Level::Debug,
                      L"NativeKeyReplayKind=%s key=0x%04X process=%s host_process=%s native_app=%s modifier_held=%s focus_single_line_edit=%s context_single_line_edit=%s replay_scope=%s focus_class=%s context_class=%s",
                      NativeKeyReplayKindName(static_cast<int>(kind)),
                      vn_ime::LoggableVirtualKey(static_cast<UINT>(wParam)),
                      focused_process.empty() ? L"<empty>" : focused_process.c_str(),
                      host_process_name_.empty() ? L"<empty>" : host_process_name_.c_str(),
                      native_app ? L"TRUE" : L"FALSE",
                      modifier_held ? L"TRUE" : L"FALSE",
                      focus_single_line_edit ? L"TRUE" : L"FALSE",
                      context_single_line_edit ? L"TRUE" : L"FALSE",
                      replay_scope ? L"TRUE" : L"FALSE",
                      focus_class.empty() ? L"<empty>" : focus_class.c_str(),
                      context_class.empty() ? L"<empty>" : context_class.c_str());
    return kind;
}

bool VietnameseIME::ContextHasNativeKeyReplayInputScope(ITfContext* pic) {
    if (!pic) {
        return false;
    }
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::DetectEnterReplayScope));
    if (!session) {
        return false;
    }
    HRESULT hr = S_OK;
    HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &hr);
    const bool result = SUCCEEDED(hrReq) && SUCCEEDED(hr) && session->is_convertible();
    logger::LogFormat(logger::Level::Debug,
                      L"ContextHasNativeKeyReplayInputScope: hrReq = 0x%08X, hr = 0x%08X, result = %s",
                      hrReq, hr, result ? L"TRUE" : L"FALSE");
    return result;
}

std::optional<core::ExcelFormulaInputKind> VietnameseIME::GetExcelFormulaInputKind(ITfContext* pic) {
    if (!pic || !IsExcelApp()) {
        return std::nullopt;
    }

    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::ReadExcelFormulaPrefix));
    if (!session) {
        return std::nullopt;
    }

    HRESULT hr = S_OK;
    HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &hr);
    if (SUCCEEDED(hrReq) && SUCCEEDED(hr) && session->is_convertible()) {
        const std::wstring& prefix = session->get_result_text();
        return core::ClassifyExcelFormulaPrefix(prefix, false);
    }

    return std::nullopt;
}

core::ExcelFormulaSessionState VietnameseIME::GetExcelFormulaSessionState(ITfContext* pic) const {
    if (!pic || !IsExcelApp()) {
        return core::ExcelFormulaSessionState::Idle;
    }
    return excel_formula_state_;
}

core::ExcelFormulaSessionState VietnameseIME::ComputeExcelFormulaStateFromBuffer() const noexcept {
    return excel_formula_state_;
}

void VietnameseIME::PrepareExcelFormulaSession(
    ITfContext* pic, WPARAM wParam, LPARAM lParam, bool from_test_sink) {
    if (!pic || !IsExcelApp() || HasTextShortcutModifier()) {
        return;
    }
    // Both key sinks call this, and everything below counts characters.
    if (!excel_key_sinks_.ShouldObserve(
            static_cast<unsigned>(wParam), from_test_sink)) {
        return;
    }

    const bool is_finish_key =
        wParam == VK_RETURN || wParam == VK_TAB || wParam == VK_ESCAPE ||
        wParam == VK_UP || wParam == VK_DOWN || wParam == VK_PRIOR ||
        wParam == VK_NEXT;
    if (is_finish_key) {
        ResetExcelFormulaSession(L"finish_key");
        return;
    }

    if (wParam == VK_DELETE) {
        ResetExcelFormulaSession(L"delete_key");
        return;
    }

    const wchar_t ch = TranslateKey(wParam, lParam);
    const bool is_composition_key =
        IsValidCompositionKey(wParam, engine_.GetInputMethod());
    // The word still being composed is not committed to the cell yet, but the
    // user sees it there and Backspace erases it first, so it counts towards
    // the caret no longer being at the start.
    std::wstring composing_display = engine_.GetDisplayString();
    const size_t composing_chars = composing_display.length();
    SecureEraseString(composing_display);

    if (ch == L'=') {
        if (excel_formula_state_ == core::ExcelFormulaSessionState::Idle) {
            const bool local_start_eligible =
                core::IsExcelCaretAtCellStart(
                    excel_cell_chars_, composing_chars);
            if (!core::ShouldStartExcelFormulaAtEntry(
                    local_start_eligible)) {
                // '=' is ordinary cell text here, and still takes up a
                // character the user can Backspace back off.
                excel_cell_chars_ = core::AdvanceExcelCellChars(
                    excel_cell_chars_, composing_chars, false, true, false);
                logger::LogFormat(
                    logger::Level::Info,
                    L"PrepareExcelFormulaSession: kept '=' as cell text (cell_chars=%zu, composing=%zu)",
                    excel_cell_chars_, composing_chars);
                return;
            }
            excel_formula_state_ = core::ExcelFormulaSessionState::FormulaSyntax;
            excel_formula_chars_ = 1;
            excel_quote_chars_ = 0;
            last_quoted_chars_ = 0;
            excel_formula_chars_after_closed_quote_ = 0;
            excel_cell_chars_ = 0;
            excel_has_closed_quote_ = false;
            logger::Log(logger::Level::Info, L"PrepareExcelFormulaSession: started formula (=)");
            return;
        } else if (excel_formula_state_ == core::ExcelFormulaSessionState::FormulaSyntax) {
            ++excel_formula_chars_;
            if (excel_has_closed_quote_) {
                ++excel_formula_chars_after_closed_quote_;
            }
            return;
        }
    }

    if (excel_formula_state_ == core::ExcelFormulaSessionState::Idle) {
        const size_t before = excel_cell_chars_;
        excel_cell_chars_ = core::AdvanceExcelCellChars(
            excel_cell_chars_, composing_chars, wParam == VK_BACK,
            ch != 0, is_composition_key);
        if (excel_cell_chars_ != before) {
            logger::LogFormat(
                logger::Level::Info,
                L"PrepareExcelFormulaSession: cell_chars %zu -> %zu (composing=%zu)",
                before, excel_cell_chars_, composing_chars);
        }
        return;
    }

    if (ch == L'"') {
        if (excel_formula_state_ == core::ExcelFormulaSessionState::FormulaSyntax) {
            ++excel_formula_chars_;
            excel_formula_state_ = core::ExcelFormulaSessionState::QuotedText;
            excel_quote_chars_ = 0;
            logger::LogFormat(
                logger::Level::Info,
                L"PrepareExcelFormulaSession: enter QuotedText (\"), formula_chars=%zu",
                excel_formula_chars_);
        } else if (excel_formula_state_ == core::ExcelFormulaSessionState::QuotedText) {
            ++excel_formula_chars_;
            // The word still being composed is committed by this key, after
            // this has run, and EndComposition adds it to the quoted text only
            // while the state is still QuotedText - which it no longer is. So
            // it is counted here: `="Việt"` saved 0, and two Backspaces then
            // took the opening quote for gone with the caret still inside the
            // string, where every key went in untouched.
            last_quoted_chars_ = excel_quote_chars_ + composing_chars;
            excel_has_closed_quote_ = true;
            excel_formula_chars_after_closed_quote_ = 0;
            excel_formula_state_ = core::ExcelFormulaSessionState::FormulaSyntax;
            excel_quote_chars_ = 0;
            logger::LogFormat(
                logger::Level::Info,
                L"PrepareExcelFormulaSession: exit QuotedText (\"), formula_chars=%zu, saved_quoted_chars=%zu",
                excel_formula_chars_, last_quoted_chars_);
        }
        return;
    }

    if (wParam == VK_BACK) {
        if (!HasActiveComposition()) {
            if (excel_formula_state_ == core::ExcelFormulaSessionState::FormulaSyntax) {
                if (core::ShouldReenterExcelQuotedTextOnBackspace(
                        excel_has_closed_quote_,
                        excel_formula_chars_after_closed_quote_)) {
                    if (excel_formula_chars_ > 0) {
                        --excel_formula_chars_;
                    }
                    excel_formula_state_ = core::ExcelFormulaSessionState::QuotedText;
                    excel_quote_chars_ = last_quoted_chars_;
                    last_quoted_chars_ = 0;
                    excel_has_closed_quote_ = false;
                    excel_formula_chars_after_closed_quote_ = 0;
                    logger::LogFormat(
                        logger::Level::Info,
                        L"PrepareExcelFormulaSession: VK_BACK re-entered QuotedText, quote_chars=%zu, formula_chars=%zu",
                        excel_quote_chars_, excel_formula_chars_);
                } else {
                    if (excel_has_closed_quote_ &&
                        excel_formula_chars_after_closed_quote_ > 0) {
                        --excel_formula_chars_after_closed_quote_;
                    }
                    if (excel_formula_chars_ > 1) {
                        --excel_formula_chars_;
                        logger::LogFormat(
                            logger::Level::Info,
                            L"PrepareExcelFormulaSession: VK_BACK in FormulaSyntax, remaining formula_chars=%zu",
                            excel_formula_chars_);
                    } else {
                        excel_formula_chars_ = 0;
                        excel_formula_state_ = core::ExcelFormulaSessionState::Idle;
                        excel_cell_chars_ = 0;
                        excel_has_closed_quote_ = false;
                        excel_formula_chars_after_closed_quote_ = 0;
                        logger::Log(
                            logger::Level::Info,
                            L"PrepareExcelFormulaSession: VK_BACK deleted '=', reset to Idle (Vietnamese mode)");
                    }
                }
            } else if (excel_formula_state_ == core::ExcelFormulaSessionState::QuotedText) {
                if (excel_quote_chars_ > 0) {
                    --excel_quote_chars_;
                    logger::LogFormat(
                        logger::Level::Info,
                        L"PrepareExcelFormulaSession: VK_BACK in QuotedText, remaining quote_chars=%zu",
                        excel_quote_chars_);
                } else {
                    if (excel_formula_chars_ > 0) {
                        --excel_formula_chars_;
                    }
                    excel_formula_state_ = core::ExcelFormulaSessionState::FormulaSyntax;
                    logger::LogFormat(
                        logger::Level::Info,
                        L"PrepareExcelFormulaSession: VK_BACK deleted opening quote (\") -> FormulaSyntax, formula_chars=%zu",
                        excel_formula_chars_);
                }
            }
        }
        return;
    }

    if (excel_formula_state_ == core::ExcelFormulaSessionState::FormulaSyntax) {
        if (ch != 0) {
            ++excel_formula_chars_;
            if (excel_has_closed_quote_) {
                ++excel_formula_chars_after_closed_quote_;
            }
        }
    } else if (excel_formula_state_ == core::ExcelFormulaSessionState::QuotedText) {
        if (ch != 0 && !is_composition_key) {
            ++excel_quote_chars_;
        }
    }
}

bool VietnameseIME::TryAdoptPendingExcelFormulaContext(ITfContext* pic) {
    return false;
}

void VietnameseIME::ObserveExcelNativeChar(
    ITfContext* pic,
    WPARAM wParam,
    LPARAM lParam,
    const wchar_t* source) {
}

void VietnameseIME::ObserveExcelNativeChar(
    ITfContext* pic,
    wchar_t ch,
    const wchar_t* source) {
}

void VietnameseIME::SetExcelFormulaSessionState(ITfContext* pic, core::ExcelFormulaSessionState state, const wchar_t* source) {
    if (pic && IsExcelApp()) {
        logger::LogFormat(logger::Level::Info, L"SetExcelFormulaSessionState: old_state=%d, new_state=%d, source=%s",
                          static_cast<int>(excel_formula_state_), static_cast<int>(state), source);
    }
    excel_formula_state_ = state;
}

void VietnameseIME::ResetExcelFormulaSession(const wchar_t* reason) noexcept {
    if (excel_formula_state_ != core::ExcelFormulaSessionState::Idle ||
        excel_formula_chars_ > 0) {
        logger::LogFormat(
            logger::Level::Info,
            L"ResetExcelFormulaSession: old_state=%d, formula_chars=%zu -> Idle, reason=%s",
            static_cast<int>(excel_formula_state_), excel_formula_chars_, reason);
    }
    excel_formula_state_ = core::ExcelFormulaSessionState::Idle;
    excel_formula_chars_ = 0;
    excel_quote_chars_ = 0;
    last_quoted_chars_ = 0;
    excel_formula_chars_after_closed_quote_ = 0;
    excel_cell_chars_ = 0;
    excel_has_closed_quote_ = false;
    ClearExcelNativePrefix(reason);
}

bool VietnameseIME::IsWordTsfInlineApp() const {
    return host_process_name_ == L"winword.exe" || GetFocusedProcessName() == L"winword.exe" ||
           host_process_name_ == L"powerpnt.exe" || GetFocusedProcessName() == L"powerpnt.exe";
}

bool VietnameseIME::IsInkscapeApp() const {
    return host_process_name_ == L"inkscape.exe" || GetFocusedProcessName() == L"inkscape.exe";
}

bool VietnameseIME::IsInkscapeKeySuppressed(WPARAM wParam) const {
    if (wParam == last_inkscape_commit_vk_) {
        if (::GetTickCount64() - last_inkscape_commit_time_ < 100) {
            return true;
        }
    }
    return false;
}

bool VietnameseIME::ProcessInkscapeNonCompositionKey(WPARAM wParam, LPARAM lParam) {
    HWND hwnd = GetBestFocusWindow();
    if (!hwnd) {
        return false;
    }

    ResetDirectInlineState();

    wchar_t ch = TranslateKey(wParam, lParam);

    // For printable characters (including Space, letters, digits, punctuation),
    // we only post the WM_CHAR message. This avoids triggering global shortcuts
    // (such as Spacebar switching tools) in Inkscape.
    // For control keys (Enter, Tab, Escape, etc.), we post the full KEYDOWN/KEYUP sequence.
    if (ch >= 32 && ch != 127) {
        ::PostMessageW(hwnd, WM_CHAR, ch, lParam | (1 << 28));
    } else {
        LPARAM customLParam = lParam | (1 << 28);
        ::PostMessageW(hwnd, WM_KEYDOWN, wParam, customLParam);
        if (ch != 0) {
            ::PostMessageW(hwnd, WM_CHAR, ch, customLParam);
        }
        ::PostMessageW(hwnd, WM_KEYUP, wParam, customLParam | 0xC0000000);
    }
    return true;
}

bool VietnameseIME::IsWordTsfInlineActive() const {
    return direct_inline_display_length_ > 0 && IsWordTsfInlineApp();
}

bool VietnameseIME::IsExplorerProcess() const {
    return host_process_name_ == L"explorer.exe" || GetFocusedProcessName() == L"explorer.exe";
}

bool VietnameseIME::IsExplorerWin32EditFocused() const {
    HWND hwnd = GetBestFocusWindow();
    if (!hwnd) {
        return false;
    }

    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    if (_wcsicmp(class_name.c_str(), L"Edit") != 0) {
        return false;
    }

    std::wstring process_name = host_process_name_.empty() ? GetFocusedProcessName() : host_process_name_;
    if (process_name == L"explorer.exe" || process_name == L"filezilla.exe" || process_name == L"antigravity.exe") {
        return true;
    }

    if (WindowOrAncestorHasClass(hwnd, L"#32770")) {
        return true;
    }

    // A file manager that draws its own rename box gets here: a real Edit, but
    // in no dialog and under a process name nobody listed. Naming each such
    // program was how explorer.exe, filezilla.exe and antigravity.exe ended up
    // above, and the list only ever grows. What those hosts have in common is
    // measurable instead - see HostTextStoreContradictsControl.
    return HostTextStoreContradictsControl();
}

void VietnameseIME::NoteHostTextStoreProbe(
    bool host_reported_no_text, bool host_described_text) {
    host_store_probe_hwnd_ = GetBestFocusWindow();
    host_store_probe_saw_no_text_ = host_reported_no_text;
    if (!host_reported_no_text && !host_described_text) {
        return;
    }
    const std::wstring window_class = GetClassNameOrEmpty(host_store_probe_hwnd_);
    const bool known = std::find(
        window_classes_with_text_.begin(), window_classes_with_text_.end(),
        window_class) != window_classes_with_text_.end();
    // A program has a handful of these. A long list is one that makes the
    // names up as it goes, and is started over.
    constexpr size_t kMaxWindowClassesWithText = 32;
    if (host_described_text && !known) {
        if (window_classes_with_text_.size() >= kMaxWindowClassesWithText) {
            window_classes_with_text_.clear();
        }
        window_classes_with_text_.push_back(window_class);
    }
    host_store_has_described_text_ = known || host_described_text;
}

// True when the host's text store disagrees with the control it is supposed to
// describe: the probe found nothing whatsoever around the caret, while the Edit
// itself holds text. A working store never does this - text in the control is
// text in the document - so the disagreement is the signature of a stub store.
// Composing into one of those puts the word beside the existing text instead of
// over it, and the host only reconciles the two when the composition ends.
//
// Both halves are required. Nothing around the caret is ordinary in an empty
// field, and text in the control is ordinary everywhere; only together do they
// mean the store cannot be trusted to place a composition.
bool VietnameseIME::HostTextStoreContradictsControl() const {
    HWND hwnd = GetBestFocusWindow();
    // The probe described a different control, so it says nothing about this
    // one. A password field is excluded by IsSingleLineWin32EditWindow; the
    // length only asks whether there was text for the store to have described.
    const bool same_control = hwnd && hwnd == host_store_probe_hwnd_;
    const bool single_line_edit = same_control && IsSingleLineWin32EditWindow(hwnd);
    const LRESULT text_length = single_line_edit
        ? ::SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0)
        : 0;
    const bool verdict = host_store_probe_saw_no_text_ && single_line_edit &&
                         text_length > 0;

    // One line naming every input, because the cost of getting this wrong is a
    // surface that should stay native being diverted to direct writes, and the
    // class alone is what tells those apart. Its class lookup is the line's
    // own, so only when the log is on.
    if (logger::IsEnabled()) {
        logger::LogFormat(
            logger::Level::Debug,
            L"HostTextStoreContradictsControl=%s probe_saw_no_text=%d same_control=%d "
            L"single_line_edit=%d text_length=%d class=%s",
            verdict ? L"TRUE" : L"FALSE",
            host_store_probe_saw_no_text_ ? 1 : 0,
            same_control ? 1 : 0,
            single_line_edit ? 1 : 0,
            static_cast<int>(text_length),
            GetClassNameOrEmpty(hwnd).c_str());
    }

    return verdict;
}

bool VietnameseIME::IsConfiguredNativeSurfaceWindow(HWND hwnd) const {
    if (!hwnd || native_surface_classes_.empty()) {
        return false;
    }

    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    if (class_name.empty()) {
        return false;
    }
    for (wchar_t& c : class_name) {
        c = core::rules::ToLower(c);
    }

    for (const auto& configured : native_surface_classes_) {
        if (configured == class_name) {
            return true;
        }
    }
    return false;
}

bool VietnameseIME::IsExplorerNativeSurfaceFocused(ITfContext* pic) const {
    HWND focus = GetBestFocusWindow();
    if (IsExplorerNativeSurfaceWindow(focus) ||
        IsConfiguredNativeSurfaceWindow(focus)) {
        return true;
    }

    HWND context_hwnd = GetContextViewWindow(pic);
    return IsExplorerNativeSurfaceWindow(context_hwnd) ||
           IsConfiguredNativeSurfaceWindow(context_hwnd);
}

bool VietnameseIME::ExplorerFocusedThreadHasCaret() const {
    if (!IsExplorerProcess()) {
        return false;
    }

    GUITHREADINFO info{};
    if (!GetForegroundGuiThreadInfo(&info)) {
        return false;
    }

    return info.hwndCaret != nullptr;
}

bool VietnameseIME::ExplorerContextHasTextInputScope(ITfContext* pic) {
    if (!pic || !IsExplorerProcess()) {
        return false;
    }

    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::DetectTextInputScope));
    if (!session) {
        return false;
    }

    HRESULT hr = S_OK;
    HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &hr);
    const bool result = SUCCEEDED(hrReq) && SUCCEEDED(hr) && session->is_convertible();
    logger::LogFormat(logger::Level::Debug,
                      L"ExplorerContextHasTextInputScope: hrReq = 0x%08X, hr = 0x%08X, result = %s",
                      hrReq,
                      hr,
                      result ? L"TRUE" : L"FALSE");
    return result;
}

VietnameseIME::ExplorerFocusKind VietnameseIME::GetExplorerFocusKind(ITfContext* pic) {
    // Check if focusing a native list/tree surface regardless of process (e.g. browser file dialogs)
    const bool focused_win32_edit = ClassNameEquals(GetBestFocusWindow(), L"Edit");
    if (ShouldTreatShellSurfaceAsNative(focused_win32_edit, IsExplorerNativeSurfaceFocused(pic))) {
        return ExplorerFocusKind::NativeSurface;
    }

    if (!IsExplorerProcess()) {
        return ExplorerFocusKind::NotExplorer;
    }
    const bool win32_edit = IsExplorerWin32EditFocused();
    const bool native_surface = false; // Checked above and is false
    ExplorerFocusKind kind = ExplorerFocusKind::NativeSurface;

    if (win32_edit) {
        kind = ExplorerFocusKind::Win32Edit;
    } else if (!native_surface) {
        kind = ExplorerFocusKind::TsfTextInput;
    }

    // Everything from here is gathered for the log line alone, on every key in
    // Explorer.
    // The input scope is an edit session of its own and the caret a thread
    // query, so they wait here too: neither decides the kind.
    if (!logger::IsEnabled()) {
        return kind;
    }
    const bool input_scope = ExplorerContextHasTextInputScope(pic);
    const bool has_caret = ExplorerFocusedThreadHasCaret();
    GUITHREADINFO info{};
    const bool has_gui_info = GetForegroundGuiThreadInfo(&info);
    HWND focus = GetBestFocusWindow();
    HWND context_hwnd = GetContextViewWindow(pic);
    std::wstring focus_class = GetClassNameOrEmpty(focus);
    std::wstring context_class = GetClassNameOrEmpty(context_hwnd);
    std::wstring caret_class = has_gui_info ? GetClassNameOrEmpty(info.hwndCaret) : L"";
    std::wstring active_class = has_gui_info ? GetClassNameOrEmpty(info.hwndActive) : L"";
    logger::LogFormat(logger::Level::Debug,
                      L"ExplorerFocusKind=%s win32_edit=%s native_surface=%s input_scope=%s has_caret=%s focus_class=%s context_class=%s caret_class=%s active_class=%s flags=0x%08X",
                      ExplorerFocusKindName(static_cast<int>(kind)),
                      win32_edit ? L"TRUE" : L"FALSE",
                      native_surface ? L"TRUE" : L"FALSE",
                      input_scope ? L"TRUE" : L"FALSE",
                      has_caret ? L"TRUE" : L"FALSE",
                      focus_class.empty() ? L"<empty>" : focus_class.c_str(),
                      context_class.empty() ? L"<empty>" : context_class.c_str(),
                      caret_class.empty() ? L"<empty>" : caret_class.c_str(),
                      active_class.empty() ? L"<empty>" : active_class.c_str(),
                      has_gui_info ? info.flags : 0);
    return kind;
}

bool VietnameseIME::ProcessExplorerEditChar(wchar_t ch) {
    if (ch == 0 || IsSecureInputContext() || !IsExplorerWin32EditFocused()) {
        return false;
    }

    HWND hwnd = GetBestFocusWindow();
    DWORD sel_start = 0;
    DWORD sel_end = 0;
    ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start), reinterpret_cast<LPARAM>(&sel_end));

    const bool can_replace_previous = CanContinueWin32EditDirectInline(
        direct_inline_display_length_, win32_direct_inline_caret_,
        sel_start, sel_end);

    if (!can_replace_previous) {
        CaptureWin32ShorthandSelection(
            hwnd, static_cast<size_t>(sel_start),
            static_cast<size_t>(sel_end), ch);
        engine_.Clear();
        direct_inline_display_length_ = 0;
    }

    engine_.ProcessKey(ch);
    std::wstring display = engine_.GetDisplayString();
    if (display.empty()) {
        SecureEraseString(display);
        return false;
    }

    DWORD replace_start = sel_start;
    DWORD replace_end = sel_end;
    if (can_replace_previous) {
        replace_start = sel_start - static_cast<DWORD>(direct_inline_display_length_);
    }

    ::SendMessageW(hwnd, EM_SETSEL, replace_start, replace_end);
    ::SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(display.c_str()));
    direct_inline_display_length_ = display.length();
    win32_direct_inline_caret_ = replace_start + display.length();
    SecureEraseString(display);
    return true;
}

bool VietnameseIME::ProcessExplorerEditBackspace() {
    if (IsSecureInputContext() || !IsExplorerWin32EditFocused() || !HasDirectInlineState()) {
        return false;
    }

    HWND hwnd = GetBestFocusWindow();
    DWORD sel_start = 0;
    DWORD sel_end = 0;
    ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start), reinterpret_cast<LPARAM>(&sel_end));
    if (!CanContinueWin32EditDirectInline(
            direct_inline_display_length_, win32_direct_inline_caret_,
            sel_start, sel_end)) {
        ResetDirectInlineState();
        return false;
    }

    engine_.BackspaceDisplayChar();
    std::wstring raw = engine_.GetRawString();
    std::wstring display = engine_.GetDisplayString();

    DWORD replace_start = sel_start - static_cast<DWORD>(direct_inline_display_length_);
    ::SendMessageW(hwnd, EM_SETSEL, replace_start, sel_end);
    ::SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(display.c_str()));

    if (raw.empty() || display.empty()) {
        ResetDirectInlineState();
    } else {
        direct_inline_display_length_ = display.length();
        win32_direct_inline_caret_ = replace_start + display.length();
    }

    SecureEraseString(raw);
    SecureEraseString(display);
    return true;
}

bool VietnameseIME::IsNotepadPlusPlusDirectInlineFocused() const {
    std::wstring process_name = host_process_name_.empty() ? GetFocusedProcessName() : host_process_name_;
    HWND hwnd = GetBestFocusWindow();
    // Every direct path writes into this window, Edit ones included: one in
    // another program is never the word being typed here.
    if (!hwnd || !IsOwnProcessWindow(hwnd)) return false;
    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    
    if (ShouldUseNotepadPlusPlusDirectInline(process_name, class_name)) {
        return true;
    }
    
    DirectAppMode mode = DirectAppMode::Inline;
    if (IsCustomDirectApp(&mode)) {
        if (mode == DirectAppMode::Inline) {
            return class_name == L"Scintilla" || class_name == L"Edit";
        }
        // Listed with another mode - "notepad.exe:composition" among them -
        // the user's word stands over the built-in choice below.
        return false;
    }

    return ShouldUseClassicNotepadDirectInline(process_name, class_name);
}

bool VietnameseIME::IsCustomDirectApp(DirectAppMode* mode) const {
    std::wstring process_name = host_process_name_.empty() ? GetFocusedProcessName() : host_process_name_;
    if (process_name.empty()) {
        return false;
    }
    std::wstring norm_name = NormalizeProcessName(process_name);
    for (const auto& app : direct_apps_) {
        if (app.process_name == norm_name) {
            if (mode) {
                *mode = app.mode;
            }
            return true;
        }
    }
    return false;
}

bool VietnameseIME::HasNotepadPlusPlusNativeSelection() const {
    HWND hwnd = GetBestFocusWindow();
    if (!IsOwnProcessWindow(hwnd)) {
        return false;
    }
    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    if (_wcsicmp(class_name.c_str(), L"Edit") == 0) {
        DWORD sel_start = 0;
        DWORD sel_end = 0;
        ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start), reinterpret_cast<LPARAM>(&sel_end));
        return sel_start != sel_end;
    }
    if (_wcsicmp(class_name.c_str(), L"Scintilla") == 0) {
        constexpr LRESULT SCI_GETSELECTIONSTART = 2143;
        constexpr LRESULT SCI_GETSELECTIONEND = 2145;
        LRESULT sel_start = ::SendMessageW(hwnd, SCI_GETSELECTIONSTART, 0, 0);
        LRESULT sel_end = ::SendMessageW(hwnd, SCI_GETSELECTIONEND, 0, 0);
        return sel_start != sel_end;
    }
    return false;
}

bool VietnameseIME::ProcessNotepadPlusPlusDirectChar(wchar_t ch) {
    if (!IsNotepadPlusPlusDirectInlineFocused()) {
        return false;
    }

    HWND hwnd = GetBestFocusWindow();
    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    if (_wcsicmp(class_name.c_str(), L"Edit") == 0) {
        return ProcessWin32EditDirectChar(hwnd, ch);
    }
    if (_wcsicmp(class_name.c_str(), L"Scintilla") == 0) {
        return ProcessScintillaDirectChar(hwnd, ch);
    }
    return false;
}

bool VietnameseIME::ProcessNotepadPlusPlusDirectBackspace() {
    if (!IsNotepadPlusPlusDirectInlineFocused()) {
        return false;
    }

    HWND hwnd = GetBestFocusWindow();
    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    if (_wcsicmp(class_name.c_str(), L"Edit") == 0) {
        return ProcessWin32EditDirectBackspace(hwnd);
    }
    if (_wcsicmp(class_name.c_str(), L"Scintilla") == 0) {
        return ProcessScintillaDirectBackspace(hwnd);
    }
    return false;
}

bool VietnameseIME::ProcessNotepadPlusPlusDirectCommitChar(wchar_t ch) {
    if (!IsNotepadPlusPlusDirectInlineFocused()) {
        return false;
    }

    HWND hwnd = GetBestFocusWindow();
    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    if (_wcsicmp(class_name.c_str(), L"Edit") == 0) {
        return ProcessWin32EditDirectCommitChar(hwnd, ch);
    }
    if (_wcsicmp(class_name.c_str(), L"Scintilla") == 0) {
        return ProcessScintillaDirectCommitChar(hwnd, ch);
    }
    return false;
}

bool VietnameseIME::ProcessWin32EditDirectChar(HWND hwnd, wchar_t ch) {
    if (!hwnd || ch == 0 || IsSecureInputContext() || !ClassNameEquals(hwnd, L"Edit")) {
        return false;
    }

    DWORD sel_start = 0;
    DWORD sel_end = 0;
    ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start), reinterpret_cast<LPARAM>(&sel_end));

    const bool can_replace_previous = CanContinueWin32EditDirectInline(
        direct_inline_display_length_, win32_direct_inline_caret_,
        sel_start, sel_end);

    if (!can_replace_previous) {
        CaptureWin32ShorthandSelection(
            hwnd, static_cast<size_t>(sel_start),
            static_cast<size_t>(sel_end), ch);
        engine_.Clear();
        direct_inline_display_length_ = 0;
    }

    engine_.ProcessKey(ch);
    std::wstring display = engine_.GetDisplayString();
    if (display.empty()) {
        SecureEraseString(display);
        return false;
    }

    DWORD replace_start = sel_start;
    DWORD replace_end = sel_end;
    if (can_replace_previous) {
        replace_start = sel_start - static_cast<DWORD>(direct_inline_display_length_);
    }

    ::SendMessageW(hwnd, EM_SETSEL, replace_start, replace_end);
    ::SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(display.c_str()));
    direct_inline_display_length_ = display.length();
    win32_direct_inline_caret_ = replace_start + display.length();
    SecureEraseString(display);
    return true;
}

bool VietnameseIME::ProcessWin32EditDirectBackspace(HWND hwnd) {
    if (!hwnd || IsSecureInputContext() || !ClassNameEquals(hwnd, L"Edit") || !HasDirectInlineState()) {
        return false;
    }

    DWORD sel_start = 0;
    DWORD sel_end = 0;
    ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start), reinterpret_cast<LPARAM>(&sel_end));
    if (!CanContinueWin32EditDirectInline(
            direct_inline_display_length_, win32_direct_inline_caret_,
            sel_start, sel_end)) {
        ResetDirectInlineState();
        return false;
    }

    engine_.BackspaceDisplayChar();
    std::wstring raw = engine_.GetRawString();
    std::wstring display = engine_.GetDisplayString();

    DWORD replace_start = sel_start - static_cast<DWORD>(direct_inline_display_length_);
    ::SendMessageW(hwnd, EM_SETSEL, replace_start, sel_end);
    ::SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(display.c_str()));

    if (raw.empty() || display.empty()) {
        ResetDirectInlineState();
    } else {
        direct_inline_display_length_ = display.length();
        win32_direct_inline_caret_ = replace_start + display.length();
    }

    SecureEraseString(raw);
    SecureEraseString(display);
    return true;
}

bool VietnameseIME::ProcessWin32EditDirectCommitChar(HWND hwnd, wchar_t ch) {
    if (!hwnd || ch == 0 || IsSecureInputContext() || !ClassNameEquals(hwnd, L"Edit")) {
        return false;
    }

    std::wstring raw = engine_.GetRawString();
    std::wstring pre_speller =
        engine_.GetPreCorrectionDisplayString();
    core::EngineDisplayResult engine_display = engine_.GetDisplayResult();
    std::wstring committed_display = engine_display.text;
    CommitUndoEntry::TransformKind transform_kind =
        engine_display.HasSpellerCorrection()
            ? CommitUndoEntry::TransformKind::SpellerCorrection
            : CommitUndoEntry::TransformKind::None;
    std::wstring previous_token;
    if (WantsPreviousToken() && ch == L' ' && !IsExcelApp() &&
        direct_inline_display_length_ == committed_display.length()) {
        DWORD context_start = 0;
        DWORD context_end = 0;
        ::SendMessageW(
            hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&context_start),
            reinterpret_cast<LPARAM>(&context_end));
        if (context_start == context_end && context_end > 0 &&
            static_cast<size_t>(context_end) <=
                kMaxCommitUndoDisplayChars) {
            std::vector<wchar_t> prefix(
                static_cast<size_t>(context_end) + 1, L'\0');
            const int copied = ::GetWindowTextW(
                hwnd, prefix.data(), static_cast<int>(prefix.size()));
            if (copied >= 0 &&
                static_cast<size_t>(copied) >=
                    static_cast<size_t>(context_end)) {
                const std::wstring_view prefix_view(
                    prefix.data(), static_cast<size_t>(context_end));
                if (const auto previous =
                        core::ExtractImmediatePreviousToken(
                            prefix_view, committed_display)) {
                    previous_token.assign(*previous);
                }
            }
            SecureEraseVector(prefix);
        }
    }
    DirectCommitTransformDecision transform =
        BuildDirectCommitTransformDecision(
            raw, committed_display, pre_speller, ch, previous_token,
            !previous_token.empty(), true);
    core::CommitTransformDecision& decision = transform.decision;

    const bool rewrite_requested =
        decision.RequiresRewrite() ||
        transform.caret_offset.has_value();
    bool rewrite_succeeded = false;
    std::wstring original_text_for_undo;
    std::optional<core::DirectCommitRewriteSpan> applied_rewrite_span;
    if (rewrite_requested && direct_inline_display_length_ > 0) {
        DWORD sel_start = 0;
        DWORD sel_end = 0;
        ::SendMessageW(
            hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start),
            reinterpret_cast<LPARAM>(&sel_end));
        const auto rewrite_span = core::ComputeDirectCommitRewriteSpan(
            static_cast<size_t>(sel_end), decision.expected_source.length(),
            decision.text.length());
        bool host_text_matches = false;
        if (sel_start == sel_end && rewrite_span &&
            direct_inline_display_length_ == committed_display.length() &&
            static_cast<size_t>(sel_end) <=
                kMaxCommitUndoDisplayChars) {
            std::vector<wchar_t> host_prefix(
                static_cast<size_t>(sel_end) + 1, L'\0');
            const int copied = ::GetWindowTextW(
                hwnd, host_prefix.data(),
                static_cast<int>(host_prefix.size()));
            if (copied >= 0 &&
                static_cast<size_t>(copied) >=
                    static_cast<size_t>(sel_end)) {
                const std::wstring_view prefix_view(
                    host_prefix.data(), static_cast<size_t>(copied));
                const auto verified = FindVerifiedTextBeforeCaret(
                    prefix_view, static_cast<size_t>(sel_end),
                    decision.expected_source);
                host_text_matches = verified &&
                    verified->start == rewrite_span->start &&
                    verified->end == rewrite_span->old_end;
            }
            SecureEraseVector(host_prefix);
        }
        if (host_text_matches) {
            ::SendMessageW(
                hwnd, EM_SETSEL, rewrite_span->start,
                rewrite_span->old_end);
            ::SendMessageW(
                hwnd, EM_REPLACESEL, TRUE,
                reinterpret_cast<LPARAM>(decision.text.c_str()));
            DWORD actual_start = 0;
            DWORD actual_end = 0;
            ::SendMessageW(
                hwnd, EM_GETSEL,
                reinterpret_cast<WPARAM>(&actual_start),
                reinterpret_cast<LPARAM>(&actual_end));
            rewrite_succeeded =
                actual_start == actual_end &&
                static_cast<size_t>(actual_end) ==
                    rewrite_span->new_caret;
            if (rewrite_succeeded) {
                applied_rewrite_span = rewrite_span;
                committed_display = decision.text;
                transform_kind = decision.transform_kind;
                original_text_for_undo = decision.undo_text;
                direct_inline_display_length_ = committed_display.length();
            }
        }
    }

    if ((!rewrite_requested || rewrite_succeeded) &&
        !transform.caret_offset) {
        CaptureCommitUndoDirectInline(
            hwnd, false, committed_display, transform_kind,
            original_text_for_undo);
    } else {
        ClearLastCommitUndo();
    }
    SecureEraseString(previous_token);
    SecureEraseString(pre_speller);
    SecureEraseString(original_text_for_undo);
    ResetDirectInlineState();
    wchar_t text[2] = { ch, L'\0' };
    ::SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text));
    if (rewrite_succeeded && transform.caret_offset &&
        applied_rewrite_span &&
        *transform.caret_offset <= decision.text.length()) {
        const size_t boundary_end =
            applied_rewrite_span->start + decision.text.length() + 1;
        DWORD actual_start = 0;
        DWORD actual_end = 0;
        ::SendMessageW(
            hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&actual_start),
            reinterpret_cast<LPARAM>(&actual_end));
        const size_t caret = applied_rewrite_span->start +
            *transform.caret_offset;
        bool cursor_applied =
            actual_start == actual_end &&
            static_cast<size_t>(actual_end) == boundary_end;
        if (cursor_applied) {
            ::SendMessageW(hwnd, EM_SETSEL, caret, caret);
            ::SendMessageW(
                hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&actual_start),
                reinterpret_cast<LPARAM>(&actual_end));
            cursor_applied = actual_start == actual_end &&
                static_cast<size_t>(actual_end) == caret;
        }
        if (!cursor_applied) {
            const size_t replacement_end = applied_rewrite_span->start +
                decision.text.length();
            ::SendMessageW(
                hwnd, EM_SETSEL, applied_rewrite_span->start,
                replacement_end);
            ::SendMessageW(
                hwnd, EM_REPLACESEL, TRUE,
                reinterpret_cast<LPARAM>(engine_display.text.c_str()));
            const size_t rollback_caret = applied_rewrite_span->start +
                engine_display.text.length() + 1;
            ::SendMessageW(
                hwnd, EM_SETSEL, rollback_caret, rollback_caret);
            ::SendMessageW(
                hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&actual_start),
                reinterpret_cast<LPARAM>(&actual_end));
            const bool rolled_back = actual_start == actual_end &&
                static_cast<size_t>(actual_end) == rollback_caret;
            logger::LogFormat(
                logger::Level::Warning,
                L"Win32 shorthand CURSOR transaction failed: rollback=%d",
                rolled_back ? 1 : 0);
            ClearLastCommitUndo();
        }
    }
    if (last_commit_undo_ && !last_commit_undo_->is_tsf &&
        last_commit_undo_->hwnd == hwnd) {
        last_commit_undo_->committed_with_ascii_space = ch == L' ';
    }
    SecureEraseString(decision.text);
    SecureEraseString(decision.expected_source);
    SecureEraseString(decision.undo_text);
    SecureEraseString(committed_display);
    SecureEraseString(engine_display.text);
    SecureEraseString(raw);
    SecureEraseBuffer(text, std::size(text));
    return true;
}

bool VietnameseIME::ProcessScintillaDirectChar(HWND hwnd, wchar_t ch) {
    if (!hwnd || ch == 0 || IsSecureInputContext() || !IsOwnScintillaWindow(hwnd)) {
        return false;
    }

    constexpr LRESULT SCI_GETSELECTIONSTART = 2143;
    constexpr LRESULT SCI_GETSELECTIONEND = 2145;
    constexpr LRESULT SCI_SETSEL = 2160;
    constexpr LRESULT SCI_REPLACESEL = 2170;

    LRESULT sel_start_lr = ::SendMessageW(hwnd, SCI_GETSELECTIONSTART, 0, 0);
    LRESULT sel_end_lr = ::SendMessageW(hwnd, SCI_GETSELECTIONEND, 0, 0);
    if (sel_start_lr < 0 || sel_end_lr < 0) {
        return false;
    }
    size_t sel_start = static_cast<size_t>((std::min)(sel_start_lr, sel_end_lr));
    size_t sel_end = static_cast<size_t>((std::max)(sel_start_lr, sel_end_lr));

    const bool can_replace_previous = CanContinueScintillaDirectInline(
        scintilla_direct_inline_byte_length_ > 0,
        scintilla_direct_inline_start_,
        scintilla_direct_inline_byte_length_,
        sel_start,
        sel_end);

    if (!can_replace_previous) {
        CaptureScintillaShorthandSelection(
            hwnd, sel_start, sel_end, ch);
        engine_.Clear();
        direct_inline_display_length_ = 0;
        scintilla_direct_inline_byte_length_ = 0;
        scintilla_direct_inline_start_ = 0;
    }

    engine_.ProcessKey(ch);
    std::wstring display = engine_.GetDisplayString();

    std::string display_utf8;
    if (!ConvertWideToUtf8(display, display_utf8)) {
        SecureEraseString(display);
        SecureEraseStringUtf8(display_utf8);
        return false;
    }

    size_t replace_start = sel_start;
    size_t replace_end = sel_end;
    if (can_replace_previous) {
        replace_start = scintilla_direct_inline_start_;
        replace_end = scintilla_direct_inline_start_ + scintilla_direct_inline_byte_length_;
    }

    ::SendMessageW(hwnd, SCI_SETSEL, replace_start, replace_end);
    ::SendMessageW(hwnd, SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(display_utf8.c_str()));

    if (display_utf8.empty()) {
        ResetDirectInlineState();
    } else {
        if (!can_replace_previous) {
            scintilla_direct_inline_start_ = sel_start;
        }
        scintilla_direct_inline_byte_length_ = display_utf8.length();
        direct_inline_display_length_ = display.length();
    }

    SecureEraseString(display);
    SecureEraseStringUtf8(display_utf8);
    return true;
}

bool VietnameseIME::ProcessScintillaDirectBackspace(HWND hwnd) {
    if (!hwnd || IsSecureInputContext() || !IsOwnScintillaWindow(hwnd) || !HasDirectInlineState()) {
        return false;
    }

    constexpr LRESULT SCI_GETSELECTIONSTART = 2143;
    constexpr LRESULT SCI_GETSELECTIONEND = 2145;
    constexpr LRESULT SCI_SETSEL = 2160;
    constexpr LRESULT SCI_REPLACESEL = 2170;

    LRESULT sel_start_lr = ::SendMessageW(hwnd, SCI_GETSELECTIONSTART, 0, 0);
    LRESULT sel_end_lr = ::SendMessageW(hwnd, SCI_GETSELECTIONEND, 0, 0);
    if (sel_start_lr < 0 || sel_end_lr < 0) {
        return false;
    }
    size_t sel_start = static_cast<size_t>((std::min)(sel_start_lr, sel_end_lr));
    size_t sel_end = static_cast<size_t>((std::max)(sel_start_lr, sel_end_lr));

    if (!CanContinueScintillaDirectInline(
            scintilla_direct_inline_byte_length_ > 0,
            scintilla_direct_inline_start_,
            scintilla_direct_inline_byte_length_, sel_start, sel_end)) {
        ResetDirectInlineState();
        return false;
    }

    engine_.BackspaceDisplayChar();
    std::wstring display = engine_.GetDisplayString();
    std::wstring raw = engine_.GetRawString();

    std::string display_utf8;
    if (!ConvertWideToUtf8(display, display_utf8)) {
        SecureEraseString(raw);
        SecureEraseString(display);
        SecureEraseStringUtf8(display_utf8);
        return false;
    }

    size_t replace_start = scintilla_direct_inline_start_;
    size_t replace_end = scintilla_direct_inline_start_ + scintilla_direct_inline_byte_length_;

    ::SendMessageW(hwnd, SCI_SETSEL, replace_start, replace_end);
    ::SendMessageW(hwnd, SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(display_utf8.c_str()));

    if (raw.empty() || display.empty()) {
        ResetDirectInlineState();
    } else {
        scintilla_direct_inline_byte_length_ = display_utf8.length();
        direct_inline_display_length_ = display.length();
    }

    SecureEraseString(raw);
    SecureEraseString(display);
    SecureEraseStringUtf8(display_utf8);
    return true;
}

// The word being written straight into a Scintilla or Edit control replaced by
// the keys that typed it, in one write: Esc and Alt+Backspace in Notepad++,
// classic Notepad and Explorer's rename box. False, with nothing written, when
// the caret has left the end of the word.
//
// It used to clear the engine and then send one direct Backspace per letter
// and one direct key per key. The first Backspace already found an empty word
// and wiped the whole span; the keys then went back through the engine, so
// "bowi" came out "bơi" again and the word was given back as nothing.
bool VietnameseIME::ReplaceDirectInlineWordWithKeys(
    HWND hwnd, const std::wstring& keys) {
    if (!hwnd || keys.empty() || IsSecureInputContext() ||
        !IsOwnProcessWindow(hwnd) || !HasDirectInlineState()) {
        return false;
    }
    if (IsOwnScintillaWindow(hwnd)) {
        constexpr LRESULT SCI_GETSELECTIONSTART = 2143;
        constexpr LRESULT SCI_GETSELECTIONEND = 2145;
        constexpr LRESULT SCI_SETSEL = 2160;
        constexpr LRESULT SCI_REPLACESEL = 2170;
        const LRESULT sel_start_lr = ::SendMessageW(hwnd, SCI_GETSELECTIONSTART, 0, 0);
        const LRESULT sel_end_lr = ::SendMessageW(hwnd, SCI_GETSELECTIONEND, 0, 0);
        if (sel_start_lr < 0 || sel_end_lr < 0) {
            return false;
        }
        const size_t sel_start = static_cast<size_t>((std::min)(sel_start_lr, sel_end_lr));
        const size_t sel_end = static_cast<size_t>((std::max)(sel_start_lr, sel_end_lr));
        if (!CanContinueScintillaDirectInline(
                scintilla_direct_inline_byte_length_ > 0,
                scintilla_direct_inline_start_,
                scintilla_direct_inline_byte_length_, sel_start, sel_end)) {
            return false;
        }
        std::string keys_utf8;
        if (!ConvertWideToUtf8(keys, keys_utf8)) {
            SecureEraseStringUtf8(keys_utf8);
            return false;
        }
        const size_t replace_start = scintilla_direct_inline_start_;
        const size_t replace_end =
            scintilla_direct_inline_start_ + scintilla_direct_inline_byte_length_;
        ::SendMessageW(hwnd, SCI_SETSEL, replace_start, replace_end);
        ::SendMessageW(hwnd, SCI_REPLACESEL, 0,
                       reinterpret_cast<LPARAM>(keys_utf8.c_str()));
        SecureEraseStringUtf8(keys_utf8);
        return true;
    }
    if (ClassNameEquals(hwnd, L"Edit")) {
        DWORD sel_start = 0;
        DWORD sel_end = 0;
        ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start),
                       reinterpret_cast<LPARAM>(&sel_end));
        if (!CanContinueWin32EditDirectInline(
                direct_inline_display_length_, win32_direct_inline_caret_,
                sel_start, sel_end)) {
            return false;
        }
        const DWORD replace_start =
            sel_start - static_cast<DWORD>(direct_inline_display_length_);
        ::SendMessageW(hwnd, EM_SETSEL, replace_start, sel_end);
        ::SendMessageW(hwnd, EM_REPLACESEL, TRUE,
                       reinterpret_cast<LPARAM>(keys.c_str()));
        return true;
    }
    return false;
}

bool VietnameseIME::ProcessScintillaDirectCommitChar(HWND hwnd, wchar_t ch) {
    if (!hwnd || ch == 0 || IsSecureInputContext() || !IsOwnScintillaWindow(hwnd)) {
        return false;
    }

    constexpr LRESULT SCI_GETSELECTIONSTART = 2143;
    constexpr LRESULT SCI_GETSELECTIONEND = 2145;
    constexpr LRESULT SCI_SETSEL = 2160;
    constexpr LRESULT SCI_REPLACESEL = 2170;
    constexpr LRESULT SCI_GETTEXTRANGE = 2162;
    struct SciCharacterRange {
        LONG_PTR cpMin;
        LONG_PTR cpMax;
    };
    struct SciTextRange {
        SciCharacterRange chrg;
        char* lpstrText;
    };

    std::wstring raw = engine_.GetRawString();
    std::wstring pre_speller =
        engine_.GetPreCorrectionDisplayString();
    core::EngineDisplayResult engine_display = engine_.GetDisplayResult();
    std::wstring committed_display = engine_display.text;
    CommitUndoEntry::TransformKind transform_kind =
        engine_display.HasSpellerCorrection()
            ? CommitUndoEntry::TransformKind::SpellerCorrection
            : CommitUndoEntry::TransformKind::None;
    std::wstring previous_token;
    if (WantsPreviousToken() && ch == L' ' && !IsExcelApp()) {
        const LRESULT context_start = ::SendMessageW(
            hwnd, SCI_GETSELECTIONSTART, 0, 0);
        const LRESULT context_end = ::SendMessageW(
            hwnd, SCI_GETSELECTIONEND, 0, 0);
        if (context_start >= 0 && context_start == context_end &&
            static_cast<size_t>(context_end) >=
                scintilla_direct_inline_byte_length_ &&
            static_cast<size_t>(context_end) -
                    scintilla_direct_inline_byte_length_ ==
                scintilla_direct_inline_start_) {
            constexpr size_t kMaxFuzzyPairUtf8Bytes =
                (2 * core::kMaxFuzzyInputTokenLength + 1) * 4;
            const size_t caret = static_cast<size_t>(context_end);
            const size_t read_start = caret > kMaxFuzzyPairUtf8Bytes
                ? caret - kMaxFuzzyPairUtf8Bytes
                : 0;
            const size_t read_length = caret - read_start;
            std::vector<char> context_bytes(read_length + 1, '\0');
            SciTextRange context_range{
                {static_cast<LONG_PTR>(read_start),
                 static_cast<LONG_PTR>(caret)},
                context_bytes.data()};
            const LRESULT copied = ::SendMessageW(
                hwnd, SCI_GETTEXTRANGE, 0,
                reinterpret_cast<LPARAM>(&context_range));
            if (copied >= 0 &&
                static_cast<size_t>(copied) == read_length) {
                size_t utf8_start = 0;
                while (utf8_start < read_length &&
                       (static_cast<unsigned char>(
                            context_bytes[utf8_start]) & 0xC0u) == 0x80u) {
                    ++utf8_start;
                }
                std::wstring context_wide;
                if (utf8_start < read_length &&
                    ConvertUtf8ToWideBounded(
                        std::string_view(
                            context_bytes.data() + utf8_start,
                            read_length - utf8_start),
                        // The byte window can contain many more ASCII code
                        // points than a two-token fuzzy pair. Convert the
                        // whole bounded suffix, then let the token extractor
                        // inspect only the immediate pair at the caret.
                        kMaxFuzzyPairUtf8Bytes,
                        context_wide)) {
                    if (const auto previous =
                            core::ExtractImmediatePreviousToken(
                                context_wide, committed_display,
                                read_start != 0 || utf8_start != 0)) {
                        previous_token.assign(*previous);
                    }
                }
                SecureEraseString(context_wide);
            }
            SecureEraseVector(context_bytes);
        }
    }
    DirectCommitTransformDecision transform =
        BuildDirectCommitTransformDecision(
            raw, committed_display, pre_speller, ch, previous_token,
            !previous_token.empty(), true);
    core::CommitTransformDecision& decision = transform.decision;

    const bool rewrite_requested =
        decision.RequiresRewrite() ||
        transform.caret_offset.has_value();
    bool rewrite_succeeded = false;
    std::wstring original_text_for_undo;
    std::optional<core::DirectCommitRewriteSpan> applied_rewrite_span;
    std::optional<size_t> cursor_byte_offset;
    size_t replacement_byte_length = 0;
    if (rewrite_requested && scintilla_direct_inline_byte_length_ > 0) {
        const LRESULT sel_start_lr = ::SendMessageW(
            hwnd, SCI_GETSELECTIONSTART, 0, 0);
        const LRESULT sel_end_lr = ::SendMessageW(
            hwnd, SCI_GETSELECTIONEND, 0, 0);
        std::string committed_utf8;
        std::string expected_utf8;
        std::string transformed_utf8;
        bool converted =
            ConvertWideToUtf8(committed_display, committed_utf8) &&
            ConvertWideToUtf8(decision.expected_source, expected_utf8) &&
            ConvertWideToUtf8(decision.text, transformed_utf8);
        if (converted && transform.caret_offset) {
            if (*transform.caret_offset > decision.text.length()) {
                converted = false;
            } else {
                std::wstring cursor_prefix = decision.text.substr(
                    0, *transform.caret_offset);
                std::string cursor_prefix_utf8;
                converted = ConvertWideToUtf8(
                    cursor_prefix, cursor_prefix_utf8);
                if (converted) {
                    cursor_byte_offset = cursor_prefix_utf8.length();
                }
                SecureEraseString(cursor_prefix);
                SecureEraseStringUtf8(cursor_prefix_utf8);
            }
        }
        const auto rewrite_span = sel_end_lr >= 0 && converted
            ? core::ComputeDirectCommitRewriteSpan(
                  static_cast<size_t>(sel_end_lr),
                  expected_utf8.length(), transformed_utf8.length())
            : std::nullopt;
        bool host_text_matches = false;
        if (sel_start_lr >= 0 && sel_end_lr >= 0 &&
            sel_start_lr == sel_end_lr && rewrite_span &&
            !committed_utf8.empty() && !expected_utf8.empty() &&
            !transformed_utf8.empty() &&
            expected_utf8.length() <= kMaxCommitUndoDisplayChars &&
            scintilla_direct_inline_byte_length_ ==
                committed_utf8.length() &&
            static_cast<size_t>(sel_end_lr) >= committed_utf8.length() &&
            static_cast<size_t>(sel_end_lr) - committed_utf8.length() ==
                scintilla_direct_inline_start_) {
            std::vector<char> current_bytes(
                expected_utf8.length() + 1, '\0');
            SciTextRange text_range{
                {static_cast<LONG_PTR>(rewrite_span->start),
                 static_cast<LONG_PTR>(rewrite_span->old_end)},
                current_bytes.data()};
            const LRESULT copied = ::SendMessageW(
                hwnd, SCI_GETTEXTRANGE, 0,
                reinterpret_cast<LPARAM>(&text_range));
            if (copied >= 0 &&
                static_cast<size_t>(copied) == expected_utf8.length()) {
                std::string current_text(
                    current_bytes.data(), expected_utf8.length());
                const auto verified = FindVerifiedBytesBeforeCaret(
                    current_text, current_text.length(), expected_utf8);
                host_text_matches = verified && verified->start == 0 &&
                    verified->end == current_text.length();
                SecureEraseStringUtf8(current_text);
            }
            SecureEraseVector(current_bytes);
        }
        if (host_text_matches) {
            ::SendMessageW(
                hwnd, SCI_SETSEL, rewrite_span->start,
                rewrite_span->old_end);
            ::SendMessageW(
                hwnd, SCI_REPLACESEL, 0,
                reinterpret_cast<LPARAM>(transformed_utf8.c_str()));
            const LRESULT actual_start = ::SendMessageW(
                hwnd, SCI_GETSELECTIONSTART, 0, 0);
            const LRESULT actual_end = ::SendMessageW(
                hwnd, SCI_GETSELECTIONEND, 0, 0);
            rewrite_succeeded =
                actual_start >= 0 && actual_start == actual_end &&
                static_cast<size_t>(actual_end) ==
                    rewrite_span->new_caret;
            if (rewrite_succeeded) {
                applied_rewrite_span = rewrite_span;
                replacement_byte_length = transformed_utf8.length();
                committed_display = decision.text;
                transform_kind = decision.transform_kind;
                original_text_for_undo = decision.undo_text;
                scintilla_direct_inline_byte_length_ =
                    transformed_utf8.length();
                direct_inline_display_length_ = committed_display.length();
            }
        }
        SecureEraseStringUtf8(committed_utf8);
        SecureEraseStringUtf8(expected_utf8);
        SecureEraseStringUtf8(transformed_utf8);
    }

    if ((!rewrite_requested || rewrite_succeeded) &&
        !transform.caret_offset) {
        CaptureCommitUndoDirectInline(
            hwnd, true, committed_display, transform_kind,
            original_text_for_undo,
            !original_text_for_undo.empty() && applied_rewrite_span
                ? std::optional<size_t>(applied_rewrite_span->new_caret)
                : std::nullopt);
    } else {
        ClearLastCommitUndo();
    }
    SecureEraseString(previous_token);
    SecureEraseString(pre_speller);
    SecureEraseString(original_text_for_undo);
    ResetDirectInlineState();
    std::wstring text_ws(1, ch);
    std::string text_utf8;
    if (!ConvertWideToUtf8(text_ws, text_utf8)) {
        SecureEraseString(decision.text);
        SecureEraseString(decision.expected_source);
        SecureEraseString(decision.undo_text);
        SecureEraseString(committed_display);
        SecureEraseString(engine_display.text);
        SecureEraseString(raw);
        SecureEraseString(text_ws);
        SecureEraseStringUtf8(text_utf8);
        return false;
    }
    ::SendMessageW(hwnd, SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(text_utf8.c_str()));
    if (rewrite_succeeded && transform.caret_offset &&
        applied_rewrite_span && cursor_byte_offset) {
        const size_t boundary_end = applied_rewrite_span->start +
            replacement_byte_length + text_utf8.length();
        LRESULT actual_start = ::SendMessageW(
            hwnd, SCI_GETSELECTIONSTART, 0, 0);
        LRESULT actual_end = ::SendMessageW(
            hwnd, SCI_GETSELECTIONEND, 0, 0);
        const size_t caret = applied_rewrite_span->start +
            *cursor_byte_offset;
        bool cursor_applied = actual_start >= 0 &&
            actual_start == actual_end &&
            static_cast<size_t>(actual_end) == boundary_end;
        if (cursor_applied) {
            ::SendMessageW(hwnd, SCI_SETSEL, caret, caret);
            actual_start = ::SendMessageW(
                hwnd, SCI_GETSELECTIONSTART, 0, 0);
            actual_end = ::SendMessageW(
                hwnd, SCI_GETSELECTIONEND, 0, 0);
            cursor_applied = actual_start >= 0 &&
                actual_start == actual_end &&
                static_cast<size_t>(actual_end) == caret;
        }
        if (!cursor_applied) {
            std::string original_utf8;
            const bool converted_original = ConvertWideToUtf8(
                engine_display.text, original_utf8);
            if (converted_original) {
                ::SendMessageW(
                    hwnd, SCI_SETSEL, applied_rewrite_span->start,
                    applied_rewrite_span->start + replacement_byte_length);
                ::SendMessageW(
                    hwnd, SCI_REPLACESEL, 0,
                    reinterpret_cast<LPARAM>(original_utf8.c_str()));
                const size_t rollback_caret = applied_rewrite_span->start +
                    original_utf8.length() + text_utf8.length();
                ::SendMessageW(
                    hwnd, SCI_SETSEL, rollback_caret, rollback_caret);
                actual_start = ::SendMessageW(
                    hwnd, SCI_GETSELECTIONSTART, 0, 0);
                actual_end = ::SendMessageW(
                    hwnd, SCI_GETSELECTIONEND, 0, 0);
                cursor_applied = actual_start >= 0 &&
                    actual_start == actual_end &&
                    static_cast<size_t>(actual_end) == rollback_caret;
            }
            logger::LogFormat(
                logger::Level::Warning,
                L"Scintilla shorthand CURSOR transaction failed: rollback=%d",
                cursor_applied ? 1 : 0);
            SecureEraseStringUtf8(original_utf8);
            ClearLastCommitUndo();
        }
    }
    SecureEraseString(decision.text);
    SecureEraseString(decision.expected_source);
    SecureEraseString(decision.undo_text);
    SecureEraseString(committed_display);
    SecureEraseString(engine_display.text);
    SecureEraseString(raw);
    if (last_commit_undo_ && !last_commit_undo_->is_tsf &&
        last_commit_undo_->hwnd == hwnd) {
        last_commit_undo_->committed_with_ascii_space = ch == L' ';
    }
    SecureEraseString(text_ws);
    SecureEraseStringUtf8(text_utf8);
    return true;
}

namespace {

// Arms the echo guard in the instant before the injected keys are handed to the
// host, so a key routed straight back into the key sink is still recognised.
struct SyntheticEditEchoArmer final
    : vn_ime::fake_backspace::EditDispatchObserver {
    // The paced dispatchers are passed in as callbacks so this helper does not
    // need access to VietnameseIME's internals. Each returns true when it took
    // the dispatch over.
    using PacedDispatchFn = std::function<bool(size_t, std::wstring_view)>;
    using PacedNativeKeyFn = std::function<bool(WORD)>;

    SyntheticEditEchoArmer(
        SyntheticEditEchoState& state,
        PacedDispatchFn paced,
        PacedNativeKeyFn paced_key)
        : state_(state),
          paced_(std::move(paced)),
          paced_key_(std::move(paced_key)) {}

    // Ordering is handled by the queue itself: once anything is pacing, every
    // later edit joins the queue behind it. Flushing the queue to make room -
    // which is what this used to do - put the pending Backspaces back on the
    // wire as one burst, which is precisely what pacing exists to prevent, and
    // CorelDRAW then dropped them: "thế" came out "thêế".
    bool OnBeforeSyntheticEdit(
        size_t backspace_count, std::wstring_view chars) override {
        if (paced_ && paced_(backspace_count, chars)) {
            return true;  // the queue arms the guard per emitted key
        }
        state_.Begin(backspace_count, chars.length(), ::GetTickCount64());
        return false;
    }

    bool OnBeforeSyntheticNativeKey(WORD virtual_key) override {
        if (paced_key_ && paced_key_(virtual_key)) {
            return true;
        }
        state_.BeginNativeKey(virtual_key, ::GetTickCount64());
        return false;
    }

    void OnSyntheticEditNotSent(
        size_t backspace_count, std::wstring_view chars) override {
        NoteNothingSent();
        state_.Forget(backspace_count, chars.length());
    }

    void OnSyntheticNativeKeyNotSent(WORD virtual_key) override {
        NoteNothingSent();
        state_.ForgetNativeKey(virtual_key);
    }

    // The host took none of what was sent, and the error SendInput left.
    bool nothing_sent() const noexcept { return nothing_sent_; }
    DWORD error() const noexcept { return error_; }

private:
    void NoteNothingSent() noexcept {
        if (!nothing_sent_) {
            nothing_sent_ = true;
            error_ = ::GetLastError();
        }
    }

    SyntheticEditEchoState& state_;
    PacedDispatchFn paced_;
    PacedNativeKeyFn paced_key_;
    bool nothing_sent_ = false;
    DWORD error_ = ERROR_SUCCESS;
};

} // namespace

// Replaying the original virtual key, rather than a unicode packet, is what
// keeps a host's single-letter accelerators alive: CorelDRAW resolves shortcuts
// from a real WM_KEYDOWN, and a packet leaves it with no key to resolve. It is
// only equivalent to the packet when the host will translate that key the way
// TranslateKey did, so it is skipped whenever the active layout is one that had
// to be substituted away.
WORD VietnameseIME::IdentityReplayVirtualKey(WPARAM wParam) const {
    if (!IsCorelDrawApp()) {
        return 0;
    }
    if (wParam == 0 || wParam > 0xFF) {
        return 0;
    }
    if (vn_ime::IsLegacyVietnameseLayout(::GetKeyboardLayout(0))) {
        return 0;
    }
    return static_cast<WORD>(wParam);
}

bool VietnameseIME::ProcessFakeBackspaceEditChar(
    wchar_t ch, WORD identity_replay_vk) {
    if (ch == 0 || IsSecureInputContext()) {
        return false;
    }
    const bool direct_post = IsInkscapeApp();
    HWND hwnd = direct_post ? GetBestFocusWindow() : nullptr;
    SyntheticEditEchoArmer armer(
        synthetic_edit_echo_,
        [this](size_t backspaces, std::wstring_view chars) {
            return EnqueuePacedSyntheticEdit(backspaces, chars);
        },
        [this](WORD vk) { return EnqueuePacedNativeKey(vk); });
    const bool handled = vn_ime::fake_backspace::ProcessFakeBackspaceChar(
        engine_, ch, direct_inline_display_length_, hwnd, direct_post,
        vn_ime::fake_backspace::HostInputDispatch::SendToHost, &armer,
        identity_replay_vk, ShouldReplaceBySelection());
    if (armer.nothing_sent()) {
        NoteInjectedInputRefused(L"synthetic inline edit", armer.error());
    }
    return handled;
}

// Everything the service types travels through SendInput, which appends to the
// TAIL of the raw input queue. A key the service does NOT eat keeps its own
// place in that queue - and while a keystroke is being handled, the next
// physical key can already be sitting there. Typed fast, the space pressed
// right after "con" was queued before the 'n' the service was about to inject,
// so the document received them in that order: "co n". Same for punctuation.
//
// Eating the word-ending key fixes it even when that key physically overtook:
// eating removes it from the stream, and re-emitting it through SendInput puts
// it back behind the text already queued there. One channel, one order.
//
// Enter, Tab and Escape keep their host meaning and are never eaten here, and
// neither is anything carrying a shortcut modifier.
wchar_t VietnameseIME::FakeBackspaceBoundaryCharFor(
    WPARAM wParam, LPARAM lParam) const {
    if (!ReplaysBoundaryBehindEdits() || HasTextShortcutModifier()) {
        return 0;
    }
    if (wParam == VK_RETURN || wParam == VK_TAB || wParam == VK_ESCAPE) {
        return 0;
    }
    const wchar_t ch = TranslateKey(wParam, lParam);
    if (ch < L' ' || ch == 0x7F) {
        return 0;
    }
    return ch;
}

// Where a word-ending key has to travel the synthetic channel with the word,
// so it cannot overtake the word's own rewrite.
//
// A passive word too: a word reopened in Chromium without a composition is
// rewritten with real Backspaces and characters, and a Space or a full stop
// typed quickly after a tone key could reach the page before that rewrite.
// The page put the space in, the rewrite's Backspaces then took it and the
// last letter off, and "vay", Space, Backspace, "j" and Space came out "vaậy"
// joined to the next word. Only while the word is open: its Space ends it.
bool VietnameseIME::ReplaysBoundaryBehindEdits() const {
    return IsCorelDrawApp() || IsBehindPacedEmulatorEdit() ||
        passive_word_active_;
}

bool VietnameseIME::ProcessFakeBackspaceBoundaryChar(wchar_t ch) {
    if (ch == 0 || IsSecureInputContext()) {
        return false;
    }
    const bool direct_post = IsInkscapeApp();
    HWND hwnd = direct_post ? GetBestFocusWindow() : nullptr;
    SyntheticEditEchoArmer armer(
        synthetic_edit_echo_,
        [this](size_t backspaces, std::wstring_view chars) {
            return EnqueuePacedSyntheticEdit(backspaces, chars);
        },
        [this](WORD vk) { return EnqueuePacedNativeKey(vk); });
    const std::wstring text(1, ch);
    // The observer drains anything still pacing out, so the delimiter lands
    // behind the word rather than in the middle of it.
    if (!armer.OnBeforeSyntheticEdit(0, text) &&
        vn_ime::fake_backspace::DispatchSyntheticEdit(0, text, hwnd, direct_post) ==
            vn_ime::fake_backspace::EditDispatchOutcome::NothingSent) {
        // Never sent, so the key goes to the host as typed instead.
        armer.OnSyntheticEditNotSent(0, text);
        NoteInjectedInputRefused(L"synthetic boundary", armer.error());
        return false;
    }
    return true;
}

// A caret key cannot be re-emitted as text, so it is replayed as itself - after
// the paced queue is drained and the echo guard armed, so it arrives behind the
// characters still in flight rather than moving the caret out from under them.
bool VietnameseIME::ProcessFakeBackspaceBoundaryKey(WORD vk) {
    if (vk == 0 || IsSecureInputContext()) {
        return false;
    }
    SyntheticEditEchoArmer armer(
        synthetic_edit_echo_,
        [this](size_t backspaces, std::wstring_view chars) {
            return EnqueuePacedSyntheticEdit(backspaces, chars);
        },
        [this](WORD vk) { return EnqueuePacedNativeKey(vk); });
    if (!armer.OnBeforeSyntheticNativeKey(vk)) {
        SendSyntheticNativeKey(vk);
    }
    return true;
}

bool VietnameseIME::ProcessFakeBackspaceEditBackspace() {
    if (IsSecureInputContext() || !HasDirectInlineState()) {
        return false;
    }
    const bool direct_post = IsInkscapeApp();
    HWND hwnd = direct_post ? GetBestFocusWindow() : nullptr;
    SyntheticEditEchoArmer armer(
        synthetic_edit_echo_,
        [this](size_t backspaces, std::wstring_view chars) {
            return EnqueuePacedSyntheticEdit(backspaces, chars);
        },
        [this](WORD vk) { return EnqueuePacedNativeKey(vk); });
    const bool handled = vn_ime::fake_backspace::ProcessFakeBackspaceBackspace(
        engine_, direct_inline_display_length_, hwnd, direct_post,
        vn_ime::fake_backspace::HostInputDispatch::SendToHost, &armer,
        ShouldReplaceBySelection());
    if (armer.nothing_sent()) {
        NoteInjectedInputRefused(L"synthetic inline Backspace", armer.error());
    }
    if (handled && direct_inline_display_length_ == 0) {
        ResetDirectInlineState();
    }
    return handled;
}


std::optional<core::ReconversionEdit> VietnameseIME::InPlaceReconversionEdit(
    std::wstring_view text, size_t selection_start, size_t selection_end,
    wchar_t ch, HWND hwnd, std::uint64_t host_caret,
    bool truncated_left, bool truncated_right) const {
    std::optional<core::ReconversionEdit> second = reconversion_repeat_.SecondPress(
        text, selection_start, selection_end, ch, hwnd, host_caret);
    if (second) {
        return second;
    }
    return core::BuildReconversionEdit(
        text, selection_start, selection_end, ch, engine_.GetInputMethod(),
        truncated_left, truncated_right);
}

void VietnameseIME::NoteInPlaceReconversion(
    std::wstring_view text, size_t selection_start, size_t selection_end,
    wchar_t ch, const core::ReconversionEdit& edit, HWND hwnd,
    std::uint64_t host_caret_after) {
    reconversion_repeat_.Remember(
        text, selection_start, selection_end, ch, engine_.GetInputMethod(),
        edit, hwnd, host_caret_after);
    reconversion_repeat_is_this_key_ = true;
}

bool VietnameseIME::TryExplorerEditReconversion(wchar_t ch, bool apply) {
    if (ch == 0 || IsSecureInputContext() || !IsExplorerWin32EditFocused()) {
        return false;
    }

    HWND hwnd = GetBestFocusWindow();
    if (!hwnd) {
        return false;
    }

    DWORD sel_start_dw = 0;
    DWORD sel_end_dw = 0;
    ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start_dw), reinterpret_cast<LPARAM>(&sel_end_dw));

    LRESULT text_length_result = ::SendMessageW(hwnd, WM_GETTEXTLENGTH, 0, 0);
    if (text_length_result <= 0 || text_length_result > 4096) {
        return false;
    }

    const size_t text_length = static_cast<size_t>(text_length_result);
    const size_t selection_start = (std::min)(static_cast<size_t>(sel_start_dw), text_length);
    const size_t selection_end = (std::min)(static_cast<size_t>(sel_end_dw), text_length);
    if (selection_start > selection_end) {
        return false;
    }

    std::wstring text(text_length + 1, L'\0');
    LRESULT copied = ::SendMessageW(hwnd, WM_GETTEXT, static_cast<WPARAM>(text.size()), reinterpret_cast<LPARAM>(text.data()));
    if (copied < 0) {
        SecureEraseString(text);
        return false;
    }
    text.resize(static_cast<size_t>(copied));
    if (selection_end > text.length()) {
        SecureEraseString(text);
        return false;
    }

    constexpr size_t kWin32ReconversionContextChars = 32;
    constexpr size_t kWin32ReconversionMaxSelectionChars = 64;
    if (selection_end - selection_start > kWin32ReconversionMaxSelectionChars) {
        SecureEraseString(text);
        return false;
    }

    const size_t window_start = selection_start > kWin32ReconversionContextChars
        ? selection_start - kWin32ReconversionContextChars
        : 0;
    const size_t window_end = (std::min)(text.length(), selection_end + kWin32ReconversionContextChars);
    std::wstring window = text.substr(window_start, window_end - window_start);
    std::optional<core::ReconversionEdit> edit = InPlaceReconversionEdit(
        window,
        selection_start - window_start,
        selection_end - window_start,
        ch,
        hwnd,
        selection_end,
        window_start > 0,
        window_end < text.length());

    logger::LogFormat(logger::Level::Debug,
                      L"Explorer edit reconversion apply=%s text_length=%zu window_length=%zu valid=%s",
                      apply ? L"TRUE" : L"FALSE",
                      text.length(),
                      window.length(),
                      edit ? L"TRUE" : L"FALSE");

    if (!edit) {
        SecureEraseString(window);
        SecureEraseString(text);
        return false;
    }

    if (apply) {
        const DWORD replace_start = static_cast<DWORD>(window_start + edit->start);
        const DWORD replace_end = static_cast<DWORD>(window_start + edit->end);
        const DWORD restore_start = static_cast<DWORD>(replace_start + edit->selection_start);
        const DWORD restore_end = static_cast<DWORD>(replace_start + edit->selection_end);

        ::SendMessageW(hwnd, EM_SETSEL, replace_start, replace_end);
        ::SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(edit->replacement.c_str()));
        ::SendMessageW(hwnd, EM_SETSEL, restore_start, restore_end);
        ResetDirectInlineState();
        NoteInPlaceReconversion(
            window, selection_start - window_start,
            selection_end - window_start, ch, *edit, hwnd, restore_end);
    }

    SecureEraseString(edit->replacement);
    SecureEraseString(window);
    SecureEraseString(text);
    return true;
}

// Reconversion for Notepad++ and anything else editing through Scintilla.
//
// Until now the Scintilla path could only ever change the word it was in the
// middle of typing: with no composition in flight a tone key went straight in
// as a letter, because the branch had no reconversion case at all. This gives
// it the same one the Explorer path has had - find the word the caret is in,
// work out the edit, put it back - so a mark can be added to a word that was
// finished, or clicked into, rather than only to the one being typed.
//
// Scintilla will not answer through ITfRange reliably, which the auto-capital
// check in this file already works around by asking Scintilla directly. Same
// here, with one difference that matters: everything Scintilla says is counted
// in bytes of UTF-8, and every Vietnamese letter with a mark is two or three of
// them. The window is walked out by whole characters using Scintilla's own
// POSITIONBEFORE/POSITIONAFTER rather than by arithmetic on byte counts, and
// the offsets the rules hand back are translated once, explicitly.
bool VietnameseIME::TryScintillaReconversion(wchar_t ch, bool apply) {
    if (ch == 0 || IsSecureInputContext()) {
        return false;
    }
    HWND hwnd = GetBestFocusWindow();
    if (!hwnd || !IsOwnScintillaWindow(hwnd)) {
        return false;
    }

    constexpr UINT SCI_GETLENGTH = 2006;
    constexpr UINT SCI_GETCHARAT = 2007;
    constexpr UINT SCI_GETCODEPAGE = 2137;
    constexpr UINT SCI_GETSELECTIONSTART = 2143;
    constexpr UINT SCI_GETSELECTIONEND = 2145;
    constexpr UINT SCI_SETSEL = 2160;
    constexpr UINT SCI_REPLACESEL = 2170;
    constexpr UINT SCI_POSITIONBEFORE = 2417;
    constexpr UINT SCI_POSITIONAFTER = 2418;

    // A document in a byte codepage would make every offset below mean
    // something else. Refuse rather than convert wrongly.
    if (::SendMessageW(hwnd, SCI_GETCODEPAGE, 0, 0) != 65001) {
        return false;
    }

    const LRESULT doc_length = ::SendMessageW(hwnd, SCI_GETLENGTH, 0, 0);
    const LRESULT sel_start = ::SendMessageW(hwnd, SCI_GETSELECTIONSTART, 0, 0);
    const LRESULT sel_end = ::SendMessageW(hwnd, SCI_GETSELECTIONEND, 0, 0);
    if (doc_length <= 0 || sel_start < 0 || sel_end < sel_start ||
        sel_end > doc_length) {
        return false;
    }

    constexpr size_t kScintillaReconversionContextChars = 32;
    constexpr size_t kScintillaReconversionMaxSelectionBytes = 256;
    if (static_cast<size_t>(sel_end - sel_start) >
        kScintillaReconversionMaxSelectionBytes) {
        return false;
    }

    // Walked out a character at a time. Stepping back a fixed number of bytes
    // would land inside a letter and make the whole window undecodable.
    LRESULT window_start = sel_start;
    for (size_t i = 0; i < kScintillaReconversionContextChars; ++i) {
        const LRESULT previous = ::SendMessageW(
            hwnd, SCI_POSITIONBEFORE, static_cast<WPARAM>(window_start), 0);
        if (previous < 0 || previous >= window_start) {
            break;
        }
        window_start = previous;
    }
    LRESULT window_end = sel_end;
    for (size_t i = 0; i < kScintillaReconversionContextChars; ++i) {
        const LRESULT next = ::SendMessageW(
            hwnd, SCI_POSITIONAFTER, static_cast<WPARAM>(window_end), 0);
        if (next <= window_end || next > doc_length) {
            break;
        }
        window_end = next;
    }
    if (window_end <= window_start) {
        return false;
    }

    // The window, its decoding, the edit and its encoding are all the user's
    // text; whichever return leaves, none of them is freed with it inside.
    // Each is built where it is declared, so none is a moved-from copy.
    std::string bytes;
    const ErasedOnExit erase_bytes([&] { SecureEraseStringUtf8(bytes); });
    bytes.reserve(static_cast<size_t>(window_end - window_start));
    for (LRESULT at = window_start; at < window_end; ++at) {
        bytes.push_back(static_cast<char>(
            ::SendMessageW(hwnd, SCI_GETCHARAT, static_cast<WPARAM>(at), 0)));
    }

    std::optional<std::wstring> window = scintilla::DecodeUtf8(bytes);
    const ErasedOnExit erase_window([&] {
        if (window) {
            SecureEraseString(*window);
        }
    });
    const auto selection_start_chars = scintilla::Utf16LengthOfPrefix(
        bytes, static_cast<size_t>(sel_start - window_start));
    const auto selection_end_chars = scintilla::Utf16LengthOfPrefix(
        bytes, static_cast<size_t>(sel_end - window_start));
    if (!window.has_value() || !selection_start_chars.has_value() ||
        !selection_end_chars.has_value()) {
        return false;
    }

    std::optional<core::ReconversionEdit> edit = InPlaceReconversionEdit(
        *window, *selection_start_chars, *selection_end_chars, ch, hwnd,
        static_cast<std::uint64_t>(sel_end), window_start > 0,
        window_end < doc_length);
    const ErasedOnExit erase_edit([&] {
        if (edit) {
            SecureEraseString(edit->replacement);
        }
    });

    logger::LogFormat(logger::Level::Debug,
                      L"Scintilla reconversion apply=%s doc_bytes=%lld window_bytes=%zu window_chars=%zu valid=%s",
                      apply ? L"TRUE" : L"FALSE",
                      static_cast<long long>(doc_length), bytes.size(),
                      window->length(), edit ? L"TRUE" : L"FALSE");
    if (!edit) {
        return false;
    }

    if (apply) {
        // Back into bytes, through the same encoder that produced them, so the
        // span replaced is exactly the span the rules chose.
        const auto start_bytes =
            scintilla::Utf8ByteLengthOfPrefix(*window, edit->start);
        const auto end_bytes =
            scintilla::Utf8ByteLengthOfPrefix(*window, edit->end);
        std::optional<std::string> replacement_bytes =
            scintilla::EncodeUtf8(edit->replacement);
        const ErasedOnExit erase_replacement([&] {
            if (replacement_bytes) {
                SecureEraseStringUtf8(*replacement_bytes);
            }
        });
        const auto caret_start_bytes = scintilla::Utf8ByteLengthOfPrefix(
            edit->replacement, edit->selection_start);
        const auto caret_end_bytes = scintilla::Utf8ByteLengthOfPrefix(
            edit->replacement, edit->selection_end);
        if (!start_bytes || !end_bytes || !replacement_bytes ||
            !caret_start_bytes || !caret_end_bytes) {
            return false;
        }

        const LRESULT replace_start = window_start + static_cast<LRESULT>(*start_bytes);
        const LRESULT replace_end = window_start + static_cast<LRESULT>(*end_bytes);
        ::SendMessageW(hwnd, SCI_SETSEL, static_cast<WPARAM>(replace_start),
                       static_cast<LPARAM>(replace_end));
        ::SendMessageW(hwnd, SCI_REPLACESEL, 0,
                       reinterpret_cast<LPARAM>(replacement_bytes->c_str()));
        ::SendMessageW(
            hwnd, SCI_SETSEL,
            static_cast<WPARAM>(replace_start +
                                static_cast<LRESULT>(*caret_start_bytes)),
            static_cast<LPARAM>(replace_start +
                                static_cast<LRESULT>(*caret_end_bytes)));
        ResetDirectInlineState();
        NoteInPlaceReconversion(
            *window, *selection_start_chars, *selection_end_chars, ch, *edit,
            hwnd,
            static_cast<std::uint64_t>(
                replace_start + static_cast<LRESULT>(*caret_end_bytes)));
    }
    return true;
}

// Reconversion for a host whose text store describes nothing - Telegram is the
// one this was built for and measured on.
//
// The read comes from UI Automation; see uia_text.hpp for why that is the only
// channel left there. The write does not: it goes out as backspaces and
// characters, the same way every edit in that application already travels,
// because UI Automation's own way of writing replaces the whole control and
// would take the rest of the line with it.
//
// Only backwards from the caret. Backspace can reach what is behind the caret
// and nothing else, so an edit whose span runs past it is declined rather than
// half-applied - the key then goes in as a letter, which is what happened
// before any of this existed.
bool VietnameseIME::UiaReconversionMayHelp() const noexcept {
    return host_store_probe_saw_no_text_ && !host_store_has_described_text_;
}

bool VietnameseIME::TryUiaReconversion(ITfContext* pic, wchar_t ch, bool apply) {
    if (ch == 0 || IsSecureInputContext()) {
        return false;
    }

    // The test sink asked UI Automation for this very key a moment ago and it
    // had nothing to give - an empty field, most of the time, since that is
    // what a working store's "no text" means too. The act that follows takes
    // that answer instead of making the same dozen COM calls again.
    const ULONGLONG now = ::GetTickCount64();
    if (apply) {
        const std::optional<ReconversionProbeMemo> memo =
            std::exchange(uia_probe_found_nothing_, std::nullopt);
        if (memo && memo->context == pic && memo->ch == ch &&
            now - memo->tick <= kReconversionProbeMemoMs) {
            return false;
        }
    } else {
        uia_probe_found_nothing_.reset();
    }
    const auto found_nothing = [&] {
        if (!apply) {
            uia_probe_found_nothing_ = ReconversionProbeMemo{pic, ch, now};
        }
        return false;
    };

    constexpr size_t kUiaReconversionMaxChars = 2048;
    uia::FocusedText focused;
    const bool answered =
        uia::ReadFocusedText(kUiaReconversionMaxChars, &focused);
    if (!answered || focused.text.empty()) {
        // Reported rather than passed over in silence: "the channel answered
        // nothing" and "the channel was never asked" look identical in a log
        // otherwise, and they call for opposite investigations.
        logger::LogFormat(
            logger::Level::Debug,
            L"UIA reconversion read failed: answered=%s chars=%zu",
            answered ? L"TRUE" : L"FALSE", focused.text.length());
        return found_nothing();
    }

    HWND hwnd = GetBestFocusWindow();
    std::optional<core::ReconversionEdit> edit = InPlaceReconversionEdit(
        focused.text, focused.selection_start, focused.selection_end, ch, hwnd,
        focused.selection_end);
    std::wstring rewritten;
    const ErasedOnExit erase_copies([&] {
        if (edit) {
            SecureEraseString(edit->replacement);
        }
        SecureEraseString(rewritten);
    });

    const bool reaches_backwards_only =
        edit.has_value() && edit->end <= focused.selection_end &&
        edit->start <= edit->end;
    logger::LogFormat(
        logger::Level::Debug,
        L"UIA reconversion apply=%s chars=%zu caret=%zu..%zu valid=%s backwards=%s",
        apply ? L"TRUE" : L"FALSE", focused.text.length(),
        focused.selection_start, focused.selection_end,
        edit ? L"TRUE" : L"FALSE", reaches_backwards_only ? L"TRUE" : L"FALSE");
    if (!edit || !reaches_backwards_only) {
        return found_nothing();
    }

    if (apply) {
        // Everything from the start of the edit up to the caret comes out, and
        // the replacement goes back with whatever sat between the edit and the
        // caret restored after it. Sized once, so no growth leaves a freed
        // copy of the word behind.
        const size_t erase_count = focused.selection_end - edit->start;
        const size_t kept_count = focused.selection_end - edit->end;
        rewritten.reserve(edit->replacement.length() + kept_count);
        rewritten.assign(edit->replacement);
        rewritten.append(focused.text, edit->end, kept_count);
        // Refused, the text is as it was and the key goes to it as typed.
        if (!SendSyntheticEditBatch(erase_count, rewritten)) {
            return false;
        }
        ResetDirectInlineState();
        // The caret ends up after everything typed, wherever the edit would
        // have left it.
        core::ReconversionEdit written;
        written.start = edit->start;
        written.end = focused.selection_end;
        written.selection_start = rewritten.length();
        written.selection_end = rewritten.length();
        written.replacement = rewritten;
        written.key_typed_as_itself = edit->key_typed_as_itself;
        NoteInPlaceReconversion(
            focused.text, focused.selection_start, focused.selection_end, ch,
            written, hwnd, edit->start + rewritten.length());
        SecureEraseString(written.replacement);
    }
    return true;
}

void VietnameseIME::ClearSensitiveState(bool reset_composition) noexcept {
    telegram_synthetic_selection_suppression_.Clear();
    if (telegram_boundary_resume_state_.IsPending()) {
        ClearLastCommitUndo();
    }
    if (telegram_raw_replay_state_.IsPending()) {
        ClearTelegramRawReplay();
    }
    ResetDirectInlineState();
    reconversion_repeat_.Clear();
    pending_commit_caret_policy_ = CommitCaretPolicy::MoveToCompositionEnd;
    mouse_commit_pending_ = false;
    composition_commit_pending_ = false;
    telegram_swallow_real_keydown_ = false;
    if (reset_composition) {
        ClearFakeBackspaceResume();
        active_composition_.Reset();
        mouse_cookie_ = 0;
    }
}

void VietnameseIME::UnadviseSelectionSink() {
    if (text_edit_cookie_ != 0 && selection_context_) {
        ComPtr<ITfSource> source;
        if (SUCCEEDED(selection_context_->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(source.GetAddressOf())))) {
            HRESULT hrSink = source->UnadviseSink(text_edit_cookie_);
            logger::LogFormat(logger::Level::Info, L"UnadviseSelectionSink: UnadviseSink(ITfTextEditSink) returned hr = 0x%08X", hrSink);
        }
        text_edit_cookie_ = 0;
        selection_context_.Reset();
    }
}

STDMETHODIMP VietnameseIME::OnEndEdit(ITfContext* pic, TfEditCookie ecReadOnly, ITfEditRecord* pEditRecord) {
    logger::Log(logger::Level::Info, L"OnEndEdit called");
    if (is_updating_selection_) {
        logger::Log(logger::Level::Info, L"OnEndEdit: Ignored (internal update)");
        return S_OK;
    }

    if (HasActiveComposition()) {
        ComPtr<ITfRange> comp_range;
        if (SUCCEEDED(active_composition_->GetRange(comp_range.GetAddressOf())) && comp_range) {
            wchar_t text_buf[256] = {0};
            ULONG fetched_chars = 0;
            if (SUCCEEDED(comp_range->GetText(ecReadOnly, 0, text_buf, 255, &fetched_chars))) {
                text_buf[fetched_chars] = L'\0';
                std::wstring comp_text(text_buf);
                std::wstring current_display = engine_.GetDisplayString();
                if (!comp_text.empty() && comp_text != current_display &&
                    engine_.UpdateCasingFromHost(comp_text)) {
                    logger::LogFormat(logger::Level::Info,
                                      L"OnEndEdit: Casing change detected. host_len=%zu, current_len=%zu",
                                      comp_text.length(), current_display.length());
                }
                SecureEraseString(comp_text);
                SecureEraseString(current_display);
            }
            SecureEraseBuffer(text_buf, std::size(text_buf));
        }

        BOOL fSelectionChanged = FALSE;
        if (SUCCEEDED(pEditRecord->GetSelectionStatus(&fSelectionChanged)) && fSelectionChanged) {
            // Check if the selection is exactly at the end of the composition.
            // If so, it is our internal update and we should ignore it.
            bool is_at_end = false;
            TF_SELECTION sel;
            ULONG fetched = 0;
            if (SUCCEEDED(pic->GetSelection(ecReadOnly, TF_DEFAULT_SELECTION, 1, &sel, &fetched)) && fetched == 1) {
                if (comp_range) {
                    ComPtr<ITfRange> comp_end;
                    if (SUCCEEDED(comp_range->Clone(comp_end.GetAddressOf())) && comp_end) {
                        comp_end->Collapse(ecReadOnly, TF_ANCHOR_END);
                        BOOL startEqual = FALSE;
                        BOOL endEqual = FALSE;
                        if (SUCCEEDED(sel.range->IsEqualStart(ecReadOnly, comp_end.Get(), TF_ANCHOR_START, &startEqual)) && startEqual &&
                            SUCCEEDED(sel.range->IsEqualEnd(ecReadOnly, comp_end.Get(), TF_ANCHOR_END, &endEqual)) && endEqual) {
                            is_at_end = true;
                        }
                    }
                }
                if (sel.range) sel.range->Release();
            }

            if (is_at_end) {
                logger::Log(logger::Level::Info, L"OnEndEdit: Selection is at composition end (internal), skipping commit");
            } else if (IsTelegramProcess()) {
                logger::Log(logger::Level::Info, L"OnEndEdit: Selection change ignored for Telegram to prevent premature composition commit");
            } else if (IsWebRichTextHostProcess()) {
                logger::Log(logger::Level::Info, L"OnEndEdit: Selection change ignored for web rich-text host to prevent host-selection races");
            } else {
                logger::Log(logger::Level::Info, L"OnEndEdit: Selection moved away from composition end, committing active composition");
                pending_commit_caret_policy_ = CommitCaretPolicy::PreserveHostSelection;
                composition_commit_pending_ = true;
                CommitCompositionSync(pic);
            }
        }
    }
    return S_OK;
}

void VietnameseIME::CaptureFakeBackspaceResume(bool has_trailing_space) {
    if (!engine_.HasPendingRaw() || direct_inline_display_length_ == 0) {
        return;
    }
    FakeBackspaceResumeEntry entry;
    entry.raw_keys = engine_.GetRawString();
    entry.display_text = engine_.GetDisplayString();
    entry.method = engine_.GetInputMethod();
    entry.keeps_typed_spelling = engine_.KeepsTypedSpelling();
    entry.committed_tick = ::GetTickCount64();
    entry.hwnd = GetBestFocusWindow();
    entry.has_trailing_space = has_trailing_space;
    // The word it replaces goes first, zeroed: assigned over, its buffers
    // would be freed with the text still in them.
    ClearFakeBackspaceResume();
    fake_backspace_resume_entry_ = std::move(entry);
}

// The entry holds the last word typed, raw and as shown, so it is zeroed
// before it is let go of, like every other copy of typed text (secure_text.hpp).
void VietnameseIME::ClearFakeBackspaceResume() noexcept {
    if (fake_backspace_resume_entry_) {
        SecureEraseString(fake_backspace_resume_entry_->raw_keys);
        SecureEraseString(fake_backspace_resume_entry_->display_text);
    }
    fake_backspace_resume_entry_.reset();
}

bool VietnameseIME::TryResumeFakeBackspaceOnBackspace() {
    if (!fake_backspace_resume_entry_.has_value()) {
        return false;
    }
    const ULONGLONG now = ::GetTickCount64();
    if (now - fake_backspace_resume_entry_->committed_tick > 10000) {
        ClearFakeBackspaceResume();
        return false;
    }
    const HWND cur_hwnd = GetBestFocusWindow();
    if (fake_backspace_resume_entry_->hwnd && cur_hwnd &&
        fake_backspace_resume_entry_->hwnd != cur_hwnd) {
        ClearFakeBackspaceResume();
        return false;
    }
    if (fake_backspace_resume_entry_->has_trailing_space) {
        engine_.Clear();
        engine_.SetInputMethod(fake_backspace_resume_entry_->method);
        // The length below is the word's on screen, so the engine has to show
        // that word, not whatever its keys type on their own.
        engine_.RestoreWord(fake_backspace_resume_entry_->raw_keys,
                            fake_backspace_resume_entry_->display_text,
                            fake_backspace_resume_entry_->keeps_typed_spelling);
        direct_inline_display_length_ = fake_backspace_resume_entry_->display_text.length();
        fake_backspace_resume_entry_->has_trailing_space = false;
        // The length only: the word is what the user typed, and a log line
        // is a plain-text file in %TEMP% and a debugger's output.
        logger::LogFormat(
            logger::Level::Info,
            L"TryResumeFakeBackspaceOnBackspace: resumed a word (inline_len: %zu)",
            direct_inline_display_length_);
        return true;
    }
    return false;
}

// A key pressed with Ctrl, Alt or Win held, while a word is being written
// straight into the field (Notepad++, Notepad, Win32 Edits, Explorer, the
// apps typed with injected keys). Whatever the shortcut does - moves the
// caret, deletes a word, undoes, pastes - the word on screen is no longer the
// one being written, and the next letter rewriting it overwrote other text:
// Ctrl+Z or Ctrl+Backspace then a letter replaced what now stood where the
// word had been. So the word ends here. The modifier keys themselves are
// passed over: Ctrl pressed and let go, or the Ctrl+Shift toggle, are not a
// shortcut on the word.
void VietnameseIME::EndDirectInlineWordForShortcut(
    WPARAM wParam, const wchar_t* sink) {
    if (IsModifierKey(wParam) || !HasDirectInlineState()) {
        return;
    }
    logger::LogFormat(logger::Level::Info,
                      L"%ls: shortcut key 0x%02X ends the direct inline word",
                      sink, static_cast<unsigned>(wParam));
    ResetDirectInlineState();
}

void VietnameseIME::ResetDirectInlineState(
    bool preserve_pending_shorthand_selection) noexcept {
    engine_.SecureClear();
    if (!preserve_pending_shorthand_selection) {
        ClearPendingShorthandSelection();
    }
    direct_inline_display_length_ = 0;
    scintilla_direct_inline_byte_length_ = 0;
    scintilla_direct_inline_start_ = 0;
    win32_direct_inline_caret_ = kNoDirectInlineCaret;
    word_reconversion_composition_active_ = false;
    ResetBrowserUrlNativeMode();
}

UINT VietnameseIME::SendTelegramBoundarySelectionSequence() noexcept {
    const auto set_key = [](INPUT& input, WORD vk, DWORD flags = 0) {
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = vk;
        input.ki.dwFlags = flags;
        input.ki.dwExtraInfo = kTelegramNativeTransactionMarker;
    };

    INPUT boundary_inputs[2]{};
    set_key(boundary_inputs[0], VK_BACK);
    set_key(boundary_inputs[1], VK_BACK, KEYEVENTF_KEYUP);
    const UINT boundary_sent = ::SendInput(
        static_cast<UINT>(std::size(boundary_inputs)), boundary_inputs,
        sizeof(INPUT));
    if (boundary_sent < std::size(boundary_inputs)) {
        UINT cleanup_sent = 0;
        if (boundary_sent > 0) {
            INPUT backspace_up{};
            set_key(backspace_up, VK_BACK, KEYEVENTF_KEYUP);
            cleanup_sent = ::SendInput(1, &backspace_up, sizeof(INPUT));
        }
        logger::LogFormat(
            logger::Level::Warning,
            L"Telegram boundary injection partial: boundary_sent=%u, cleanup_sent=%u",
            boundary_sent, cleanup_sent);
        return boundary_sent;
    }

    INPUT selection_inputs[6]{};
    set_key(selection_inputs[0], VK_CONTROL);
    set_key(selection_inputs[1], VK_SHIFT);
    set_key(selection_inputs[2], VK_LEFT, KEYEVENTF_EXTENDEDKEY);
    set_key(selection_inputs[3], VK_LEFT,
            KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP);
    set_key(selection_inputs[4], VK_SHIFT, KEYEVENTF_KEYUP);
    set_key(selection_inputs[5], VK_CONTROL, KEYEVENTF_KEYUP);
    const UINT selection_sent = ::SendInput(
        static_cast<UINT>(std::size(selection_inputs)), selection_inputs,
        sizeof(INPUT));

    if (selection_sent < std::size(selection_inputs)) {
        INPUT cleanup_inputs[3]{};
        set_key(cleanup_inputs[0], VK_LEFT,
                KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP);
        set_key(cleanup_inputs[1], VK_SHIFT, KEYEVENTF_KEYUP);
        set_key(cleanup_inputs[2], VK_CONTROL, KEYEVENTF_KEYUP);
        const UINT cleanup_sent = ::SendInput(
            static_cast<UINT>(std::size(cleanup_inputs)), cleanup_inputs,
            sizeof(INPUT));
        const bool collapse_sent = selection_sent >= 3 &&
            SendTelegramSelectionCollapseRight();
        logger::LogFormat(
            logger::Level::Warning,
            L"Telegram selection injection partial: selection_sent=%u, cleanup_sent=%u, collapse_sent=%d",
            selection_sent, cleanup_sent, collapse_sent ? 1 : 0);
    }

    return boundary_sent + selection_sent;
}

// Sends what TryRestoreLastCommittedRaw left for a transitory store: one real
// Backspace per character it matched before the caret - the host deletes
// them as it deletes any - and then the word's keys, which come back through
// this service and open a composition at the caret like any word being
// typed. The Backspaces carry the native-transaction marker, so the key sinks
// pass them straight to the host; the keys carry the raw-replay marker, which
// the sinks treat as typing. All of it is queued behind the key being handled
// now and ahead of anything the user types next.
//
// Chromium hands the odd one back without its marker. In a WebView2 window 6
// of 19 rewrites of "minh" lost it on the first of the four Backspaces: that
// one was taken for the user's, took the h off the word being kept here, and
// was answered with a Backspace of this service's own - behind the new word,
// so "mình" came out mmìn. There every key sent is also counted off as it
// returns, the ones that go out with the passive word's next edits included
// (SyntheticEditEchoState).
NativeResumeOutcome VietnameseIME::DispatchNativeResume() noexcept {
    if (!pending_native_resume_) {
        return NativeResumeOutcome::NoPlan;
    }
    NativeResumePlan plan = std::move(*pending_native_resume_);
    pending_native_resume_.reset();

    // Whether a SendInput call came back having sent nothing at all, and the
    // error it left: the host refusing injected input, rather than a key lost.
    bool refused = false;
    DWORD refusal_error = ERROR_SUCCESS;
    const auto note_sent = [&refused, &refusal_error](UINT requested, UINT sent) {
        if (!refused && IsInjectedInputRefused(requested, sent)) {
            refused = true;
            refusal_error = ::GetLastError();
        }
    };
    // A press that went out without its release leaves the key held down for
    // the host, and every key after it is read with it. Whatever part of a
    // pair did not go, its release follows on its own.
    const auto release_if_half_sent = [](UINT sent, INPUT (&inputs)[2]) {
        if (sent == 1) {
            ::SendInput(1, &inputs[1], sizeof(INPUT));
        }
    };
    // Every keystroke whose press went counts, so a Backspace sent as one
    // event of two is known to have deleted.
    NativeResumeTally tally;
    const bool counted = FocusIsChromium();
    if (counted) {
        synthetic_edit_echo_.CountEveryKey();
    }
    // Counted before it goes, and not after all if it never went. 0 stands for
    // a character.
    const auto expect_echo = [this, counted](WORD vk) {
        if (!counted) {
            return;
        }
        if (vk == 0 || vk == VK_BACK) {
            synthetic_edit_echo_.Begin(
                vk == 0 ? 0 : 1, vk == 0 ? 1 : 0, ::GetTickCount64());
        } else {
            synthetic_edit_echo_.BeginNativeKey(vk, ::GetTickCount64());
        }
    };
    const auto forget_echo = [this, counted](WORD vk) {
        if (!counted) {
            return;
        }
        if (vk == 0 || vk == VK_BACK) {
            synthetic_edit_echo_.Forget(vk == 0 ? 0 : 1, vk == 0 ? 1 : 0);
        } else {
            synthetic_edit_echo_.ForgetNativeKey(vk);
        }
    };
    // One marked press-and-release of a navigation or editing key.
    const auto send_native = [&](WORD vk, DWORD extended) {
        INPUT inputs[2]{};
        for (INPUT& input : inputs) {
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = vk;
            input.ki.dwFlags = extended;
            input.ki.dwExtraInfo = kTelegramNativeTransactionMarker;
        }
        inputs[1].ki.dwFlags |= KEYEVENTF_KEYUP;
        expect_echo(vk);
        const UINT sent = ::SendInput(2, inputs, sizeof(INPUT));
        note_sent(2, sent);
        release_if_half_sent(sent, inputs);
        if (!PairPressReachedHost(sent)) {
            forget_echo(vk);
        }
        return tally.Note(PairPressReachedHost(sent), sent == 2);
    };

    const size_t planned = plan.deletes + plan.backspaces + plan.keys.size() +
        plan.literal.length() + plan.lefts;
    bool sent_all = true;
    for (size_t i = 0; i < plan.deletes && sent_all; ++i) {
        sent_all = send_native(VK_DELETE, KEYEVENTF_EXTENDEDKEY);
    }
    for (size_t i = 0; i < plan.backspaces && sent_all; ++i) {
        sent_all = send_native(VK_BACK, 0);
    }
    size_t sent_keys = 0;
    if (sent_all) {
        for (const TelegramRawReplayKey& key : plan.keys) {
            bool pressed = false;
            const bool whole = SendTelegramRawReplayKey(key, &pressed);
            if (!whole && !pressed && !refused && tally.reached == 0) {
                refused = true;
                refusal_error = ::GetLastError();
            }
            sent_keys += pressed ? 1 : 0;
            if (!tally.Note(pressed, whole)) {
                sent_all = false;
                break;
            }
        }
    }
    // Literal text goes in as Unicode characters with the native-transaction
    // marker, so this service lets them through untouched: Smart Undo puts
    // back "ko" as typed, and running it through the engine would make it a
    // word the next Space expands again.
    size_t sent_chars = 0;
    if (sent_all) {
        for (const wchar_t ch : plan.literal) {
            INPUT inputs[2]{};
            for (INPUT& input : inputs) {
                input.type = INPUT_KEYBOARD;
                input.ki.wScan = ch;
                input.ki.dwFlags = KEYEVENTF_UNICODE;
                input.ki.dwExtraInfo = kTelegramNativeTransactionMarker;
            }
            inputs[1].ki.dwFlags |= KEYEVENTF_KEYUP;
            expect_echo(0);
            const UINT sent_records = ::SendInput(2, inputs, sizeof(INPUT));
            note_sent(2, sent_records);
            release_if_half_sent(sent_records, inputs);
            if (!PairPressReachedHost(sent_records)) {
                forget_echo(0);
            }
            // The character stays in these until the next one, or after the
            // last one for good, as SendTelegramRawReplayKey also clears its.
            SecureZeroMemory(inputs, sizeof(inputs));
            const bool pressed = PairPressReachedHost(sent_records);
            sent_chars += pressed ? 1 : 0;
            if (!tally.Note(pressed, sent_records == 2)) {
                sent_all = false;
                break;
            }
        }
    }
    for (size_t i = 0; i < plan.lefts && sent_all; ++i) {
        sent_all = send_native(VK_LEFT, KEYEVENTF_EXTENDEDKEY);
    }
    if (sent_keys != 0) {
        native_replay_skip_reconversion_ = true;
        native_replay_dispatched_tick_ = ::GetTickCount64();
    }
    const size_t sent_steps = tally.reached;
    const NativeResumeOutcome outcome = ClassifyNativeResume(planned, sent_steps);
    logger::LogFormat(
        outcome == NativeResumeOutcome::Complete ? logger::Level::Info
                                                 : logger::Level::Warning,
        L"Native resume dispatched: complete=%d, sent=%zu/%zu, deletes=%zu, backspaces=%zu, "
        L"keys=%zu/%zu, literal=%zu/%zu, lefts=%zu",
        outcome == NativeResumeOutcome::Complete ? 1 : 0, sent_steps, planned,
        plan.deletes, plan.backspaces, sent_keys,
        plan.keys.size(), sent_chars, plan.literal.length(), plan.lefts);
    SecureEraseTelegramRawReplayPlan(plan.keys);
    SecureEraseString(plan.literal);
    if (refused) {
        NoteInjectedInputRefused(L"native resume", refusal_error);
    }
    // A passive word counts its characters from what this plan was to leave
    // on screen; a plan that did not all go out left something else.
    if (outcome != NativeResumeOutcome::Complete) {
        EndPassiveWord();
    }
    return outcome;
}

// The host gave SendInput nothing to deliver. Said once, with the error, so a
// report shows what refused it; from here this service no longer rewrites a
// word with real keys in this thread (SkipsRealKeyRewrite), and each key
// composes as in any other host.
void VietnameseIME::NoteInjectedInputRefused(
    const wchar_t* where, DWORD error) noexcept {
    if (injected_input_refused_) {
        return;
    }
    injected_input_refused_ = true;
    logger::LogFormat(
        logger::Level::Warning,
        L"Injected input refused by this host (%ls, SendInput sent nothing, error %lu): "
        L"words are no longer rewritten with real keys here; keys compose instead",
        where, error);
}

// Space then Backspace in a transitory store (Chromium) reopens the word
// without a composition. The plan removes the space, the word stays on screen,
// and from here the word is typed into the way a host without a composition
// is (IsFakeBackspaceApp): real Backspaces and characters worked out here.
//
// Reopening it as a composition by replaying its keys (0d207c4) needed every
// replayed key to meet a browser ready to answer the input-scope check.
// XenForo's editor on voz.vn handles Backspace in script, Chromium refocuses
// its documents a dozen times for each one, the check was refused for every
// replayed key, and "vậy", Space, Backspace came back as "va65y". Characters
// sent as characters are taken in order however busy the host is. A word a
// commit transform changed comes back from its keys, as it did before.
VietnameseIME::NativeResumePlan VietnameseIME::BeginPassiveWord(
    ITfContext* pic, const CommitUndoEntry& entry,
    size_t matched_length, bool has_trailing_space) {
    NativeResumePlan plan;
    engine_.Clear();
    engine_.SetInputMethod(entry.method);
    ReplayCommittedWord(entry);
    std::wstring shown = engine_.GetDisplayString();
    if (entry.transform_kind == CommitUndoEntry::TransformKind::None &&
        shown == entry.display_text) {
        plan.backspaces = has_trailing_space ? 1 : 0;
    } else {
        plan.backspaces = matched_length;
        plan.literal = shown;
    }
    EnterPassiveWord(pic, shown.length(), plan);
    SecureEraseString(shown);
    return plan;
}

// A key that reconverts the word before the caret in a transitory store
// ("minh" and 2 is "mình"). Backspaces take the word out, the new one goes in
// as characters, and it stays open as a passive word, so the next key goes on
// with it. Retyping its keys (77e0c1e) met the same refused input-scope checks
// on voz.vn as the replay after Space and Backspace: the first keys of the
// word reached the page as they were typed.
VietnameseIME::NativeResumePlan VietnameseIME::BeginPassiveReconvertedWord(
    ITfContext* pic, const std::wstring& raw_keys,
    const std::wstring& word, size_t replaced_length) {
    NativeResumePlan plan;
    engine_.RestoreWord(raw_keys, word);
    plan.backspaces = replaced_length;
    plan.literal = word;
    EnterPassiveWord(pic, word.length(), plan);
    return plan;
}

// What every way into a passive word shares: the engine holds the word, and
// once the plan has run, `shown_length` characters of it stand before the
// caret.
void VietnameseIME::EnterPassiveWord(
    ITfContext* pic, size_t shown_length,
    const NativeResumePlan& plan) noexcept {
    direct_inline_display_length_ = shown_length;
    ClearFakeBackspaceResume();
    passive_word_active_ = true;
    passive_word_context_ = ComPtr<ITfContext>(pic);
    logger::LogFormat(
        logger::Level::Info,
        L"Passive word begun: display_len=%zu, backspaces=%zu, literal=%zu",
        shown_length, plan.backspaces, plan.literal.length());
}

void VietnameseIME::EndPassiveWord() noexcept {
    if (!passive_word_active_) {
        return;
    }
    passive_word_active_ = false;
    passive_word_context_.Reset();
    ClearFakeBackspaceResume();
    ResetDirectInlineState();
    logger::Log(logger::Level::Info, L"Passive word ended");
}

bool VietnameseIME::PassiveWordIsIn(ITfContext* pic) const noexcept {
    return passive_word_active_ && pic && passive_word_context_ &&
        IsSameComObject(pic, passive_word_context_.Get());
}

// The word goes on while it is in flight in its own context, and a Backspace
// may still reopen it after its Space. Anything else - a new word, another
// field - ends it, and that key takes the ordinary path.
bool VietnameseIME::PassiveWordContinues(
    ITfContext* pic, WPARAM wParam) const noexcept {
    return ShouldPassiveWordContinue(
        PassiveWordIsIn(pic), HasDirectInlineState(), wParam == VK_BACK,
        fake_backspace_resume_entry_.has_value() &&
            fake_backspace_resume_entry_->has_trailing_space);
}

bool VietnameseIME::WordInFlightIn(ITfContext* pic) const noexcept {
    return ActiveCompositionIsIn(pic) ||
        (PassiveWordIsIn(pic) && HasDirectInlineState());
}

bool VietnameseIME::SendTelegramSelectionCollapseRight() noexcept {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_RIGHT;
    inputs[0].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
    inputs[0].ki.dwExtraInfo = kTelegramNativeTransactionMarker;
    inputs[1] = inputs[0];
    inputs[1].ki.dwFlags |= KEYEVENTF_KEYUP;
    return ::SendInput(2, inputs, sizeof(INPUT)) == 2;
}

namespace {

// An Enter replayed a moment after the commit, from a thread of its own.
struct DelayedNativeKey {
    WORD vk = 0;
    HWND target_hwnd = nullptr;
    // The top-level window it was pressed in. The key goes only if that is
    // still the window in front; see vn_ime::DelayedKeyStillOnTarget.
    HWND target_root = nullptr;
    // Shift was down when the key was pressed. A browser's chat box reads
    // Shift+Enter as a new line and Enter as "send", and a finger can leave
    // Shift inside the delay: the replay then sent the message.
    bool shift_held = false;
    // A reference on this DLL for the thread's life, so the module cannot be
    // unloaded under the sleeping thread.
    HMODULE module = nullptr;
};

DWORD WINAPI SendDelayedNativeKeyThread(LPVOID parameter) {
    std::unique_ptr<DelayedNativeKey> key(
        static_cast<DelayedNativeKey*>(parameter));
    const HMODULE module = key->module;
    const auto leave = [&key, module] {
        key.reset();
        ClassFactory::DecrementActiveObjects();
        ::FreeLibraryAndExitThread(module, 0);
    };
    ::Sleep(60);

    // The focus moved during the wait - another window, another field: the
    // key is dropped rather than sent there.
    GUITHREADINFO focus_info{};
    const HWND focus = GetForegroundGuiThreadInfo(&focus_info)
        ? focus_info.hwndFocus : nullptr;
    const HWND foreground = ::GetForegroundWindow();
    if (!vn_ime::DelayedKeyStillOnTarget(
            key->target_hwnd, key->target_root,
            foreground ? ::GetAncestor(foreground, GA_ROOT) : nullptr,
            focus)) {
        logger::LogFormat(logger::Level::Warning,
            L"SendSyntheticNativeKey (delayed): the focus moved during the wait; key 0x%02X dropped",
            vn_ime::LoggableVirtualKey(key->vk));
        leave();
        return 0;
    }

    // Shift is pressed for the replay only when the user has let go of it;
    // still held, the real one already applies, and releasing it here would
    // leave the user's next keys unshifted under a finger still on Shift.
    const bool wrap_shift = key->shift_held &&
        (::GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0;
    INPUT inputs[4]{};
    UINT count = 0;
    const auto add = [&](WORD virtual_key, DWORD flags) {
        inputs[count].type = INPUT_KEYBOARD;
        inputs[count].ki.wVk = virtual_key;
        inputs[count].ki.dwFlags = flags;
        inputs[count].ki.dwExtraInfo = 0xDEADC0DE;
        ++count;
    };
    if (wrap_shift) {
        add(VK_SHIFT, 0);
    }
    add(key->vk, 0);
    add(key->vk, KEYEVENTF_KEYUP);
    if (wrap_shift) {
        add(VK_SHIFT, KEYEVENTF_KEYUP);
    }

    UINT sent = ::SendInput(count, inputs, sizeof(INPUT));
    if (sent != count) {
        logger::LogFormat(logger::Level::Warning,
            L"SendSyntheticNativeKey (delayed) sent %u of %u inputs", sent, count);
        if (sent == 0) {
            ::Sleep(20);
            sent = ::SendInput(count, inputs, sizeof(INPUT));
        }
        // Never leave a key down, from either attempt: Shift, or the key
        // itself when the send stopped between its press and its release.
        if (sent > 0 && sent < count) {
            vn_ime::fake_backspace::ReleaseHalfSentKeys(inputs, sent);
        }
        if (sent == 0 && key->target_hwnd && ::IsWindow(key->target_hwnd)) {
            const UINT scan_code = ::MapVirtualKeyW(key->vk, MAPVK_VK_TO_VSC);
            const LPARAM down_lparam = 1 | (scan_code << 16) | (1 << 28);
            const LPARAM up_lparam = 0xC0000001 | (scan_code << 16) | (1 << 28);
            ::PostMessageW(key->target_hwnd, WM_KEYDOWN, key->vk, down_lparam);
            ::PostMessageW(key->target_hwnd, WM_KEYUP, key->vk, up_lparam);
            logger::Log(logger::Level::Info, L"SendSyntheticNativeKey: fallback to PostMessage dispatched");
        }
    }
    leave();
    return 0;
}

}  // namespace

void VietnameseIME::SendSyntheticNativeKey(WORD vk) {
    if (IsInkscapeApp()) {
        HWND hwnd = GetBestFocusWindow();
        if (hwnd) {
            UINT scanCode = ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
            LPARAM downLParam = 1 | (scanCode << 16) | (1 << 28);
            LPARAM upLParam = 0xC0000001 | (scanCode << 16) | (1 << 28);
            ::PostMessageW(hwnd, WM_KEYDOWN, vk, downLParam);
            ::PostMessageW(hwnd, WM_KEYUP, vk, upLParam);
            return;
        }
    }

    const bool is_notepadpp = (host_process_name_ == L"notepad++.exe") || (GetFocusedProcessName() == L"notepad++.exe");
    bool delay_needed = (vk == VK_RETURN) && IsNativeEnterReplayApp() && !is_notepadpp;

    if (delay_needed) {
        logger::Log(logger::Level::Info, L"SendSyntheticNativeKey: delaying Enter key by 60ms to allow DOM update");
        auto* key = new (std::nothrow) DelayedNativeKey{};
        if (key) {
            key->vk = vk;
            key->target_hwnd = GetBestFocusWindow();
            key->target_root = key->target_hwnd
                ? ::GetAncestor(key->target_hwnd, GA_ROOT) : nullptr;
            key->shift_held = IsKeyDown(VK_SHIFT);
            if (::GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                    reinterpret_cast<LPCWSTR>(&SendDelayedNativeKeyThread),
                    &key->module)) {
                // Counted as an object of this DLL's until it ends.
                // DllCanUnloadNow shuts the log down when there is none, and a
                // line written by the thread after that would start the log's
                // own thread again, to be joined under the loader lock when
                // this one lets go of the DLL.
                ClassFactory::IncrementActiveObjects();
                const HANDLE thread = ::CreateThread(
                    nullptr, 0, SendDelayedNativeKeyThread, key, 0, nullptr);
                if (thread) {
                    ::CloseHandle(thread);
                    return;
                }
                ClassFactory::DecrementActiveObjects();
                ::FreeLibrary(key->module);
            }
            delete key;
        }
        logger::Log(logger::Level::Warning, L"SendSyntheticNativeKey: no thread for the delayed Enter; sending it now");
    }

    HWND target_hwnd = GetBestFocusWindow();
    const DWORD extended =
        IsExtendedVirtualKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0u;
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = vk;
    inputs[0].ki.dwFlags = extended;
    inputs[0].ki.dwExtraInfo = 0xDEADC0DE;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = vk;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP | extended;
    inputs[1].ki.dwExtraInfo = 0xDEADC0DE;

    UINT sent = ::SendInput(2, inputs, sizeof(INPUT));
    if (sent != 2) {
        logger::LogFormat(logger::Level::Warning, L"SendSyntheticNativeKey sent %u of 2 inputs", sent);
        if (sent == 1) {
            // The press went: only its release is missing. Posting the pair
            // again as well pressed the key twice.
            ::SendInput(1, &inputs[1], sizeof(INPUT));
        } else if (target_hwnd && ::IsWindow(target_hwnd)) {
            UINT scanCode = ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
            LPARAM downLParam = 1 | (scanCode << 16) | (1 << 28);
            LPARAM upLParam = 0xC0000001 | (scanCode << 16) | (1 << 28);
            ::PostMessageW(target_hwnd, WM_KEYDOWN, vk, downLParam);
            ::PostMessageW(target_hwnd, WM_KEYUP, vk, upLParam);
        }
    }
}

void VietnameseIME::SendSyntheticUnicodeChar(wchar_t ch) {
    const bool direct_post = IsInkscapeApp();
    HWND hwnd = direct_post ? GetBestFocusWindow() : nullptr;
    vn_ime::fake_backspace::SendSyntheticUnicodeChar(ch, hwnd, direct_post);
}

bool VietnameseIME::SendSyntheticEditBatch(
    size_t backspace_count, std::wstring_view chars) {
    const bool direct_post = IsInkscapeApp();
    HWND hwnd = direct_post ? GetBestFocusWindow() : nullptr;
    // Arm before dispatching so a host that strips the marker cannot make the
    // service reprocess its own injected keys.
    synthetic_edit_echo_.Begin(
        backspace_count, chars.length(), ::GetTickCount64());
    vn_ime::fake_backspace::EditDelivery delivered;
    const vn_ime::fake_backspace::EditDispatchOutcome outcome =
        vn_ime::fake_backspace::DispatchSyntheticEdit(
            backspace_count, chars, hwnd, direct_post, false, &delivered);
    if (outcome == vn_ime::fake_backspace::EditDispatchOutcome::Complete) {
        return true;
    }
    const DWORD error = ::GetLastError();
    // Keys that never left will never come back; counted, they would leave
    // the guard armed for keys the user really presses. Those that did leave
    // stay counted: they are on their way back.
    synthetic_edit_echo_.Forget(
        backspace_count - (std::min)(backspace_count, delivered.backspaces),
        chars.length() - (std::min)(chars.length(), delivered.chars));
    if (outcome == vn_ime::fake_backspace::EditDispatchOutcome::NothingSent) {
        NoteInjectedInputRefused(L"synthetic edit", error);
        return false;
    }
    // Part of it went, so the host is not refusing injected input, and the
    // host has already acted on what went.
    return true;
}

void VietnameseIME::EnsureInkscapeSubclassed() {
    if (IsInkscapeApp()) {
        // Windows that have gone - closed dialogs - leave the list, which
        // otherwise only grew for as long as Inkscape ran, and at Deactivate
        // a reused handle would have been unsubclassed in somebody else.
        subclassed_hwnds_.erase(
            std::remove_if(subclassed_hwnds_.begin(), subclassed_hwnds_.end(),
                           [](HWND window) { return !::IsWindow(window); }),
            subclassed_hwnds_.end());
        HWND hwnd = GetBestFocusWindow();
        if (hwnd) {
            std::vector<HWND> targets;
            HWND current = hwnd;
            int depth = 0;
            while (current && depth < 32) {
                targets.push_back(current);
                current = ::GetParent(current);
                depth++;
            }
            HWND root = ::GetAncestor(hwnd, GA_ROOT);
            if (root) {
                targets.push_back(root);
            }
            HWND root_owner = ::GetAncestor(hwnd, GA_ROOTOWNER);
            if (root_owner) {
                targets.push_back(root_owner);
            }

            for (HWND target : targets) {
                DWORD_PTR ref_data = 0;
                if (!::GetWindowSubclass(target, InkscapeSubclassProc, 0x1991, &ref_data)) {
                    if (::SetWindowSubclass(target, InkscapeSubclassProc, 0x1991, reinterpret_cast<DWORD_PTR>(this))) {
                        subclassed_hwnds_.push_back(target);
                        logger::LogFormat(logger::Level::Info, L"Subclassed Inkscape window 0x%p to suppress IMM32 composition messages", target);
                    }
                }
            }
        }
    }
}


HRESULT VietnameseIME::ReplaceDirectInlineText(
    TfEditCookie ec, ITfContext* pic, ITfRange* caret_range,
    const std::wstring& text, const std::wstring& old_text, wchar_t ch,
    bool* text_applied, ITfRange** applied_range) {
    if (text_applied) {
        *text_applied = false;
    }
    if (applied_range) {
        *applied_range = nullptr;
    }
    if (!pic || !caret_range) {
        return E_INVALIDARG;
    }
    if (IsSecureInputContext()) {
        ClearSensitiveState(false);
        return E_FAIL;
    }

    if (GetFocusedProcessName() == L"anydesk.exe") {
        SendSyntheticEditBatch(direct_inline_display_length_, text);
        direct_inline_display_length_ = text.length();
        if (text_applied) {
            *text_applied = true;
        }
        return applied_range ? E_NOTIMPL : S_OK;
    }

    ComPtr<ITfRange> replace_range;
    HRESULT hr = caret_range->Clone(replace_range.GetAddressOf());
    if (FAILED(hr)) {
        return hr;
    }

    bool handled_inkscape = false;
    if (direct_inline_display_length_ > 0 && IsInkscapeApp()) {
        bool transformation = true;
        if (ch != 0) {
            std::wstring expected = old_text + ch;
            if (text == expected) {
                transformation = false;
            }
        }

        if (transformation) {
            SendSyntheticEditBatch(
                direct_inline_display_length_, std::wstring_view{});
            hr = replace_range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.length()));
        } else {
            wchar_t ch_str[2] = { ch, L'\0' };
            hr = replace_range->SetText(ec, 0, ch_str, 1);
        }
        handled_inkscape = true;
    }

    if (!handled_inkscape) {
        if (direct_inline_display_length_ > 0) {
            replace_range->Collapse(ec, TF_ANCHOR_END);
            LONG shifted = 0;
            hr = replace_range->ShiftStart(ec, -static_cast<LONG>(direct_inline_display_length_), &shifted, nullptr);
            if (FAILED(hr)) {
                return hr;
            }
        }
        hr = replace_range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.length()));
    }

    if (FAILED(hr)) {
        return hr;
    }

    direct_inline_display_length_ = text.length();
    if (text_applied) {
        *text_applied = true;
    }

    if (applied_range) {
        hr = replace_range->Clone(applied_range);
        if (FAILED(hr)) {
            return hr;
        }
    }

    replace_range->Collapse(ec, TF_ANCHOR_END);
    TF_SELECTION new_sel;
    new_sel.range = replace_range.Get();
    new_sel.style.ase = TF_AE_NONE;
    new_sel.style.fInterimChar = FALSE;
    hr = pic->SetSelection(ec, 1, &new_sel);
    return hr;
}

bool VietnameseIME::IsSecureInputContext() const noexcept {
    password_context::SecureInputDecisionInput input{};
    input.secure_desktop = logger::IsSecureDesktop();
    // Unknown after a context/focus transition is not permission to inspect
    // typed text. The key sink refreshes the scope before NoteTypedContextKey.
    input.password_input_scope =
        input_scope_check_pending_ || is_password_field_;
    HWND hwnd = GetBestFocusWindow();
    input.has_window = hwnd != nullptr;
    if (!hwnd || input.secure_desktop || input.password_input_scope) {
        return password_context::IsSecureInputContext(input);
    }

    std::wstring class_name = GetClassNameOrEmpty(hwnd);
    input.class_name_available = !class_name.empty();
    input.password_message_control =
        password_context::SupportsPasswordCharacterMessage(class_name);
    if (!input.class_name_available || !input.password_message_control) {
        return password_context::IsSecureInputContext(input);
    }

    input.password_style =
        (::GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_PASSWORD) != 0;
    DWORD_PTR password_character = 0;
    input.password_query_succeeded =
        ::SendMessageTimeoutW(
            hwnd, EM_GETPASSWORDCHAR, 0, 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 50,
            &password_character) != 0;
    input.password_character =
        static_cast<unsigned long long>(password_character);
    return password_context::IsSecureInputContext(input);
}

bool VietnameseIME::IsKeyFiltered(WPARAM wParam, LPARAM lParam) const noexcept {
    if (IsSecureInputContext()) {
        return false;
    }

    if (HasTextShortcutModifier()) {
        return false;
    }

    if (active_composition_) {
        if (wParam == VK_BACK || wParam == VK_SPACE || wParam == VK_RETURN) {
            return true;
        }
    }

    if (IsValidCompositionKey(wParam, engine_.GetInputMethod())) {
        return true;
    }

    if (active_composition_ &&
        IsSmartContextContinuationKey(wParam, lParam)) {
        return true;
    }

    return false;
}

// ITfThreadMgrEventSink Implementation
STDMETHODIMP VietnameseIME::OnInitDocumentMgr([[maybe_unused]] ITfDocumentMgr* pdm) {
    return S_OK;
}

STDMETHODIMP VietnameseIME::OnUninitDocumentMgr([[maybe_unused]] ITfDocumentMgr* pdm) {
    return S_OK;
}

STDMETHODIMP VietnameseIME::OnSetFocus(ITfDocumentMgr* pdmFocus, ITfDocumentMgr* pdmPrevFocus) {
    // The window class belongs here. Three separate diagnoses this month
    // needed to know which surface inside an application had the focus - the
    // VBA editor inside Excel, a Scintilla pane, an Explorer file list - and
    // the log recorded the process and not the window, so each of them had to
    // be answered by asking somebody to run a probe while the right thing was
    // focused. It changes once per focus change, which is where this already
    // is, and it names a window class rather than anything anybody typed.
    composition_placement_empty_streak_ = 0;
    host_cannot_place_composition_ = false;
    composition_placed_ = false;
    const HWND focus_hwnd = GetBestFocusWindow();
    // Chromium hands the focus back to the document that already has it, a
    // dozen times within a few milliseconds, while keys it was sent are still
    // arriving - every native resume set it off. Each call cleared the word in
    // the engine under a composition still on screen and sent the next key
    // through the browser's input-scope check, which Chromium, still busy,
    // refused: in Opera "vậy", Space, Backspace came back as "6y5" or not at
    // all. Focus that stays on its document is not a focus change.
    const bool browser_focus = IsBrowserProcess();
    bool focus_holds_composition = false;
    bool focus_holds_passive_word = false;
    if (browser_focus && pdmFocus &&
        (active_composition_ || passive_word_active_)) {
        ComPtr<ITfContext> focus_top;
        if (SUCCEEDED(pdmFocus->GetTop(focus_top.GetAddressOf())) && focus_top) {
            focus_holds_composition = ActiveCompositionIsIn(focus_top.Get());
            focus_holds_passive_word = PassiveWordIsIn(focus_top.Get());
        }
    }
    // A passive word (BeginPassiveWord) has no composition to tie it to a
    // document, and its own Backspaces set the refocusing off on such pages.
    // It is checked at the next key instead (PassiveWordContinues): another
    // context there ends it, and a click ends it at once.
    const bool focus_stays = browser_focus &&
        IsFocusStayingOnDocument(
            pdmFocus != nullptr,
            pdmFocus && pdmPrevFocus && IsSameComObject(pdmFocus, pdmPrevFocus),
            focus_holds_composition || focus_holds_passive_word);
    // inline= is the word typed without a composition that a focus change
    // here clears: a MuMu report of "dấu" coming out "da6u1" reads as that
    // word lost between two keys, and this says whether a focus change did it.
    // Chromium sends a dozen of these a keystroke; the lookups are the line's.
    if (logger::IsEnabled()) {
        logger::LogFormat(
            logger::Level::Info,
            L"OnSetFocus (ITfDocumentMgr) called: focus=%d prev=%d has_comp=%d "
            L"stays=%d inline=%zu class=%ls fake_bs=%d excel=%d",
            pdmFocus ? 1 : 0, pdmPrevFocus ? 1 : 0,
            HasActiveComposition() ? 1 : 0, focus_stays ? 1 : 0,
            direct_inline_display_length_,
            GetClassNameOrEmpty(focus_hwnd).c_str(),
            IsFakeBackspaceApp() ? 1 : 0, IsExcelApp() ? 1 : 0);
    }
    if (focus_stays) {
        // Focus that stays on its document may still have moved between the
        // fields of a page: Chromium keeps one document for the text fields
        // of a page, and a field's inputmode changes the scopes on that same
        // document. A field read as taking plain keys - an amount, a code - is
        // read again at the next key rather than carried into the next field:
        // Tab from a numeric code to a name field typed the name without
        // marks. Nothing changes while a word is in flight.
        if ((is_plain_keys_field_ || is_password_field_) && pdmFocus &&
            !focus_holds_composition && !focus_holds_passive_word) {
            ComPtr<ITfContext> context;
            if (SUCCEEDED(pdmFocus->GetTop(context.GetAddressOf())) &&
                context) {
                MarkInputScopeCheckPending(context.Get());
            }
        }
        return S_OK;
    }
    const bool is_browser = IsBrowserProcess();
    const InputScopeFocusRefreshPolicy refresh_policy =
        SelectInputScopeFocusRefreshPolicy(is_browser);
    if (browser_url_native_mode_active_) {
        ResetDirectInlineState();
    }
    browser_not_address_bar_context_.Reset();
    ClearLastCommitUndo();
    ClearTelegramRawReplay();
    is_password_field_ = false;
    is_plain_keys_field_ = false;

    // Excel builds its in-cell editor on the first key of a cell and hands the
    // focus to it, which commits the word this service is in the middle of and
    // clears the engine. Take a copy first: the commit below is what puts the
    // characters in the cell, and they are unreachable from the new document.
    // Deliberately not gated on pdmFocus: Excel drops the focus first and only
    // names the cell editor on the call after this one, so requiring a target
    // document here skipped the very transition this exists for.
    //
    // A composition is not the only way a word can be in flight here. Excel
    // takes the direct path, where the characters are typed into the cell one
    // at a time and the word lives in the engine with no composition anywhere -
    // so asking for one skipped every cell entry this was written for. The
    // first letter opened the editor, the engine was cleared with it, and every
    // tone key after that found nothing to put a tone on: "d9oc65" stayed in
    // the cell as "D9oc65" instead of becoming "độc". Typing it again worked,
    // because by then the editor was already open and no focus moved.
    if (IsExcelApp() && pdmPrevFocus &&
        (HasActiveComposition() || direct_inline_display_length_ > 0)) {
        CaptureExcelEditEntryResume();
    }

    // The switch into the cell editor is part of the keystroke that opened it
    // and lands a couple of milliseconds later, so it must not disturb the
    // character the host was just given. A switch any later than that is the
    // user leaving the cell, and that character stays behind in it.
    if (!excel_native_prefix_keys_.empty()) {
        const ULONGLONG now = ::GetTickCount64();
        // Only a switch into the spreadsheet can be Excel opening its cell
        // editor; one into or out of a completing box is the user moving on.
        if (!IsExcelApp() || now < excel_native_prefix_tick_ ||
            now - excel_native_prefix_tick_ >
                kExcelNativePrefixSwitchGraceMs) {
            ClearExcelNativePrefix(L"focus moved on");
        } else {
            // This switch IS Excel opening the cell editor for that character,
            // which only happens for a cell that was not being edited a moment
            // ago - so nothing of the user's can be sitting after the caret.
            excel_native_prefix_opened_editor_ = true;
            // Whatever holds the focus now is that editor. Learned rather than
            // guessed, and relearned every time, so a new window or workbook
            // corrects it by itself.
            excel_cell_editor_hwnd_ = GetBestFocusWindow();
        }
    }

    if (pdmPrevFocus) {
        if (!is_browser) {
            ComPtr<ITfContext> context;
            if (SUCCEEDED(pdmPrevFocus->GetTop(context.GetAddressOf())) && context) {
                CommitCompositionSync(context.Get());
            }
        }
        ClearSensitiveState(false);
    }

    // Arm as soon as a document to aim at appears - this call or the next one.
    if (pdmFocus && HasPendingExcelEditEntryResume() &&
        !HasErasedExcelEditEntryResume()) {
        ComPtr<ITfContext> context;
        if (SUCCEEDED(pdmFocus->GetTop(context.GetAddressOf())) && context) {
            BeginExcelEditEntryResume(context.Get(), false);
        }
    }

    if (refresh_policy ==
        InputScopeFocusRefreshPolicy::DeferToTextKeySyncOnly) {
        ClearSensitiveState(false);
        if (!pdmFocus) {
            ResetInputScopeCheck();
            return S_OK;
        }

        EnsureInkscapeSubclassed();
        ComPtr<ITfContext> context;
        if (SUCCEEDED(pdmFocus->GetTop(context.GetAddressOf())) && context) {
            MarkInputScopeCheckPending(context.Get());
        } else {
            MarkInputScopeCheckPending(nullptr);
        }
        return S_OK;
    }

    ResetInputScopeCheck();
    if (pdmFocus) {
        EnsureInkscapeSubclassed();
        ComPtr<ITfContext> context;
        if (SUCCEEDED(pdmFocus->GetTop(context.GetAddressOf())) && context) {
            MarkInputScopeCheckPending(context.Get());
            ComPtr<EditSession> session;
            session.Attach(new (std::nothrow) EditSession(this, context.Get(), EditAction::CheckPassword));
            if (session) {
                HRESULT hr = S_OK;
                HRESULT hrReq = context->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &hr);
                if (FAILED(hrReq) || FAILED(hr)) {
                    context->RequestEditSession(client_id_, session.Get(), TF_ES_READ, &hr);
                }
            }
        }
    }
    return S_OK;
}

STDMETHODIMP VietnameseIME::OnPushContext(ITfContext* pic) {
    logger::Log(logger::Level::Info, L"OnPushContext called.");
    const InputScopeFocusRefreshPolicy refresh_policy =
        SelectInputScopeFocusRefreshPolicy(IsBrowserProcess());
    if (refresh_policy ==
        InputScopeFocusRefreshPolicy::DeferToTextKeySyncOnly) {
        ClearSensitiveState(false);
        is_password_field_ = false;
        is_plain_keys_field_ = false;
        MarkInputScopeCheckPending(pic);
        return S_OK;
    }

    MarkInputScopeCheckPending(pic);
    if (browser_url_native_mode_active_) {
        ResetDirectInlineState();
    }
    is_password_field_ = false;
    is_plain_keys_field_ = false;
    if (pic) {
        ComPtr<EditSession> session;
        session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::CheckPassword));
        if (session) {
            HRESULT hr = S_OK;
            HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &hr);
            if (FAILED(hrReq) || FAILED(hr)) {
                pic->RequestEditSession(client_id_, session.Get(), TF_ES_READ, &hr);
            }
        }
    }
    return S_OK;
}

STDMETHODIMP VietnameseIME::OnPopContext(ITfContext* pic) {
    ResetInputScopeCheck();
    ClearSensitiveState(false);
    if (IsExcelApp()) {
        ResetExcelFormulaSession(L"pop_context");
    }
    return S_OK;
}

// Helper methods for event sinks
HRESULT VietnameseIME::InitKeySink() {
    logger::Log(logger::Level::Info, L"VietnameseIME::InitKeySink called.");
    ComPtr<ITfKeystrokeMgr> keystroke_mgr;
    HRESULT hr = thread_mgr_.As(keystroke_mgr);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Error, L"Failed to query ITfKeystrokeMgr. hr = 0x%08X", hr);
        return hr;
    }

    hr = keystroke_mgr->AdviseKeyEventSink(client_id_, this, TRUE);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Error, L"AdviseKeyEventSink failed. hr = 0x%08X", hr);
        return hr;
    }
    // Alt+Backspace: see GUID_NeokeyEnglishRestoreKey. Only while the setting
    // is on - ReloadConfig follows it - since a preserved key the service
    // declines has to be handed on by hand. Not fatal: the rest of typing does
    // not depend on it.
    SetEnglishRestoreKeyPreserved(enable_english_restore_hotkey_);
    logger::Log(logger::Level::Info, L"VietnameseIME::InitKeySink succeeded.");
    return S_OK;
}

void VietnameseIME::UninitKeySink() {
    logger::Log(logger::Level::Info, L"VietnameseIME::UninitKeySink called.");
    SetEnglishRestoreKeyPreserved(false);
    english_restore_key_handed_back_ = false;
    ComPtr<ITfKeystrokeMgr> keystroke_mgr;
    if (SUCCEEDED(thread_mgr_.As(keystroke_mgr))) {
        HRESULT hr = keystroke_mgr->UnadviseKeyEventSink(client_id_);
        logger::LogFormat(logger::Level::Info, L"UnadviseKeyEventSink returned. hr = 0x%08X", hr);
    }
}

void VietnameseIME::SetEnglishRestoreKeyPreserved(bool preserve) {
    if (preserve == english_restore_key_preserved_ || !thread_mgr_) {
        return;
    }
    ComPtr<ITfKeystrokeMgr> keystroke_mgr;
    if (FAILED(thread_mgr_.As(keystroke_mgr)) || !keystroke_mgr) {
        return;
    }
    HRESULT hr = S_OK;
    if (preserve) {
        static constexpr wchar_t kDescription[] =
            L"Neokey: give the word back as typed";
        hr = keystroke_mgr->PreserveKey(
            client_id_, GUID_NeokeyEnglishRestoreKey,
            &kEnglishRestorePreservedKey, kDescription,
            static_cast<ULONG>(std::size(kDescription) - 1));
    } else {
        hr = keystroke_mgr->UnpreserveKey(
            GUID_NeokeyEnglishRestoreKey, &kEnglishRestorePreservedKey);
    }
    // Already registered by an earlier activation counts as registered.
    if (SUCCEEDED(hr) || (preserve && hr == TF_E_ALREADY_EXISTS)) {
        english_restore_key_preserved_ = preserve;
    }
    logger::LogFormat(logger::Level::Info,
                      L"%ls(Alt+Backspace) returned hr = 0x%08X",
                      preserve ? L"PreserveKey" : L"UnpreserveKey", hr);
}

void VietnameseIME::HandEnglishRestoreKeyToHost() {
    SetEnglishRestoreKeyPreserved(false);
    english_restore_key_handed_back_ = true;
    // Alt is still held, so this reaches the host as the Alt+Backspace the
    // user pressed - its undo, in Notepad and Excel.
    vn_ime::fake_backspace::SendSyntheticNativeKey(VK_BACK);
}

HRESULT VietnameseIME::InitThreadMgrEventSink() {
    logger::Log(logger::Level::Info, L"VietnameseIME::InitThreadMgrEventSink called.");
    ComPtr<ITfSource> source;
    HRESULT hr = thread_mgr_.As(source);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Error, L"Failed to query ITfSource for ThreadMgrEventSink. hr = 0x%08X", hr);
        return hr;
    }

    hr = source->AdviseSink(IID_ITfThreadMgrEventSink, static_cast<ITfThreadMgrEventSink*>(this), &thread_mgr_cookie_);
    if (FAILED(hr)) {
        logger::LogFormat(logger::Level::Error, L"AdviseSink failed for ThreadMgrEventSink. hr = 0x%08X", hr);
        return hr;
    }
    logger::LogFormat(logger::Level::Info, L"VietnameseIME::InitThreadMgrEventSink succeeded. cookie = %u", thread_mgr_cookie_);

    // Advised separately: losing the thread focus is the only notification that
    // arrives when the user switches to another application, and without it the
    // inline word survives the excursion and is rewritten onto text that has
    // moved on.
    HRESULT hr_focus = source->AdviseSink(
        IID_ITfThreadFocusSink, static_cast<ITfThreadFocusSink*>(this),
        &thread_focus_cookie_);
    if (FAILED(hr_focus)) {
        thread_focus_cookie_ = 0;
        logger::LogFormat(
            logger::Level::Warning,
            L"AdviseSink failed for ThreadFocusSink. hr = 0x%08X", hr_focus);
    } else {
        logger::LogFormat(
            logger::Level::Info,
            L"VietnameseIME::InitThreadMgrEventSink: ThreadFocusSink cookie = %u",
            thread_focus_cookie_);
    }
    return S_OK;
}

void VietnameseIME::UninitThreadMgrEventSink() {
    logger::Log(logger::Level::Info, L"VietnameseIME::UninitThreadMgrEventSink called.");
    ComPtr<ITfSource> source;
    if (thread_focus_cookie_ != 0 && SUCCEEDED(thread_mgr_.As(source))) {
        HRESULT hr = source->UnadviseSink(thread_focus_cookie_);
        logger::LogFormat(logger::Level::Info, L"UnadviseSink (ThreadFocusSink) returned. hr = 0x%08X", hr);
        thread_focus_cookie_ = 0;
    }
    source.Reset();
    if (thread_mgr_cookie_ != 0 && SUCCEEDED(thread_mgr_.As(source))) {
        HRESULT hr = source->UnadviseSink(thread_mgr_cookie_);
        logger::LogFormat(logger::Level::Info, L"UnadviseSink returned. hr = 0x%08X", hr);
        thread_mgr_cookie_ = 0;
    }
}

STDMETHODIMP VietnameseIME::OnSetThreadFocus() {
    logger::Log(logger::Level::Info, L"OnSetThreadFocus called.");
    // The mode may have changed while the application was away - the tray
    // clicked, the hotkey pressed in another window - so the next key asks.
    tray_query_retry_tick_ = 0;
    if (RetryAutomaticProfileRestore()) {
        ReloadConfig();
    }
    // Nothing is restored on purpose: the word was ended when focus left, and
    // starting the next one from scratch is what the user expects.
    //
    // What does need checking is the composition. A host that tore ours down
    // while it was unfocused does not always say so, and acting on a dead
    // composition writes the buffered word wherever the caret happens to be
    // now - which is how one word ends up in the document twice.
    if (active_composition_) {
        ComPtr<ITfRange> range;
        if (FAILED(active_composition_->GetRange(range.GetAddressOf())) ||
            !range) {
            logger::Log(
                logger::Level::Warning,
                L"OnSetThreadFocus: composition did not survive the excursion; "
                L"dropping it");
            ClearSensitiveState(true);
        }
    }
    return S_OK;
}

STDMETHODIMP VietnameseIME::OnKillThreadFocus() {
    logger::LogFormat(
        logger::Level::Info, L"OnKillThreadFocus called: inline=%zu",
        direct_inline_display_length_);
    ClearExcelNativePrefix(L"thread focus lost");
    if (HasPendingExcelEditEntryResume()) {
        // The cell is losing focus with characters possibly already erased;
        // settle now rather than letting the timer fire into a stale document.
        SettleExcelEditEntryResume(excel_edit_entry_resume_context_.Get());
    }
    // The keyboard has already left this thread, so anything still queued
    // would go to the window that took it.
    DropPacedSyntheticEdit(L"thread focus lost");
    synthetic_edit_echo_.Clear();
    // The resume entry means "the user just ended this word and may press
    // Backspace to carry on with it". Leaving the application ends that
    // situation, and its own guards - ten seconds, same window handle - do not
    // catch a quick return to the same edit box.
    ClearFakeBackspaceResume();
    if (thread_mgr_) {
        ComPtr<ITfDocumentMgr> doc_mgr;
        if (SUCCEEDED(thread_mgr_->GetFocus(doc_mgr.GetAddressOf())) &&
            doc_mgr) {
            ComPtr<ITfContext> context;
            if (SUCCEEDED(doc_mgr->GetTop(context.GetAddressOf())) && context) {
                CommitCompositionSync(context.Get());
            }
        }
    }
    ClearSensitiveState(false);
    // CommitCompositionSync falls back to an ASYNC edit session when the
    // synchronous request is refused, and an async session queued while the
    // thread is losing focus may never run. Say so plainly in the log: a
    // composition still standing here is the one that crosses the excursion.
    if (active_composition_) {
        logger::Log(
            logger::Level::Warning,
            L"OnKillThreadFocus: composition still active after the commit "
            L"attempt; it will be revalidated when focus returns");
    }
    ResetInputScopeCheck();
    return S_OK;
}

// ITfDisplayAttributeProvider implementation
STDMETHODIMP VietnameseIME::EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) {
    if (!ppEnum) return E_INVALIDARG;
    *ppEnum = new (std::nothrow) VietnameseEnumDisplayAttributeInfo(
        CompositionLineStyleFromConfig(ResolveCompositionUnderline()));
    return *ppEnum ? S_OK : E_OUTOFMEMORY;
}

DWORD VietnameseIME::ResolveCompositionUnderline() {
    if (!config_loaded_) {
        // ITfDisplayAttributeMgr can CoCreate a provider instance of its own
        // instead of asking the activated text service, and that instance
        // never runs Activate/ReloadConfig. Pull the value straight from the
        // registry so both instances answer the same.
        composition_underline_ = LoadConfigFromRegistry().composition_underline;
        config_loaded_ = true;
    }
    return composition_underline_;
}

STDMETHODIMP VietnameseIME::GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo** ppInfo) {
    if (!ppInfo) return E_INVALIDARG;
    *ppInfo = nullptr;
    if (IsEqualGUID(guid, GUID_VietnameseDisplayAttribute)) {
        logger::Log(logger::Level::Info, L"VietnameseIME::GetDisplayAttributeInfo: matched GUID_VietnameseDisplayAttribute");
        *ppInfo = new (std::nothrow) VietnameseDisplayAttributeInfo(
            CompositionLineStyleFromConfig(ResolveCompositionUnderline()));
        return *ppInfo ? S_OK : E_OUTOFMEMORY;
    }
    logger::Log(logger::Level::Warning, L"VietnameseIME::GetDisplayAttributeInfo: unknown GUID requested");
    return E_INVALIDARG;
}

STDMETHODIMP VietnameseIME::OnCompositionTerminated([[maybe_unused]] TfEditCookie ecWrite, [[maybe_unused]] ITfComposition *pComposition) {
    logger::Log(logger::Level::Info, L"OnCompositionTerminated called");

    // A composition this service is no longer tracking ended. The one it is
    // tracking now, and everything that goes with it, is not that one's to
    // tear down.
    if (pComposition && active_composition_ &&
        !IsSameComObject(pComposition, active_composition_.Get())) {
        logger::Log(logger::Level::Warning,
                    L"OnCompositionTerminated: not the active composition; kept");
        return S_OK;
    }
    
    // Unadvise Mouse Sink
    if (mouse_cookie_ != 0 && pComposition) {
        ComPtr<ITfRange> comp_range;
        if (SUCCEEDED(pComposition->GetRange(comp_range.GetAddressOf())) && comp_range) {
            ComPtr<ITfContext> context;
            if (SUCCEEDED(comp_range->GetContext(context.GetAddressOf())) && context) {
                ComPtr<ITfMouseTracker> mouse_tracker;
                if (SUCCEEDED(context->QueryInterface(IID_ITfMouseTracker, reinterpret_cast<void**>(mouse_tracker.GetAddressOf())))) {
                    HRESULT hrMouse = mouse_tracker->UnadviseMouseSink(mouse_cookie_);
                    logger::LogFormat(logger::Level::Info, L"OnCompositionTerminated: UnadviseMouseSink returned hr = 0x%08X", hrMouse);
                }
            }
        }
        mouse_cookie_ = 0;
    }

    if (active_subclassed_hwnd_ != nullptr) {
        ::RemoveWindowSubclass(active_subclassed_hwnd_, MouseHookSubclassProc, 0x2026);
        logger::LogFormat(logger::Level::Info, L"OnCompositionTerminated: Removed MouseHookSubclassProc subclass from HWND 0x%p", active_subclassed_hwnd_);
        active_subclassed_hwnd_ = nullptr;
    }
    if (active_subclassed_root_hwnd_ != nullptr) {
        ::RemoveWindowSubclass(active_subclassed_root_hwnd_, MouseHookSubclassProc, 0x2027);
        logger::LogFormat(logger::Level::Info, L"OnCompositionTerminated: Removed MouseHookSubclassProc subclass from Root HWND 0x%p", active_subclassed_root_hwnd_);
        active_subclassed_root_hwnd_ = nullptr;
    }

    RemoveThreadCompositionHooks();

    UnadviseSelectionSink();

    ClearSensitiveState(true);
    return S_OK;
}

// Composition management helper methods
// What this host can do with a composition, written down once per composition
// so the next report of a floating input box arrives with its own diagnosis.
//
// Two candidate signals, because neither is proven yet and they fail in
// different ways. TS_SS_TRANSITORY is cheap and known before a key is pressed,
// and CorelDRAW sets it - but a host can be transitory and still render
// inline. The IME UI window is the symptom itself rather than a proxy: it is
// the window the system draws a composition in when the application will not,
// and it is hidden the rest of the time. If it is visible while we hold a
// composition, the box the user is complaining about is that window.
//
// Recorded rather than acted on. Switching a host to the synthetic path costs
// something real - SendInput races the user's own keys and loses the undo
// integration - so the trigger has to be shown to separate good hosts from bad
// ones before it is allowed to decide anything.
// The per-thread window the system draws a composition in when the host will
// not. Hidden whenever the host is doing its own rendering, so its being up
// while we hold a composition is the floating box itself rather than a
// property standing in for it.
HWND VietnameseIME::FindThreadImeUiWindow() const {
    const HWND focus_hwnd = GetBestFocusWindow();
    if (!focus_hwnd) {
        return nullptr;
    }
    struct Search {
        HWND found;
    } search{nullptr};
    ::EnumThreadWindows(
        ::GetWindowThreadProcessId(focus_hwnd, nullptr),
        [](HWND hwnd, LPARAM param) -> BOOL {
            auto* state = reinterpret_cast<Search*>(param);
            wchar_t cls[64] = {0};
            if (::GetClassNameW(hwnd, cls, 64) &&
                (_wcsicmp(cls, L"MSCTFIME UI") == 0 ||
                 _wcsicmp(cls, L"IME") == 0)) {
                state->found = hwnd;
                if (::IsWindowVisible(hwnd)) {
                    return FALSE;  // a visible one is the answer
                }
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.found;
}

void VietnameseIME::NoteImeUiWindowIfVisible() const {
    // A log line and nothing else, and walking every window of the thread on
    // every key costs a host with a hundred of them over 100us. Only when the
    // log is on.
    if (!logger::IsEnabled()) {
        return;
    }
    const HWND ime_ui = FindThreadImeUiWindow();
    if (!ime_ui || !::IsWindowVisible(ime_ui)) {
        return;
    }
    RECT rect{};
    ::GetWindowRect(ime_ui, &rect);
    logger::LogFormat(
        logger::Level::Warning,
        L"ImeUiVisible: the system is drawing this composition, not the host. "
        L"class=%ls ime_ui=%p at (%ld,%ld)-(%ld,%ld)",
        GetClassNameOrEmpty(GetBestFocusWindow()).c_str(), ime_ui,
        rect.left, rect.top, rect.right, rect.bottom);
}

// Where the host says this composition is on the screen.
//
// The two flag words did not separate a host that renders its own composition
// from one that does not: Inkscape and Excel's cell editor report the same
// static 0x04 and dynamic 0x80000000, and one of them is fine. So ask the
// question the box actually answers - a composition is drawn in a default
// window precisely when nobody can say where the text is.
//
// Once per composition, not per key, and the caret rectangle goes beside it:
// a host can return a rectangle and still have it be nonsense, and the caret
// is the only independent account of where the text ought to be.
void VietnameseIME::NoteCompositionPlacement(
    TfEditCookie ec, ITfContext* pic, ITfRange* range) {
    // Asked on each key only until this composition has been placed once: a
    // host that has said where the text is has answered the question, and
    // the layout query and the caret lookup behind it were being paid again
    // on every key of every word.
    if (!pic || !range || host_cannot_place_composition_ ||
        composition_placed_ || !enable_auto_synthetic_fallback_) {
        return;
    }
    // Chromium answers "not laid out yet" here while it draws the composition
    // itself (IsChromiumWindowClassName). In Zalo, a WebView2 app, that sent
    // the surface over to synthetic keys after nearly every focus change.
    if (vn_ime::IsChromiumWindowClassName(
            GetClassNameOrEmpty(GetBestFocusWindow()))) {
        return;
    }

    RECT text_rect{};
    BOOL clipped = FALSE;
    HRESULT hr = E_FAIL;
    ComPtr<ITfContextView> view;
    if (SUCCEEDED(pic->GetActiveView(view.GetAddressOf())) && view) {
        hr = view->GetTextExt(ec, range, &text_rect, &clipped);
    }

    RECT caret_rect{};
    bool have_caret = false;
    GUITHREADINFO gui{};
    if (GetForegroundGuiThreadInfo(&gui) && gui.hwndCaret) {
        caret_rect = gui.rcCaret;
        POINT top_left{caret_rect.left, caret_rect.top};
        POINT bottom_right{caret_rect.right, caret_rect.bottom};
        if (::ClientToScreen(gui.hwndCaret, &top_left) &&
            ::ClientToScreen(gui.hwndCaret, &bottom_right)) {
            caret_rect = RECT{top_left.x, top_left.y,
                              bottom_right.x, bottom_right.y};
            have_caret = true;
        }
    }

    // A rectangle with no width is the host saying it knows which line the
    // text is on and not which column - which leaves the system nowhere to
    // draw a composition except its own window, in the corner. Measured over
    // four hosts, and it is the only thing that separated them:
    //
    //   Word        21 wide, caret present   renders its own
    //   Excel cell  56 wide, caret present   renders its own
    //   Notepad     10 wide, caret present   renders its own
    //   Inkscape     0 wide, no caret        the box
    //
    // The two TF_STATUS words did not: Inkscape and Excel's cell editor both
    // report static 0x04 and dynamic 0x80000000, and one of them is fine.
    const bool placed =
        SUCCEEDED(hr) && text_rect.right > text_rect.left;
    if (placed) {
        composition_placement_empty_streak_ = 0;
        composition_placed_ = true;
        return;
    }

    // Not on the first one. GetTextExt is allowed to say TF_E_NOLAYOUT while
    // the host has not laid the line out yet, and a host that is about to
    // answer properly should not be written off for being asked too early.
    // Twice in a row is the same threshold the CorelDRAW rule uses, for the
    // same reason.
    ++composition_placement_empty_streak_;
    if (composition_placement_empty_streak_ <
        kMaxCompositionPlacementFailures) {
        return;
    }

    host_cannot_place_composition_ = true;
    logger::LogFormat(
        logger::Level::Warning,
        L"CompositionPlacement: class=%ls cannot place a composition "
        L"(GetTextExt hr=0x%08X rect=(%ld,%ld)-(%ld,%ld) caret=%d), "
        L"switching this surface to the synthetic path",
        GetClassNameOrEmpty(GetBestFocusWindow()).c_str(), hr,
        text_rect.left, text_rect.top, text_rect.right, text_rect.bottom,
        have_caret ? 1 : 0);
    (void)clipped;
    (void)caret_rect;
}

void VietnameseIME::LogHostCompositionCapability(ITfContext* pic) const {
    // Every value below is gathered for the line alone, a window walk among
    // them, at the start of every word.
    if (!logger::IsEnabled()) {
        return;
    }
    DWORD status_static = 0;
    DWORD status_dynamic = 0;
    if (pic) {
        TF_STATUS status{};
        if (SUCCEEDED(pic->GetStatus(&status))) {
            status_static = status.dwStaticFlags;
            status_dynamic = status.dwDynamicFlags;
        }
    }

    const HWND focus_hwnd = GetBestFocusWindow();
    const HWND ime_ui = FindThreadImeUiWindow();
    const bool ime_ui_visible = ime_ui && ::IsWindowVisible(ime_ui);

    logger::LogFormat(
        logger::Level::Info,
        L"HostCapability: class=%ls static=0x%08lX dynamic=0x%08lX "
        L"transitory=%d ime_ui=%p ime_ui_visible=%d fake_bs=%d",
        GetClassNameOrEmpty(focus_hwnd).c_str(),
        status_static, status_dynamic,
        (status_static & TS_SS_TRANSITORY) ? 1 : 0,
        ime_ui, ime_ui_visible ? 1 : 0,
        IsFakeBackspaceApp() ? 1 : 0);
}

HRESULT VietnameseIME::StartComposition(
    TfEditCookie ec, ITfContext* pic, ITfRange* range,
    bool allow_live_range_fallback) {
    if (IsSecureInputContext()) {
        ClearSensitiveState(false);
        return E_FAIL;
    }
    if (!range) return E_INVALIDARG;
    // One composition at a time. Started over an open one, the old one was
    // released without being ended and its sinks' cookies written over,
    // leaving sink registrations that hold this object alive. Every caller
    // ends the old one first; this makes a caller that forgets fail loudly.
    if (active_composition_) {
        logger::Log(logger::Level::Warning,
                    L"StartComposition: a composition is already open; refused");
        return E_UNEXPECTED;
    }
    pending_commit_caret_policy_ = CommitCaretPolicy::MoveToCompositionEnd;
    mouse_commit_pending_ = false;
    composition_placed_ = false;
    page_composition_.Reset();
    composition_text_lost_ = false;
    text_before_word_from_page_ = false;
    page_text_before_word_.reset();

    LogHostCompositionCapability(pic);

    ComPtr<ITfContextComposition> context_comp;
    HRESULT hr = pic->QueryInterface(IID_ITfContextComposition, reinterpret_cast<void**>(context_comp.GetAddressOf()));
    logger::LogFormat(logger::Level::Info, L"StartComposition: QueryInterface(IID_ITfContextComposition) returned hr = 0x%08X", hr);
    if (FAILED(hr)) return hr;
    
    ComPtr<ITfRange> cloned_range;
    hr = range->Clone(cloned_range.GetAddressOf());
    logger::LogFormat(logger::Level::Info, L"StartComposition: range->Clone returned hr = 0x%08X", hr);
    const bool use_live_range = FAILED(hr) && allow_live_range_fallback &&
                                IsTelegramProcess();
    if (FAILED(hr) && !use_live_range) return hr;
    ITfRange* const composition_range =
        use_live_range ? range : cloned_range.Get();

    hr = context_comp->StartComposition(
        ec, composition_range, static_cast<ITfCompositionSink*>(this),
        active_composition_.ReleaseAndGetAddressOf());
    logger::LogFormat(
        logger::Level::Info,
        L"StartComposition: context_comp->StartComposition returned hr = 0x%08X, live_range=%d, active=%d",
        hr, use_live_range ? 1 : 0, active_composition_ ? 1 : 0);
    if (SUCCEEDED(hr) && !active_composition_) {
        logger::Log(logger::Level::Warning,
                    L"StartComposition: host accepted request without creating a composition");
        return E_FAIL;
    }
    
    if (SUCCEEDED(hr)) {
        ++composition_serial_;
        HWND target = GetBestFocusWindow();
        if (target) {
            if (active_subclassed_hwnd_) {
                ::RemoveWindowSubclass(active_subclassed_hwnd_, MouseHookSubclassProc, 0x2026);
                active_subclassed_hwnd_ = nullptr;
            }
            if (::SetWindowSubclass(target, MouseHookSubclassProc, 0x2026, reinterpret_cast<DWORD_PTR>(this))) {
                active_subclassed_hwnd_ = target;
                logger::LogFormat(logger::Level::Info, L"StartComposition: Subclassed focus window 0x%p to monitor mouse clicks", target);
            } else {
                logger::LogFormat(logger::Level::Warning, L"StartComposition: SetWindowSubclass failed for HWND 0x%p", target);
            }

            HWND root = ::GetAncestor(target, GA_ROOT);
            if (root && root != target) {
                if (active_subclassed_root_hwnd_) {
                    ::RemoveWindowSubclass(active_subclassed_root_hwnd_, MouseHookSubclassProc, 0x2027);
                    active_subclassed_root_hwnd_ = nullptr;
                }
                if (::SetWindowSubclass(root, MouseHookSubclassProc, 0x2027, reinterpret_cast<DWORD_PTR>(this))) {
                    active_subclassed_root_hwnd_ = root;
                    logger::LogFormat(logger::Level::Info, L"StartComposition: Subclassed root window 0x%p to monitor mouse clicks", root);
                } else {
                    logger::LogFormat(logger::Level::Warning, L"StartComposition: SetWindowSubclass failed for Root HWND 0x%p", root);
                }
            }
        }

        g_ime_instance = this;
        if (!g_msg_hook) {
            g_msg_hook = ::SetWindowsHookExW(WH_GETMESSAGE, GetMessageHookProc, nullptr, ::GetCurrentThreadId());
            if (g_msg_hook) {
                logger::Log(logger::Level::Info, L"StartComposition: Thread-local GetMessage hook installed");
            } else {
                logger::LogFormat(logger::Level::Warning, L"StartComposition: SetWindowsHookExW(WH_GETMESSAGE) failed, error = %u", ::GetLastError());
            }
        }
        if (!g_call_wnd_hook) {
            g_call_wnd_hook = ::SetWindowsHookExW(WH_CALLWNDPROC, CallWndProc, nullptr, ::GetCurrentThreadId());
            if (g_call_wnd_hook) {
                logger::Log(logger::Level::Info, L"StartComposition: Thread-local CallWndProc hook installed");
            } else {
                logger::LogFormat(logger::Level::Warning, L"StartComposition: SetWindowsHookExW(WH_CALLWNDPROC) failed, error = %u", ::GetLastError());
            }
        }
        if (!g_mouse_hook) {
            g_mouse_hook = ::SetWindowsHookExW(WH_MOUSE, MouseHookProc, nullptr, ::GetCurrentThreadId());
            if (g_mouse_hook) {
                logger::Log(logger::Level::Info, L"StartComposition: Thread-local Mouse hook installed");
            } else {
                logger::LogFormat(logger::Level::Warning, L"StartComposition: SetWindowsHookExW(WH_MOUSE) failed, error = %u", ::GetLastError());
            }
        }

        // Advise text edit sink to monitor caret/selection changes during active composition
        ComPtr<ITfSource> source;
        if (SUCCEEDED(pic->QueryInterface(IID_ITfSource, reinterpret_cast<void**>(source.GetAddressOf())))) {
            HRESULT hrSink = source->AdviseSink(IID_ITfTextEditSink, static_cast<ITfTextEditSink*>(this), &text_edit_cookie_);
            if (SUCCEEDED(hrSink)) {
                selection_context_ = ComPtr<ITfContext>(pic);
                logger::LogFormat(logger::Level::Info, L"StartComposition: AdviseSink(ITfTextEditSink) returned cookie = %u", text_edit_cookie_);
            } else {
                logger::LogFormat(logger::Level::Warning, L"StartComposition: AdviseSink(ITfTextEditSink) failed, hr = 0x%08X", hrSink);
            }
        }

        ComPtr<ITfMouseTracker> mouse_tracker;
        if (SUCCEEDED(pic->QueryInterface(IID_ITfMouseTracker, reinterpret_cast<void**>(mouse_tracker.GetAddressOf())))) {
            // Advise mouse sink on the entire document to capture clicks anywhere in the text box
            ComPtr<ITfRange> entire_range;
            if (SUCCEEDED(pic->GetStart(ec, entire_range.GetAddressOf())) && entire_range) {
                LONG shifted = 0;
                entire_range->ShiftEnd(ec, 1000000, &shifted, nullptr);
                HRESULT hrMouse = mouse_tracker->AdviseMouseSink(entire_range.Get(), static_cast<ITfMouseSink*>(this), &mouse_cookie_);
                logger::LogFormat(logger::Level::Info, L"StartComposition: AdviseMouseSink (entire range) returned hr = 0x%08X, cookie = %u", hrMouse, mouse_cookie_);
            } else {
                HRESULT hrMouse = mouse_tracker->AdviseMouseSink(cloned_range.Get(), static_cast<ITfMouseSink*>(this), &mouse_cookie_);
                logger::LogFormat(logger::Level::Info, L"StartComposition: AdviseMouseSink (fallback) returned hr = 0x%08X, cookie = %u", hrMouse, mouse_cookie_);
            }
        } else {
            logger::Log(logger::Level::Warning, L"StartComposition: Context does not support ITfMouseTracker");
        }
    }

    return hr;
}

void VietnameseIME::ClearShorthandCaretTransaction() noexcept {
    shorthand_transaction_range_.Reset();
    shorthand_caret_range_.Reset();
    SecureEraseString(shorthand_transaction_original_text_);
    shorthand_caret_transaction_active_ = false;
}

VietnameseIME::ShorthandCaretTransactionResult
VietnameseIME::PrepareShorthandCaretTransaction(
    TfEditCookie ec, ITfContext* context, ITfRange* replacement_range,
    std::wstring_view original_text, size_t caret_offset) {
    ClearShorthandCaretTransaction();
    if (!replacement_range) {
        return ShorthandCaretTransactionResult::MutationRetained;
    }

    ComPtr<ITfContext> resolved_context;
    if (!context && SUCCEEDED(replacement_range->GetContext(
            resolved_context.GetAddressOf()))) {
        context = resolved_context.Get();
    }

    auto restore_original = [&]() {
        const HRESULT text_hr = replacement_range->SetText(
            ec, 0, original_text.data(),
            static_cast<LONG>(original_text.length()));
        ComPtr<ITfRange> end_range;
        HRESULT selection_hr = E_FAIL;
        if (SUCCEEDED(text_hr) &&
            SUCCEEDED(replacement_range->Clone(end_range.GetAddressOf())) &&
            end_range &&
            SUCCEEDED(end_range->Collapse(ec, TF_ANCHOR_END))) {
            TF_SELECTION selection{};
            selection.range = end_range.Get();
            selection.style.ase = TF_AE_NONE;
            selection.style.fInterimChar = FALSE;
            selection_hr = context
                ? context->SetSelection(ec, 1, &selection)
                : E_POINTER;
        }
        return SUCCEEDED(text_hr);
    };

    if (!context ||
        caret_offset > static_cast<size_t>((std::numeric_limits<LONG>::max)()) ||
        original_text.length() >
            static_cast<size_t>((std::numeric_limits<LONG>::max)())) {
        const bool rolled_back = restore_original();
        ClearShorthandCaretTransaction();
        return rolled_back
            ? ShorthandCaretTransactionResult::RolledBack
            : ShorthandCaretTransactionResult::MutationRetained;
    }

    HRESULT hr = replacement_range->Clone(
        shorthand_transaction_range_.GetAddressOf());
    if (SUCCEEDED(hr) && shorthand_transaction_range_) {
        hr = shorthand_transaction_range_->SetGravity(
            ec, TF_GRAVITY_BACKWARD, TF_GRAVITY_BACKWARD);
    }
    if (SUCCEEDED(hr)) {
        hr = replacement_range->Clone(
            shorthand_caret_range_.GetAddressOf());
    }
    if (SUCCEEDED(hr) && shorthand_caret_range_) {
        hr = shorthand_caret_range_->Collapse(ec, TF_ANCHOR_START);
    }
    LONG shifted = 0;
    if (SUCCEEDED(hr)) {
        const LONG delta = static_cast<LONG>(caret_offset);
        hr = shorthand_caret_range_->ShiftStart(
            ec, delta, &shifted, nullptr);
        if (SUCCEEDED(hr) && shifted != delta) {
            hr = E_FAIL;
        }
    }
    if (SUCCEEDED(hr)) {
        hr = shorthand_caret_range_->ShiftEnd(ec, 0, &shifted, nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = shorthand_caret_range_->SetGravity(
            ec, TF_GRAVITY_BACKWARD, TF_GRAVITY_BACKWARD);
    }

    ComPtr<ITfRange> end_range;
    if (SUCCEEDED(hr)) {
        hr = replacement_range->Clone(end_range.GetAddressOf());
    }
    if (SUCCEEDED(hr) && end_range) {
        hr = end_range->Collapse(ec, TF_ANCHOR_END);
    }

    if (SUCCEEDED(hr)) {
        TF_SELECTION selection{};
        selection.range = shorthand_caret_range_.Get();
        selection.style.ase = TF_AE_NONE;
        selection.style.fInterimChar = FALSE;
        hr = context->SetSelection(ec, 1, &selection);
    }
    if (SUCCEEDED(hr)) {
        TF_SELECTION selection{};
        selection.range = end_range.Get();
        selection.style.ase = TF_AE_NONE;
        selection.style.fInterimChar = FALSE;
        hr = context->SetSelection(ec, 1, &selection);
    }

    if (FAILED(hr)) {
        const bool rolled_back = restore_original();
        logger::LogFormat(
            logger::Level::Warning,
            L"Shorthand caret transaction prepare failed: hr=0x%08X, rollback=%d",
            hr, rolled_back ? 1 : 0);
        ClearShorthandCaretTransaction();
        return rolled_back
            ? ShorthandCaretTransactionResult::RolledBack
            : ShorthandCaretTransactionResult::MutationRetained;
    }

    shorthand_transaction_original_text_.assign(original_text);
    shorthand_caret_transaction_active_ = true;
    return ShorthandCaretTransactionResult::Prepared;
}

VietnameseIME::ShorthandCaretTransactionResult
VietnameseIME::FinalizeShorthandCaretTransaction(
    TfEditCookie ec, ITfContext* context) {
    if (!shorthand_caret_transaction_active_) {
        return ShorthandCaretTransactionResult::Applied;
    }
    if (!shorthand_transaction_range_ || !shorthand_caret_range_) {
        ClearShorthandCaretTransaction();
        return ShorthandCaretTransactionResult::MutationRetained;
    }

    ComPtr<ITfContext> resolved_context;
    if (!context && SUCCEEDED(shorthand_transaction_range_->GetContext(
            resolved_context.GetAddressOf()))) {
        context = resolved_context.Get();
    }
    if (!context) {
        ClearShorthandCaretTransaction();
        return ShorthandCaretTransactionResult::MutationRetained;
    }

    TF_SELECTION fallback_selection{};
    ULONG fallback_fetched = 0;
    ComPtr<ITfRange> fallback_range;
    HRESULT fallback_hr = context->GetSelection(
        ec, TF_DEFAULT_SELECTION, 1,
        &fallback_selection, &fallback_fetched);
    if (SUCCEEDED(fallback_hr) && fallback_fetched == 1 &&
        fallback_selection.range) {
        fallback_range.Attach(fallback_selection.range);
        fallback_hr = fallback_range->SetGravity(
            ec, TF_GRAVITY_FORWARD, TF_GRAVITY_FORWARD);
    } else if (fallback_selection.range) {
        fallback_selection.range->Release();
    }

    TF_SELECTION caret_selection{};
    caret_selection.range = shorthand_caret_range_.Get();
    caret_selection.style.ase = TF_AE_NONE;
    caret_selection.style.fInterimChar = FALSE;
    const HRESULT caret_hr = context->SetSelection(
        ec, 1, &caret_selection);
    if (SUCCEEDED(caret_hr)) {
        ClearShorthandCaretTransaction();
        return ShorthandCaretTransactionResult::Applied;
    }

    const HRESULT rollback_text_hr = shorthand_transaction_range_->SetText(
        ec, 0, shorthand_transaction_original_text_.c_str(),
        static_cast<LONG>(shorthand_transaction_original_text_.length()));
    HRESULT rollback_selection_hr = E_FAIL;
    if (SUCCEEDED(rollback_text_hr) && SUCCEEDED(fallback_hr) &&
        fallback_range) {
        TF_SELECTION selection{};
        selection.range = fallback_range.Get();
        selection.style.ase = TF_AE_NONE;
        selection.style.fInterimChar = FALSE;
        rollback_selection_hr = context->SetSelection(ec, 1, &selection);
    }
    const bool rolled_back = SUCCEEDED(rollback_text_hr);
    logger::LogFormat(
        logger::Level::Warning,
        L"Shorthand caret transaction finalize failed: caret=0x%08X, rollback_text=0x%08X, rollback_selection=0x%08X, rollback=%d",
        caret_hr, rollback_text_hr, rollback_selection_hr,
        rolled_back ? 1 : 0);
    ClearShorthandCaretTransaction();
    return rolled_back
        ? ShorthandCaretTransactionResult::RolledBack
        : ShorthandCaretTransactionResult::MutationRetained;
}

VietnameseIME::AppliedCompositionTransform
VietnameseIME::ApplyCompositionCommitTransforms(
    TfEditCookie ec, ITfContext* pic, wchar_t delimiter,
    bool allow_cursor, const QueuedCommitInput* queued) {
    AppliedCompositionTransform applied;
    if (!active_composition_) {
        return applied;
    }
    const bool secure_input = IsSecureInputContext();
    // The settings as last loaded, as the direct-inline commit reads them.
    // Reading the registry here cost about 0.9 ms on every Space in RichEdit;
    // the key that commits has already been through CheckAndReloadConfig.
    ClearShorthandCaretTransaction();

    ComPtr<ITfRange> commit_range;
    if (SUCCEEDED(active_composition_->GetRange(
            commit_range.GetAddressOf())) && commit_range) {
        wchar_t commit_buf[256] = {0};
        ULONG commit_fetched = 0;
        if (SUCCEEDED(commit_range->GetText(
                ec, 0, commit_buf, 255, &commit_fetched)) &&
            commit_fetched > 0) {
            std::wstring commit_text(commit_buf, commit_fetched);
            bool shorthand_matched = false;

            if (!secure_input && enable_shorthand_) {
                RefreshShorthandRulesIfChanged();
                auto expanded = LookUpShorthand(
                    commit_text, allow_cursor && !IsExcelApp());
                shorthand_matched = expanded &&
                    (expanded->text != commit_text ||
                     expanded->HasSelection());
                if (shorthand_matched) {
                    const HRESULT hr = commit_range->SetText(
                        ec, 0, expanded->text.c_str(),
                        static_cast<LONG>(expanded->text.length()));
                    if (SUCCEEDED(hr)) {
                        bool keep_mutation = true;
                        if (expanded->HasSelection()) {
                            ComPtr<ITfContext> context;
                            const HRESULT context_hr = commit_range->GetContext(
                                context.GetAddressOf());
                            const ShorthandCaretTransactionResult prepared =
                                PrepareShorthandCaretTransaction(
                                    ec,
                                    SUCCEEDED(context_hr)
                                        ? context.Get()
                                        : nullptr,
                                    commit_range.Get(), commit_text,
                                    *expanded->selection_start);
                            keep_mutation = prepared !=
                                ShorthandCaretTransactionResult::RolledBack;
                        }
                        if (keep_mutation) {
                            applied.transform_kind = CommitUndoEntry::TransformKind::
                                ShorthandExpansion;
                            commit_text = expanded->text;
                        } else {
                            shorthand_matched = false;
                        }
                    } else {
                        shorthand_matched = false;
                    }
                }
                if (expanded) {
                    SecureEraseString(expanded->text);
                }
            }

            if (!shorthand_matched) {
                std::wstring raw = engine_.GetRawString();
                std::wstring pre_speller =
                    engine_.GetPreCorrectionDisplayString();
                bool keeps_typed_spelling = engine_.KeepsTypedSpelling();
                // A queued commit whose engine was cleared before it ran: the
                // word is judged from what the engine held when it was queued,
                // as long as that is still the word in the document.
                if (raw.empty() && queued && !queued->raw.empty() &&
                    queued->display == commit_text) {
                    raw.assign(queued->raw);
                    pre_speller.assign(queued->pre_speller);
                    keeps_typed_spelling = queued->keeps_typed_spelling;
                }
                std::wstring previous_token;
                const bool commit_is_readable =
                    !secure_input && delimiter == L' ' && !IsExcelApp() &&
                    !IsInkscapeApp() && !IsFakeBackspaceApp();
                const bool fuzzy_enabled =
                    commit_is_readable && enable_fuzzy_input_;
                // The corrector reads the previous token as well now, so the
                // read is no longer Fuzzy Input's alone - but rewriting that
                // token still is, and so is the flag that turns Fuzzy Input on.
                const bool wants_previous =
                    commit_is_readable && WantsPreviousToken();
                if (wants_previous) {
                    previous_token = ReadImmediatePreviousTokenFromTsf(
                        ec, commit_range.Get(), commit_text);
                }
                core::CommitTransformDecision decision =
                    core::DecideCommitTransform({
                        raw,
                        commit_text,
                        engine_.GetInputMethod(),
                        engine_.GetCorrectionLevel(),
                        delimiter,
                        enable_auto_word_segmentation_,
                        secure_input,
                        false,
                        fuzzy_enabled,
                        fuzzy_input_flags_,
                        previous_token,
                        fuzzy_enabled && !previous_token.empty() && pic &&
                            !IsTelegramProcess(),
                        pre_speller,
                        engine_.GetNewStyleTonePlacement(),
                        keeps_typed_spelling,
                        engine_.GetEnglishProtectionLevel(),
                        engine_.GetSmartContextProtection(),
                        engine_.GetUnderscoreAsSeparator(),
                    });
                if (decision.RequiresRewrite()) {
                    bool rewrite_succeeded = false;
                    if (decision.rewrite_scope ==
                        core::CommitRewriteScope::CurrentToken) {
                        const HRESULT hr = commit_range->SetText(
                            ec, 0, decision.text.c_str(),
                            static_cast<LONG>(decision.text.length()));
                        rewrite_succeeded = SUCCEEDED(hr);
                    } else if (pic && !previous_token.empty()) {
                        const auto pair_plan =
                            core::BuildCompositionPairRewritePlan(
                                decision, previous_token, commit_text);
                        if (pair_plan) {
                            ComPtr<ITfRange> pair_range;
                            if (SUCCEEDED(pic->GetStart(ec, pair_range.GetAddressOf())) && pair_range) {
                                if (FAILED(pair_range->ShiftEndToRange(ec, commit_range.Get(), TF_ANCHOR_END)) ||
                                    FAILED(pair_range->ShiftStartToRange(ec, commit_range.Get(), TF_ANCHOR_START))) {
                                    pair_range.Reset();
                                }
                            }
                            if (!pair_range) {
                                (void)commit_range->Clone(pair_range.GetAddressOf());
                            }
                            if (pair_range) {
                                LONG shifted_start = 0;
                                const LONG source_prefix_length =
                                    static_cast<LONG>(
                                        pair_plan->source_previous.length() +
                                        1);
                                HRESULT pair_hr = pair_range->ShiftStart(
                                    ec, -source_prefix_length,
                                    &shifted_start, nullptr);

                                std::vector<wchar_t> source_buffer(
                                    decision.expected_source.length() + 1,
                                    L'\0');
                                ULONG source_fetched = 0;
                                const HRESULT source_hr =
                                    SUCCEEDED(pair_hr) &&
                                            shifted_start ==
                                                -source_prefix_length
                                        ? pair_range->GetText(
                                              ec, 0, source_buffer.data(),
                                              static_cast<ULONG>(
                                                  decision.expected_source
                                                      .length()),
                                              &source_fetched)
                                        : E_FAIL;
                                const bool source_matches =
                                    SUCCEEDED(source_hr) &&
                                    source_fetched ==
                                        decision.expected_source.length() &&
                                    std::wstring_view(
                                        source_buffer.data(), source_fetched) ==
                                        decision.expected_source;
                                SecureEraseVector(source_buffer);

                                logger::LogFormat(
                                    logger::Level::Info,
                                    L"Fuzzy pair rewrite check: shifted=%d/-%d, matched=%d, hr=0x%08X",
                                    shifted_start, source_prefix_length,
                                    source_matches ? 1 : 0, source_hr);

                                if (source_matches) {
                                    if (active_composition_) {
                                        HRESULT shift_comp_hr =
                                            active_composition_->ShiftStart(
                                                ec, pair_range.Get());
                                        logger::LogFormat(
                                            logger::Level::Info,
                                            L"Fuzzy active_composition_->ShiftStart: hr=0x%08X",
                                            shift_comp_hr);
                                    }
                                    // Replace the verified pair atomically.
                                    // Splitting this into two SetText calls
                                    // lets some TSF hosts invalidate the
                                    // sibling range after the first write.
                                    const HRESULT replace_hr =
                                        pair_range->SetText(
                                            ec, 0, decision.text.data(),
                                            static_cast<LONG>(
                                                decision.text.length()));
                                    logger::LogFormat(
                                        logger::Level::Info,
                                        L"Fuzzy pair SetText: hr=0x%08X",
                                        replace_hr);
                                    rewrite_succeeded = SUCCEEDED(replace_hr);
                                    if (rewrite_succeeded) {
                                        applied.committed_range =
                                            std::move(pair_range);
                                    }
                                }
                            }
                        }
                    }
                    if (rewrite_succeeded) {
                        applied.transform_kind = decision.transform_kind;
                        applied.original_text = decision.undo_text;
                        applied.display_text = decision.text;
                    }
                }
                SecureEraseString(decision.text);
                SecureEraseString(decision.expected_source);
                SecureEraseString(decision.undo_text);
                SecureEraseString(previous_token);
                SecureEraseString(pre_speller);
                SecureEraseString(raw);
            }
            SecureEraseString(commit_text);
        }
        SecureEraseBuffer(commit_buf, std::size(commit_buf));
    }

    if (!secure_input && enable_auto_capitalize_) {
        ComPtr<ITfRange> comp_range;
        // An empty one - its only letter taken back with Backspace - has no
        // first character, and the one read below would be the text after it.
        BOOL no_text = TRUE;
        if (SUCCEEDED(active_composition_->GetRange(comp_range.GetAddressOf())) && comp_range &&
            SUCCEEDED(comp_range->IsEmpty(ec, &no_text)) && !no_text) {
            ComPtr<ITfRange> context_range;
            if (SUCCEEDED(comp_range->Clone(context_range.GetAddressOf())) && context_range) {
                context_range->Collapse(ec, TF_ANCHOR_START);
                LONG shifted = 0;
                context_range->ShiftStart(ec, -20, &shifted, nullptr);
                
                wchar_t buf[32] = {0};
                ULONG fetched = 0;
                if (SUCCEEDED(context_range->GetText(ec, 0, buf, 31, &fetched)) && fetched > 0) {
                    std::wstring preceding_text(buf, fetched);
                    if (HasSentenceBoundaryBeforeCaret(preceding_text)) {
                        // The first character alone is read and rewritten.
                        // Writing the whole composition back cut an expansion
                        // longer than the 255 characters read, and replacing
                        // the whole range moved a {{CURSOR}} placed inside it
                        // back to its start.
                        ComPtr<ITfRange> first_range;
                        if (SUCCEEDED(comp_range->Clone(first_range.GetAddressOf())) &&
                            first_range) {
                            first_range->Collapse(ec, TF_ANCHOR_START);
                            LONG first_shifted = 0;
                            wchar_t first_char = 0;
                            ULONG first_fetched = 0;
                            if (SUCCEEDED(first_range->ShiftEnd(
                                    ec, 1, &first_shifted, nullptr)) &&
                                first_shifted == 1 &&
                                SUCCEEDED(first_range->GetText(
                                    ec, 0, &first_char, 1, &first_fetched)) &&
                                first_fetched == 1) {
                                const wchar_t uppercase_first =
                                    core::rules::ToUpper(first_char);
                                if (NeedsAutoCapitalizeRewrite(
                                        first_char, uppercase_first)) {
                                    first_range->SetText(
                                        ec, 0, &uppercase_first, 1);
                                }
                            }
                            first_char = 0;
                        }
                    }
                    SecureEraseString(preceding_text);
                }
                SecureEraseBuffer(buf, 32);
            }
        }
    }

    return applied;
}

VietnameseIME::DirectCommitTransformDecision
VietnameseIME::BuildDirectCommitTransformDecision(
    std::wstring_view raw_token,
    std::wstring_view display_token,
    std::wstring_view pre_speller_token,
    wchar_t delimiter,
    std::wstring_view previous_token,
    bool allow_previous_token_rewrite,
    bool allow_cursor) {
    ClearShorthandCaretTransaction();
    if (GetFocusedProcessName() == L"anydesk.exe") {
        allow_cursor = false;
    }
    const bool secure_input = IsSecureInputContext();
    std::wstring working_text(display_token);
    bool shorthand_applied = false;
    std::optional<size_t> caret_offset;
    if (!secure_input && enable_shorthand_) {
        RefreshShorthandRulesIfChanged();
        auto expanded = LookUpShorthand(working_text, allow_cursor);
        shorthand_applied = expanded &&
            (expanded->text != working_text || expanded->HasSelection());
        if (shorthand_applied) {
            working_text = expanded->text;
            if (expanded->HasSelection()) {
                caret_offset = expanded->selection_start;
            }
        }
        if (expanded) {
            SecureEraseString(expanded->text);
        }
    }

    core::CommitTransformDecision decision = core::DecideCommitTransform({
        raw_token,
        working_text,
        engine_.GetInputMethod(),
        engine_.GetCorrectionLevel(),
        delimiter,
        enable_auto_word_segmentation_,
        secure_input,
        shorthand_applied,
        enable_fuzzy_input_ && !IsExcelApp() && !IsInkscapeApp() &&
            !IsFakeBackspaceApp(),
        fuzzy_input_flags_,
        previous_token,
        allow_previous_token_rewrite && !IsExcelApp() &&
            !IsTelegramProcess(),
        pre_speller_token,
        engine_.GetNewStyleTonePlacement(),
        engine_.KeepsTypedSpelling(),
        engine_.GetEnglishProtectionLevel(),
        engine_.GetSmartContextProtection(),
        engine_.GetUnderscoreAsSeparator(),
    });
    if (shorthand_applied) {
        // The pure request sees the expanded text, while the host still owns
        // the original current-token display span.
        decision.expected_source.assign(display_token);
        decision.rewrite_scope = core::CommitRewriteScope::CurrentToken;
    }
    if (caret_offset && decision.text != working_text) {
        caret_offset.reset();
    }
    SecureEraseString(working_text);
    return DirectCommitTransformDecision{
        std::move(decision), caret_offset};
}

HRESULT VietnameseIME::EndComposition(
    TfEditCookie ec, bool apply_commit_transforms) {
    if (!active_composition_) return S_OK;
    if (composition_text_lost_) {
        // Its word is gone from the page, and is not written back.
        return AbortComposition(ec);
    }

    if (apply_commit_transforms) {
        // This path has no post-commit transaction owner. CURSOR therefore
        // fails closed; explicit keyboard commits finalize it themselves.
        (void)ApplyCompositionCommitTransforms(
            ec, nullptr, L'\0', false);
    }

    // The commit source owns the caret policy. Internal SetText transforms can
    // move the host selection transiently and must not be mistaken for a click.
    const CommitCaretPolicy caret_policy = pending_commit_caret_policy_;

    // The composition is held here, and the document it lives in read now, so
    // both are still to hand once TSF has ended it (as AbortComposition does).
    ComPtr<ITfComposition> composition = active_composition_;
    ComPtr<ITfContext> composition_context;
    {
        ComPtr<ITfRange> comp_range;
        if (SUCCEEDED(composition->GetRange(comp_range.GetAddressOf())) && comp_range) {
            comp_range->GetContext(composition_context.GetAddressOf());
        }
    }

    if (ShouldMoveCommitCaretToCompositionEnd(caret_policy)) {
        // Keyboard commits finalize at the composition end. Mouse-triggered
        // commits preserve the host's newly positioned caret instead.
        ComPtr<ITfRange> final_comp_range;
        if (SUCCEEDED(composition->GetRange(final_comp_range.GetAddressOf())) && final_comp_range) {
            ComPtr<ITfContext> context;
            if (SUCCEEDED(final_comp_range->GetContext(context.GetAddressOf())) && context) {
                ComPtr<ITfRange> caret_range;
                if (SUCCEEDED(final_comp_range->Clone(caret_range.GetAddressOf())) && caret_range) {
                    caret_range->Collapse(ec, TF_ANCHOR_END);

                    TF_SELECTION sel;
                    sel.range = caret_range.Get();
                    sel.style.ase = TF_AE_NONE;
                    sel.style.fInterimChar = FALSE;
                    HRESULT hrSel = context->SetSelection(ec, 1, &sel);
                    logger::LogFormat(logger::Level::Info, L"EndComposition: SetSelection to composition end returned hr = 0x%08X", hrSel);
                }
            }
        }
    }

    HRESULT hr = composition->EndComposition(ec);
    if (FAILED(hr)) {
        // TSF still has the composition - a session holding only a read lock
        // cannot end one. Forgetting it here would leave it open in the
        // document with nothing tracking it, and its own termination later
        // would be taken for whichever composition came after. Kept, it ends
        // with the next edit session that can write.
        logger::LogFormat(logger::Level::Warning,
            L"EndComposition: TSF kept the composition, hr = 0x%08X", hr);
        return hr;
    }

    // Unadvise Mouse Sink
    if (mouse_cookie_ != 0) {
        if (composition_context) {
            ComPtr<ITfMouseTracker> mouse_tracker;
            if (SUCCEEDED(composition_context->QueryInterface(IID_ITfMouseTracker, reinterpret_cast<void**>(mouse_tracker.GetAddressOf())))) {
                HRESULT hrMouse = mouse_tracker->UnadviseMouseSink(mouse_cookie_);
                logger::LogFormat(logger::Level::Info, L"EndComposition: UnadviseMouseSink returned hr = 0x%08X", hrMouse);
            }
        }
        mouse_cookie_ = 0;
    }

    if (active_subclassed_hwnd_ != nullptr) {
        ::RemoveWindowSubclass(active_subclassed_hwnd_, MouseHookSubclassProc, 0x2026);
        logger::LogFormat(logger::Level::Info, L"EndComposition: Removed MouseHookSubclassProc subclass from HWND 0x%p", active_subclassed_hwnd_);
        active_subclassed_hwnd_ = nullptr;
    }
    if (active_subclassed_root_hwnd_ != nullptr) {
        ::RemoveWindowSubclass(active_subclassed_root_hwnd_, MouseHookSubclassProc, 0x2027);
        logger::LogFormat(logger::Level::Info, L"EndComposition: Removed MouseHookSubclassProc subclass from Root HWND 0x%p", active_subclassed_root_hwnd_);
        active_subclassed_root_hwnd_ = nullptr;
    }

    RemoveThreadCompositionHooks();

    UnadviseSelectionSink();

    if (IsExcelApp() &&
        excel_formula_state_ == core::ExcelFormulaSessionState::QuotedText) {
        excel_quote_chars_ += engine_.GetDisplayString().length();
        logger::LogFormat(logger::Level::Info, L"EndComposition (Excel QuotedText): added %zu chars, total quote_chars=%zu",
                          engine_.GetDisplayString().length(), excel_quote_chars_);
    }
    active_composition_.Reset();
    ClearSensitiveState(false);
    return hr;
}

HRESULT VietnameseIME::AbortComposition(TfEditCookie ec, bool clear_text) {
    if (!active_composition_) {
        return S_OK;
    }

    HRESULT hrClearText = S_OK;
    HRESULT hrMouse = S_OK;
    HRESULT hrEnd = S_OK;
    ComPtr<ITfRange> comp_range;
    ComPtr<ITfContext> context;
    ComPtr<ITfComposition> composition = active_composition_;
    hrClearText = composition->GetRange(comp_range.GetAddressOf());
    if (SUCCEEDED(hrClearText) && comp_range) {
        hrClearText = clear_text
            ? comp_range->SetText(ec, 0, L"", 0)
            : S_OK;
        comp_range->GetContext(context.GetAddressOf());
    } else if (SUCCEEDED(hrClearText)) {
        hrClearText = E_POINTER;
    }
    if (!context && selection_context_) {
        context = selection_context_;
    }

    // End the same COM object that was captured before the termination
    // callback can reset active_composition_.  Do not tear down lifecycle
    // resources while TSF still reports an active composition.
    hrEnd = composition->EndComposition(ec);
    const bool composition_end_succeeded = SUCCEEDED(hrEnd);
    bool sink_cleanup_attempted = false;
    bool sink_cleanup_succeeded = mouse_cookie_ == 0;

    if (composition_end_succeeded) {
        if (mouse_cookie_ != 0) {
            sink_cleanup_attempted = true;
            if (context) {
                ComPtr<ITfMouseTracker> mouse_tracker;
                if (SUCCEEDED(context->QueryInterface(
                        IID_ITfMouseTracker,
                        reinterpret_cast<void**>(mouse_tracker.GetAddressOf()))) &&
                    mouse_tracker) {
                    hrMouse = mouse_tracker->UnadviseMouseSink(mouse_cookie_);
                } else {
                    hrMouse = E_NOINTERFACE;
                }
            } else {
                hrMouse = E_FAIL;
            }
            mouse_cookie_ = 0;
            sink_cleanup_succeeded = SUCCEEDED(hrMouse);
        }

        if (active_subclassed_hwnd_ != nullptr) {
            ::RemoveWindowSubclass(active_subclassed_hwnd_, MouseHookSubclassProc, 0x2026);
            active_subclassed_hwnd_ = nullptr;
        }
        if (active_subclassed_root_hwnd_ != nullptr) {
            ::RemoveWindowSubclass(active_subclassed_root_hwnd_, MouseHookSubclassProc, 0x2027);
            active_subclassed_root_hwnd_ = nullptr;
        }

        RemoveThreadCompositionHooks();

        UnadviseSelectionSink();

        // EndComposition succeeded, so releasing a callback that did not
        // clear the member is now lifecycle-safe.
        active_composition_.Reset();
        ClearSensitiveState(false);
    }

    const bool active_cleared = composition_end_succeeded && !HasActiveComposition();
    const bool document_cleanup_succeeded =
        IsCommitUndoDocumentCleanupSuccessful(
            SUCCEEDED(hrClearText), SUCCEEDED(hrEnd), active_cleared);
    logger::LogFormat(
        !clear_text && document_cleanup_succeeded
            ? logger::Level::Info
            : logger::Level::Warning,
        L"AbortComposition: clear_text=%d, clear_hr=0x%08X, mouse_hr=0x%08X, end_hr=0x%08X, active_cleared=%s, "
        L"document_cleanup=%s, sink_attempted=%s, sink_cleanup=%s, "
        L"text_edit_cookie=%u, mouse_cookie=%u",
        clear_text ? 1 : 0, hrClearText, hrMouse, hrEnd,
        active_cleared ? L"TRUE" : L"FALSE",
        document_cleanup_succeeded ? L"TRUE" : L"FALSE",
        sink_cleanup_attempted ? L"TRUE" : L"FALSE",
        sink_cleanup_succeeded ? L"TRUE" : L"FALSE",
        text_edit_cookie_, mouse_cookie_);
    if (!composition_end_succeeded) {
        logger::LogFormat(
            logger::Level::Warning,
            L"AbortComposition: EndComposition failed; retaining active TSF lifecycle, hr=0x%08X",
            hrEnd);
    } else if (sink_cleanup_attempted && !sink_cleanup_succeeded) {
        logger::LogFormat(
            logger::Level::Warning,
            L"AbortComposition: mouse sink teardown failed, hr=0x%08X, document_cleanup=%s",
            hrMouse, document_cleanup_succeeded ? L"TRUE" : L"FALSE");
    }
    if (document_cleanup_succeeded) {
        return S_OK;
    }
    if (FAILED(hrClearText)) {
        return hrClearText;
    }
    if (FAILED(hrEnd)) {
        return hrEnd;
    }
    return E_FAIL;
}

HRESULT VietnameseIME::UpdateCompositionText(TfEditCookie ec, ITfContext* pic, ITfRange* range, const std::wstring& text) {
    if (IsSecureInputContext()) {
        ClearSensitiveState(false);
        return E_FAIL;
    }
    logger::LogFormat(logger::Level::Info, L"UpdateCompositionText called: text_length = %zu", text.length());
    if (!active_composition_) {
        logger::Log(logger::Level::Error, L"UpdateCompositionText: active_composition_ is null");
        return E_FAIL;
    }
    
    ComPtr<ITfRange> comp_range;
    HRESULT hr = active_composition_->GetRange(comp_range.GetAddressOf());
    logger::LogFormat(logger::Level::Info, L"UpdateCompositionText: active_composition_->GetRange returned hr = 0x%08X", hr);
    if (FAILED(hr)) return hr;
    
    hr = comp_range->SetText(ec, 0, text.c_str(), static_cast<LONG>(text.length()));
    logger::LogFormat(logger::Level::Info, L"UpdateCompositionText: comp_range->SetText returned hr = 0x%08X", hr);
    if (FAILED(hr)) return hr;
    if (composition_text_lost_) {
        // Something else is in it now, and the page has that.
        composition_text_lost_ = false;
        page_composition_.Reset();
        text_before_word_from_page_ = true;
        page_text_before_word_.reset();
    }
    
    if (display_attribute_atom_ != 0 && !IsInkscapeApp()) {
        ComPtr<ITfProperty> prop;
        if (SUCCEEDED(pic->GetProperty(GUID_PROP_ATTRIBUTE, prop.GetAddressOf()))) {
            VARIANT var;
            var.vt = VT_I4;
            var.lVal = static_cast<LONG>(display_attribute_atom_);
            HRESULT hrProp = prop->SetValue(ec, comp_range.Get(), &var);
            logger::LogFormat(logger::Level::Info, L"UpdateCompositionText: prop->SetValue returned hr = 0x%08X", hrProp);
        } else {
            logger::Log(logger::Level::Warning, L"UpdateCompositionText: GetProperty(GUID_PROP_ATTRIBUTE) failed");
        }
    } else if (display_attribute_atom_ == 0) {
        logger::Log(logger::Level::Warning, L"UpdateCompositionText: display_attribute_atom_ is 0");
    }
    
    ComPtr<ITfRange> end_range;
    hr = comp_range->Clone(end_range.GetAddressOf());
    if (SUCCEEDED(hr)) {
        end_range->Collapse(ec, TF_ANCHOR_END);
        TF_SELECTION sel;
        sel.range = end_range.Get();
        sel.style.ase = TF_AE_NONE;
        sel.style.fInterimChar = FALSE;
        HRESULT hrSetSel = pic->SetSelection(ec, 1, &sel);
        logger::LogFormat(logger::Level::Info, L"UpdateCompositionText: pic->SetSelection (caret update) returned hr = 0x%08X", hrSetSel);
    } else {
        logger::LogFormat(logger::Level::Warning, L"UpdateCompositionText: Clone returned hr = 0x%08X", hr);
    }

    // The box, if there is one, appears once there is text to put in it, which
    // is here and not at StartComposition - sampling it there found it hidden
    // in a host that shows it and in a host that does not, which said nothing.
    // Silent unless it is actually up, so a host that renders its own
    // composition writes nothing at all.
    NoteImeUiWindowIfVisible();
    NoteCompositionPlacement(ec, pic, range);

    return S_OK;
}

void VietnameseIME::CommitCompositionAsync(ITfContext* pic, WORD replay_vk) {
    if (!active_composition_ || !pic) return;
    
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::Commit, L'\0', nullptr, replay_vk));
    if (session) {
        session->SnapshotQueuedCommitInput();
        HRESULT hr = 0;
        pic->RequestEditSession(client_id_, session.Get(), TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
    }
}

bool VietnameseIME::FinishCompositionAsShown(ITfContext* pic) {
    if (!active_composition_ || !pic) {
        return false;
    }
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic, EditAction::FinishCompositionAsShown));
    if (!session) {
        return false;
    }
    HRESULT hr = E_FAIL;
    const HRESULT hr_req = pic->RequestEditSession(
        client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
    if (SUCCEEDED(hr_req) && SUCCEEDED(hr) && session->action_succeeded()) {
        return true;
    }
    // Refused now, so queued for as soon as the host allows an edit - which
    // is before the next key in every host measured.
    logger::LogFormat(logger::Level::Warning,
        L"FinishCompositionAsShown: sync refused (hrReq = 0x%08X, hr = 0x%08X), queued",
        hr_req, hr);
    hr = E_FAIL;
    pic->RequestEditSession(
        client_id_, session.Get(), TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
    return false;
}

void VietnameseIME::QueueFinishCompositionAsShown() {
    if (!active_composition_) {
        return;
    }
    // The composition's own document, which may not be the one being looked
    // at: the focus has just moved into a password field.
    ComPtr<ITfRange> range;
    ComPtr<ITfContext> owner;
    if (FAILED(active_composition_->GetRange(range.GetAddressOf())) || !range ||
        FAILED(range->GetContext(owner.GetAddressOf())) || !owner) {
        return;
    }
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, owner.Get(), EditAction::FinishCompositionAsShown));
    if (!session) {
        return;
    }
    HRESULT hr = E_FAIL;
    const HRESULT hr_req = owner->RequestEditSession(
        client_id_, session.Get(), TF_ES_ASYNC | TF_ES_READWRITE, &hr);
    logger::LogFormat(logger::Level::Info,
        L"QueueFinishCompositionAsShown: hrReq = 0x%08X, hr = 0x%08X",
        hr_req, hr);
}

bool VietnameseIME::CommitCompositionSync(
    ITfContext* pic,
    WORD replay_vk,
    wchar_t host_owned_commit_delimiter) {
    if (!active_composition_ || !pic) return false;

    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic, EditAction::Commit, L'\0', nullptr, replay_vk,
        host_owned_commit_delimiter));
    if (!session) {
        return false;
    }
    HRESULT hr = E_FAIL;
    HRESULT hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
    if (vn_ime::IsEditSessionAccepted(hrReq, hr)) {
        return true;
    }
    logger::LogFormat(logger::Level::Warning, L"CommitCompositionSync: Sync request failed (hrReq = 0x%08X, hr = 0x%08X), falling back to async", hrReq, hr);
    session->SnapshotQueuedCommitInput();
    hr = E_FAIL;
    hrReq = pic->RequestEditSession(client_id_, session.Get(), TF_ES_ASYNCDONTCARE | TF_ES_READWRITE, &hr);
    const bool accepted = vn_ime::IsEditSessionAccepted(hrReq, hr);
    if (!accepted) {
        logger::LogFormat(logger::Level::Warning, L"CommitCompositionSync: async request refused too (hrReq = 0x%08X, hr = 0x%08X)", hrReq, hr);
    }
    return accepted;
}

// ITfFunctionProvider methods
STDMETHODIMP VietnameseIME::GetType(GUID* pguid) {
    if (!pguid) return E_INVALIDARG;
    *pguid = CLSID_VietnameseIME;
    return S_OK;
}

STDMETHODIMP VietnameseIME::GetDescription(BSTR* pbstrDesc) {
    if (!pbstrDesc) return E_INVALIDARG;
    *pbstrDesc = SysAllocString(L"Vietnamese IME Function Provider");
    return *pbstrDesc ? S_OK : E_OUTOFMEMORY;
}

// rguid is the function group, which TSF reserves: GUID_NULL. The interface
// asked for is riid. This used to take the interface's IID as the group and
// refuse GUID_NULL as an invalid argument, so nothing could get the function.
STDMETHODIMP VietnameseIME::GetFunction(REFGUID rguid, REFIID riid, IUnknown** ppunk) {
    if (!ppunk) return E_INVALIDARG;
    *ppunk = nullptr;
    if (rguid != GUID_NULL ||
        (riid != IID_ITfFnReconversion && riid != IID_ITfFunction)) {
        return E_NOINTERFACE;
    }
    if (!ExternalReconversionAllowedInHost()) {
        return E_NOINTERFACE;
    }
    return QueryInterface(riid, reinterpret_cast<void**>(ppunk));
}

// ITfFunction methods (base of ITfFnReconversion)
STDMETHODIMP VietnameseIME::GetDisplayName(BSTR* pbstrName) {
    if (!pbstrName) return E_INVALIDARG;
    *pbstrName = SysAllocString(L"Reconversion");
    return *pbstrName ? S_OK : E_OUTOFMEMORY;
}

// ITfFnReconversion methods
STDMETHODIMP VietnameseIME::QueryRange(ITfRange* pRange, ITfRange** ppNewRange, BOOL* pfConvertible) {
    if (!pRange || !pfConvertible) return E_INVALIDARG;
    if (ppNewRange) *ppNewRange = nullptr;
    *pfConvertible = FALSE;
    ComPtr<ITfContext> context;
    HRESULT hr = pRange->GetContext(context.GetAddressOf());
    if (FAILED(hr) || !context) return FAILED(hr) ? hr : E_FAIL;
    if (!ExternalReconversionAllowed(context.Get())) return S_OK;
    if (!EnsureInputScopeForReconversion(context.Get())) return S_OK;
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(this, context.Get(), EditAction::QueryReconversionRange, 0, pRange));
    if (!session) return E_OUTOFMEMORY;
    HRESULT session_hr = S_OK;
    hr = context->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &session_hr);
    if (FAILED(hr) || FAILED(session_hr)) return FAILED(hr) ? hr : session_hr;
    if (!session->is_convertible()) return S_OK;
    *pfConvertible = TRUE;
    if (ppNewRange) {
        *ppNewRange = session->detach_result_range();
    }
    return S_OK;
}

STDMETHODIMP VietnameseIME::GetReconversion(ITfRange* pRange, ITfCandidateList** ppCandList) {
    if (!pRange || !ppCandList) return E_INVALIDARG;
    *ppCandList = nullptr;
    ComPtr<ITfContext> context;
    HRESULT hr = pRange->GetContext(context.GetAddressOf());
    if (FAILED(hr) || !context) return FAILED(hr) ? hr : E_FAIL;
    if (!ExternalReconversionAllowed(context.Get())) return E_FAIL;
    if (!EnsureInputScopeForReconversion(context.Get())) return E_FAIL;
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(this, context.Get(), EditAction::ReadReconversionText, 0, pRange));
    if (!session) return E_OUTOFMEMORY;
    HRESULT session_hr = S_OK;
    hr = context->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READ, &session_hr);
    if (FAILED(hr) || FAILED(session_hr)) return FAILED(hr) ? hr : session_hr;
    if (!session->is_convertible()) return E_FAIL;
    *ppCandList = new (std::nothrow) ReconversionCandidateList(session->get_result_text());
    return *ppCandList ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP VietnameseIME::Reconvert(ITfRange* pRange) {
    if (!pRange || HasActiveComposition()) return E_INVALIDARG;
    ComPtr<ITfContext> context;
    HRESULT hr = pRange->GetContext(context.GetAddressOf());
    if (FAILED(hr) || !context) return FAILED(hr) ? hr : E_FAIL;
    if (!ExternalReconversionAllowed(context.Get())) return E_FAIL;
    if (!EnsureInputScopeForReconversion(context.Get())) return E_INVALIDARG;
    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(this, context.Get(), EditAction::StartReconversion, 0, pRange));
    if (!session) return E_OUTOFMEMORY;
    HRESULT session_hr = S_OK;
    hr = context->RequestEditSession(client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &session_hr);
    if (FAILED(hr) || FAILED(session_hr)) return FAILED(hr) ? hr : session_hr;
    return session->is_convertible() ? S_OK : E_FAIL;
}

// ITfMouseSink methods
STDMETHODIMP VietnameseIME::OnMouseEvent(ULONG uEdge, ULONG uQuadrant, DWORD dwBtnStatus, BOOL* pfEaten) {
    if (!pfEaten) return E_INVALIDARG;
    
    logger::LogFormat(logger::Level::Info, L"OnMouseEvent: uEdge = %u, uQuadrant = %u, dwBtnStatus = 0x%X", uEdge, uQuadrant, dwBtnStatus);

    const bool button_click =
        (dwBtnStatus & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) != 0;
    if (button_click && last_commit_undo_ &&
        ShouldCaptureSmartUndo(*last_commit_undo_)) {
        ClearLastCommitUndo();
    }
    if (button_click) {
        // The caret moved to wherever the user clicked, so the typed-key
        // sentence context no longer describes what precedes it.
        typed_context_.ObserveCaretJump();
    }
    
    if (IsBrowserProcess()) {
        logger::Log(logger::Level::Info, L"OnMouseEvent: Browser process detected, skipping forced commit");
        *pfEaten = FALSE;
        return S_OK;
    }
    
    // If a button click occurred (left, right, or middle mouse button)
    // We should commit the active composition.
    if (button_click) {
        ResetExcelFormulaSession(L"mouse_click");
        if (!mouse_commit_pending_) {
            logger::Log(logger::Level::Info, L"OnMouseEvent: Mouse click detected, committing composition asynchronously");
        
            // We need an ITfContext to commit the composition.
            // We can get the context from the active composition's range.
            if (active_composition_) {
                ComPtr<ITfRange> comp_range;
                if (SUCCEEDED(active_composition_->GetRange(comp_range.GetAddressOf())) && comp_range) {
                    ComPtr<ITfContext> context;
                    if (SUCCEEDED(comp_range->GetContext(context.GetAddressOf())) && context) {
                        pending_commit_caret_policy_ = CommitCaretPolicy::PreserveHostSelection;
                        mouse_commit_pending_ = true;
                        CommitCompositionAsync(context.Get());
                    }
                }
            }
        }
    }
    
    // Always set pfEaten to FALSE so the application handles the click (e.g. moves the caret)
    *pfEaten = FALSE;
    return S_OK;
}

// Key translation helper
wchar_t VietnameseIME::TranslateKey(WPARAM wParam, LPARAM lParam) const {
    wchar_t ch = 0;
    BYTE keyboard_state[256]{};
    const bool num_lock_on =
        (::GetKeyState(VK_NUMLOCK) & 0x0001) != 0;
    if (::GetKeyboardState(keyboard_state)) {
        const UINT scan_code =
            static_cast<UINT>((lParam >> 16) & 0xFF);
        const HKL keyboard_layout = ::GetKeyboardLayout(0);
        const HKL effective_layout =
            vn_ime::SanitizeKeyboardLayoutForInputMethod(keyboard_layout);
        ch = TranslateVirtualKeyForInputMethod(
            static_cast<UINT>(wParam),
            scan_code,
            keyboard_state,
            effective_layout,
            num_lock_on,
            engine_.GetInputMethod() == core::InputMethod::VNI,
            [](UINT virtual_key, UINT scan, const BYTE* state,
               LPWSTR buffer, int buffer_size, UINT flags, HKL layout) {
                return ::ToUnicodeEx(
                    virtual_key, scan, state, buffer, buffer_size,
                    flags, layout);
            });
    }
    if (ch == 0 && wParam >= 0x60 && wParam <= 0x69) {
        if (num_lock_on) {
            ch = L'0' + (static_cast<wchar_t>(wParam) - 0x60);
        }
    }
    return ch;
}

void VietnameseIME::ReloadConfig() {
    telegram_synthetic_selection_suppression_.Clear();
    if (telegram_boundary_resume_state_.IsPending()) {
        ClearLastCommitUndo();
    }
    if (telegram_raw_replay_state_.IsPending()) {
        ClearTelegramRawReplay();
    }
    // Sample before reading values: a save racing the read must remain
    // detectable on the next poll instead of marking older values current.
    config_revision_ = ReadConfigRevision().value_or(0);
    IMEConfig config = LoadConfigFromRegistry();
    logger::SetEnabled(config.enable_log);
    logger::Log(logger::Level::Info, L"VietnameseIME::ReloadConfig loading configuration...");
    engine_.SetCorrectionLevel(config.auto_correct_level);
    engine_.SetEnglishProtectionLevel(config.english_protection_level);
    engine_.SetStripMarksOnBackspace(config.strip_marks_on_backspace);
    engine_.SetSmartContextProtection(
        config.enable_smart_context_protection);
    enable_smart_undo_ = config.enable_smart_undo;
    enable_shorthand_ = config.enable_shorthand;
    enable_auto_capitalize_ = config.enable_auto_capitalize;
    enable_auto_word_segmentation_ =
        config.enable_auto_word_segmentation;
    enable_auto_synthetic_fallback_ = config.enable_auto_synthetic_fallback;
    fuzzy_input_flags_ = core::SanitizeFuzzyInputFlags(
        static_cast<core::FuzzyInputFlags>(config.fuzzy_input_flags));
    enable_fuzzy_input_ = IsFuzzyInputEffectivelyEnabled(
        config.enable_fuzzy_input,
        static_cast<DWORD>(fuzzy_input_flags_));
    global_input_method_ = config.input_method;
    global_typing_mode_ = config.typing_mode;
    corel_inline_mode_ = config.corel_inline_mode;
    corel_paced_edit_ = config.corel_paced_edit;
    emulator_backspace_gap_ms_ = config.emulator_backspace_gap_ms;
    emulator_text_gap_ms_ = config.emulator_text_gap_ms;
    jetbrains_backspace_gap_ms_ = config.jetbrains_backspace_gap_ms;
    composition_underline_ = config.composition_underline;
    config_loaded_ = true;
    enable_vni_numpad_ = config.enable_vni_numpad;
    enable_english_restore_hotkey_ = config.enable_english_restore_hotkey;
    // Not while a handed-back key may still be on its way to the host: the
    // next real key puts the registration back. See HandEnglishRestoreKeyToHost.
    if (!english_restore_key_handed_back_) {
        SetEnglishRestoreKeyPreserved(enable_english_restore_hotkey_);
    }
    // For this engine and for every throwaway one the text service builds to
    // replay keys - reconversion, the address bar. See
    // core::Engine::SetDefaultNewStyleTonePlacement.
    core::Engine::SetDefaultNewStyleTonePlacement(
        config.new_style_tone_placement);
    engine_.SetNewStyleTonePlacement(config.new_style_tone_placement);
    core::Engine::SetDefaultQuickTelex(config.enable_quick_telex);
    engine_.SetQuickTelex(config.enable_quick_telex);
    enable_app_input_profiles_ = config.enable_app_input_profiles;
    enable_auto_app_input_profiles_ =
        config.enable_auto_app_input_profiles;
    app_input_profiles_ = NormalizeAppInputProfiles(
        config.app_input_profiles);
    engine_.SetFreeTyping(config.enable_free_typing);
    engine_.SetUnderscoreAsSeparator(config.underscore_as_separator);
    native_surface_classes_ = config.native_surface_classes;
    native_enter_apps_ = config.native_enter_apps;
    direct_apps_.clear();
    for (const auto& app_str : config.direct_apps) {
        if (app_str.empty()) continue;
        
        const DirectAppEntry parsed = ParseDirectAppEntry(app_str);
        std::wstring norm_name = NormalizeProcessName(parsed.process_name);
        if (norm_name.empty()) continue;

        DirectAppConfig item;
        item.process_name = std::move(norm_name);
        item.mode = parsed.mode;
        direct_apps_.push_back(std::move(item));
    }
    cached_process_id_ = 0;
    cached_process_name_.clear();
    effective_process_name_ = host_process_name_.empty()
        ? GetFocusedProcessName()
        : host_process_name_;
    ResolvedAppInputProfile effective =
        ResolveEffectiveAppInputProfile(
            enable_app_input_profiles_, app_input_profiles_,
            effective_process_name_, global_typing_mode_ == 0,
            global_input_method_);
    if (vn_ime::tray_ipc::IsPackagedProcess()) {
        if (const auto live = vn_ime::tray_ipc::QueryInputProfile(effective_process_name_)) {
            tray_input_profile_ = live;
        }
        // Keep the last authoritative answer if the tray is briefly busy.
        // A package-private registry snapshot must not undo a confirmed E.
        if (tray_input_profile_) effective = *tray_input_profile_;
    }
    current_app_explicitly_disabled_ =
        effective.has_explicit_profile && !effective.enabled;
    engine_.SetInputMethod(effective.input_method);
    typing_mode_ = effective.enabled ? 0 : 1;
    if (hotkey_mode_ != config.hotkey_mode) {
        hotkey_toggle_state_.Reset();
    }
    hotkey_mode_ = config.hotkey_mode;

    // Load shorthand rules
    LoadShorthandRules();

    logger::LogFormat(logger::Level::Info, L"Config loaded: global_input_method = %d, effective_input_method = %d, auto_correct_level = %d, enable_log = %s, enable_shorthand = %s, enable_smart_undo = %s, enable_smart_context = %s, enable_segmentation = %s, enable_fuzzy = %s, fuzzy_flags = 0x%X, enable_app_profiles = %s, app_profiles = %zu, enable_auto_profiles = %s, resolved_for = %ls, effective_typing_mode = %u, hotkey_mode = %u",
                      static_cast<int>(global_input_method_), static_cast<int>(effective.input_method), static_cast<int>(config.auto_correct_level),
                      config.enable_log ? L"true" : L"false", config.enable_shorthand ? L"true" : L"false",
                      enable_smart_undo_ ? L"true" : L"false",
                      engine_.GetSmartContextProtection() ? L"true" : L"false",
                      enable_auto_word_segmentation_ ? L"true" : L"false",
                      enable_fuzzy_input_ ? L"true" : L"false",
                      static_cast<unsigned int>(fuzzy_input_flags_),
                      enable_app_input_profiles_ ? L"true" : L"false", app_input_profiles_.size(),
                      enable_auto_app_input_profiles_ ? L"true" : L"false",
                      // The name the per-app profile was matched against. It is
                      // the host process where that is known and the foreground
                      // process where it is not, and those are not always the
                      // same application - which is exactly the question when
                      // one program types English while every other one does
                      // not, and nothing in its own settings says so.
                      effective_process_name_.empty()
                          ? L"<unknown>"
                          : effective_process_name_.c_str(),
                      typing_mode_, hotkey_mode_);
    // The rule this process matched, and the list it matched against.
    //
    // "resolved_for" above says which application was looked up; this says what
    // was found for it. Without the answer, an application typing the wrong
    // language is indistinguishable from one whose rule says so, and the two
    // are fixed in different places.
    {
        const auto matched = LookupAppInputProfile(
            app_input_profiles_, effective_process_name_);
        logger::LogFormat(
            logger::Level::Info,
            L"Config loaded (rule for this app): app=%ls raw_rules=%zu "
            L"normalised=%zu matched=%ls enabled=%d method=%d origin=%d",
            effective_process_name_.empty() ? L"<unknown>"
                                            : effective_process_name_.c_str(),
            config.app_input_profiles.size(), app_input_profiles_.size(),
            matched.has_value() ? L"yes" : L"no",
            matched.has_value() ? static_cast<int>(matched->enabled) : -1,
            matched.has_value() ? static_cast<int>(matched->preferred_method)
                                : -1,
            matched.has_value() ? static_cast<int>(matched->origin) : -1);
    }

    // Reported separately so a process can be asked what it actually sees.
    // "Set in the registry" and "in effect inside this app" are different
    // claims, and only the second one explains typing.
    logger::LogFormat(logger::Level::Info,
                      L"Config loaded (typing modes): free_typing = %s, underscore_separator = %s, strip_marks_on_backspace = %s",
                      engine_.GetFreeTyping() ? L"true" : L"false",
                      engine_.GetUnderscoreAsSeparator() ? L"true" : L"false",
                      engine_.GetStripMarksOnBackspace() ? L"true" : L"false");
}

std::optional<DynamicShorthandResult> VietnameseIME::LookUpShorthand(
    const std::wstring& shortcut, bool allow_cursor) {
    if (shorthand_map_.empty() || shortcut.empty()) {
        return std::nullopt;
    }

    // Normalize shortcut to lower case for map lookup
    std::wstring lower_shortcut;
    const core::TextsZeroedOnExit erased_shortcut(lower_shortcut);
    lower_shortcut.reserve(shortcut.length());
    for (wchar_t c : shortcut) {
        lower_shortcut.push_back(core::rules::ToLower(c));
    }

    auto it = shorthand_map_.find(lower_shortcut);
    if (it == shorthand_map_.end()) {
        return std::nullopt;
    }

    const std::wstring& expansion_rule = it->second;
    if (expansion_rule.empty()) {
        return std::nullopt;
    }

    // "K" was read as all capitals, giving KHÔNG, and a key with no letters
    // at all ("123") had its text set in capitals too.
    std::wstring expansion = core::rules::ApplyTypedCasing(shortcut, expansion_rule);

    const bool needs_date = HasShorthandDateTag(expansion);
    const bool needs_time = HasShorthandTimeTag(expansion);
    const bool needs_weekday = HasShorthandWeekdayTag(expansion);
    const bool needs_uuid = HasShorthandUuidTag(expansion);
    const bool needs_clipboard = HasShorthandClipboardTag(expansion);
    const bool needs_clipboard_trim =
        HasShorthandClipboardTrimTag(expansion);
    const bool needs_clipboard_upper =
        HasShorthandClipboardUpperTag(expansion);
    const bool needs_clipboard_lower =
        HasShorthandClipboardLowerTag(expansion);
    const bool needs_selection = HasShorthandSelectionTag(expansion);
    const bool needs_cursor = HasShorthandCursorTag(expansion);
    if (needs_cursor && !allow_cursor) {
        SecureEraseString(expansion);
        return std::nullopt;
    }
    if (!needs_date && !needs_time && !needs_weekday &&
        !needs_uuid && !needs_clipboard && !needs_selection &&
        !needs_cursor) {
        return DynamicShorthandResult{std::move(expansion), {}, {}};
    }

    DynamicShorthandValues values;
    std::wstring formatted_date;
    std::wstring formatted_time;
    std::wstring generated_uuid;
    SensitiveWString clipboard_text;
    SensitiveWString clipboard_trimmed;
    SensitiveWString clipboard_upper;
    SensitiveWString clipboard_lower;

    if (needs_date || needs_time || needs_weekday) {
        SYSTEMTIME local_time{};
        ::GetLocalTime(&local_time);
        if (needs_date) {
            auto date = FormatShorthandDate(
                local_time.wDay, local_time.wMonth, local_time.wYear);
            if (!date) {
                SecureEraseString(expansion);
                return std::nullopt;
            }
            formatted_date = std::move(*date);
            values.date = std::wstring_view(formatted_date);
        }
        if (needs_time) {
            auto time = FormatShorthandTime(
                local_time.wHour, local_time.wMinute);
            if (!time) {
                SecureEraseString(expansion);
                return std::nullopt;
            }
            formatted_time = std::move(*time);
            values.time = std::wstring_view(formatted_time);
        }
        if (needs_weekday) {
            const auto weekday = FormatShorthandWeekday(
                local_time.wDayOfWeek);
            if (!weekday) {
                SecureEraseString(expansion);
                return std::nullopt;
            }
            values.weekday = *weekday;
        }
    }

    if (needs_uuid) {
        if (!GenerateShorthandUuid(generated_uuid)) {
            SecureEraseString(expansion);
            return std::nullopt;
        }
        values.uuid = std::wstring_view(generated_uuid);
    }

    if (needs_clipboard) {
        if (!ReadUnicodeClipboardTextBounded(
                MAX_SHORTHAND_VALUE_CHARS, clipboard_text.value)) {
            SecureEraseString(expansion);
            return std::nullopt;
        }
        values.clipboard = std::wstring_view(clipboard_text.value);
        if (needs_clipboard_trim) {
            clipboard_trimmed.value = TrimShorthandText(
                clipboard_text.value);
            values.clipboard_trim =
                std::wstring_view(clipboard_trimmed.value);
        }
        if (needs_clipboard_upper) {
            if (!MapShorthandTextCaseBounded(
                    clipboard_text.value, LCMAP_UPPERCASE,
                    MAX_SHORTHAND_VALUE_CHARS,
                    clipboard_upper.value)) {
                SecureEraseString(expansion);
                return std::nullopt;
            }
            values.clipboard_upper =
                std::wstring_view(clipboard_upper.value);
        }
        if (needs_clipboard_lower) {
            if (!MapShorthandTextCaseBounded(
                    clipboard_text.value, LCMAP_LOWERCASE,
                    MAX_SHORTHAND_VALUE_CHARS,
                    clipboard_lower.value)) {
                SecureEraseString(expansion);
                return std::nullopt;
            }
            values.clipboard_lower =
                std::wstring_view(clipboard_lower.value);
        }
    }

    if (needs_selection) {
        if (!pending_shorthand_selection_) {
            SecureEraseString(expansion);
            return std::nullopt;
        }
        values.selection =
            std::wstring_view(*pending_shorthand_selection_);
    }

    auto resolved = ResolveDynamicShorthandTemplateWithSelection(
        expansion, values, MAX_SHORTHAND_VALUE_CHARS);
    SecureEraseString(expansion);
    if (!resolved) {
        return std::nullopt;
    }
    return resolved;
}

void VietnameseIME::ClearPendingShorthandSelection() noexcept {
    if (pending_shorthand_selection_) {
        SecureEraseString(*pending_shorthand_selection_);
        pending_shorthand_selection_.reset();
    }
}

// Asked at the start of every word. The first letters are worked out when the
// rules are loaded, rather than every rule - up to 4,096 - being searched for
// the tag each time.
bool VietnameseIME::HasSelectionShorthandStartingWith(
    wchar_t first_char) const {
    const wchar_t normalized = core::rules::ToLower(first_char);
    return selection_shorthand_first_chars_.find(normalized) !=
        std::wstring::npos;
}

void VietnameseIME::NoteSelectionShorthandFirstChars() {
    selection_shorthand_first_chars_.clear();
    shorthand_first_chars_.clear();
    for (const auto& [key, value] : shorthand_map_) {
        if (key.empty()) {
            continue;
        }
        const wchar_t first = core::rules::ToLower(key.front());
        if (shorthand_first_chars_.find(first) == std::wstring::npos) {
            shorthand_first_chars_.push_back(first);
        }
        if (HasShorthandSelectionTag(value) &&
            selection_shorthand_first_chars_.find(key.front()) ==
                std::wstring::npos) {
            selection_shorthand_first_chars_.push_back(key.front());
        }
    }
}

bool VietnameseIME::HasShorthandStartingWith(wchar_t first_char) const {
    return shorthand_first_chars_.find(core::rules::ToLower(first_char)) !=
        std::wstring::npos;
}

bool VietnameseIME::DigitGoesStraightToApp(
    ITfContext* pic, wchar_t ch) const {
    return vn_ime::DigitGoesStraightToApp(
        engine_.GetInputMethod() == core::InputMethod::VNI, ch,
        HasActiveComposition() || HasDirectInlineState() ||
            WordInFlightIn(pic),
        enable_shorthand_ && HasShorthandStartingWith(ch));
}

bool VietnameseIME::CaptureTsfShorthandSelection(
    TfEditCookie ec, ITfRange* selection_range,
    wchar_t first_char) {
    if (pending_shorthand_selection_) {
        return true;
    }
    if (!selection_range || !enable_shorthand_ ||
        IsSecureInputContext() || IsExcelApp()) {
        return false;
    }
    RefreshShorthandRulesIfChanged();
    if (!HasSelectionShorthandStartingWith(first_char)) {
        return false;
    }

    BOOL empty = TRUE;
    if (FAILED(selection_range->IsEmpty(ec, &empty)) || empty) {
        return false;
    }
    std::vector<wchar_t> buffer(
        MAX_SHORTHAND_VALUE_CHARS + 1, L'\0');
    ULONG fetched = 0;
    const HRESULT hr = selection_range->GetText(
        ec, 0, buffer.data(), static_cast<ULONG>(buffer.size()), &fetched);
    if (SUCCEEDED(hr) && fetched > 0 &&
        fetched <= MAX_SHORTHAND_VALUE_CHARS) {
        pending_shorthand_selection_.emplace(
            buffer.data(), static_cast<size_t>(fetched));
    }
    SecureEraseVector(buffer);
    return pending_shorthand_selection_.has_value();
}

// The selection a {{SELECTION}} rule takes when TSF could not give one, read
// from the control the key is going to - the focused window first, then the
// window of the context the key arrived in - and from nothing else.
//
// It used to look at every visible window under the root as well, and take the
// one Edit with a selection. In a dialog that picked the wrong field: tabbing
// through a form leaves each Edit fully selected, an Edit keeps its selection
// after it loses focus, and the user clicking into the next field with only a
// caret got the previous field's text typed into it. A selection the user made
// in the field they are typing in was refused whenever any other field still
// had one.
bool VietnameseIME::CaptureFocusedWin32ShorthandSelection(
    ITfContext* pic, wchar_t first_char) {
    if (pending_shorthand_selection_) {
        return true;
    }
    if (!pic || !enable_shorthand_ || IsSecureInputContext() ||
        IsExcelApp()) {
        return false;
    }

    const HWND focus_hwnd = GetBestFocusWindow();
    const HWND context_hwnd = GetContextViewWindow(pic);
    const HWND candidates[] = {
        focus_hwnd, context_hwnd != focus_hwnd ? context_hwnd : nullptr};
    for (const HWND hwnd : candidates) {
        if (!hwnd) {
            continue;
        }
        DWORD selection_start = 0;
        DWORD selection_end = 0;
        if (!ReadNonPasswordEditSelection(hwnd, &selection_start,
                                          &selection_end)) {
            continue;
        }
        CaptureWin32ShorthandSelection(
            hwnd, static_cast<size_t>(selection_start),
            static_cast<size_t>(selection_end), first_char);
        return pending_shorthand_selection_.has_value();
    }
    return false;
}

// The selection of an Edit or RichEdit control in this process, when it has a
// non-empty one and is not a password field. The password test is the one
// IsSecureInputContext makes of the focused control - the style, and the
// password character, which a control can have without the style - applied to
// this window, since it need not be the focused one.
bool VietnameseIME::ReadNonPasswordEditSelection(
    HWND hwnd, DWORD* selection_start, DWORD* selection_end) const {
    if (!hwnd || !selection_start || !selection_end ||
        !::IsWindowVisible(hwnd)) {
        return false;
    }
    DWORD process_id = 0;
    ::GetWindowThreadProcessId(hwnd, &process_id);
    if (process_id != ::GetCurrentProcessId()) {
        return false;
    }

    const std::wstring class_name = GetClassNameOrEmpty(hwnd);
    const bool is_edit = _wcsicmp(class_name.c_str(), L"Edit") == 0;
    const bool is_rich_edit =
        class_name.size() >= 8 &&
        _wcsnicmp(class_name.c_str(), L"RichEdit", 8) == 0;
    if (!is_edit && !is_rich_edit) {
        return false;
    }

    password_context::SecureInputDecisionInput input{};
    input.has_window = true;
    input.class_name_available = true;
    // Every Edit and RichEdit answers the password-character question, the
    // RichEdit classes not on the policy's list included.
    input.password_message_control = true;
    input.password_style =
        (::GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_PASSWORD) != 0;
    DWORD_PTR password_character = 0;
    input.password_query_succeeded =
        ::SendMessageTimeoutW(
            hwnd, EM_GETPASSWORDCHAR, 0, 0,
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &password_character) != 0;
    input.password_character =
        static_cast<unsigned long long>(password_character);
    if (password_context::IsSecureInputContext(input)) {
        return false;
    }

    DWORD start = 0;
    DWORD end = 0;
    DWORD_PTR message_result = 0;
    if (::SendMessageTimeoutW(
            hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&start),
            reinterpret_cast<LPARAM>(&end), SMTO_ABORTIFHUNG | SMTO_BLOCK, 50,
            &message_result) == 0 ||
        start == end) {
        return false;
    }
    *selection_start = start;
    *selection_end = end;
    return true;
}

void VietnameseIME::CaptureWin32ShorthandSelection(
    HWND hwnd, size_t selection_start, size_t selection_end,
    wchar_t first_char) {
    ClearPendingShorthandSelection();
    if (!hwnd || !enable_shorthand_ || IsSecureInputContext()) {
        return;
    }
    RefreshShorthandRulesIfChanged();
    if (!HasSelectionShorthandStartingWith(first_char)) {
        return;
    }
    if (selection_start > selection_end) {
        (std::swap)(selection_start, selection_end);
    }
    const size_t selection_length = selection_end - selection_start;
    if (selection_length == 0 ||
        selection_length > MAX_SHORTHAND_VALUE_CHARS) {
        return;
    }

    DWORD process_id = 0;
    ::GetWindowThreadProcessId(hwnd, &process_id);
    if (process_id != ::GetCurrentProcessId() ||
        (::GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_PASSWORD) != 0) {
        return;
    }

    const std::wstring class_name = GetClassNameOrEmpty(hwnd);
    const bool is_edit = _wcsicmp(class_name.c_str(), L"Edit") == 0;
    const bool is_rich_edit =
        class_name.size() >= 8 &&
        _wcsnicmp(class_name.c_str(), L"RichEdit", 8) == 0;
    if (!is_edit && !is_rich_edit) {
        return;
    }

    if (is_rich_edit &&
        selection_start <= static_cast<size_t>((std::numeric_limits<LONG>::max)()) &&
        selection_end <= static_cast<size_t>((std::numeric_limits<LONG>::max)())) {
        std::vector<wchar_t> selection(selection_length + 1, L'\0');
        TEXTRANGEW text_range{};
        text_range.chrg.cpMin = static_cast<LONG>(selection_start);
        text_range.chrg.cpMax = static_cast<LONG>(selection_end);
        text_range.lpstrText = selection.data();
        DWORD_PTR copied_result = 0;
        const LRESULT delivered = ::SendMessageTimeoutW(
            hwnd, EM_GETTEXTRANGE, 0,
            reinterpret_cast<LPARAM>(&text_range),
            SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &copied_result);
        const size_t copied = static_cast<size_t>(copied_result);
        if (delivered != 0 && copied > 0 && copied <= selection_length) {
            pending_shorthand_selection_.emplace(
                selection.data(), copied);
        }
        SecureEraseVector(selection);
        return;
    }

    const int window_length = ::GetWindowTextLengthW(hwnd);
    const size_t max_window_chars = MAX_SHORTHAND_VALUE_CHARS * 4;
    if (window_length < 0 ||
        static_cast<size_t>(window_length) < selection_end ||
        static_cast<size_t>(window_length) > max_window_chars) {
        return;
    }
    std::vector<wchar_t> window(
        static_cast<size_t>(window_length) + 1, L'\0');
    const int copied = ::GetWindowTextW(
        hwnd, window.data(), static_cast<int>(window.size()));
    if (copied >= 0 && static_cast<size_t>(copied) >= selection_end) {
        pending_shorthand_selection_.emplace(
            window.data() + selection_start, selection_length);
    }
    SecureEraseVector(window);
}

void VietnameseIME::CaptureScintillaShorthandSelection(
    HWND hwnd, size_t selection_start, size_t selection_end,
    wchar_t first_char) {
    ClearPendingShorthandSelection();
    if (!hwnd || !enable_shorthand_ || IsSecureInputContext()) {
        return;
    }
    RefreshShorthandRulesIfChanged();
    if (!HasSelectionShorthandStartingWith(first_char)) {
        return;
    }
    if (selection_start > selection_end) {
        (std::swap)(selection_start, selection_end);
    }
    const size_t byte_length = selection_end - selection_start;
    if (byte_length == 0 ||
        byte_length > MAX_SHORTHAND_VALUE_CHARS * 4) {
        return;
    }

    constexpr LRESULT SCI_GETTEXTRANGE = 2162;
    struct SciCharacterRange {
        LONG_PTR cpMin;
        LONG_PTR cpMax;
    };
    struct SciTextRange {
        SciCharacterRange chrg;
        char* lpstrText;
    };
    std::vector<char> bytes(byte_length + 1, '\0');
    SciTextRange text_range{
        {static_cast<LONG_PTR>(selection_start),
         static_cast<LONG_PTR>(selection_end)},
        bytes.data()};
    const LRESULT copied = ::SendMessageW(
        hwnd, SCI_GETTEXTRANGE, 0,
        reinterpret_cast<LPARAM>(&text_range));
    if (copied >= 0 && static_cast<size_t>(copied) == byte_length) {
        std::wstring selection;
        if (ConvertUtf8ToWideBounded(
                std::string_view(bytes.data(), byte_length),
                MAX_SHORTHAND_VALUE_CHARS, selection)) {
            pending_shorthand_selection_ = std::move(selection);
        }
        SecureEraseString(selection);
    }
    SecureEraseVector(bytes);
}

void VietnameseIME::RefreshShorthandRulesIfChanged() {
    // Asked at the start of every word and again at every commit, and each
    // ask is a file-system call of 15 to 22us. Once a second is still well
    // inside the time it takes to save a rule and go back to typing.
    constexpr ULONGLONG kShorthandFileCheckIntervalMs = 1000;
    const ULONGLONG now = ::GetTickCount64();
    if (shorthand_file_version_ &&
        now - shorthand_file_checked_tick_ < kShorthandFileCheckIntervalMs) {
        return;
    }
    shorthand_file_checked_tick_ = now;
    if (shorthand_file_path_.empty()) {
        shorthand_file_path_ = GetShorthandFilePath(g_hInst);
    }
    const auto observed =
        ReadShorthandFileVersion(shorthand_file_path_);
    if (!ShouldReloadShorthandFile(
            shorthand_file_version_, observed)) {
        return;
    }
    LoadShorthandRules();
}

void VietnameseIME::LoadShorthandRules() {
    shorthand_file_path_ = GetShorthandFilePath(g_hInst);
    shorthand_file_checked_tick_ = ::GetTickCount64();
    if (shorthand_file_path_.empty()) {
        shorthand_map_.clear();
        selection_shorthand_first_chars_.clear();
        shorthand_first_chars_.clear();
        shorthand_file_version_.reset();
        return;
    }

    const auto observed =
        ReadShorthandFileVersion(shorthand_file_path_);
    const IMEConfig config = LoadConfigFromRegistry();
    if (!config.enable_shorthand) {
        shorthand_map_.clear();
        selection_shorthand_first_chars_.clear();
        shorthand_first_chars_.clear();
        shorthand_file_version_ = observed;
        return;
    }

    std::wstring utf16_content;
    if (!ReadUtf8TextFile(shorthand_file_path_, utf16_content)) {
        if (observed && !observed->exists) {
            shorthand_map_.clear();
            selection_shorthand_first_chars_.clear();
            shorthand_first_chars_.clear();
            shorthand_file_version_ = observed;
        }
        logger::Log(
            logger::Level::Warning,
            L"Shorthand file not found or cannot be opened");
        return;
    }

    ShorthandParseResult parsed = ParseShorthandRules(utf16_content);
    SecureEraseString(utf16_content);
    std::unordered_map<std::wstring, std::wstring> updated_rules;
    updated_rules.reserve(parsed.rules.size());
    for (const auto& rule : parsed.rules) {
        updated_rules[rule.key] = rule.value;
    }
    shorthand_map_.swap(updated_rules);
    NoteSelectionShorthandFirstChars();

    // Keep the pre-read version. If the file changes during the read, the
    // next commit boundary observes a different version and reloads again.
    shorthand_file_version_ = observed;

    logger::LogFormat(
        logger::Level::Info,
        L"Loaded %zu shorthand rules, invalid_lines = %zu, duplicate_lines = %zu, limit_exceeded_lines = %zu",
        shorthand_map_.size(), parsed.invalid_lines,
        parsed.duplicate_lines, parsed.limit_exceeded_lines);
}

// Whether anything at this commit will read the token before this one.
//
// Fuzzy Input has always wanted it, and for a long time was the only thing
// that did, so the reads were written with its name on them. At Experimental
// the corrector wants it too: a slip that leaves two real words equally
// possible - "phood" is phố or phổ - is decided by what came before it, and
// gated on Fuzzy Input the corrector simply never saw one.
bool VietnameseIME::WantsPreviousToken() const noexcept {
    return enable_fuzzy_input_ ||
           engine_.GetCorrectionLevel() >= CorrectionLevel::Experimental;
}

void VietnameseIME::CheckAndReloadConfig() {
    // Also covers hosts that resume input without a thread-focus callback.
    if (RetryAutomaticProfileRestore()) {
        ReloadConfig();
        return;
    }
    // In a packaged host the tray is asked what the mode is, since the
    // registry there may not be the one the tray writes. Asked at most every
    // half second, and at once when the application gets focus back
    // (OnSetThreadFocus) - the moment a click on the tray or a hotkey pressed
    // elsewhere can have changed it. It used to be asked on every key sink
    // call, four times a keystroke, each one a cross-process round trip of
    // 80 to 220 microseconds with the typist's thread blocked, and up to 30ms
    // each while the tray was busy.
    constexpr ULONGLONG kTrayQueryIntervalMs = 500;
    if (vn_ime::tray_ipc::IsPackagedProcess() &&
        GetTickCount64() >= tray_query_retry_tick_) {
        const auto live = vn_ime::tray_ipc::QueryInputProfile(
            host_process_name_.empty() ? GetFocusedProcessName() : host_process_name_);
        tray_query_retry_tick_ = GetTickCount64() + kTrayQueryIntervalMs;
        if (live) {
            tray_input_profile_ = live;
            if (typing_mode_ != (live->enabled ? 0u : 1u) ||
                engine_.GetInputMethod() != live->input_method ||
                current_app_explicitly_disabled_ !=
                    (live->has_explicit_profile && !live->enabled)) {
                logger::Log(logger::Level::Info,
                    L"CheckAndReloadConfig: tray input profile changed");
                ReloadConfig();
                return;
            }
        }
    }
    if (config_changed_.exchange(false)) {
        logger::Log(logger::Level::Info,
                    L"CheckAndReloadConfig: the registry watch fired");
        ReloadConfig();
        return;
    }

    // The registry watch does not fire in every host. Changing a setting with
    // two applications open reached one on the next keystroke and the other not
    // until it was restarted, which is what a missed notification looks like
    // from the outside. Which hosts miss it, and why, has not been established -
    // an earlier note here blamed MSIX registry virtualization and was wrong.
    //
    // So the saved revision is polled as well, which needs no notification to
    // arrive and so does not depend on knowing. Rarely: a
    // reload clears the commit undo and the pending Telegram state, and the
    // answer only changes when somebody presses Save in the settings window.
    // Two seconds is below noticing and far above the cost of one value read.
    constexpr ULONGLONG kRevisionPollIntervalMs = 2000;
    const ULONGLONG now = GetTickCount64();
    if (now - last_revision_poll_tick_ < kRevisionPollIntervalMs) {
        return;
    }
    last_revision_poll_tick_ = now;

    const std::optional<ULONGLONG> revision = ReadConfigRevision();
    // Said every couple of seconds while a key is down, and only at Debug,
    // because the question it answers cannot be asked from outside: a service
    // that has not noticed a saved setting looks exactly like one that noticed
    // and disagreed. Notepad++ went on typing Vietnamese after its rule was
    // saved and said nothing at all, which is how this line came to exist.
    logger::LogFormat(
        logger::Level::Debug,
        L"CheckAndReloadConfig: read=%llu held=%llu%ls",
        revision.value_or(0), config_revision_,
        revision.has_value() ? L"" : L" (the value could not be read)");
    if (!revision.has_value()) {
        // No config app has ever saved, so there is nothing to be behind.
        return;
    }
    if (*revision == config_revision_) {
        return;
    }
    logger::LogFormat(
        logger::Level::Info,
        L"CheckAndReloadConfig: settings revision changed (%llu -> %llu)",
        config_revision_, *revision);
    ReloadConfig();
}

DWORD WINAPI VietnameseIME::RegistryWatchThreadProc(LPVOID lpParam) {
    logger::Log(logger::Level::Info, L"RegistryWatchThreadProc started");
    VietnameseIME* pThis = reinterpret_cast<VietnameseIME*>(lpParam);
    if (!pThis) return 0;

    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        logger::Log(logger::Level::Error, L"RegistryWatchThreadProc: Failed to open Registry key for watching");
        pThis->Release();
        return 0;
    }

    HANDLE waitHandles[2] = { pThis->registry_shutdown_event_, pThis->registry_watch_event_ };

    while (true) {
        LONG status = RegNotifyChangeKeyValue(hKey, FALSE, REG_NOTIFY_CHANGE_LAST_SET, pThis->registry_watch_event_, TRUE);
        if (status != ERROR_SUCCESS) {
            logger::LogFormat(logger::Level::Error, L"RegNotifyChangeKeyValue failed: %d", status);
            break;
        }

        DWORD waitResult = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
        if (waitResult == WAIT_OBJECT_0) {
            logger::Log(logger::Level::Info, L"RegistryWatchThreadProc: Shutdown event signaled");
            break;
        } else if (waitResult == WAIT_OBJECT_0 + 1) {
            logger::Log(logger::Level::Info, L"RegistryWatchThreadProc: Registry change detected");
            pThis->config_changed_ = true;
        } else {
            logger::LogFormat(logger::Level::Error, L"WaitForMultipleObjects failed or returned unexpected result: %u", waitResult);
            break;
        }
    }

    if (hKey) {
        RegCloseKey(hKey);
    }
    logger::Log(logger::Level::Info, L"RegistryWatchThreadProc exiting");
    pThis->Release();
    return 0;
}

LRESULT CALLBACK VietnameseIME::MouseHookSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    if (uIdSubclass == 0x2026 || uIdSubclass == 0x2027) {
        auto* ime = reinterpret_cast<VietnameseIME*>(dwRefData);
        if (ime) {
            bool trigger_commit = false;
            const wchar_t* msg_name = L"";

            if (uMsg == WM_LBUTTONDOWN) { msg_name = L"WM_LBUTTONDOWN"; trigger_commit = true; }
            else if (uMsg == WM_RBUTTONDOWN) { msg_name = L"WM_RBUTTONDOWN"; trigger_commit = true; }
            else if (uMsg == WM_MBUTTONDOWN) { msg_name = L"WM_MBUTTONDOWN"; trigger_commit = true; }
            else if (uMsg == 0x0246) { msg_name = L"WM_POINTERDOWN"; trigger_commit = true; }
            else if (uMsg == WM_NCLBUTTONDOWN) { msg_name = L"WM_NCLBUTTONDOWN"; trigger_commit = true; }
            else if (uMsg == WM_NCRBUTTONDOWN) { msg_name = L"WM_NCRBUTTONDOWN"; trigger_commit = true; }
            else if (uMsg == WM_KILLFOCUS) { msg_name = L"WM_KILLFOCUS"; trigger_commit = true; }
            else if (uMsg == WM_MOUSEACTIVATE) { msg_name = L"WM_MOUSEACTIVATE"; trigger_commit = true; }
            else if (uMsg == WM_LBUTTONUP) { msg_name = L"WM_LBUTTONUP"; trigger_commit = true; }
            else if (uMsg == 0x0247) { msg_name = L"WM_POINTERUP"; trigger_commit = true; }
            else if (uMsg == WM_NCLBUTTONUP) { msg_name = L"WM_NCLBUTTONUP"; trigger_commit = true; }

            if (trigger_commit) {
                logger::LogFormat(logger::Level::Info, L"MouseHookSubclassProc: Message %s observed", msg_name);
                if (ime->IsExcelApp()) {
                    ime->ResetExcelFormulaSession(L"mouse_click_hook");
                }
                if (!ime->IsBrowserProcess()) {
                    ComPtr<ITfDocumentMgr> doc_mgr;
                    if (ime->thread_mgr_ && SUCCEEDED(ime->thread_mgr_->GetFocus(doc_mgr.GetAddressOf())) && doc_mgr) {
                        ComPtr<ITfContext> context;
                        if (SUCCEEDED(doc_mgr->GetTop(context.GetAddressOf())) && context) {
                            ime->pending_commit_caret_policy_ = CommitCaretPolicy::PreserveHostSelection;
                            ime->CommitCompositionSync(context.Get());
                        }
                    }
                } else {
                    logger::Log(logger::Level::Info, L"MouseHookSubclassProc: Browser process detected, skipping forced commit");
                }
            }
        }
    }
    return ::DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

void VietnameseIME::CommitActiveCompositionFromHook() {
    if (IsBrowserProcess()) return;
    if (!active_composition_ || !thread_mgr_) return;
    ComPtr<ITfDocumentMgr> doc_mgr;
    if (SUCCEEDED(thread_mgr_->GetFocus(doc_mgr.GetAddressOf())) && doc_mgr) {
        ComPtr<ITfContext> context;
        if (SUCCEEDED(doc_mgr->GetTop(context.GetAddressOf())) && context) {
            pending_commit_caret_policy_ = CommitCaretPolicy::PreserveHostSelection;
            CommitCompositionSync(context.Get());
        }
    }
}

bool VietnameseIME::ScheduleTelegramRawReplay(
    ITfContext* pic,
    std::vector<TelegramRawReplayKey>&& plan,
    bool caps_lock_on) noexcept {
    const ULONGLONG now = GetTickCount64();
    if (!pic || plan.empty() ||
        telegram_raw_replay_timer_id_ != 0 ||
        g_telegram_raw_replay_timer.owner != nullptr ||
        !telegram_raw_replay_state_.Begin(
            plan.size(), now, core::kMaxRawKeysPerComposition)) {
        SecureEraseTelegramRawReplayPlan(plan);
        return false;
    }

    const UINT_PTR timer_id = ::SetTimer(
        nullptr, 0, kTelegramRawReplayDelayMs,
        TelegramRawReplayTimerProc);
    if (timer_id == 0) {
        telegram_raw_replay_state_.Cancel();
        SecureEraseTelegramRawReplayPlan(plan);
        return false;
    }

    AddRef();
    SecureEraseTelegramRawReplayPlan(telegram_raw_replay_plan_);
    telegram_raw_replay_plan_ = std::move(plan);
    telegram_raw_replay_context_ = ComPtr<ITfContext>(pic);
    telegram_raw_replay_timer_id_ = timer_id;
    telegram_raw_replay_thread_id_ = ::GetCurrentThreadId();
    telegram_raw_replay_foreground_ = ::GetForegroundWindow();
    telegram_raw_replay_method_ = engine_.GetInputMethod();
    telegram_raw_replay_caps_lock_on_ = caps_lock_on;
    g_telegram_raw_replay_timer = {timer_id, this};
    return true;
}

bool VietnameseIME::CancelTelegramRawReplayTimer() noexcept {
    if (telegram_raw_replay_timer_id_ == 0) {
        return false;
    }
    if (telegram_raw_replay_thread_id_ != ::GetCurrentThreadId()) {
        logger::Log(
            logger::Level::Warning,
            L"Telegram raw replay timer cancel deferred: thread mismatch");
        return false;
    }

    const UINT_PTR timer_id = telegram_raw_replay_timer_id_;
    ::KillTimer(nullptr, timer_id);
    telegram_raw_replay_timer_id_ = 0;
    telegram_raw_replay_thread_id_ = 0;
    if (g_telegram_raw_replay_timer.timer_id == timer_id &&
        g_telegram_raw_replay_timer.owner == this) {
        g_telegram_raw_replay_timer = {};
    }
    return true;
}

void VietnameseIME::ClearTelegramRawReplay() noexcept {
    const bool release_timer_reference = CancelTelegramRawReplayTimer();
    telegram_raw_replay_state_.Cancel();
    SecureEraseTelegramRawReplayPlan(telegram_raw_replay_plan_);
    telegram_raw_replay_context_.Reset();
    telegram_raw_replay_foreground_ = nullptr;
    telegram_raw_replay_method_ = core::InputMethod::Telex;
    telegram_raw_replay_caps_lock_on_ = false;
    if (release_timer_reference) {
        Release();
    }
}

bool VietnameseIME::SendTelegramRawReplayKey(
    const TelegramRawReplayKey& key, bool* key_pressed) noexcept {
    if (key_pressed) {
        *key_pressed = false;
    }
    if (key.virtual_key == 0) {
        return false;
    }

    INPUT inputs[4]{};
    UINT input_count = 0;
    const auto append_key = [&](WORD virtual_key, DWORD flags) {
        INPUT& input = inputs[input_count++];
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = virtual_key;
        input.ki.wScan = static_cast<WORD>(
            ::MapVirtualKeyW(virtual_key, MAPVK_VK_TO_VSC));
        input.ki.dwFlags = flags;
        input.ki.dwExtraInfo = kTelegramRawReplayMarker;
    };

    if (key.shift_down) {
        append_key(VK_SHIFT, 0);
    }
    append_key(key.virtual_key, 0);
    append_key(key.virtual_key, KEYEVENTF_KEYUP);
    if (key.shift_down) {
        append_key(VK_SHIFT, KEYEVENTF_KEYUP);
    }

    const UINT sent = ::SendInput(input_count, inputs, sizeof(INPUT));
    const auto decision = DecideTelegramRawReplaySend(key, sent);
    if (key_pressed) {
        *key_pressed = decision.key_pressed;
    }
    if (!decision.complete) {
        INPUT cleanup[2]{};
        UINT cleanup_count = 0;
        if (decision.cleanup_key_up) {
            cleanup[cleanup_count].type = INPUT_KEYBOARD;
            cleanup[cleanup_count].ki.wVk = key.virtual_key;
            cleanup[cleanup_count].ki.wScan = static_cast<WORD>(
                ::MapVirtualKeyW(key.virtual_key, MAPVK_VK_TO_VSC));
            cleanup[cleanup_count].ki.dwFlags = KEYEVENTF_KEYUP;
            cleanup[cleanup_count].ki.dwExtraInfo =
                kTelegramRawReplayMarker;
            ++cleanup_count;
        }
        if (decision.cleanup_shift_up) {
            cleanup[cleanup_count].type = INPUT_KEYBOARD;
            cleanup[cleanup_count].ki.wVk = VK_SHIFT;
            cleanup[cleanup_count].ki.wScan = static_cast<WORD>(
                ::MapVirtualKeyW(VK_SHIFT, MAPVK_VK_TO_VSC));
            cleanup[cleanup_count].ki.dwFlags = KEYEVENTF_KEYUP;
            cleanup[cleanup_count].ki.dwExtraInfo =
                kTelegramRawReplayMarker;
            ++cleanup_count;
        }
        if (cleanup_count != 0) {
            ::SendInput(cleanup_count, cleanup, sizeof(INPUT));
        }
        SecureZeroMemory(cleanup, sizeof(cleanup));
    }

    SecureZeroMemory(inputs, sizeof(inputs));
    return decision.complete;
}

bool VietnameseIME::DispatchTelegramRawReplay() noexcept {
    const ULONGLONG now = GetTickCount64();
    const bool valid =
        telegram_raw_replay_state_.MarkDispatching(now) &&
        !telegram_raw_replay_plan_.empty() &&
        telegram_raw_replay_context_ &&
        last_commit_undo_ && last_commit_undo_->is_tsf &&
        last_commit_undo_->committed_with_ascii_space &&
        last_commit_undo_->committed_text_range &&
        last_commit_undo_->method == telegram_raw_replay_method_ &&
        telegram_boundary_resume_state_.phase ==
            TelegramBoundaryResumePhase::TimerScheduled &&
        IsCommitUndoRestoreWindowValid(
            now, last_commit_undo_->committed_tick) &&
        IsTelegramProcess() && !HasActiveComposition() &&
        !IsSecureInputContext() && typing_mode_ == 0 &&
        engine_.GetInputMethod() == telegram_raw_replay_method_ &&
        ::GetForegroundWindow() == telegram_raw_replay_foreground_;
    if (!valid) {
        logger::Log(
            logger::Level::Warning,
            L"Telegram raw replay rejected by dispatch preconditions");
        engine_.SecureClear();
        ClearLastCommitUndo();
        ClearTelegramRawReplay();
        return false;
    }

    ComPtr<ITfDocumentMgr> document_mgr;
    ComPtr<ITfContext> current_context;
    const bool same_context = thread_mgr_ &&
        SUCCEEDED(thread_mgr_->GetFocus(document_mgr.GetAddressOf())) &&
        document_mgr &&
        SUCCEEDED(document_mgr->GetTop(current_context.GetAddressOf())) &&
        current_context &&
        IsSameComObject(
            current_context.Get(), telegram_raw_replay_context_.Get());
    if (!same_context || IsCurrentAppBlocked(current_context.Get())) {
        logger::Log(
            logger::Level::Warning,
            L"Telegram raw replay rejected by context verification");
        engine_.SecureClear();
        ClearLastCommitUndo();
        ClearTelegramRawReplay();
        return false;
    }

    engine_.SecureClear();
    ClearLastCommitUndo();

    bool sent_all = true;
    size_t sent_keys = 0;
    for (const TelegramRawReplayKey& key : telegram_raw_replay_plan_) {
        if (!SendTelegramRawReplayKey(key)) {
            sent_all = false;
            break;
        }
        ++sent_keys;
    }

    const bool complete = sent_all &&
        sent_keys == telegram_raw_replay_plan_.size() &&
        telegram_raw_replay_state_.Complete();
    logger::LogFormat(
        complete ? logger::Level::Info : logger::Level::Warning,
        L"Telegram raw replay dispatched: complete=%d, sent_keys=%zu, total_keys=%zu, caps=%d",
        complete ? 1 : 0, sent_keys,
        telegram_raw_replay_plan_.size(),
        telegram_raw_replay_caps_lock_on_ ? 1 : 0);
    ClearTelegramRawReplay();
    return complete;
}

VOID CALLBACK VietnameseIME::TelegramRawReplayTimerProc(
    [[maybe_unused]] HWND hwnd,
    [[maybe_unused]] UINT message,
    UINT_PTR timer_id,
    [[maybe_unused]] DWORD time) {
    ::KillTimer(nullptr, timer_id);

    const TelegramResumeTimerRegistration registration =
        g_telegram_raw_replay_timer;
    if (registration.timer_id != timer_id || !registration.owner) {
        return;
    }
    g_telegram_raw_replay_timer = {};

    VietnameseIME* const ime = registration.owner;
    ime->telegram_raw_replay_timer_id_ = 0;
    ime->telegram_raw_replay_thread_id_ = 0;
    const bool dispatched = ime->DispatchTelegramRawReplay();
    logger::LogFormat(
        dispatched ? logger::Level::Info : logger::Level::Warning,
        L"Telegram raw replay timer fired: dispatched=%d",
        dispatched ? 1 : 0);
    ime->Release();
}

bool VietnameseIME::CancelTelegramNativeSelectionForRealKey(
    ITfContext* pic) {
    const bool valid = pic && telegram_boundary_resume_state_.IsPending() &&
        last_commit_undo_ &&
        IsSameComObject(pic, last_commit_undo_->expected_context.Get()) &&
        IsSameComObject(pic, telegram_boundary_resume_context_.Get());
    if (!valid) {
        if (!HasActiveComposition()) {
            engine_.SecureClear();
        }
        ClearLastCommitUndo();
        return false;
    }

    ComPtr<EditSession> session;
    session.Attach(new (std::nothrow) EditSession(
        this, pic, EditAction::CancelTelegramNativeSelection));
    if (!session) {
        engine_.SecureClear();
        ClearLastCommitUndo();
        return false;
    }

    HRESULT hrSession = E_FAIL;
    const HRESULT hrRequest = pic->RequestEditSession(
        client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hrSession);
    const bool canceled_safely = SUCCEEDED(hrRequest) &&
        SUCCEEDED(hrSession) && session->action_succeeded();
    logger::LogFormat(
        canceled_safely ? logger::Level::Info : logger::Level::Warning,
        L"Telegram pending native selection cancel: request_hr=0x%08X, session_hr=0x%08X, safe=%d",
        hrRequest, hrSession, canceled_safely ? 1 : 0);
    if (!HasActiveComposition()) {
        engine_.SecureClear();
    }
    ClearLastCommitUndo();
    return canceled_safely;
}

bool VietnameseIME::CollapseTelegramNativeSelection(
    TfEditCookie ec, ITfContext* pic) {
    TF_SELECTION selection{};
    ULONG fetched = 0;
    const HRESULT hrSelection = pic
        ? pic->GetSelection(
              ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched)
        : E_POINTER;
    ComPtr<ITfRange> selection_range;
    if (selection.range) {
        selection_range.Attach(selection.range);
    }

    BOOL empty = TRUE;
    const HRESULT hrEmpty = selection_range
        ? selection_range->IsEmpty(ec, &empty)
        : E_POINTER;
    HRESULT hrCollapse = S_OK;
    HRESULT hrSetSelection = S_OK;
    if (SUCCEEDED(hrSelection) && fetched == 1 && selection_range &&
        SUCCEEDED(hrEmpty) && !empty) {
        hrCollapse = selection_range->Collapse(ec, TF_ANCHOR_END);
        if (SUCCEEDED(hrCollapse)) {
            TF_SELECTION collapsed_selection{};
            collapsed_selection.range = selection_range.Get();
            collapsed_selection.style.ase = TF_AE_NONE;
            collapsed_selection.style.fInterimChar = FALSE;
            hrSetSelection = pic->SetSelection(
                ec, 1, &collapsed_selection);
        }
    }
    const bool safe = SUCCEEDED(hrSelection) && fetched == 1 &&
        selection_range && SUCCEEDED(hrEmpty) &&
        (empty || (SUCCEEDED(hrCollapse) && SUCCEEDED(hrSetSelection)));
    logger::LogFormat(
        safe ? logger::Level::Info : logger::Level::Warning,
        L"Telegram pending selection collapse: selection_hr=0x%08X, fetched=%u, empty_hr=0x%08X, empty=%d, collapse_hr=0x%08X, set_hr=0x%08X, safe=%d",
        hrSelection, fetched, hrEmpty, empty ? 1 : 0,
        hrCollapse, hrSetSelection, safe ? 1 : 0);
    return safe;
}

void VietnameseIME::ClearLastCommitUndo() noexcept {
    telegram_synthetic_selection_suppression_.Clear();
    telegram_boundary_resume_state_.Cancel();
    telegram_boundary_resume_context_.Reset();
    if (last_commit_undo_) {
        SecureClearCommitUndoEntry(*last_commit_undo_);
    }
    last_commit_undo_.reset();
}

void VietnameseIME::ReplayCommittedWord(const CommitUndoEntry& entry) {
    if (entry.transform_kind == CommitUndoEntry::TransformKind::None) {
        engine_.RestoreWord(entry.raw_keys, entry.display_text,
                            entry.keeps_typed_spelling);
        return;
    }
    engine_.Clear();
    for (const wchar_t key : entry.raw_keys) {
        engine_.ProcessKey(key);
    }
}

bool VietnameseIME::TrySmartUndoLastCommittedCorrection(
    TfEditCookie ec, ITfContext* pic) {
    if (!last_commit_undo_ || !last_commit_undo_->is_tsf || !pic ||
        !last_commit_undo_->committed_text_range) {
        ClearLastCommitUndo();
        return false;
    }

    const HWND focus_hwnd = GetBestFocusWindow();
    const bool focus_matches = focus_hwnd != nullptr &&
        focus_hwnd == last_commit_undo_->hwnd;
    const bool context_matches = IsSameComObject(
        pic, last_commit_undo_->expected_context.Get());
    const bool safe_context = typing_mode_ == 0 &&
        !IsSecureInputContext() && !IsCurrentAppBlocked(pic) &&
        !IsBuiltInNativeBypassProcess(GetFocusedProcessName());
    if (!ShouldRouteSmartUndoBackspace(
            *last_commit_undo_, enable_smart_undo_, GetTickCount64(),
            HasActiveComposition(), true, focus_matches, context_matches,
            true, IsSecureInputContext(), safe_context)) {
        ClearLastCommitUndo();
        return false;
    }

    TF_SELECTION selection{};
    ULONG fetched_selection = 0;
    ComPtr<ITfRange> caret_range;
    const HRESULT selection_hr = pic->GetSelection(
        ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched_selection);
    if (selection.range) {
        caret_range.Attach(selection.range);
    }
    BOOL selection_empty = FALSE;
    if (FAILED(selection_hr) || fetched_selection != 1 || !caret_range ||
        FAILED(caret_range->IsEmpty(ec, &selection_empty)) ||
        !selection_empty) {
        ClearLastCommitUndo();
        return false;
    }

    ComPtr<ITfRange> transaction_range;
    if (FAILED(last_commit_undo_->committed_text_range->Clone(
            transaction_range.GetAddressOf())) || !transaction_range) {
        ClearLastCommitUndo();
        return false;
    }

    LONG shifted = 0;
    if (FAILED(transaction_range->ShiftEnd(
            ec, 1, &shifted, nullptr)) || shifted != 1) {
        ClearLastCommitUndo();
        return false;
    }

    LONG caret_comparison = 1;
    if (FAILED(caret_range->CompareStart(
            ec, transaction_range.Get(), TF_ANCHOR_END,
            &caret_comparison)) || caret_comparison != 0) {
        ClearLastCommitUndo();
        return false;
    }

    const size_t expected_length =
        last_commit_undo_->display_text.length() + 1;
    if (expected_length <= 1 ||
        expected_length > kMaxCommitUndoDisplayChars + 1) {
        ClearLastCommitUndo();
        return false;
    }

    std::vector<wchar_t> current_text(expected_length + 1, L'\0');
    ULONG fetched_chars = 0;
    const HRESULT text_hr = transaction_range->GetText(
        ec, 0, current_text.data(),
        static_cast<ULONG>(expected_length + 1), &fetched_chars);
    const bool text_matches = SUCCEEDED(text_hr) &&
        fetched_chars == expected_length &&
        current_text[expected_length - 1] == L' ' &&
        std::wstring_view(current_text.data(), expected_length - 1) ==
            last_commit_undo_->display_text;
    if (!text_matches) {
        SecureEraseVector(current_text);
        ClearLastCommitUndo();
        return false;
    }

    const std::wstring& restore_text =
        last_commit_undo_->original_text.empty()
            ? last_commit_undo_->raw_keys
            : last_commit_undo_->original_text;
    const size_t restore_length = restore_text.length();

    // In a transitory store SetText over the committed text is not put in its
    // place: Devin kept "không" and added the restored "ko" beside it, ko,
    // Space, Backspace came out khôngko. As for resuming a word, the host is
    // sent real Backspaces for what was verified and then the text as typed.
    // See TryRestoreLastCommittedRaw.
    if (IsTransitoryContext(pic)) {
        // Only with real keys here, and the host has refused them: the
        // Backspace is the host's, as if there were nothing to undo.
        if (injected_input_refused_) {
            SecureEraseVector(current_text);
            ClearLastCommitUndo();
            return false;
        }
        NativeResumePlan undo;
        undo.backspaces = expected_length;
        undo.literal = restore_text;
        pending_native_resume_ = std::move(undo);
        logger::LogFormat(
            logger::Level::Info,
            L"Smart Undo: transitory store, undoing with %zu native "
            L"Backspace(s) and %zu character(s)",
            expected_length, restore_length);
        SecureEraseVector(current_text);
        engine_.SecureClear();
        ClearLastCommitUndo();
        return true;
    }

    is_updating_selection_ = true;
    const HRESULT replace_hr = transaction_range->SetText(
        ec, 0, restore_text.c_str(),
        static_cast<LONG>(restore_length));
    HRESULT set_selection_hr = E_FAIL;
    if (SUCCEEDED(replace_hr)) {
        transaction_range->Collapse(ec, TF_ANCHOR_END);
        TF_SELECTION restored_selection{};
        restored_selection.range = transaction_range.Get();
        restored_selection.style.ase = TF_AE_NONE;
        restored_selection.style.fInterimChar = FALSE;
        set_selection_hr = pic->SetSelection(
            ec, 1, &restored_selection);
    }
    is_updating_selection_ = false;

    SecureEraseVector(current_text);
    // Once SetText succeeds the physical Backspace must stay consumed; passing
    // it through would delete one more raw character even if caret placement
    // failed afterward.
    const bool restored = SUCCEEDED(replace_hr);
    logger::LogFormat(
        restored ? logger::Level::Info : logger::Level::Warning,
        L"Smart Undo TSF transaction: restored=%d, selection_set=%d, display_len=%zu, restore_len=%zu",
        restored ? 1 : 0,
        SUCCEEDED(set_selection_hr) ? 1 : 0,
        last_commit_undo_->display_text.length(), restore_length);
    engine_.SecureClear();
    ClearLastCommitUndo();
    return restored;
}

bool VietnameseIME::TrySmartUndoLastCommittedCorrectionDirectInline(
    HWND hwnd) {
    if (!last_commit_undo_ || last_commit_undo_->is_tsf || !hwnd ||
        hwnd != last_commit_undo_->hwnd || IsSecureInputContext() ||
        !enable_smart_undo_ || typing_mode_ != 0 ||
        IsBuiltInNativeBypassProcess(GetFocusedProcessName()) ||
        !ShouldCaptureSmartUndo(*last_commit_undo_) ||
        !last_commit_undo_->committed_with_ascii_space) {
        ClearLastCommitUndo();
        return false;
    }

    if (IsOwnScintillaWindow(hwnd)) {
        constexpr LRESULT SCI_GETSELECTIONSTART = 2143;
        constexpr LRESULT SCI_GETSELECTIONEND = 2145;
        constexpr LRESULT SCI_SETSEL = 2160;
        constexpr LRESULT SCI_REPLACESEL = 2170;
        constexpr LRESULT SCI_GETTEXTRANGE = 2162;
        struct SciCharacterRange {
            LONG_PTR cpMin;
            LONG_PTR cpMax;
        };
        struct SciTextRange {
            SciCharacterRange chrg;
            char* lpstrText;
        };

        const LRESULT sel_start = ::SendMessageW(
            hwnd, SCI_GETSELECTIONSTART, 0, 0);
        const LRESULT sel_end = ::SendMessageW(
            hwnd, SCI_GETSELECTIONEND, 0, 0);
        if (sel_start < 0 || sel_start != sel_end) {
            ClearLastCommitUndo();
            return false;
        }

        const size_t caret = static_cast<size_t>(sel_end);
        if (caret != last_commit_undo_->expected_caret_offset + 1) {
            ClearLastCommitUndo();
            return false;
        }

        const std::wstring& restore_text =
            last_commit_undo_->original_text.empty()
                ? last_commit_undo_->raw_keys
                : last_commit_undo_->original_text;
        std::string display_utf8;
        std::string restore_utf8;
        if (!ConvertWideToUtf8(
                last_commit_undo_->display_text, display_utf8) ||
            !ConvertWideToUtf8(restore_text, restore_utf8) ||
            display_utf8.empty() || restore_utf8.empty() ||
            caret < display_utf8.length() + 1) {
            SecureEraseStringUtf8(display_utf8);
            SecureEraseStringUtf8(restore_utf8);
            ClearLastCommitUndo();
            return false;
        }

        const size_t span_length = display_utf8.length() + 1;
        const size_t span_start = caret - span_length;
        std::vector<char> current_bytes(span_length + 1, '\0');
        SciTextRange text_range{
            {static_cast<LONG_PTR>(span_start),
             static_cast<LONG_PTR>(caret)},
            current_bytes.data()};
        ::SendMessageW(hwnd, SCI_GETTEXTRANGE, 0,
                       reinterpret_cast<LPARAM>(&text_range));
        std::string current_text(
            current_bytes.data(),
            strnlen(current_bytes.data(), span_length));
        const auto verified_span =
            FindVerifiedSmartUndoBytesBeforeCaret(
                current_text, current_text.length(), display_utf8,
                *last_commit_undo_);
        if (!verified_span || verified_span->start != 0 ||
            verified_span->end != span_length) {
            SecureEraseVector(current_bytes);
            SecureEraseStringUtf8(current_text);
            SecureEraseStringUtf8(display_utf8);
            SecureEraseStringUtf8(restore_utf8);
            ClearLastCommitUndo();
            return false;
        }

        ::SendMessageW(hwnd, SCI_SETSEL, span_start, caret);
        ::SendMessageW(hwnd, SCI_REPLACESEL, 0,
                       reinterpret_cast<LPARAM>(restore_utf8.c_str()));
        logger::LogFormat(
            logger::Level::Info,
            L"Smart Undo Scintilla transaction: display_bytes=%zu, restore_bytes=%zu",
            display_utf8.length(), restore_utf8.length());
        SecureEraseVector(current_bytes);
        SecureEraseStringUtf8(current_text);
        SecureEraseStringUtf8(display_utf8);
        SecureEraseStringUtf8(restore_utf8);
        ResetDirectInlineState();
        ClearLastCommitUndo();
        return true;
    }

    if (ClassNameEquals(hwnd, L"Edit")) {
        DWORD sel_start = 0;
        DWORD sel_end = 0;
        ::SendMessageW(hwnd, EM_GETSEL,
                       reinterpret_cast<WPARAM>(&sel_start),
                       reinterpret_cast<LPARAM>(&sel_end));
        const size_t caret = static_cast<size_t>(sel_end);
        if (sel_start != sel_end ||
            caret != last_commit_undo_->expected_caret_offset + 1) {
            ClearLastCommitUndo();
            return false;
        }

        if (caret == 0 || caret > kMaxCommitUndoDisplayChars + 1) {
            ClearLastCommitUndo();
            return false;
        }

        // Standard Edit controls do not expose a bounded text-range read.
        // Read only the prefix through the verified caret and fail closed for
        // unusually large fields instead of copying the whole document.
        std::vector<wchar_t> text_buffer(caret + 1, L'\0');
        const int copied = ::GetWindowTextW(
            hwnd, text_buffer.data(),
            static_cast<int>(text_buffer.size()));
        if (copied < 0 || static_cast<size_t>(copied) < caret) {
            SecureEraseVector(text_buffer);
            ClearLastCommitUndo();
            return false;
        }
        std::wstring current_text(
            text_buffer.data(),
            static_cast<size_t>(copied));
        const auto verified_span = FindVerifiedSmartUndoTextBeforeCaret(
            current_text, caret, *last_commit_undo_);
        if (!verified_span) {
            SecureEraseVector(text_buffer);
            SecureEraseString(current_text);
            ClearLastCommitUndo();
            return false;
        }

        ::SendMessageW(hwnd, EM_SETSEL,
                       verified_span->start, verified_span->end);
        const std::wstring& restore_text =
            last_commit_undo_->original_text.empty()
                ? last_commit_undo_->raw_keys
                : last_commit_undo_->original_text;
        ::SendMessageW(
            hwnd, EM_REPLACESEL, TRUE,
            reinterpret_cast<LPARAM>(restore_text.c_str()));
        logger::LogFormat(
            logger::Level::Info,
            L"Smart Undo Edit transaction: display_len=%zu, restore_len=%zu",
            last_commit_undo_->display_text.length(),
            restore_text.length());
        SecureEraseVector(text_buffer);
        SecureEraseString(current_text);
        ResetDirectInlineState();
        ClearLastCommitUndo();
        return true;
    }

    ClearLastCommitUndo();
    return false;
}

void VietnameseIME::CaptureCommitUndo(
    TfEditCookie ec, ITfContext* pic,
    CommitUndoEntry::TransformKind transform_kind,
    std::wstring_view original_text,
    std::wstring_view display_override,
    ITfRange* committed_range_override) {
    if (!active_composition_) return;

    ComPtr<ITfRange> comp_range;
    if (committed_range_override) {
        if (FAILED(committed_range_override->Clone(
                comp_range.GetAddressOf())) || !comp_range) {
            return;
        }
    } else {
        if (FAILED(active_composition_->GetRange(
                comp_range.GetAddressOf())) || !comp_range) {
            return;
        }
    }

    std::vector<wchar_t> buf(
        kMaxCommitUndoDisplayChars + 2, L'\0');
    ULONG fetched_chars = 0;
    comp_range->GetText(
        ec, 0, buf.data(),
        static_cast<ULONG>(kMaxCommitUndoDisplayChars + 1),
        &fetched_chars);
    std::wstring display(buf.data(), fetched_chars);
    if (!display_override.empty() && display != display_override) {
        // Changed after the transform - capitalised at a sentence start, say.
        // Nothing is captured for this word, and the entry for the word before
        // it no longer describes the last word committed either.
        SecureEraseString(display);
        SecureEraseVector(buf);
        ClearLastCommitUndo();
        return;
    }
    std::wstring raw = engine_.GetRawString();
    core::EngineDisplayResult engine_display = engine_.GetDisplayResult();
    if (transform_kind == CommitUndoEntry::TransformKind::None &&
        engine_display.HasSpellerCorrection()) {
        transform_kind = CommitUndoEntry::TransformKind::SpellerCorrection;
    }

    const std::wstring_view restore_text = original_text.empty()
        ? std::wstring_view(raw)
        : original_text;
    if (!ShouldCaptureCommitUndo(restore_text, display)) {
        SecureEraseString(engine_display.text);
        SecureEraseString(raw);
        SecureEraseString(display);
        SecureEraseVector(buf);
        return;
    }

    CommitUndoEntry entry;
    entry.raw_keys = raw;
    entry.keeps_typed_spelling = engine_.KeepsTypedSpelling();
    entry.original_text.assign(original_text);
    entry.display_text = display;
    entry.method = engine_.GetInputMethod();
    entry.transform_kind = transform_kind;
    entry.committed_tick = GetTickCount64();
    entry.hwnd = GetBestFocusWindow();
    entry.expected_context = ComPtr<ITfContext>(pic);
    entry.is_tsf = true;

    ComPtr<ITfRange> committed_text_range;
    HRESULT hrCommittedRange = comp_range->Clone(committed_text_range.GetAddressOf());
    HRESULT hrCommittedGravity = E_FAIL;
    if (SUCCEEDED(hrCommittedRange) && committed_text_range) {
        hrCommittedGravity = committed_text_range->SetGravity(
            ec, TF_GRAVITY_FORWARD, TF_GRAVITY_BACKWARD);
        if (SUCCEEDED(hrCommittedGravity)) {
            entry.committed_text_range = committed_text_range;
        } else {
            committed_text_range.Reset();
        }
    }

    ComPtr<ITfRange> caret_range;
    if (SUCCEEDED(comp_range->Clone(caret_range.GetAddressOf())) && caret_range) {
        caret_range->Collapse(ec, TF_ANCHOR_END);
        entry.expected_caret_range = caret_range;
    }

    ClearLastCommitUndo();
    last_commit_undo_ = entry;
    logger::LogFormat(logger::Level::Info,
                      L"CaptureCommitUndo (TSF): raw_len=%zu, display_len=%zu, range_hr=0x%08X, gravity_hr=0x%08X, stored_range=%d",
                      raw.length(), display.length(), hrCommittedRange,
                      hrCommittedGravity, entry.committed_text_range ? 1 : 0);
    SecureClearCommitUndoEntry(entry);
    SecureEraseString(engine_display.text);
    SecureEraseString(raw);
    SecureEraseString(display);
    SecureEraseVector(buf);
}

void VietnameseIME::CaptureCommitUndoDirectInlineTsf(
    TfEditCookie ec, ITfContext* pic,
    std::wstring_view committed_display,
    CommitUndoEntry::TransformKind transform_kind,
    std::wstring_view original_text,
    ITfRange* committed_range_override) {
    if (!pic || committed_display.empty()) {
        return;
    }

    std::wstring raw = engine_.GetRawString();
    std::wstring display(committed_display);
    const std::wstring_view restore_text = original_text.empty()
        ? std::wstring_view(raw)
        : original_text;
    if (!ShouldCaptureCommitUndo(restore_text, display)) {
        SecureEraseString(raw);
        SecureEraseString(display);
        return;
    }

    TF_SELECTION selection{};
    ULONG fetched = 0;
    ComPtr<ITfRange> caret_range;
    if (FAILED(pic->GetSelection(
            ec, TF_DEFAULT_SELECTION, 1, &selection, &fetched)) ||
        fetched == 0 || !selection.range) {
        SecureEraseString(raw);
        SecureEraseString(display);
        return;
    }
    caret_range.Attach(selection.range);

    ComPtr<ITfRange> committed_range;
    LONG shifted = 0;
    HRESULT hrRange = S_OK;
    if (committed_range_override) {
        hrRange = committed_range_override->Clone(
            committed_range.GetAddressOf());
        shifted = -static_cast<LONG>(display.length());
    } else {
        hrRange = caret_range->Clone(committed_range.GetAddressOf());
        if (SUCCEEDED(hrRange) && committed_range) {
            committed_range->Collapse(ec, TF_ANCHOR_END);
            hrRange = committed_range->ShiftStart(
                ec, -static_cast<LONG>(display.length()), &shifted, nullptr);
        }
    }
    if (FAILED(hrRange) || !committed_range ||
        shifted != -static_cast<LONG>(display.length())) {
        SecureEraseString(raw);
        SecureEraseString(display);
        return;
    }

    std::vector<wchar_t> verified_text(display.length() + 1, L'\0');
    ULONG verified_fetched = 0;
    const HRESULT hrVerify = committed_range->GetText(
        ec, 0, verified_text.data(),
        static_cast<ULONG>(display.length()), &verified_fetched);
    const bool text_matches = SUCCEEDED(hrVerify) &&
        verified_fetched == display.length() &&
        std::wstring_view(verified_text.data(), verified_fetched) == display;
    const HRESULT hrGravity = text_matches
        ? committed_range->SetGravity(
              ec, TF_GRAVITY_FORWARD, TF_GRAVITY_BACKWARD)
        : E_FAIL;
    SecureEraseVector(verified_text);
    if (!text_matches || FAILED(hrGravity)) {
        SecureEraseString(raw);
        SecureEraseString(display);
        return;
    }

    CommitUndoEntry entry;
    entry.raw_keys = raw;
    entry.keeps_typed_spelling = engine_.KeepsTypedSpelling();
    entry.original_text.assign(original_text);
    entry.display_text = display;
    entry.method = engine_.GetInputMethod();
    entry.transform_kind = transform_kind;
    entry.committed_tick = GetTickCount64();
    entry.hwnd = GetBestFocusWindow();
    entry.expected_context = ComPtr<ITfContext>(pic);
    entry.committed_text_range = committed_range;
    entry.expected_caret_range = caret_range;
    entry.is_tsf = true;

    ClearLastCommitUndo();
    last_commit_undo_ = entry;
    logger::LogFormat(
        logger::Level::Info,
        L"CaptureCommitUndo (TSF direct): raw_len=%zu, display_len=%zu, kind=%d",
        raw.length(), display.length(), static_cast<int>(transform_kind));
    SecureClearCommitUndoEntry(entry);
    SecureEraseString(raw);
    SecureEraseString(display);
}

void VietnameseIME::CaptureCommitUndoDirectInline(
    HWND hwnd, bool is_scintilla,
    std::wstring_view committed_display,
    CommitUndoEntry::TransformKind transform_kind,
    std::wstring_view original_text,
    std::optional<size_t> expected_caret_override) {
    core::EngineDisplayResult engine_display = engine_.GetDisplayResult();
    std::wstring display = committed_display.empty()
        ? engine_display.text
        : std::wstring(committed_display);
    std::wstring raw = engine_.GetRawString();

    const std::wstring_view restore_text = original_text.empty()
        ? std::wstring_view(raw)
        : original_text;
    if (!ShouldCaptureCommitUndo(restore_text, display)) {
        SecureEraseString(engine_display.text);
        SecureEraseString(raw);
        SecureEraseString(display);
        return;
    }

    CommitUndoEntry entry;
    entry.raw_keys = raw;
    entry.keeps_typed_spelling = engine_.KeepsTypedSpelling();
    entry.original_text.assign(original_text);
    entry.display_text = display;
    entry.method = engine_.GetInputMethod();
    if (transform_kind == CommitUndoEntry::TransformKind::None &&
        engine_display.HasSpellerCorrection()) {
        transform_kind = CommitUndoEntry::TransformKind::SpellerCorrection;
    }
    entry.transform_kind = transform_kind;
    entry.committed_tick = GetTickCount64();
    entry.hwnd = hwnd;
    entry.is_tsf = false;

    if (expected_caret_override) {
        entry.expected_caret_offset = *expected_caret_override;
    } else if (is_scintilla) {
        entry.expected_caret_offset = scintilla_direct_inline_start_ + scintilla_direct_inline_byte_length_;
    } else {
        DWORD sel_start = 0;
        DWORD sel_end = 0;
        ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start), reinterpret_cast<LPARAM>(&sel_end));
        entry.expected_caret_offset = static_cast<size_t>(sel_end);
    }

    ClearLastCommitUndo();
    last_commit_undo_ = entry;
    logger::LogFormat(logger::Level::Info,
                      L"CaptureCommitUndo (Direct): raw_len=%zu, display_len=%zu, scintilla=%d, offset=%zu",
                      raw.length(), display.length(), is_scintilla, entry.expected_caret_offset);
    SecureClearCommitUndoEntry(entry);
    SecureEraseString(engine_display.text);
    SecureEraseString(raw);
    SecureEraseString(display);
}

bool VietnameseIME::TryRestoreLastCommittedRaw(
    TfEditCookie ec, ITfContext* pic, bool from_backspace, bool as_typed) {
    last_restore_host_unreadable_ = false;
    if (last_commit_undo_ && !last_commit_undo_->original_text.empty()) {
        ClearLastCommitUndo();
        return false;
    }

    enum class VerificationFailureStage {
        Preconditions = 1,
        Context,
        Selection,
        Empty,
        Clone,
        Shift,
        Read,
        Match,
        StoredClone,
        StoredRead,
        StoredBoundary,
        StoredCaret,
        StoredReady,
    };

    if (!last_commit_undo_ || !last_commit_undo_->is_tsf || !pic) {
        logger::LogFormat(
            logger::Level::Warning,
            L"TSF restore verify failed: stage=%d, entry=%d, tsf=%d, context=%d",
            static_cast<int>(VerificationFailureStage::Preconditions),
            last_commit_undo_.has_value() ? 1 : 0,
            last_commit_undo_ && last_commit_undo_->is_tsf ? 1 : 0,
            pic ? 1 : 0);
        return false;
    }

    const bool telegram_tsf = IsTelegramProcess();
    const bool same_tsf_context = telegram_tsf &&
                                  IsSameComObject(pic, last_commit_undo_->expected_context.Get());
    const bool context_valid = telegram_tsf
        ? same_tsf_context
        : GetBestFocusWindow() == last_commit_undo_->hwnd;
    if (!context_valid) {
        logger::LogFormat(
            logger::Level::Warning,
            L"TSF restore verify failed: stage=%d, telegram=%d, context=%d, display_len=%zu, raw_len=%zu",
            static_cast<int>(VerificationFailureStage::Context),
            telegram_tsf ? 1 : 0, context_valid ? 1 : 0,
            last_commit_undo_->display_text.length(),
            last_commit_undo_->raw_keys.length());
        ClearLastCommitUndo();
        return false;
    }

    TF_SELECTION sel{};
    ULONG fetched = 0;
    const HRESULT hrSelection = pic->GetSelection(
        ec, TF_DEFAULT_SELECTION, 1, &sel, &fetched);
    ComPtr<ITfRange> range;
    if (sel.range) {
        range.Attach(sel.range);
    }
    if (FAILED(hrSelection) || fetched == 0 || !range) {
        logger::LogFormat(
            logger::Level::Warning,
            L"TSF restore verify failed: stage=%d, selection_hr=0x%08X, fetched=%u, range=%d, display_len=%zu, raw_len=%zu",
            static_cast<int>(VerificationFailureStage::Selection),
            hrSelection, fetched, range ? 1 : 0,
            last_commit_undo_->display_text.length(), last_commit_undo_->raw_keys.length());
        ClearLastCommitUndo();
        return false;
    }

    BOOL empty = TRUE;
    const HRESULT hrEmpty = range->IsEmpty(ec, &empty);
    if (FAILED(hrEmpty) || !empty) {
        logger::LogFormat(
            logger::Level::Warning,
            L"TSF restore verify failed: stage=%d, telegram=%d, empty_hr=0x%08X, empty=%d, display_len=%zu, raw_len=%zu",
            static_cast<int>(VerificationFailureStage::Empty),
            telegram_tsf ? 1 : 0, hrEmpty, empty ? 1 : 0,
            last_commit_undo_->display_text.length(), last_commit_undo_->raw_keys.length());
        ClearLastCommitUndo();
        return false;
    }

    {
        ComPtr<ITfRange> verify_range;
        bool match_found = false;
        bool has_trailing_space = false;
        bool used_stored_range_fallback = false;
        std::wstring matched_text;
        const size_t display_length = last_commit_undo_->display_text.length();
        ComPtr<ITfRange> stored_word_range;
        ComPtr<ITfRange> stored_boundary_range;

        struct CandidateVerificationStatus {
            HRESULT clone_hr = E_FAIL;
            HRESULT shift_hr = E_FAIL;
            HRESULT read_hr = E_FAIL;
            LONG shifted = 0;
            ULONG fetched = 0;
            bool shift_succeeded = false;
            bool read_succeeded = false;
            bool matched = false;
        };

        CandidateVerificationStatus exact_status;
        exact_status.clone_hr = range->Clone(verify_range.GetAddressOf());
        CandidateVerificationStatus spaced_status;

        auto verify_candidate = [&](ITfRange* candidate,
                                     size_t expected_length,
                                     bool candidate_has_trailing_space,
                                     CandidateVerificationStatus& status) -> bool {
            if (!candidate || expected_length == 0 ||
                expected_length > static_cast<size_t>((std::numeric_limits<ULONG>::max)())) {
                return false;
            }

            std::wstring text_buf(expected_length, L'\0');
            status.read_hr = candidate->GetText(
                ec, 0, &text_buf[0], static_cast<ULONG>(text_buf.size()), &status.fetched);
            status.read_succeeded = SUCCEEDED(status.read_hr) &&
                                    status.fetched == static_cast<ULONG>(text_buf.size());
            bool matched = status.read_succeeded;
            if (matched) {
                matched = candidate_has_trailing_space
                    ? text_buf.back() == L' ' &&
                      text_buf.compare(0, display_length, last_commit_undo_->display_text) == 0
                    : text_buf == last_commit_undo_->display_text;
            }
            if (matched) {
                matched_text = std::move(text_buf);
            }
            status.matched = matched;
            SecureEraseString(text_buf);
            return matched;
        };

        if (SUCCEEDED(exact_status.clone_hr) && verify_range) {
            const LONG to_shift = -static_cast<LONG>(display_length);
            exact_status.shift_hr = verify_range->ShiftStart(
                ec, to_shift, &exact_status.shifted, nullptr);
            exact_status.shift_succeeded = SUCCEEDED(exact_status.shift_hr) &&
                (exact_status.shifted == to_shift || exact_status.shifted == -to_shift);
            if (exact_status.shift_succeeded) {
                match_found = verify_candidate(
                    verify_range.Get(), display_length, false, exact_status);
            }
        }

        if (!match_found) {
            verify_range.Reset();
            spaced_status.clone_hr = range->Clone(verify_range.GetAddressOf());
            if (SUCCEEDED(spaced_status.clone_hr) && verify_range) {
                const size_t boundary_length = display_length + 1;
                const LONG to_shift_space = -static_cast<LONG>(boundary_length);
                spaced_status.shift_hr = verify_range->ShiftStart(
                    ec, to_shift_space, &spaced_status.shifted, nullptr);
                spaced_status.shift_succeeded = SUCCEEDED(spaced_status.shift_hr) &&
                    (spaced_status.shifted == to_shift_space ||
                     spaced_status.shifted == -to_shift_space);
                if (spaced_status.shift_succeeded) {
                    match_found = verify_candidate(
                        verify_range.Get(), boundary_length, true, spaced_status);
                    has_trailing_space = match_found;
                }
            }
        }

        const bool selection_path_unreadable =
            !spaced_status.shift_succeeded || !spaced_status.read_succeeded;
        if (!match_found && telegram_tsf && selection_path_unreadable) {
            HRESULT hrStoredClone = E_POINTER;
            HRESULT hrStoredRead = E_FAIL;
            ULONG stored_fetched = 0;
            bool stored_word_matches = false;
            HRESULT hrBoundaryClone = E_FAIL;
            HRESULT hrBoundaryCollapse = E_FAIL;
            HRESULT hrBoundaryShift = E_FAIL;
            LONG boundary_shifted = 0;
            HRESULT hrBoundaryRead = E_FAIL;
            ULONG boundary_fetched = 0;
            bool boundary_is_space = false;
            HRESULT hrBoundaryEndClone = E_FAIL;
            HRESULT hrBoundaryEndCollapse = E_FAIL;
            HRESULT hrCaretStart = E_FAIL;
            HRESULT hrCaretEnd = E_FAIL;
            LONG caret_start_comparison = 1;
            LONG caret_end_comparison = 1;
            bool caret_at_boundary_end = false;
            HRESULT hrCombinedClone = E_FAIL;
            HRESULT hrCombinedShift = E_FAIL;
            LONG combined_shifted = 0;

            if (last_commit_undo_->committed_text_range) {
                hrStoredClone = last_commit_undo_->committed_text_range->Clone(
                    stored_word_range.GetAddressOf());
            }
            if (SUCCEEDED(hrStoredClone) && stored_word_range &&
                display_length < static_cast<size_t>((std::numeric_limits<ULONG>::max)())) {
                std::wstring stored_text(display_length + 1, L'\0');
                hrStoredRead = stored_word_range->GetText(
                    ec, 0, stored_text.data(), static_cast<ULONG>(stored_text.size()),
                    &stored_fetched);
                stored_word_matches = SUCCEEDED(hrStoredRead) &&
                    stored_fetched == display_length &&
                    stored_text.compare(0, display_length,
                                        last_commit_undo_->display_text) == 0;
                SecureEraseString(stored_text);
            }

            if (stored_word_matches) {
                hrBoundaryClone = stored_word_range->Clone(
                    stored_boundary_range.GetAddressOf());
                if (SUCCEEDED(hrBoundaryClone) && stored_boundary_range) {
                    hrBoundaryCollapse = stored_boundary_range->Collapse(
                        ec, TF_ANCHOR_END);
                }
                if (SUCCEEDED(hrBoundaryCollapse)) {
                    hrBoundaryShift = stored_boundary_range->ShiftEnd(
                        ec, 1, &boundary_shifted, nullptr);
                }
                if (SUCCEEDED(hrBoundaryShift) && boundary_shifted == 1) {
                    wchar_t boundary_text[2] = {0, 0};
                    hrBoundaryRead = stored_boundary_range->GetText(
                        ec, 0, boundary_text, 2, &boundary_fetched);
                    boundary_is_space = SUCCEEDED(hrBoundaryRead) &&
                        boundary_fetched == 1 && boundary_text[0] == L' ';
                    SecureEraseBuffer(boundary_text, std::size(boundary_text));
                }
            }

            ComPtr<ITfRange> boundary_end;
            if (boundary_is_space) {
                hrBoundaryEndClone = stored_boundary_range->Clone(
                    boundary_end.GetAddressOf());
                if (SUCCEEDED(hrBoundaryEndClone) && boundary_end) {
                    hrBoundaryEndCollapse = boundary_end->Collapse(ec, TF_ANCHOR_END);
                }
                if (SUCCEEDED(hrBoundaryEndCollapse)) {
                    hrCaretStart = range->CompareStart(
                        ec, boundary_end.Get(), TF_ANCHOR_START,
                        &caret_start_comparison);
                    hrCaretEnd = range->CompareEnd(
                        ec, boundary_end.Get(), TF_ANCHOR_END,
                        &caret_end_comparison);
                    caret_at_boundary_end = SUCCEEDED(hrCaretStart) &&
                        SUCCEEDED(hrCaretEnd) &&
                        caret_start_comparison == 0 &&
                        caret_end_comparison == 0;
                }
            }

            bool fallback_accepted = CanUseStoredTsfRangeFallback(
                telegram_tsf, selection_path_unreadable, stored_word_matches,
                boundary_is_space, caret_at_boundary_end);
            if (fallback_accepted) {
                verify_range.Reset();
                hrCombinedClone = stored_word_range->Clone(
                    verify_range.GetAddressOf());
                if (SUCCEEDED(hrCombinedClone) && verify_range) {
                    hrCombinedShift = verify_range->ShiftEnd(
                        ec, 1, &combined_shifted, nullptr);
                }
                fallback_accepted = SUCCEEDED(hrCombinedClone) &&
                    SUCCEEDED(hrCombinedShift) && combined_shifted == 1;
            }

            VerificationFailureStage fallback_stage =
                VerificationFailureStage::StoredReady;
            if (FAILED(hrStoredClone) || !stored_word_range) {
                fallback_stage = VerificationFailureStage::StoredClone;
            } else if (!stored_word_matches) {
                fallback_stage = VerificationFailureStage::StoredRead;
            } else if (!boundary_is_space) {
                fallback_stage = VerificationFailureStage::StoredBoundary;
            } else if (!caret_at_boundary_end) {
                fallback_stage = VerificationFailureStage::StoredCaret;
            } else if (FAILED(hrCombinedClone) || FAILED(hrCombinedShift) ||
                       combined_shifted != 1) {
                fallback_stage = VerificationFailureStage::StoredBoundary;
            }

            logger::LogFormat(
                fallback_accepted ? logger::Level::Info : logger::Level::Warning,
                L"Telegram stored-range verify: stage=%d, clone_hr=0x%08X, "
                L"word_read_hr=0x%08X, word_fetched=%u, word_match=%d, "
                L"boundary_clone_hr=0x%08X, boundary_collapse_hr=0x%08X, "
                L"boundary_shift_hr=0x%08X, boundary_shift=%ld, "
                L"boundary_read_hr=0x%08X, boundary_fetched=%u, boundary_match=%d, "
                L"boundary_end_clone_hr=0x%08X, boundary_end_collapse_hr=0x%08X, "
                L"caret_start_hr=0x%08X, caret_start_cmp=%ld, "
                L"caret_end_hr=0x%08X, caret_end_cmp=%ld, caret_match=%d, "
                L"combined_clone_hr=0x%08X, combined_shift_hr=0x%08X, "
                L"combined_shift=%ld, accepted=%d, display_len=%zu, raw_len=%zu",
                static_cast<int>(fallback_stage), hrStoredClone,
                hrStoredRead, stored_fetched, stored_word_matches ? 1 : 0,
                hrBoundaryClone, hrBoundaryCollapse, hrBoundaryShift,
                boundary_shifted, hrBoundaryRead, boundary_fetched,
                boundary_is_space ? 1 : 0, hrBoundaryEndClone,
                hrBoundaryEndCollapse, hrCaretStart, caret_start_comparison,
                hrCaretEnd, caret_end_comparison,
                caret_at_boundary_end ? 1 : 0, hrCombinedClone,
                hrCombinedShift, combined_shifted,
                fallback_accepted ? 1 : 0, display_length,
                last_commit_undo_->raw_keys.length());

            if (fallback_accepted) {
                SecureEraseString(matched_text);
                matched_text.reserve(display_length + 1);
                matched_text.assign(last_commit_undo_->display_text);
                matched_text.push_back(L' ');
                match_found = true;
                has_trailing_space = true;
                used_stored_range_fallback = true;
            }
        }

        if (!match_found) {
            const bool clone_succeeded = SUCCEEDED(exact_status.clone_hr) ||
                                         SUCCEEDED(spaced_status.clone_hr);
            const bool shift_succeeded = exact_status.shift_succeeded ||
                                         spaced_status.shift_succeeded;
            const bool read_succeeded = exact_status.read_succeeded ||
                                        spaced_status.read_succeeded;
            VerificationFailureStage stage = VerificationFailureStage::Match;
            if (!clone_succeeded) {
                stage = VerificationFailureStage::Clone;
            } else if (!shift_succeeded) {
                stage = VerificationFailureStage::Shift;
            } else if (!read_succeeded) {
                stage = VerificationFailureStage::Read;
            }
            // The host would not let the text before the caret be read, which
            // is not the same as the text being something else. Excel's cell
            // editor is one: the range will not move back over what was
            // committed (shift 0, read E_FAIL). See RestoreEnglishForHotkey.
            // A range that moved back part of the way met the start of the
            // document: the text there is readable, and shorter than the word,
            // so it is not the word. Counted unreadable, that had Alt+Backspace
            // near the start of a document retype the word blind over
            // whatever was there.
            const bool range_moved =
                exact_status.shifted != 0 || spaced_status.shifted != 0;
            last_restore_host_unreadable_ =
                stage == VerificationFailureStage::Clone ||
                stage == VerificationFailureStage::Read ||
                (stage == VerificationFailureStage::Shift && !range_moved);
            logger::LogFormat(
                logger::Level::Warning,
                L"TSF restore verify failed: stage=%d, telegram=%d, "
                L"exact_clone_hr=0x%08X, exact_shift_hr=0x%08X, exact_shift=%ld, "
                L"exact_read_hr=0x%08X, exact_fetched=%u, exact_match=%d, "
                L"spaced_clone_hr=0x%08X, spaced_shift_hr=0x%08X, spaced_shift=%ld, "
                L"spaced_read_hr=0x%08X, spaced_fetched=%u, spaced_match=%d, "
                L"display_len=%zu, raw_len=%zu",
                static_cast<int>(stage), telegram_tsf ? 1 : 0,
                exact_status.clone_hr, exact_status.shift_hr, exact_status.shifted,
                exact_status.read_hr, exact_status.fetched, exact_status.matched ? 1 : 0,
                spaced_status.clone_hr, spaced_status.shift_hr, spaced_status.shifted,
                spaced_status.read_hr, spaced_status.fetched, spaced_status.matched ? 1 : 0,
                display_length, last_commit_undo_->raw_keys.length());
        }

        // The caret right after the word, which ended without a space: an arrow
        // key, a click. Backspace takes a letter off there. Reopening the word
        // ate the key, nothing went, and the next letter joined the word:
        // "nguoi72", Right, Backspace, "a" came out nguoi72a. Esc and
        // Alt+Backspace do want the word there.
        if (match_found && from_backspace && !has_trailing_space) {
            SecureEraseString(matched_text);
            ClearLastCommitUndo();
            return false;
        }

        if (match_found && verify_range) {
                    logger::LogFormat(logger::Level::Info, L"TryRestoreLastCommittedRaw (TSF) match: replacing word (len: %zu) with raw (len: %zu)",
                                      last_commit_undo_->display_text.length(), last_commit_undo_->raw_keys.length());

                    if (telegram_tsf) {
                        ComPtr<ITfRange> original_caret;
                        ComPtr<ITfRange> restore_anchor;
                        ComPtr<ITfRange> transaction_range;
                        ComPtr<ITfRange> boundary_range;
                        HRESULT hrOriginalCaret = range->Clone(original_caret.GetAddressOf());
                        HRESULT hrRestoreAnchor = verify_range->Clone(restore_anchor.GetAddressOf());
                        if (SUCCEEDED(hrRestoreAnchor) && restore_anchor) {
                            hrRestoreAnchor = restore_anchor->Collapse(ec, TF_ANCHOR_START);
                        }

                        HRESULT hrRangePrep = S_OK;
                        if (used_stored_range_fallback) {
                            hrRangePrep = stored_word_range->Clone(
                                transaction_range.GetAddressOf());
                            if (SUCCEEDED(hrRangePrep) && transaction_range) {
                                hrRangePrep = stored_boundary_range->Clone(
                                    boundary_range.GetAddressOf());
                            }
                            if (SUCCEEDED(hrRangePrep) && !boundary_range) {
                                hrRangePrep = E_POINTER;
                            }
                        } else if (has_trailing_space) {
                            hrRangePrep = verify_range->Clone(transaction_range.GetAddressOf());
                            if (SUCCEEDED(hrRangePrep) && transaction_range) {
                                LONG shifted_end = 0;
                                hrRangePrep = transaction_range->ShiftEnd(
                                    ec, -1, &shifted_end, nullptr);
                                if (SUCCEEDED(hrRangePrep) &&
                                    shifted_end != -1 && shifted_end != 1) {
                                    hrRangePrep = E_FAIL;
                                }
                            }
                            if (SUCCEEDED(hrRangePrep)) {
                                hrRangePrep = verify_range->Clone(boundary_range.GetAddressOf());
                            }
                            if (SUCCEEDED(hrRangePrep) && boundary_range) {
                                LONG shifted_start = 0;
                                const LONG display_shift =
                                    static_cast<LONG>(display_length);
                                hrRangePrep = boundary_range->ShiftStart(
                                    ec, display_shift, &shifted_start, nullptr);
                                if (SUCCEEDED(hrRangePrep) &&
                                    shifted_start != display_shift &&
                                    shifted_start != -display_shift) {
                                    hrRangePrep = E_FAIL;
                                }
                            }
                        } else {
                            transaction_range = verify_range;
                        }

                        ReplayCommittedWord(*last_commit_undo_);
                        std::wstring restored_display = engine_.GetDisplayString();
                        const bool replay_valid = !restored_display.empty();
                        HRESULT hrRemove = E_FAIL;
                        HRESULT hrCollapse = has_trailing_space ? hrRangePrep : E_FAIL;
                        HRESULT hrComp = E_FAIL;
                        HRESULT hrUpdate = E_FAIL;
                        HRESULT hrCaret = E_FAIL;
                        bool caret_positioned = false;
                        bool text_removed = false;

                        auto verify_current_selection = [&]() -> bool {
                            if (matched_text.empty() ||
                                matched_text.length() >
                                    static_cast<size_t>((std::numeric_limits<ULONG>::max)())) {
                                return false;
                            }

                            TF_SELECTION current_selection{};
                            ULONG current_fetched = 0;
                            if (FAILED(pic->GetSelection(
                                    ec, TF_DEFAULT_SELECTION, 1,
                                    &current_selection, &current_fetched)) ||
                                current_fetched == 0 ||
                                !current_selection.range) {
                                return false;
                            }

                            ComPtr<ITfRange> current_range;
                            current_range.Attach(current_selection.range);
                            BOOL selection_empty = TRUE;
                            if (FAILED(current_range->IsEmpty(ec, &selection_empty)) ||
                                !selection_empty) {
                                return false;
                            }

                            LONG shifted = 0;
                            const LONG to_shift =
                                -static_cast<LONG>(matched_text.length());
                            if (FAILED(current_range->ShiftStart(
                                    ec, to_shift, &shifted, nullptr)) ||
                                (shifted != to_shift && shifted != -to_shift)) {
                                return false;
                            }

                            std::wstring text_buf(matched_text.length(), L'\0');
                            ULONG fetched_chars = 0;
                            const HRESULT hrText = current_range->GetText(
                                ec, 0, &text_buf[0],
                                static_cast<ULONG>(text_buf.size()), &fetched_chars);
                            const bool matched =
                                SUCCEEDED(hrText) &&
                                fetched_chars == static_cast<ULONG>(text_buf.size()) &&
                                text_buf == matched_text;
                            SecureEraseString(text_buf);
                            return matched;
                        };

                        SelectionUpdateScope selection_update_scope(is_updating_selection_);

                        auto rollback_telegram_restore = [&]() -> bool {
                            HRESULT hrAbort = S_OK;
                            if (HasActiveComposition()) {
                                hrAbort = AbortComposition(ec);
                            }

                            engine_.SecureClear();
                            HRESULT hrRestoreText = text_removed ? S_FALSE : S_OK;
                            HRESULT hrRestoreSelection = S_FALSE;
                            if (text_removed && has_trailing_space && transaction_range) {
                                // The trailing boundary was the only text removed in
                                // the canonical Telegram transaction. Reapply the
                                // word through the original word range first so a
                                // failed abort cannot duplicate it, then restore the
                                // single verified delimiter.
                                hrRestoreText = transaction_range->SetText(
                                    ec, 0, last_commit_undo_->display_text.c_str(),
                                    static_cast<LONG>(last_commit_undo_->display_text.length()));
                                if (SUCCEEDED(hrRestoreText)) {
                                    hrRestoreText = transaction_range->Collapse(
                                        ec, TF_ANCHOR_END);
                                }
                                if (SUCCEEDED(hrRestoreText)) {
                                    hrRestoreText = transaction_range->SetText(
                                        ec, 0, L" ", 1);
                                }
                                if (SUCCEEDED(hrRestoreText)) {
                                    hrRestoreText = transaction_range->Collapse(
                                        ec, TF_ANCHOR_END);
                                }
                                if (SUCCEEDED(hrRestoreText)) {
                                    TF_SELECTION restore_selection{};
                                    restore_selection.range = transaction_range.Get();
                                    restore_selection.style = sel.style;
                                    hrRestoreSelection = pic->SetSelection(
                                        ec, 1, &restore_selection);
                                }
                            } else if (text_removed && restore_anchor) {
                                hrRestoreText = restore_anchor->SetText(
                                    ec, 0, matched_text.c_str(),
                                    static_cast<LONG>(matched_text.length()));
                                if (SUCCEEDED(hrRestoreText)) {
                                    hrRestoreText = restore_anchor->Collapse(ec, TF_ANCHOR_END);
                                    if (SUCCEEDED(hrRestoreText)) {
                                        TF_SELECTION restore_selection{};
                                        restore_selection.range = restore_anchor.Get();
                                        restore_selection.style = sel.style;
                                        hrRestoreSelection = pic->SetSelection(
                                            ec, 1, &restore_selection);
                                    }
                                }
                            } else if (!text_removed && original_caret) {
                                TF_SELECTION restore_selection{};
                                restore_selection.range = original_caret.Get();
                                restore_selection.style = sel.style;
                                hrRestoreSelection = pic->SetSelection(
                                    ec, 1, &restore_selection);
                            }

                            bool rollback_text_verified = false;
                            bool rollback_selection_verified = false;
                            if (SUCCEEDED(hrRestoreSelection)) {
                                const bool verified = verify_current_selection();
                                rollback_text_verified = verified;
                                rollback_selection_verified = verified;
                            }
                            const bool rollback_verified =
                                rollback_text_verified && rollback_selection_verified &&
                                SUCCEEDED(hrAbort);
                            bool boundary_removed_for_backspace = false;
                            bool native_replay_succeeded = false;
                            HRESULT hrBoundaryFallback = E_FAIL;
                            HRESULT hrNativeReplay = E_FAIL;
                            if (from_backspace && has_trailing_space && rollback_verified) {
                                ComPtr<ITfRange> fallback_boundary;
                                if (text_removed && transaction_range) {
                                    hrBoundaryFallback = transaction_range->Clone(
                                        fallback_boundary.GetAddressOf());
                                    if (SUCCEEDED(hrBoundaryFallback) && fallback_boundary) {
                                        LONG shifted_start = 0;
                                        hrBoundaryFallback = fallback_boundary->ShiftStart(
                                            ec, -1, &shifted_start, nullptr);
                                        if (SUCCEEDED(hrBoundaryFallback) &&
                                            shifted_start != -1 && shifted_start != 1) {
                                            hrBoundaryFallback = E_FAIL;
                                        }
                                    }
                                } else if (boundary_range) {
                                    // If deleting the delimiter failed before any
                                    // mutation, boundary_range is already the exact
                                    // verified one-character range.
                                    hrBoundaryFallback = boundary_range->Clone(
                                        fallback_boundary.GetAddressOf());
                                }
                                if (SUCCEEDED(hrBoundaryFallback) && fallback_boundary) {
                                    std::wstring boundary_text(1, L'\0');
                                    ULONG boundary_fetched = 0;
                                    const HRESULT hrBoundaryText = fallback_boundary->GetText(
                                        ec, 0, &boundary_text[0], 1, &boundary_fetched);
                                    const bool boundary_matches =
                                        SUCCEEDED(hrBoundaryText) &&
                                        boundary_fetched == 1 && boundary_text[0] == L' ';
                                    SecureEraseString(boundary_text);
                                    if (boundary_matches) {
                                        hrBoundaryFallback = fallback_boundary->SetText(
                                            ec, 0, L"", 0);
                                        if (SUCCEEDED(hrBoundaryFallback)) {
                                            // The delimiter is gone even if caret
                                            // positioning below is rejected.
                                            boundary_removed_for_backspace = true;
                                            hrBoundaryFallback = fallback_boundary->Collapse(
                                                ec, TF_ANCHOR_START);
                                            if (SUCCEEDED(hrBoundaryFallback)) {
                                                TF_SELECTION fallback_selection{};
                                                fallback_selection.range = fallback_boundary.Get();
                                                fallback_selection.style = sel.style;
                                                hrBoundaryFallback = pic->SetSelection(
                                                    ec, 1, &fallback_selection);
                                            }
                                        }
                                    }
                                }

                                if (!boundary_removed_for_backspace) {
                                    INPUT inputs[2]{};
                                    inputs[0].type = INPUT_KEYBOARD;
                                    inputs[0].ki.wVk = VK_BACK;
                                    inputs[0].ki.dwExtraInfo = 0xDEADC0DE;
                                    inputs[1].type = INPUT_KEYBOARD;
                                    inputs[1].ki.wVk = VK_BACK;
                                    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
                                    inputs[1].ki.dwExtraInfo = 0xDEADC0DE;
                                    const UINT sent = ::SendInput(
                                        2, inputs, sizeof(INPUT));
                                    hrNativeReplay = sent == 2 ? S_OK : E_FAIL;
                                    native_replay_succeeded = sent == 2;
                                }
                            }
                            const CommitUndoRollbackDisposition disposition =
                                DecideCommitUndoRollbackDisposition(
                                    rollback_text_verified,
                                    rollback_selection_verified,
                                    SUCCEEDED(hrAbort),
                                    has_trailing_space,
                                    from_backspace);
                            const bool consume_backspace = CanConsumeCommitUndoBackspace(
                                false,
                                rollback_verified,
                                has_trailing_space,
                                boundary_removed_for_backspace,
                                native_replay_succeeded);
                            logger::LogFormat(
                                logger::Level::Warning,
                                L"Telegram restore rollback: remove_hr=0x%08X, collapse_hr=0x%08X, "
                                L"start_hr=0x%08X, update_hr=0x%08X, abort_hr=0x%08X, "
                                L"restore_text_hr=0x%08X, restore_selection_hr=0x%08X, removed=%s, "
                                L"text_verified=%s, selection_verified=%s, boundary_removed=%s, "
                                L"native_replay=%s, consume=%s, disposition=%d, "
                                L"display_len=%zu, raw_len=%zu",
                                hrRemove, hrCollapse, hrComp, hrUpdate, hrAbort,
                                hrRestoreText, hrRestoreSelection, text_removed ? L"TRUE" : L"FALSE",
                                rollback_text_verified ? L"TRUE" : L"FALSE",
                                rollback_selection_verified ? L"TRUE" : L"FALSE",
                                boundary_removed_for_backspace ? L"TRUE" : L"FALSE",
                                native_replay_succeeded ? L"TRUE" : L"FALSE",
                                consume_backspace ? L"TRUE" : L"FALSE",
                                static_cast<int>(disposition),
                                matched_text.length(), last_commit_undo_->raw_keys.length());
                            logger::LogFormat(
                                logger::Level::Info,
                                L"Telegram restore fallback: boundary_hr=0x%08X, replay_hr=0x%08X",
                                hrBoundaryFallback, hrNativeReplay);
                            SecureEraseString(restored_display);
                            SecureEraseString(matched_text);
                            ClearLastCommitUndo();
                            return from_backspace && consume_backspace;
                        };

                        if (!replay_valid ||
                            FAILED(hrOriginalCaret) ||
                            FAILED(hrRestoreAnchor) ||
                            !restore_anchor ||
                            FAILED(hrRangePrep) ||
                            !transaction_range) {
                            return rollback_telegram_restore();
                        }

                        // Keep OnEndEdit out of the document transaction from the
                        // first text mutation through rollback/commit cleanup.
                        if (has_trailing_space) {
                            hrRemove = boundary_range
                                ? boundary_range->SetText(ec, 0, L"", 0)
                                : E_POINTER;
                        } else {
                            hrRemove = transaction_range->SetText(ec, 0, L"", 0);
                        }
                        text_removed = SUCCEEDED(hrRemove);
                        if (!has_trailing_space && SUCCEEDED(hrRemove)) {
                            hrCollapse = transaction_range->Collapse(ec, TF_ANCHOR_START);
                        }
                        if (SUCCEEDED(hrRemove) && SUCCEEDED(hrCollapse)) {
                            hrComp = StartComposition(ec, pic, transaction_range.Get());
                            if (SUCCEEDED(hrComp)) {
                                hrUpdate = UpdateCompositionText(
                                    ec, pic, transaction_range.Get(), restored_display);
                                if (SUCCEEDED(hrUpdate) && HasActiveComposition()) {
                                    ComPtr<ITfRange> comp_range;
                                    if (SUCCEEDED(active_composition_->GetRange(
                                            comp_range.GetAddressOf())) &&
                                        comp_range) {
                                        ComPtr<ITfRange> caret_range;
                                        hrCaret = comp_range->Clone(caret_range.GetAddressOf());
                                        if (SUCCEEDED(hrCaret) && caret_range) {
                                            hrCaret = caret_range->Collapse(ec, TF_ANCHOR_END);
                                        } else if (SUCCEEDED(hrCaret)) {
                                            hrCaret = E_POINTER;
                                        }
                                        if (SUCCEEDED(hrCaret) && caret_range) {
                                            TF_SELECTION caret_selection{};
                                            caret_selection.range = caret_range.Get();
                                            caret_selection.style = sel.style;
                                            // Telegram may not expose a synchronized
                                            // selection range for CompareStart here;
                                            // the direct SetSelection HRESULT is the
                                            // authoritative caret result.
                                            hrCaret = pic->SetSelection(
                                                ec, 1, &caret_selection);
                                        }
                                    }
                                }
                                caret_positioned = SUCCEEDED(hrCaret);
                            }
                        }

                        const CommitUndoResumeDisposition disposition =
                            DecideCommitUndoResumeDisposition(
                                SUCCEEDED(hrComp), SUCCEEDED(hrUpdate),
                                HasActiveComposition(), caret_positioned);
                        logger::LogFormat(
                            logger::Level::Info,
                            L"Telegram restore transaction: boundary=%s, remove_hr=0x%08X, "
                            L"collapse_hr=0x%08X, start_hr=0x%08X, update_hr=0x%08X, "
                            L"caret_hr=0x%08X, active=%s, caret=%s, disposition=%d, "
                            L"display_len=%zu, raw_len=%zu",
                            has_trailing_space ? L"TRUE" : L"FALSE",
                            hrRemove, hrCollapse, hrComp, hrUpdate, hrCaret,
                            HasActiveComposition() ? L"TRUE" : L"FALSE",
                            caret_positioned ? L"TRUE" : L"FALSE",
                            static_cast<int>(disposition),
                            restored_display.length(), last_commit_undo_->raw_keys.length());
                        if (disposition == CommitUndoResumeDisposition::ResumeComposition) {
                            SecureEraseString(restored_display);
                            SecureEraseString(matched_text);
                            ClearLastCommitUndo();
                            return true;
                        }
                        return rollback_telegram_restore();
                    }

                    // The keys as plain text, in a transitory store: real
                    // Backspaces and then the keys as characters, for the
                    // reason given below for resuming the word.
                    if (as_typed && IsTransitoryContext(pic)) {
                        // Real keys or nothing here, and the host refused
                        // them: the key is the host's.
                        if (injected_input_refused_) {
                            SecureEraseString(matched_text);
                            ClearLastCommitUndo();
                            return false;
                        }
                        NativeResumePlan as_typed_plan;
                        as_typed_plan.backspaces = matched_text.length();
                        as_typed_plan.literal.reserve(
                            last_commit_undo_->raw_keys.length() + 1);
                        as_typed_plan.literal.assign(last_commit_undo_->raw_keys);
                        if (has_trailing_space) {
                            as_typed_plan.literal.push_back(L' ');
                        }
                        pending_native_resume_ = std::move(as_typed_plan);
                        logger::LogFormat(
                            logger::Level::Info,
                            L"TryRestoreLastCommittedRaw: transitory store, "
                            L"keys as typed with %zu native Backspace(s)",
                            pending_native_resume_->backspaces);
                        engine_.Clear();
                        SecureEraseString(matched_text);
                        ClearLastCommitUndo();
                        return true;
                    }
                    is_updating_selection_ = true;
                    if (as_typed) {
                        // The keys go back as plain text where the word was,
                        // the space typed after it kept, and the caret after
                        // them - "ì " becomes "if ". Reopening the word here,
                        // as Esc does, replays the keys through the engine
                        // and shows ì again with the space gone, which read
                        // as a plain Backspace.
                        std::wstring restored = has_trailing_space
                            ? WithLastChar(last_commit_undo_->raw_keys, L' ')
                            : last_commit_undo_->raw_keys;
                        const HRESULT hrText = verify_range->SetText(
                            ec, 0, restored.c_str(),
                            static_cast<LONG>(restored.length()));
                        SecureEraseString(restored);
                        if (SUCCEEDED(hrText)) {
                            verify_range->Collapse(ec, TF_ANCHOR_END);
                            TF_SELECTION restored_selection{};
                            restored_selection.range = verify_range.Get();
                            restored_selection.style = sel.style;
                            restored_selection.style.ase = TF_AE_NONE;
                            restored_selection.style.fInterimChar = FALSE;
                            pic->SetSelection(ec, 1, &restored_selection);
                        }
                        is_updating_selection_ = false;
                        engine_.Clear();
                        SecureEraseString(matched_text);
                        ClearLastCommitUndo();
                        return SUCCEEDED(hrText);
                    }
                    // A transitory store knows only the text near the caret,
                    // and the host decides what a composition over text it
                    // already holds means. Devin's editor (Chromium, Monaco)
                    // kept the committed "hư " and showed the composition
                    // beside it: hư, Space, Backspace came out hưhư. Taking
                    // the word out in the same edit session did not help -
                    // Chromium hands the host the session's net result, and
                    // that is still a composition over the old text. So there
                    // nothing is edited here, and the word comes back without
                    // a composition at all: OnKeyDown sends the host a real
                    // Backspace for the space, and the next keys edit the word
                    // with real Backspaces and characters (BeginPassiveWord,
                    // which also says why replaying its keys to reopen a
                    // composition was not enough on every page).
                    if (IsTransitoryContext(pic)) {
                        // Reopening the word here takes real keys, and the
                        // host refused them: the Backspace is the host's and
                        // takes the space off, as without Neokey.
                        if (injected_input_refused_) {
                            is_updating_selection_ = false;
                            SecureEraseString(matched_text);
                            ClearLastCommitUndo();
                            return false;
                        }
                        pending_native_resume_ = BeginPassiveWord(
                            pic, *last_commit_undo_, matched_text.length(),
                            has_trailing_space);
                        logger::LogFormat(
                            logger::Level::Info,
                            L"TryRestoreLastCommittedRaw: transitory store, "
                            L"passive word with %zu native Backspace(s) and %zu character(s)",
                            pending_native_resume_->backspaces,
                            pending_native_resume_->literal.length());
                        is_updating_selection_ = false;
                        SecureEraseString(matched_text);
                        ClearLastCommitUndo();
                        return true;
                    }
                    ReplayCommittedWord(*last_commit_undo_);
                    HRESULT hrComp = StartComposition(ec, pic, verify_range.Get());
                    const HRESULT hrShown = SUCCEEDED(hrComp)
                        ? UpdateCompositionText(ec, pic, verify_range.Get(), engine_.GetDisplayString())
                        : hrComp;
                    if (FAILED(hrShown) && from_backspace) {
                        // The host would not have the word reopened. Nothing
                        // in it has changed, and the Backspace is the host's:
                        // it takes the space off, as without Neokey. The keys
                        // are not written out here, as they are for Esc.
                        if (SUCCEEDED(hrComp)) {
                            EndComposition(ec, /*apply_commit_transforms=*/false);
                        }
                        engine_.SecureClear();
                        is_updating_selection_ = false;
                        SecureEraseString(matched_text);
                        ClearLastCommitUndo();
                        return false;
                    }
                    if (FAILED(hrComp)) {
                        verify_range->SetText(ec, 0, last_commit_undo_->raw_keys.c_str(), static_cast<LONG>(last_commit_undo_->raw_keys.length()));
                        verify_range->Collapse(ec, TF_ANCHOR_END);
                        TF_SELECTION restored_selection{};
                        restored_selection.range = verify_range.Get();
                        restored_selection.style = sel.style;
                        restored_selection.style.ase = TF_AE_NONE;
                        restored_selection.style.fInterimChar = FALSE;
                        pic->SetSelection(ec, 1, &restored_selection);
                        // The keys are plain text now, and no word is open.
                        engine_.SecureClear();
                    }
                    is_updating_selection_ = false;
                    SecureEraseString(matched_text);
                    ClearLastCommitUndo();
                    return true;
                }
                SecureEraseString(matched_text);
            }
    ClearLastCommitUndo();
    return false;
}

bool VietnameseIME::TryRestoreLastCommittedRawDirectInline(HWND hwnd, bool resume_after_boundary) {
    if (!last_commit_undo_ || last_commit_undo_->is_tsf) {
        return false;
    }
    if (!last_commit_undo_->original_text.empty()) {
        ClearLastCommitUndo();
        return false;
    }

    if (hwnd != last_commit_undo_->hwnd) {
        ClearLastCommitUndo();
        return false;
    }

    // Backspace takes back the space after the word. Anywhere else it is the
    // host's: right after the word, it used to put the keys in its place.
    if (resume_after_boundary && !CommittedWordStandsBeforeDirectCaret()) {
        ClearLastCommitUndo();
        return false;
    }

    if (IsOwnScintillaWindow(hwnd)) {
        constexpr LRESULT SCI_GETSELECTIONSTART = 2143;
        constexpr LRESULT SCI_GETSELECTIONEND = 2145;
        constexpr LRESULT SCI_SETSEL = 2160;
        constexpr LRESULT SCI_REPLACESEL = 2170;
        constexpr LRESULT SCI_GETTEXTRANGE = 2162;
        struct SciCharacterRange {
            LONG_PTR cpMin;
            LONG_PTR cpMax;
        };
        struct SciTextRange {
            SciCharacterRange chrg;
            char* lpstrText;
        };

        LRESULT sel_start = ::SendMessageW(hwnd, SCI_GETSELECTIONSTART, 0, 0);
        LRESULT sel_end = ::SendMessageW(hwnd, SCI_GETSELECTIONEND, 0, 0);
        if (sel_start >= 0 && sel_start == sel_end) {
            size_t caret = static_cast<size_t>(sel_start);
            const size_t expected_caret = last_commit_undo_->expected_caret_offset;
            // After the space that ended the word as well. Backspace reopens
            // the word there (resume_after_boundary); Esc and Alt+Backspace
            // give it back as its keys and keep the space. They asked for
            // the caret to be right after the word, which it never is in a
            // field typed into directly, since a space is what ends a word
            // there, and both always failed.
            const bool has_trailing_space =
                caret > expected_caret && caret - expected_caret == 1;
            if (caret == expected_caret || has_trailing_space) {
                std::string display_utf8;
                if (!ConvertWideToUtf8(last_commit_undo_->display_text, display_utf8)) {
                    SecureEraseStringUtf8(display_utf8);
                    ClearLastCommitUndo();
                    return false;
                }

                const size_t span_length = display_utf8.length() + (has_trailing_space ? 1 : 0);
                if (display_utf8.empty() || caret < span_length) {
                    SecureEraseStringUtf8(display_utf8);
                    ClearLastCommitUndo();
                    return false;
                }

                const size_t start_pos = caret - span_length;
                std::vector<char> current_bytes(span_length + 1, '\0');
                SciTextRange text_range{
                    {static_cast<LONG_PTR>(start_pos), static_cast<LONG_PTR>(caret)},
                    current_bytes.data()
                };
                ::SendMessageW(hwnd, SCI_GETTEXTRANGE, 0, reinterpret_cast<LPARAM>(&text_range));
                std::string current_text(current_bytes.data(), std::strlen(current_bytes.data()));
                std::optional<VerifiedTextSpan> verified_span;
                if (has_trailing_space) {
                    verified_span = FindVerifiedBytesBeforeCaretWithOptionalTrailingSpace(
                        current_text, current_text.length(), display_utf8);
                    if (!verified_span || !verified_span->has_trailing_space) {
                        SecureEraseVector(current_bytes);
                        SecureEraseStringUtf8(display_utf8);
                        SecureEraseStringUtf8(current_text);
                        ClearLastCommitUndo();
                        return false;
                    }
                } else {
                    verified_span = FindVerifiedBytesBeforeCaret(current_text, current_text.length(), display_utf8);
                    if (!verified_span) {
                        SecureEraseVector(current_bytes);
                        SecureEraseStringUtf8(display_utf8);
                        SecureEraseStringUtf8(current_text);
                        ClearLastCommitUndo();
                        return false;
                    }
                }

                if (has_trailing_space && resume_after_boundary) {
                    ReplayCommittedWord(*last_commit_undo_);
                    std::wstring restored_display = engine_.GetDisplayString();
                    std::string restored_utf8;
                    if (!ConvertWideToUtf8(restored_display, restored_utf8) ||
                        restored_display.empty() || restored_utf8.empty()) {
                        engine_.SecureClear();
                        SecureEraseString(restored_display);
                        SecureEraseStringUtf8(restored_utf8);
                        SecureEraseVector(current_bytes);
                        SecureEraseStringUtf8(display_utf8);
                        SecureEraseStringUtf8(current_text);
                        ClearLastCommitUndo();
                        return false;
                    }

                    ::SendMessageW(hwnd, SCI_SETSEL, start_pos, caret);
                    logger::LogFormat(logger::Level::Info,
                                      L"TryRestoreLastCommittedRawDirectInline (Scintilla) boundary match: display_len=%zu, raw_len=%zu",
                                      restored_display.length(), last_commit_undo_->raw_keys.length());
                    ::SendMessageW(hwnd, SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(restored_utf8.c_str()));
                    scintilla_direct_inline_start_ = start_pos;
                    scintilla_direct_inline_byte_length_ = restored_utf8.length();
                    direct_inline_display_length_ = restored_display.length();

                    SecureEraseString(restored_display);
                    SecureEraseStringUtf8(restored_utf8);
                    SecureEraseVector(current_bytes);
                    SecureEraseStringUtf8(display_utf8);
                    SecureEraseStringUtf8(current_text);
                    ClearLastCommitUndo();
                    return true;
                }

                std::wstring keys = has_trailing_space
                    ? WithLastChar(last_commit_undo_->raw_keys, L' ')
                    : last_commit_undo_->raw_keys;
                const core::TextsZeroedOnExit erased_keys(keys);
                std::string raw_utf8;
                if (last_commit_undo_->raw_keys.empty() ||
                    !ConvertWideToUtf8(keys, raw_utf8) || raw_utf8.empty()) {
                    SecureEraseVector(current_bytes);
                    SecureEraseStringUtf8(display_utf8);
                    SecureEraseStringUtf8(current_text);
                    SecureEraseStringUtf8(raw_utf8);
                    ClearLastCommitUndo();
                    return false;
                }

                ::SendMessageW(hwnd, SCI_SETSEL, start_pos, caret);
                logger::LogFormat(logger::Level::Info, L"TryRestoreLastCommittedRawDirectInline (Scintilla) match: replacing with raw (len: %zu)", raw_utf8.length());
                ::SendMessageW(hwnd, SCI_REPLACESEL, 0, reinterpret_cast<LPARAM>(raw_utf8.c_str()));
                SecureEraseVector(current_bytes);
                SecureEraseStringUtf8(display_utf8);
                SecureEraseStringUtf8(current_text);
                SecureEraseStringUtf8(raw_utf8);
                ClearLastCommitUndo();
                return true;
            }
        }
    } else if (ClassNameEquals(hwnd, L"Edit")) {
        DWORD sel_start = 0;
        DWORD sel_end = 0;
        ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_start), reinterpret_cast<LPARAM>(&sel_end));
        if (sel_start == sel_end) {
            size_t caret = static_cast<size_t>(sel_end);
            const size_t expected_caret = last_commit_undo_->expected_caret_offset;
            // After the space that ended the word as well. Backspace reopens
            // the word there (resume_after_boundary); Esc and Alt+Backspace
            // give it back as its keys and keep the space. They asked for
            // the caret to be right after the word, which it never is in a
            // field typed into directly, since a space is what ends a word
            // there, and both always failed.
            const bool has_trailing_space =
                caret > expected_caret && caret - expected_caret == 1;
            if (caret == expected_caret || has_trailing_space) {
                const int text_len = ::GetWindowTextLengthW(hwnd);
                if (text_len < 0) {
                    ClearLastCommitUndo();
                    return false;
                }
                std::vector<wchar_t> text_buf(static_cast<size_t>(text_len) + 1, L'\0');
                ::GetWindowTextW(hwnd, text_buf.data(), static_cast<int>(text_buf.size()));
                std::wstring current_text(text_buf.data(), static_cast<size_t>(text_len));
                std::optional<VerifiedTextSpan> verified_span;
                if (has_trailing_space) {
                    verified_span = FindVerifiedTextBeforeCaretWithOptionalTrailingSpace(
                        current_text, caret, last_commit_undo_->display_text);
                    if (!verified_span || !verified_span->has_trailing_space) {
                        SecureEraseVector(text_buf);
                        SecureEraseString(current_text);
                        ClearLastCommitUndo();
                        return false;
                    }
                } else {
                    verified_span = FindVerifiedTextBeforeCaret(current_text, caret, last_commit_undo_->display_text);
                    if (!verified_span) {
                        SecureEraseVector(text_buf);
                        SecureEraseString(current_text);
                        ClearLastCommitUndo();
                        return false;
                    }
                }

                if (has_trailing_space && resume_after_boundary) {
                    ReplayCommittedWord(*last_commit_undo_);
                    std::wstring restored_display = engine_.GetDisplayString();
                    if (restored_display.empty()) {
                        engine_.SecureClear();
                        SecureEraseString(restored_display);
                        SecureEraseVector(text_buf);
                        SecureEraseString(current_text);
                        ClearLastCommitUndo();
                        return false;
                    }

                    ::SendMessageW(hwnd, EM_SETSEL, verified_span->start, verified_span->end);
                    logger::LogFormat(logger::Level::Info,
                                      L"TryRestoreLastCommittedRawDirectInline (Edit) boundary match: display_len=%zu, raw_len=%zu",
                                      restored_display.length(), last_commit_undo_->raw_keys.length());
                    ::SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(restored_display.c_str()));
                    direct_inline_display_length_ = restored_display.length();
                    win32_direct_inline_caret_ =
                        verified_span->start + restored_display.length();

                    SecureEraseString(restored_display);
                    SecureEraseVector(text_buf);
                    SecureEraseString(current_text);
                    ClearLastCommitUndo();
                    return true;
                }

                if (!verified_span) {
                    SecureEraseVector(text_buf);
                    SecureEraseString(current_text);
                    ClearLastCommitUndo();
                    return false;
                }

                std::wstring replacement = has_trailing_space
                    ? WithLastChar(last_commit_undo_->raw_keys, L' ')
                    : last_commit_undo_->raw_keys;
                ::SendMessageW(hwnd, EM_SETSEL, verified_span->start, verified_span->end);
                logger::LogFormat(logger::Level::Info, L"TryRestoreLastCommittedRawDirectInline (Edit) match: replacing with raw (len: %zu)", replacement.length());
                ::SendMessageW(hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(replacement.c_str()));
                SecureEraseString(replacement);
                SecureEraseVector(text_buf);
                SecureEraseString(current_text);
                ClearLastCommitUndo();
                return true;
            }
        }
    }

    ClearLastCommitUndo();
    return false;
}

bool VietnameseIME::TryProcessDirectCommitEsc(ITfContext* pic) {
    if (!HasDirectInlineState()) return false;
    
    std::wstring raw_keys = engine_.GetRawString();
    std::wstring display_str = engine_.GetDisplayString();
    // Zeroed on whichever return leaves, like every copy of the word.
    const core::TextsZeroedOnExit erased_copies(raw_keys, display_str);

    HWND hwnd = GetBestFocusWindow();
    if (hwnd) {
        if (IsNotepadPlusPlusDirectInlineFocused()) {
            // See ReplaceDirectInlineWordWithKeys. The word ends as its keys,
            // as Esc ends a composition.
            (void)ReplaceDirectInlineWordWithKeys(hwnd, raw_keys);
            ResetDirectInlineState();
        } else if (IsDirectCommitApp()) {
            if (IsExplorerWin32EditFocused()) {
                (void)ReplaceDirectInlineWordWithKeys(hwnd, raw_keys);
            }
            ResetDirectInlineState();
        } else if (IsFakeBackspaceApp()) {
            // One edit from what is on screen to the keys. Sent key by key
            // through the cleared engine, the Backspaces had no word left to
            // take apart and sent nothing, and the keys were transformed
            // again: "boi" (typed "bio") came out "boiboi" in Claude.
            vn_ime::fake_backspace::RevertEdit edit =
                vn_ime::fake_backspace::PlanRevertToKeys(display_str, raw_keys);
            engine_.SecureClear();
            if (!IsSecureInputContext() && (edit.backspaces > 0 || !edit.text.empty())) {
                const bool direct_post = IsInkscapeApp();
                HWND target = direct_post ? hwnd : nullptr;
                SyntheticEditEchoArmer armer(
                    synthetic_edit_echo_,
                    [this](size_t backspaces, std::wstring_view chars) {
                        return EnqueuePacedSyntheticEdit(backspaces, chars);
                    },
                    [this](WORD vk) { return EnqueuePacedNativeKey(vk); });
                if (!armer.OnBeforeSyntheticEdit(edit.backspaces, edit.text) &&
                    vn_ime::fake_backspace::DispatchSyntheticEdit(
                        edit.backspaces, edit.text, target, direct_post,
                        ShouldReplaceBySelection()) ==
                        vn_ime::fake_backspace::EditDispatchOutcome::NothingSent) {
                    armer.OnSyntheticEditNotSent(edit.backspaces, edit.text);
                }
            }
            SecureEraseString(edit.text);
            // The word is finished as its keys, as Esc finishes a composition.
            EndPassiveWord();
            ResetDirectInlineState();
        } else if (IsWordTsfInlineApp() && pic) {
            ComPtr<EditSession> session;
            session.Attach(new (std::nothrow) EditSession(this, pic, EditAction::DirectRevertRaw, raw_keys));
            if (session) {
                // Word refuses an edit at once now and then; the keys typed
                // into it are queued then, and so is this.
                const EditSessionDispatchResult dispatch =
                    RequestEditSessionWithWordAsyncFallback(
                        pic, client_id_, session.Get(),
                        TF_ES_SYNC | TF_ES_READWRITE, true);
                logger::LogFormat(
                    logger::Level::Info,
                    L"RequestEditSession (DirectRevertRaw): sync_req=0x%08X, sync_hr=0x%08X, async_retry=%d, deferred=%d",
                    dispatch.sync_request_hr, dispatch.sync_session_hr,
                    dispatch.retried_async ? 1 : 0, dispatch.deferred ? 1 : 0);
            }
        } else {
            ResetDirectInlineState();
        }
    } else {
        ResetDirectInlineState();
    }
    
    return true;
}

bool VietnameseIME::ShouldClaimHotkeyTestEvent(
    WPARAM wParam, bool is_key_down) const noexcept {
    if (hotkey_mode_ > static_cast<DWORD>(HotkeyMode::AltZ)) {
        return false;
    }
    return hotkey_toggle_state_.ShouldClaimTestEvent(
        static_cast<HotkeyMode>(hotkey_mode_),
        ClassifyHotkeyKey(wParam), is_key_down,
        ReadHotkeyModifiers());
}

bool VietnameseIME::DispatchHotkeyEvent(
    WPARAM wParam, LPARAM lParam, bool is_key_down, BOOL* pfEaten) {
    if (pfEaten) {
        *pfEaten = FALSE;
    }
    if (hotkey_mode_ > static_cast<DWORD>(HotkeyMode::AltZ)) {
        return false;
    }

    const HotkeyMode mode = static_cast<HotkeyMode>(hotkey_mode_);
    const HotkeyKey key = ClassifyHotkeyKey(wParam);
    const HotkeyModifiers modifiers = ReadHotkeyModifiers();
    const bool was_key_down =
        (static_cast<ULONG_PTR>(lParam) & (ULONG_PTR{1} << 30)) != 0;
    const bool alt_z_event = mode == HotkeyMode::AltZ &&
        hotkey_toggle_state_.ShouldClaimTestEvent(
            mode, key, is_key_down, modifiers);
    const bool should_toggle = hotkey_toggle_state_.DispatchEvent(
        mode, key, is_key_down, was_key_down, modifiers);

    if (should_toggle) {
        ToggleTypingMode();
    }
    if (alt_z_event) {
        if (pfEaten) {
            *pfEaten = TRUE;
        }
        return true;
    }

    return mode == HotkeyMode::CtrlShift &&
           (key == HotkeyKey::Control || key == HotkeyKey::Shift);
}

// Alt+Backspace, the old Windows undo key: in Telex, where an English word can
// come out Vietnamese, it gives the word back as the keys that typed it - "ì"
// back to "if" - the way Esc does. Esc is not always there to use: the address
// bar and dialogs take it for themselves. Not in a console, where
// Alt+Backspace is the shell's delete-a-word, and not with Ctrl (AltGr),
// Shift or Win held.
bool VietnameseIME::IsEnglishRestoreHotkey(WPARAM wParam) const noexcept {
    if (!enable_english_restore_hotkey_ || typing_mode_ != 0 ||
        wParam != VK_BACK) {
        return false;
    }
    const core::InputMethod method = engine_.GetInputMethod();
    if (method != core::InputMethod::Telex &&
        method != core::InputMethod::SimpleTelex) {
        return false;
    }
    return IsKeyDown(VK_MENU) && !IsKeyDown(VK_CONTROL) &&
           !IsKeyDown(VK_SHIFT) && !IsKeyDown(VK_LWIN) &&
           !IsKeyDown(VK_RWIN);
}

// The same targets as Esc, in the same order: the word still being typed, the
// inline word of a host typed into with synthetic keys, the address bar's
// word, the word just committed. Each only when giving back its keys changes
// it - "an" is an whichever way round, and the key is then the host's.
bool VietnameseIME::HasEnglishRestoreTarget(ITfContext* pic) {
    if (!pic || IsSecureInputContext() || IsConsoleProcess()) {
        return false;
    }
    if (active_composition_ ||
        (HasDirectInlineState() && !IsDirectCommitApp())) {
        std::wstring raw = engine_.GetRawString();
        std::wstring shown = engine_.GetDisplayString();
        const bool differs = !raw.empty() && raw != shown;
        SecureEraseString(raw);
        SecureEraseString(shown);
        return differs;
    }
    if (IsBrowserUrlNativeModeActiveForContext(pic)) {
        return TryBrowserUrlTypedReconversion(
            pic, core::kBrowserUrlRestoreKeysKey, false);
    }
    return last_commit_undo_ && last_commit_undo_->original_text.empty() &&
           !IsDirectCommitApp() &&
           last_commit_undo_->raw_keys != last_commit_undo_->display_text &&
           IsCommitUndoRestoreWindowValid(
               GetTickCount64(), last_commit_undo_->committed_tick) &&
           DirectInlineCommitCaretIntact();
}

// Whether a word committed straight into a Scintilla or Win32 Edit control is
// still where the restore looks for it: the caret right after it, or after the
// space that followed it. Anywhere else the restore is bound to fail, and the
// key is the application's. Taken for a target regardless, Alt+Backspace was
// eaten for the ten seconds after every word - which in Notepad++ is undo.
// Words committed through TSF, and other controls, are left to the restore.
bool VietnameseIME::DirectInlineCommitCaretIntact() {
    if (!last_commit_undo_ || last_commit_undo_->is_tsf) {
        return true;
    }
    const HWND hwnd = last_commit_undo_->hwnd;
    if (!hwnd || hwnd != GetBestFocusWindow()) {
        return false;
    }
    DWORD window_process = 0;
    ::GetWindowThreadProcessId(hwnd, &window_process);
    if (window_process != ::GetCurrentProcessId()) {
        return false;
    }
    size_t caret = 0;
    if (IsOwnScintillaWindow(hwnd)) {
        constexpr UINT SCI_GETSELECTIONSTART = 2143;
        constexpr UINT SCI_GETSELECTIONEND = 2145;
        const LRESULT start = ::SendMessageW(hwnd, SCI_GETSELECTIONSTART, 0, 0);
        const LRESULT end = ::SendMessageW(hwnd, SCI_GETSELECTIONEND, 0, 0);
        if (start < 0 || start != end) {
            return false;
        }
        caret = static_cast<size_t>(start);
    } else if (ClassNameEquals(hwnd, L"Edit")) {
        DWORD start = 0;
        DWORD end = 0;
        ::SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&start),
                       reinterpret_cast<LPARAM>(&end));
        if (start != end) {
            return false;
        }
        caret = static_cast<size_t>(end);
    } else {
        return true;
    }
    const size_t expected = last_commit_undo_->expected_caret_offset;
    return caret == expected || caret == expected + 1;
}

// Esc gives back the keys a word was typed with: the word being composed, the
// inline word of a host typed into with synthetic keys, the word just
// committed. Each only when its keys differ from what is on screen, the rule
// Alt+Backspace already keeps (HasEnglishRestoreTarget): "ok" is ok whichever
// way round, so Esc is then the application's, and closes the dialog or the
// list it was pressed for. Without this Esc was eaten for ten seconds after
// every committed word, the word reopened and its space taken off.
//
// And never the committed word in a transitory store - Chromium and the apps
// built on it. Giving it back there is real Backspaces into the page, after
// the word is already part of it, and a page has Esc for itself: a list to
// close, a dialog, an edit to cancel. The word still being typed there keeps
// Esc, as it does everywhere.
bool VietnameseIME::EscapeGivesBackKeys(ITfContext* pic) const {
    if (active_composition_ || HasDirectInlineState()) {
        std::wstring raw = engine_.GetRawString();
        std::wstring shown = engine_.GetDisplayString();
        const bool differs = !raw.empty() && raw != shown;
        SecureEraseString(raw);
        SecureEraseString(shown);
        return differs;
    }
    if (!last_commit_undo_ || !last_commit_undo_->original_text.empty() ||
        last_commit_undo_->raw_keys == last_commit_undo_->display_text ||
        !IsCommitUndoRestoreWindowValid(
            GetTickCount64(), last_commit_undo_->committed_tick)) {
        return false;
    }
    return !IsTransitoryContext(pic) && !IsBrowserProcess();
}

bool VietnameseIME::RestoreEnglishForHotkey(ITfContext* pic) {
    // Alt is still down. Let go of it first - with a key between its press and
    // this release, so the host opens no menu on it - or every key sent below
    // arrives as a shortcut. See fake_backspace::BuildAltReleaseInputs.
    vn_ime::fake_backspace::SendAltRelease(IsKeyDown(VK_RMENU));

    if (active_composition_) {
        logger::Log(logger::Level::Info,
                    L"Alt+Backspace: giving the composition back as its keys");
        std::wstring raw_keys = engine_.GetRawString();
        engine_.SecureClear();
        ComPtr<EditSession> session;
        session.Attach(new (std::nothrow) EditSession(
            this, pic, EditAction::CommitEscRaw, raw_keys));
        bool committed = false;
        if (session) {
            HRESULT hr = E_FAIL;
            const HRESULT request_hr = pic->RequestEditSession(
                client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
            committed = SUCCEEDED(request_hr) && SUCCEEDED(hr);
        }
        SecureEraseString(raw_keys);
        return committed;
    }
    if (HasDirectInlineState()) {
        logger::Log(logger::Level::Info,
                    L"Alt+Backspace: giving the inline word back as its keys");
        TryProcessDirectCommitEsc(pic);
        return true;
    }
    if (IsBrowserUrlNativeModeActiveForContext(pic)) {
        logger::Log(logger::Level::Info,
                    L"Alt+Backspace: giving the address bar word back as its keys");
        return TryBrowserUrlTypedReconversion(
                   pic, core::kBrowserUrlRestoreKeysKey, false) &&
               TryBrowserUrlTypedReconversion(
                   pic, core::kBrowserUrlRestoreKeysKey, true);
    }
    if (!last_commit_undo_) {
        return false;
    }
    logger::Log(logger::Level::Info,
                L"Alt+Backspace: giving the committed word back as its keys");
    bool restored = false;
    if (last_commit_undo_->is_tsf) {
        // Taken before the session, which clears the entry when it fails.
        std::wstring committed_display = last_commit_undo_->display_text;
        std::wstring committed_keys = last_commit_undo_->raw_keys;
        const bool committed_with_space =
            last_commit_undo_->committed_with_ascii_space;
        const HWND committed_hwnd = last_commit_undo_->hwnd;
        ComPtr<EditSession> session;
        session.Attach(new (std::nothrow) EditSession(
            this, pic, EditAction::RestoreRawAsTyped));
        if (session) {
            HRESULT hr = E_FAIL;
            const HRESULT request_hr = pic->RequestEditSession(
                client_id_, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
            restored = SUCCEEDED(request_hr) && SUCCEEDED(hr) &&
                session->action_succeeded();
        }
        // Nothing reached the page: Alt+Backspace did nothing.
        if (pending_native_resume_ &&
            ShouldTypeKeyAfterNativeResume(DispatchNativeResume())) {
            restored = false;
        }
        // Excel's cell editor will not give the committed word back to be
        // read, so it cannot be verified and replaced in place - "ì " and
        // Alt+Backspace did nothing there. The word is known, though, and it
        // is still the last thing typed: any other key, a click or a change
        // of focus clears the entry this came from. So it is retyped - one
        // Backspace per character and one for the space, then the keys and
        // the space again. Only in the window it was typed into, and only
        // when the host refused the read, never when it read something else.
        //
        // Excel only. It is the one host known to refuse the read, and a
        // retype nobody can check is not to be done on a guess anywhere
        // else.
        if (!restored && last_restore_host_unreadable_ && IsExcelApp() &&
            committed_hwnd != nullptr &&
            committed_hwnd == GetBestFocusWindow() &&
            !committed_display.empty() && !committed_keys.empty()) {
            std::wstring retyped = committed_with_space
                ? WithLastChar(committed_keys, L' ')
                : committed_keys;
            logger::LogFormat(
                logger::Level::Info,
                L"Alt+Backspace: host unreadable, retyping: backspaces=%zu, text_len=%zu",
                committed_display.length() + (committed_with_space ? 1 : 0),
                retyped.length());
            SendSyntheticEditBatch(
                committed_display.length() + (committed_with_space ? 1 : 0),
                retyped);
            SecureEraseString(retyped);
            restored = true;
        }
        SecureEraseString(committed_display);
        SecureEraseString(committed_keys);
        // Telegram's restore reopens the word as a composition whatever it is
        // asked; give that composition its keys, as Esc would.
        if (restored && active_composition_) {
            std::wstring raw_keys = engine_.GetRawString();
            engine_.SecureClear();
            ComPtr<EditSession> commit;
            commit.Attach(new (std::nothrow) EditSession(
                this, pic, EditAction::CommitEscRaw, raw_keys));
            if (commit) {
                HRESULT hr = E_FAIL;
                pic->RequestEditSession(
                    client_id_, commit.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
            }
            SecureEraseString(raw_keys);
        }
    } else {
        restored = TryRestoreLastCommittedRawDirectInline(
            last_commit_undo_->hwnd, false);
    }
    if (!restored) {
        ClearLastCommitUndo();
    }
    return restored;
}

bool VietnameseIME::AskTrayToRemember(
    vn_ime::tray_ipc::RequestKind kind,
    const std::wstring& process_name) const {
    vn_ime::tray_ipc::ConfigRequest request;
    if (!vn_ime::tray_ipc::BuildConfigRequest(
            kind, process_name, host_process_path_, request)) {
        return false;
    }
    return vn_ime::tray_ipc::SendConfigRequest(request);
}

bool VietnameseIME::RetryAutomaticProfileRestore() {
    if (!is_active_ || !automatic_profile_restore_.Pending()) {
        return false;
    }
    const ULONGLONG now = ::GetTickCount64();
    if (!automatic_profile_restore_.CanAttempt(now)) {
        return false;
    }
    DWORD foreground_pid = 0;
    const HWND foreground = ::GetForegroundWindow();
    const DWORD foreground_tid = foreground
        ? ::GetWindowThreadProcessId(foreground, &foreground_pid) : 0;
    if (foreground_pid != ::GetCurrentProcessId() ||
        foreground_tid != ::GetCurrentThreadId()) {
        return false;
    }
    const std::wstring process_name = host_process_name_.empty()
        ? GetFocusedProcessName() : host_process_name_;
    if (!IsValidAppProfileProcessName(process_name)) {
        return false;
    }

    automatic_profile_restore_.Attempted(now);
    bool restored = AskTrayToRemember(
        vn_ime::tray_ipc::RequestKind::RestoreAutomatic, process_name);
    if (!restored && !vn_ime::tray_ipc::IsPackagedProcess()) {
        IMEConfig config = LoadConfigFromRegistry();
        const bool changed = RestoreAutomaticAppInputProfileOnActivate(
            config, process_name);
        // A missing rule, Manual Off, or disabled automatic profiles is an
        // acknowledged no-op. A failed write still needs a later retry.
        restored = !changed || SaveConfigToRegistry(config);
    }
    if (!restored) {
        logger::LogFormat(logger::Level::Warning,
            L"Automatic profile restore for %ls is still pending; retrying after focus or input",
            process_name.c_str());
        return false;
    }

    automatic_profile_restore_.Cancel();
    tray_query_retry_tick_ = 0;
    logger::LogFormat(logger::Level::Info,
        L"Automatic profile restore acknowledged for %ls", process_name.c_str());
    return true;
}

void VietnameseIME::ToggleTypingMode() {
    // An explicit toggle supersedes a delayed activation intent, even if the
    // tray is currently unavailable. It must not be undone by a later retry.
    automatic_profile_restore_.Cancel();
    const std::wstring hotkey_process_name = host_process_name_.empty()
        ? GetFocusedProcessName()
        : host_process_name_;
    // The tray owns the registry - see tray_ipc.hpp. It also reads the settings
    // this process may not be able to see, so it decides what the toggle means
    // rather than being handed a config edited against a frozen copy.
    if (AskTrayToRemember(
            vn_ime::tray_ipc::RequestKind::ToggleMode, hotkey_process_name)) {
        ReloadConfig();
        logger::LogFormat(
            logger::Level::Info,
            L"ToggleTypingMode: the tray applied the toggle for %ls, "
            L"effective_mode=%u",
            hotkey_process_name.c_str(), typing_mode_);
        return;
    }
    if (vn_ime::tray_ipc::IsPackagedProcess()) {
        logger::LogFormat(
            logger::Level::Warning,
            L"ToggleTypingMode: could not reach the tray for %ls, and this "
            L"process is packaged, so nothing was written",
            hotkey_process_name.c_str());
        return;
    }

    IMEConfig config = LoadConfigFromRegistry();
    const std::wstring& process_name = hotkey_process_name;
    const bool list_full = IsAppInputProfileListFull(
        config.app_input_profiles, process_name);
    const AppInputUpdateResult result = ToggleUserInputMode(
        config, process_name);
    const bool path_recorded =
        result.target != AppInputUpdateTarget::Global &&
        process_name == host_process_name_ &&
        UpsertAppProfilePath(
            config.app_profile_paths, process_name, host_process_path_);
    if (!result.changed && !path_recorded) {
        if (list_full) {
            logger::LogFormat(
                logger::Level::Warning,
                L"ToggleTypingMode: no rule was recorded - the per-app list is "
                L"full at %zu entries",
                MAX_APP_INPUT_PROFILE_RULES);
        }
        return;
    }

    if (!SaveConfigToRegistry(config)) {
        logger::Log(
            logger::Level::Warning,
            L"ToggleTypingMode: failed to persist the requested mode");
        return;
    }
    ReloadConfig();
    logger::LogFormat(
        logger::Level::Info,
        L"ToggleTypingMode: target=%d, effective_mode=%u",
        static_cast<int>(result.target), typing_mode_);
}

} // namespace vn_ime
