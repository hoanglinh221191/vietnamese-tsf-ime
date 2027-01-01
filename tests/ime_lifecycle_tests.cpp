// Integration regressions for the real TSF service. Only operating-system,
// configuration and tray boundaries are substituted; edit sessions and focus
// callbacks execute the shipping implementation below.
#include <windows.h>
#include <msctf.h>
#include <inputscope.h>
#include <uiautomation.h>
#include <commctrl.h>
#include <richedit.h>
#include <atomic>
#include <unordered_map>
#include <string>
#include <vector>
#include <functional>
#include <memory>
#include <optional>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include "com_ptr.hpp"
#include "class_factory.hpp"
#include "engine.hpp"
#include "commit_undo.hpp"
#include "commit_transform.hpp"
#include "browser_interaction.hpp"
#include "config.hpp"
#include "tray_ipc.hpp"
#include "hotkey_toggle_state.hpp"
#include "direct_app_mode.hpp"
#include "shorthand_reload.hpp"
#include "shorthand_template.hpp"
#include "word_inline_policy.hpp"
#include "fake_backspace_handler.hpp"
#include "auto_capitalize_context.hpp"
#include "logger.hpp"

// Include implementation in this TU: MSVC encodes method accessibility in its
// symbol names, so exposing fields in only the test TU would not link safely.
#define private public
#include "ime_processor.hpp"
#undef private

namespace fixture {
inline vn_ime::IMEConfig config;
inline ULONGLONG tick = 10000;
inline ULONGLONG revision = 1;
inline bool foreground = true;
inline bool foreground_thread_matches = true;
inline bool packaged = true;
inline bool tray_available = true;
inline bool query_available = true;
inline bool save_succeeds = true;
inline bool secure_desktop = false;
inline unsigned restore_requests = 0;
inline unsigned save_requests = 0;
inline unsigned input_requests = 0;
inline unsigned message_requests = 0;
inline unsigned total_input_or_message_requests = 0;
inline std::wstring process_name = L"chatgpt.exe";
inline std::wstring window_class = L"LifecycleTestControl";
inline LPARAM extra_info = 0;
inline unsigned automation_requests = 0;
// An Edit control's answers, for the windows the fixture pretends exist. Off,
// every message fails, as it does for the made-up handles of a real call.
inline bool window_visible = false;
inline bool edit_answers = false;
inline int held_key = 0;
// When set, SendInput delivers: the keys are kept here for the test to hand
// back, and do not count as input dispatched by a test.
inline std::vector<INPUT>* delivered_input = nullptr;
inline DWORD edit_selection_start = 0;
inline DWORD edit_selection_end = 0;
inline DWORD_PTR edit_password_char = 0;
// What the renderer last told the browser of the box: Chromium's answer to
// IMR_DOCUMENTFEED. Without it the message is not handled.
struct Page {
    std::wstring text;
    size_t start = 0;     // of the composition, or the caret
    size_t composed = 0;
};
inline std::optional<Page> page;
inline unsigned page_requests = 0;
inline DWORD page_offset_error = 0;
// A real control with the keyboard focus, for a test that creates one.
inline HWND focus_window = nullptr;

void Reset() {
    config = {};
    config.enable_log = false;
    config.enable_shorthand = false;
    config.enable_english_restore_hotkey = false;
    tick = 10000;
    revision = 1;
    foreground = foreground_thread_matches = true;
    packaged = tray_available = query_available = save_succeeds = true;
    secure_desktop = false;
    restore_requests = save_requests = input_requests = message_requests = 0;
    process_name = L"chatgpt.exe";
    window_class = L"LifecycleTestControl";
    extra_info = 0;
    automation_requests = 0;
    window_visible = edit_answers = false;
    held_key = 0;
    delivered_input = nullptr;
    edit_selection_start = edit_selection_end = 0;
    edit_password_char = 0;
    page.reset();
    page_requests = page_offset_error = 0;
    focus_window = nullptr;
}

// The executable creates no windows, so GetFocus on its own thread is null;
// foreground fallbacks below supply the complete simulated desktop identity.
HWND WINAPI GetForegroundWindow() {
    return reinterpret_cast<HWND>(static_cast<ULONG_PTR>(foreground ? 1 : 2));
}
DWORD WINAPI GetWindowThreadProcessId(HWND window, LPDWORD process) {
    if (process) *process = window == reinterpret_cast<HWND>(2)
        ? ::GetCurrentProcessId() + 1 : ::GetCurrentProcessId();
    return ::GetCurrentThreadId() + (foreground_thread_matches ? 0 : 1);
}
BOOL WINAPI GetGUIThreadInfo(DWORD, PGUITHREADINFO info) {
    info->hwndFocus = info->hwndActive = GetForegroundWindow();
    if (focus_window) info->hwndFocus = focus_window;
    return TRUE;
}
int WINAPI GetClassNameW(HWND, LPWSTR output, int size) {
    wcsncpy_s(output, size, window_class.c_str(), _TRUNCATE);
    return static_cast<int>(wcslen(output));
}
HWND WINAPI GetParent(HWND) { return nullptr; }
HWND WINAPI GetAncestor(HWND window, UINT) { return window; }
SHORT WINAPI GetKeyState(int key) {
    return key == held_key ? static_cast<SHORT>(0x8000) : 0;
}
SHORT WINAPI GetAsyncKeyState(int) { return 0; }
BOOL WINAPI GetKeyboardState(PBYTE state) { ZeroMemory(state, 256); return TRUE; }
HKL WINAPI GetKeyboardLayout(DWORD) { return reinterpret_cast<HKL>(0x04090409); }
int WINAPI ToUnicodeEx(UINT key, UINT, const BYTE*, LPWSTR output, int size, UINT, HKL) {
    if (size < 1) return 0;
    if (key >= 'A' && key <= 'Z') { output[0] = static_cast<wchar_t>(key + 32); return 1; }
    if (key >= '0' && key <= '9') { output[0] = static_cast<wchar_t>(key); return 1; }
    if (key == VK_OEM_7) { output[0] = L'"'; return 1; }
    return 0;
}
LPARAM WINAPI GetMessageExtraInfo() { return extra_info; }
ULONGLONG WINAPI GetTickCount64() { return tick; }
DWORD WINAPI GetModuleFileNameW(HMODULE, LPWSTR output, DWORD size) {
    const std::wstring path = L"C:\\NeokeyLifecycleTests\\" + process_name;
    wcsncpy_s(output, size, path.c_str(), _TRUNCATE);
    return static_cast<DWORD>(wcslen(output));
}
HANDLE WINAPI OpenProcess(DWORD, BOOL, DWORD) { return reinterpret_cast<HANDLE>(3); }
BOOL WINAPI CloseHandle(HANDLE) { return TRUE; }
BOOL WINAPI QueryFullProcessImageNameW(HANDLE, DWORD, LPWSTR output, PDWORD size) {
    *size = GetModuleFileNameW(nullptr, output, *size); return TRUE;
}
HHOOK WINAPI SetWindowsHookExW(int, HOOKPROC, HINSTANCE, DWORD) { return nullptr; }
BOOL WINAPI UnhookWindowsHookEx(HHOOK) { return TRUE; }
HANDLE WINAPI CreateEventW(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR) { return nullptr; }
HANDLE WINAPI CreateThread(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD) { return nullptr; }
HRESULT WINAPI CoCreateInstance(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID* output) {
    ++automation_requests;
    *output = nullptr; return E_NOINTERFACE;
}
BOOL WINAPI IsWindowVisible(HWND) { return window_visible ? TRUE : FALSE; }
LRESULT WINAPI SendMessageTimeoutW(HWND, UINT message, WPARAM wparam, LPARAM lparam,
                                   UINT, UINT, PDWORD_PTR result) {
    if (message == WM_IME_REQUEST && wparam == IMR_DOCUMENTFEED) {
        ++page_requests;
        if (!page) return 0;
        *result = 0;
        if (page->text.empty()) return 1;
        const size_t from = page->start > 20 ? page->start - 20 : 0;
        const size_t to = (std::min)(page->text.size(),
                                     page->start + page->composed + 20);
        const size_t size =
            sizeof(RECONVERTSTRING) + (to - from) * sizeof(wchar_t);
        *result = size;
        auto* const feed = reinterpret_cast<RECONVERTSTRING*>(lparam);
        if (!feed) return 1;
        if (feed->dwSize < size) { *result = 0; return 1; }
        *feed = {static_cast<DWORD>(size)};
        feed->dwStrLen = static_cast<DWORD>(to - from);
        feed->dwStrOffset = sizeof(RECONVERTSTRING) + page_offset_error;
        feed->dwCompStrLen = static_cast<DWORD>(page->composed);
        feed->dwCompStrOffset =
            static_cast<DWORD>((page->start - from) * sizeof(wchar_t));
        std::copy_n(page->text.data() + from, to - from,
                    reinterpret_cast<wchar_t*>(feed + 1));
        return 1;
    }
    if (!edit_answers) return 0;
    if (message == EM_GETPASSWORDCHAR) {
        if (result) *result = edit_password_char;
        return 1;
    }
    if (message == EM_GETSEL) {
        *reinterpret_cast<DWORD*>(wparam) = edit_selection_start;
        *reinterpret_cast<DWORD*>(lparam) = edit_selection_end;
        if (result) *result = 0;
        return 1;
    }
    return 0;
}
UINT WINAPI SendInput(UINT count, LPINPUT inputs, int) {
    if (delivered_input) {
        delivered_input->insert(delivered_input->end(), inputs, inputs + count);
        return count;
    }
    ++input_requests; ++total_input_or_message_requests; return 0; }
BOOL WINAPI PostMessageW(HWND, UINT, WPARAM, LPARAM) { ++message_requests; ++total_input_or_message_requests; return FALSE; }
UINT_PTR WINAPI SetTimer(HWND, UINT_PTR, UINT, TIMERPROC) { return 0; }
BOOL WINAPI KillTimer(HWND, UINT_PTR) { return TRUE; }
}

namespace vn_ime {
IMEConfig LifecycleLoadConfig() { return fixture::config; }
bool LifecycleSaveConfig(const IMEConfig& value) {
    ++fixture::save_requests;
    if (!fixture::save_succeeds) return false;
    fixture::config = value; ++fixture::revision; return true;
}
std::optional<ULONGLONG> LifecycleConfigRevision() { return fixture::revision; }
std::wstring LifecycleShorthandPath(HINSTANCE = nullptr) { return {}; }
}
namespace vn_ime::logger {
void Initialize() {}
void Shutdown() {}
void Log(Level, std::wstring_view) {}
void LogFormat(Level, const wchar_t*, ...) {}
bool IsSecureDesktop() { return fixture::secure_desktop; }
bool IsAppContainer() { return false; }
void SetEnabled(bool) {}
bool IsEnabled() { return false; }
}
namespace vn_ime::tray_ipc {
bool IsPackagedProcess() noexcept { return fixture::packaged; }
bool BuildConfigRequest(RequestKind kind, std::wstring_view process,
                        std::wstring_view path, ConfigRequest& out) noexcept {
    out.kind = static_cast<uint32_t>(kind);
    wcsncpy_s(out.process_name, process.data(), _TRUNCATE);
    wcsncpy_s(out.process_path, path.data(), _TRUNCATE);
    return true;
}
bool SendConfigRequest(const ConfigRequest& request) noexcept {
    if (request.kind == static_cast<uint32_t>(RequestKind::RestoreAutomatic)) {
        ++fixture::restore_requests;
        if (!fixture::tray_available) return false;
        // The actual server policy is retained; an acknowledged no-op must
        // never turn a Manual Off rule on.
        RestoreAutomaticAppInputProfileOnActivate(
            fixture::config, request.process_name);
    }
    return fixture::tray_available;
}
std::optional<ResolvedAppInputProfile> QueryInputProfile(std::wstring_view process) noexcept {
    if (!fixture::query_available) return std::nullopt;
    return ResolveEffectiveAppInputProfile(
        fixture::config.enable_app_input_profiles,
        fixture::config.app_input_profiles, process,
        fixture::config.typing_mode == 0, fixture::config.input_method);
}
std::optional<ResolvedAppInputProfile> QueryInputProfileFromWindow(HWND, std::wstring_view process) noexcept {
    return QueryInputProfile(process);
}
}

#define GetForegroundWindow fixture::GetForegroundWindow
#define GetWindowThreadProcessId fixture::GetWindowThreadProcessId
#define GetGUIThreadInfo fixture::GetGUIThreadInfo
#define GetClassNameW fixture::GetClassNameW
#define GetParent fixture::GetParent
#define GetAncestor fixture::GetAncestor
#define GetKeyState fixture::GetKeyState
#define GetAsyncKeyState fixture::GetAsyncKeyState
#define GetKeyboardState fixture::GetKeyboardState
#define GetKeyboardLayout fixture::GetKeyboardLayout
#define ToUnicodeEx fixture::ToUnicodeEx
#define GetMessageExtraInfo fixture::GetMessageExtraInfo
#define GetTickCount64 fixture::GetTickCount64
#define GetModuleFileNameW fixture::GetModuleFileNameW
#define OpenProcess fixture::OpenProcess
#define CloseHandle fixture::CloseHandle
#define QueryFullProcessImageNameW fixture::QueryFullProcessImageNameW
#define SetWindowsHookExW fixture::SetWindowsHookExW
#define UnhookWindowsHookEx fixture::UnhookWindowsHookEx
#define CreateEventW fixture::CreateEventW
#define CreateThread fixture::CreateThread
#define CoCreateInstance fixture::CoCreateInstance
#define IsWindowVisible fixture::IsWindowVisible
#define SendMessageTimeoutW fixture::SendMessageTimeoutW
#define SendInput fixture::SendInput
#define PostMessageW fixture::PostMessageW
#define SetTimer fixture::SetTimer
#define KillTimer fixture::KillTimer
#define LoadConfigFromRegistry LifecycleLoadConfig
#define SaveConfigToRegistry LifecycleSaveConfig
#define ReadConfigRevision LifecycleConfigRevision
#define GetShorthandFilePath LifecycleShorthandPath
#include "ime_processor.cpp"
#include "fake_backspace_handler.cpp"
#undef GetForegroundWindow
#undef GetWindowThreadProcessId
#undef GetGUIThreadInfo
#undef GetClassNameW
#undef GetParent
#undef GetAncestor
#undef GetKeyState
#undef GetAsyncKeyState
#undef GetKeyboardState
#undef GetKeyboardLayout
#undef ToUnicodeEx
#undef GetMessageExtraInfo
#undef GetTickCount64
#undef GetModuleFileNameW
#undef OpenProcess
#undef CloseHandle
#undef QueryFullProcessImageNameW
#undef SetWindowsHookExW
#undef UnhookWindowsHookEx
#undef CreateEventW
#undef CreateThread
#undef CoCreateInstance
#undef IsWindowVisible
#undef SendMessageTimeoutW
#undef SendInput
#undef PostMessageW
#undef SetTimer
#undef KillTimer
#undef LoadConfigFromRegistry
#undef SaveConfigToRegistry
#undef ReadConfigRevision
#undef GetShorthandFilePath

HINSTANCE g_hInst = nullptr;

namespace {
unsigned passed = 0;
unsigned failed = 0;
void Expect(bool condition, const char* message) {
    if (condition) ++passed;
    else { ++failed; std::printf("FAIL: %s\n", message); }
}

// Mock objects live on the fixture's stack. Their COM references are counted
// and deferred sessions own real AddRefs until execution/cancellation.
#define MOCK_REFS \
    ULONG refs = 1; \
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; } \
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }

struct Scope final : ITfInputScope {
    MOCK_REFS
    InputScope value;
    explicit Scope(InputScope scope) : value(scope) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        *output = nullptr;
        if (id != IID_IUnknown && id != IID_ITfInputScope) return E_NOINTERFACE;
        *output = static_cast<ITfInputScope*>(this); AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetInputScopes(InputScope** output, UINT* count) override {
        *output = static_cast<InputScope*>(CoTaskMemAlloc(sizeof(InputScope)));
        if (!*output) return E_OUTOFMEMORY;
        **output = value; *count = 1; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPhrase(BSTR**, UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetRegularExpression(BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetSRGS(BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetXML(BSTR*) override { return E_NOTIMPL; }
};

struct ScopeProperty final : ITfReadOnlyProperty {
    MOCK_REFS
    Scope scope;
    bool fail_value = false;
    std::function<void()> on_read;
    explicit ScopeProperty(InputScope value) : scope(value) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        *output = nullptr;
        if (id != IID_IUnknown && id != IID_ITfReadOnlyProperty) return E_NOINTERFACE;
        *output = static_cast<ITfReadOnlyProperty*>(this); AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetType(GUID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumRanges(TfEditCookie, IEnumTfRanges**, ITfRange*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetValue(TfEditCookie, ITfRange*, VARIANT* output) override {
        VariantInit(output);
        if (fail_value) return E_FAIL;
        if (on_read) {
            auto callback = std::move(on_read);
            on_read = {};
            callback();
        }
        output->vt = VT_UNKNOWN; output->punkVal = &scope; scope.AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetContext(ITfContext**) override { return E_NOTIMPL; }
};

struct Range : ITfRange {
    MOCK_REFS
    ITfContext* owner = nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        *output = nullptr;
        if (id != IID_IUnknown && id != IID_ITfRange) return E_NOINTERFACE;
        *output = static_cast<ITfRange*>(this); AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetText(TfEditCookie, DWORD, WCHAR*, ULONG, ULONG* count) override { *count = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE SetText(TfEditCookie, DWORD, const WCHAR*, LONG) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFormattedText(TfEditCookie, IDataObject**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetEmbedded(TfEditCookie, REFGUID, REFIID, IUnknown**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE InsertEmbedded(TfEditCookie, DWORD, IDataObject*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftStart(TfEditCookie, LONG, LONG* moved, const TF_HALTCOND*) override { *moved = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE ShiftEnd(TfEditCookie, LONG, LONG* moved, const TF_HALTCOND*) override { *moved = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE ShiftStartToRange(TfEditCookie, ITfRange*, TfAnchor) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ShiftEndToRange(TfEditCookie, ITfRange*, TfAnchor) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ShiftStartRegion(TfEditCookie, TfShiftDir, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftEndRegion(TfEditCookie, TfShiftDir, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsEmpty(TfEditCookie, BOOL* empty) override { *empty = TRUE; return S_OK; }
    HRESULT STDMETHODCALLTYPE Collapse(TfEditCookie, TfAnchor) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE IsEqualStart(TfEditCookie, ITfRange* other, TfAnchor, BOOL* equal) override { *equal = other == this; return S_OK; }
    HRESULT STDMETHODCALLTYPE IsEqualEnd(TfEditCookie, ITfRange* other, TfAnchor, BOOL* equal) override { *equal = other == this; return S_OK; }
    HRESULT STDMETHODCALLTYPE CompareStart(TfEditCookie, ITfRange*, TfAnchor, LONG* result) override { *result = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE CompareEnd(TfEditCookie, ITfRange*, TfAnchor, LONG* result) override { *result = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE AdjustForInsert(TfEditCookie, ULONG, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetGravity(TfGravity*, TfGravity*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetGravity(TfEditCookie, TfGravity, TfGravity) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Clone(ITfRange** output) override { *output = this; AddRef(); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetContext(ITfContext** output) override { *output = owner; if (owner) owner->AddRef(); return owner ? S_OK : E_FAIL; }
};

// What an application says of a context besides its text. Nothing is set unless
// a test sets it: the value is then empty and the answer S_FALSE, as TSF has it.
struct Compartments final : ITfCompartmentMgr {
    MOCK_REFS
    struct Value final : ITfCompartment {
        MOCK_REFS
        std::optional<long> value;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
            *output = nullptr;
            if (id != IID_IUnknown && id != IID_ITfCompartment) return E_NOINTERFACE;
            *output = static_cast<ITfCompartment*>(this); AddRef(); return S_OK;
        }
        HRESULT STDMETHODCALLTYPE SetValue(TfClientId, const VARIANT*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE GetValue(VARIANT* output) override {
            VariantInit(output);
            if (!value) return S_FALSE;
            output->vt = VT_I4; output->lVal = *value; return S_OK;
        }
    };
    Value keyboard_disabled, empty_context;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        *output = nullptr;
        if (id != IID_IUnknown && id != IID_ITfCompartmentMgr) return E_NOINTERFACE;
        *output = static_cast<ITfCompartmentMgr*>(this); AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCompartment(REFGUID id, ITfCompartment** output) override {
        *output = nullptr;
        Value* found = id == GUID_COMPARTMENT_KEYBOARD_DISABLED ? &keyboard_disabled
                     : id == GUID_COMPARTMENT_EMPTYCONTEXT ? &empty_context : nullptr;
        if (!found) return E_INVALIDARG;
        *output = found; found->AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ClearCompartment(TfClientId, REFGUID) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumCompartments(IEnumGUID**) override { return E_NOTIMPL; }
};

struct Context : ITfContext {
    MOCK_REFS
    Compartments compartments;
    ScopeProperty property;
    Range range;
    bool refuse_sync = false;
    bool refuse_async = false;
    HRESULT refusal = TF_E_LOCKED;
    bool fail_property = false;
    HRESULT property_result = S_OK;
    bool defer_sync = false;
    HRESULT selection_result = S_OK;
    unsigned reads = 0;
    std::vector<vn_ime::ComPtr<ITfEditSession>> queued;
    explicit Context(InputScope scope = IS_DEFAULT) : property(scope) { range.owner = this; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        *output = nullptr;
        if (id == IID_ITfCompartmentMgr) return compartments.QueryInterface(id, output);
        if (id != IID_IUnknown && id != IID_ITfContext) return E_NOINTERFACE;
        *output = static_cast<ITfContext*>(this); AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RequestEditSession(TfClientId, ITfEditSession* session, DWORD flags, HRESULT* result) override {
        ++reads;
        if (((flags & TF_ES_SYNC) && refuse_sync) || (!(flags & TF_ES_SYNC) && refuse_async)) {
            *result = refusal; return S_OK;
        }
        if (!(flags & TF_ES_SYNC) || defer_sync) {
            queued.emplace_back(session); *result = TF_S_ASYNC; return S_OK;
        }
        *result = session->DoEditSession(1); return S_OK;
    }
    void RunQueued() {
        auto ready = std::move(queued);
        queued.clear();
        for (auto& session : ready) session->DoEditSession(1);
    }
    HRESULT STDMETHODCALLTYPE InWriteSession(TfClientId, BOOL* value) override { *value = FALSE; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetSelection(TfEditCookie, ULONG, ULONG count, TF_SELECTION* selection, ULONG* fetched) override {
        if (FAILED(selection_result)) { *fetched = 0; return selection_result; }
        *fetched = count ? 1 : 0;
        if (count) { selection->range = &range; range.AddRef(); selection->style = {TF_AE_NONE, FALSE}; }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSelection(TfEditCookie, ULONG, const TF_SELECTION*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetStart(TfEditCookie, ITfRange** output) override { *output = &range; range.AddRef(); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetEnd(TfEditCookie ec, ITfRange** output) override { return GetStart(ec, output); }
    HRESULT STDMETHODCALLTYPE GetActiveView(ITfContextView** output) override { *output = nullptr; return E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE EnumViews(IEnumTfContextViews**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetStatus(TF_STATUS* status) override { *status = {}; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetProperty(REFGUID, ITfProperty** output) override { *output = nullptr; return E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE GetAppProperty(REFGUID, ITfReadOnlyProperty** output) override {
        *output = nullptr; if (fail_property) return E_FAIL;
        if (FAILED(property_result)) return property_result;
        *output = &property; property.AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE TrackProperties(const GUID**, ULONG, const GUID**, ULONG, ITfReadOnlyProperty**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumProperties(IEnumTfProperties**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDocumentMgr(ITfDocumentMgr** output) override { *output = nullptr; return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateRangeBackup(TfEditCookie, ITfRange*, ITfRangeBackup**) override { return E_NOTIMPL; }
};

// A document with text in it and a caret, read the way Chromium's is: the
// store says it holds only what is near the caret.
struct TextContext final : Context {
    std::wstring text;
    size_t caret = 0;
    bool transitory = true;
    HRESULT set_selection_result = S_OK;
    HRESULT set_text_result = S_OK;
    HRESULT start_composition_result = S_OK;
    // How much of the text before the caret is selected.
    size_t selected = 0;
    // The composition open in it, and what each one before it left behind.
    std::optional<std::pair<size_t, size_t>> composed;
    std::vector<std::wstring> left_behind;

    struct TextRange final : Range {
        TextContext& document;
        size_t start;
        size_t end;
        TextRange(TextContext& of, size_t from, size_t to)
            : document(of), start(from), end(to) { owner = &of; }
        ULONG STDMETHODCALLTYPE Release() override {
            const ULONG left = --refs;
            if (left == 0) delete this;
            return left;
        }
        static LONG Move(size_t& at, LONG by, size_t size) {
            const LONG from = static_cast<LONG>(at);
            const LONG to = (std::clamp)(from + by, 0L, static_cast<LONG>(size));
            at = static_cast<size_t>(to);
            return to - from;
        }
        HRESULT STDMETHODCALLTYPE GetText(TfEditCookie, DWORD, WCHAR* output, ULONG size, ULONG* count) override {
            *count = (std::min)(size, static_cast<ULONG>(end - start));
            std::copy_n(document.text.data() + start, *count, output);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE SetText(TfEditCookie, DWORD, const WCHAR* value, LONG count) override {
            if (FAILED(document.set_text_result)) return document.set_text_result;
            document.text.replace(start, end - start, value, static_cast<size_t>(count));
            const bool is_composition = document.composed && document.composed->first == start;
            end = start + static_cast<size_t>(count);
            if (is_composition) document.composed->second = end;
            document.caret = end;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE ShiftStart(TfEditCookie, LONG by, LONG* moved, const TF_HALTCOND*) override {
            *moved = Move(start, by, document.text.size());
            end = (std::max)(start, end);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE ShiftEnd(TfEditCookie, LONG by, LONG* moved, const TF_HALTCOND*) override {
            *moved = Move(end, by, document.text.size());
            start = (std::min)(start, end);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE IsEmpty(TfEditCookie, BOOL* empty) override { *empty = start == end; return S_OK; }
        HRESULT STDMETHODCALLTYPE Collapse(TfEditCookie, TfAnchor to) override {
            (to == TF_ANCHOR_START ? end : start) = to == TF_ANCHOR_START ? start : end;
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE Clone(ITfRange** output) override {
            *output = new TextRange(document, start, end); return S_OK;
        }
    };

    struct TextComposition final : ITfComposition {
        MOCK_REFS
        TextContext* document = nullptr;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** output) override { *output = nullptr; return E_NOINTERFACE; }
        HRESULT STDMETHODCALLTYPE GetRange(ITfRange** output) override {
            if (!document->composed) { *output = nullptr; return E_UNEXPECTED; }
            *output = new TextRange(*document, document->composed->first, document->composed->second);
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE ShiftStart(TfEditCookie, ITfRange*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE ShiftEnd(TfEditCookie, ITfRange*) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE EndComposition(TfEditCookie) override {
            const auto [from, to] = *document->composed;
            document->left_behind.push_back(document->text.substr(from, to - from));
            document->composed.reset();
            return S_OK;
        }
    } composition;
    struct Compositions final : ITfContextComposition {
        MOCK_REFS
        TextContext* document = nullptr;
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** output) override { *output = nullptr; return E_NOINTERFACE; }
        HRESULT STDMETHODCALLTYPE StartComposition(TfEditCookie, ITfRange* range, ITfCompositionSink*, ITfComposition** output) override {
            *output = nullptr;
            if (FAILED(document->start_composition_result)) return document->start_composition_result;
            const auto* const at = static_cast<TextRange*>(range);
            document->composed.emplace(at->start, at->end);
            *output = &document->composition; document->composition.AddRef();
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE EnumCompositions(IEnumITfCompositionView**) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE FindComposition(TfEditCookie, ITfRange*, IEnumITfCompositionView**) override { return E_NOTIMPL; }
        HRESULT STDMETHODCALLTYPE TakeOwnership(TfEditCookie, ITfCompositionView*, ITfCompositionSink*, ITfComposition**) override { return E_NOTIMPL; }
    } compositions;
    TextContext() { composition.document = compositions.document = this; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        if (id != IID_ITfContextComposition) return Context::QueryInterface(id, output);
        *output = static_cast<ITfContextComposition*>(&compositions); compositions.AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSelection(TfEditCookie, ULONG, const TF_SELECTION* selection) override {
        if (FAILED(set_selection_result)) return set_selection_result;
        caret = static_cast<TextRange*>(selection->range)->end; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSelection(TfEditCookie, ULONG, ULONG count, TF_SELECTION* selection, ULONG* fetched) override {
        *fetched = count ? 1 : 0;
        if (count) {
            selection->range = new TextRange(*this, caret - selected, caret);
            selection->style = {TF_AE_NONE, FALSE};
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStatus(TF_STATUS* status) override {
        *status = {}; status->dwStaticFlags = transitory ? TS_SS_TRANSITORY : 0; return S_OK;
    }
    void Show(std::wstring_view value) { text = value; caret = text.find(L'|'); text.erase(caret, 1); }
};

struct Document final : ITfDocumentMgr {
    MOCK_REFS
    Context* context;
    explicit Document(Context& top) : context(&top) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        *output = nullptr;
        if (id != IID_IUnknown && id != IID_ITfDocumentMgr) return E_NOINTERFACE;
        *output = static_cast<ITfDocumentMgr*>(this); AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateContext(TfClientId, DWORD, IUnknown*, ITfContext**, TfEditCookie*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Push(ITfContext*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Pop(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetTop(ITfContext** output) override { *output = context; context->AddRef(); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBase(ITfContext** output) override { return GetTop(output); }
    HRESULT STDMETHODCALLTYPE EnumContexts(IEnumTfContexts**) override { return E_NOTIMPL; }
};

struct Composition final : ITfComposition {
    MOCK_REFS
    Range& range;
    HRESULT end_result = S_OK;
    unsigned end_requests = 0;
    explicit Composition(Range& value) : range(value) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        *output = nullptr;
        if (id != IID_IUnknown && id != IID_ITfComposition) return E_NOINTERFACE;
        *output = static_cast<ITfComposition*>(this); AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRange(ITfRange** output) override { *output = &range; range.AddRef(); return S_OK; }
    HRESULT STDMETHODCALLTYPE ShiftStart(TfEditCookie, ITfRange*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ShiftEnd(TfEditCookie, ITfRange*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EndComposition(TfEditCookie) override { ++end_requests; return end_result; }
};

struct ThreadManager final : ITfThreadMgr, ITfSource, ITfKeystrokeMgr {
    MOCK_REFS
    DWORD next_cookie = 1;
    std::unordered_map<DWORD, vn_ime::ComPtr<IUnknown>> sinks;
    vn_ime::ComPtr<ITfKeyEventSink> key_sink;
    Document* focused_document = nullptr;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** output) override {
        *output = nullptr;
        if (id == IID_IUnknown || id == IID_ITfThreadMgr) *output = static_cast<ITfThreadMgr*>(this);
        else if (id == IID_ITfSource) *output = static_cast<ITfSource*>(this);
        else if (id == IID_ITfKeystrokeMgr) *output = static_cast<ITfKeystrokeMgr*>(this);
        else return E_NOINTERFACE;
        AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Activate(TfClientId* client) override { *client = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE Deactivate() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE CreateDocumentMgr(ITfDocumentMgr**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumDocumentMgrs(IEnumTfDocumentMgrs**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFocus(ITfDocumentMgr** output) override {
        *output = focused_document; if (*output) (*output)->AddRef(); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus(ITfDocumentMgr*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE AssociateFocus(HWND, ITfDocumentMgr*, ITfDocumentMgr**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsThreadFocus(BOOL* value) override { *value = fixture::foreground; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetFunctionProvider(REFCLSID, ITfFunctionProvider**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFunctionProviders(IEnumTfFunctionProviders**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetGlobalCompartment(ITfCompartmentMgr**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AdviseSink(REFIID, IUnknown* sink, DWORD* cookie) override {
        *cookie = next_cookie++; sinks.emplace(*cookie, vn_ime::ComPtr<IUnknown>(sink)); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UnadviseSink(DWORD cookie) override { sinks.erase(cookie); return S_OK; }
    HRESULT STDMETHODCALLTYPE AdviseKeyEventSink(TfClientId, ITfKeyEventSink* sink, BOOL) override {
        key_sink = vn_ime::ComPtr<ITfKeyEventSink>(sink); return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UnadviseKeyEventSink(TfClientId) override { key_sink.Reset(); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetForeground(CLSID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TestKeyDown(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TestKeyUp(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE KeyDown(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE KeyUp(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPreservedKey(ITfContext*, const TF_PRESERVEDKEY*, GUID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsPreservedKey(REFGUID, const TF_PRESERVEDKEY*, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE PreserveKey(TfClientId, REFGUID, const TF_PRESERVEDKEY*, const WCHAR*, ULONG) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE UnpreserveKey(REFGUID, const TF_PRESERVEDKEY*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetPreservedKeyDescription(REFGUID, const WCHAR*, ULONG) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPreservedKeyDescription(REFGUID, BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SimulatePreservedKey(ITfContext*, REFGUID, BOOL*) override { return E_NOTIMPL; }
};

struct ImeOwner {
    vn_ime::VietnameseIME* value = new vn_ime::VietnameseIME;
    ImeOwner() { value->enable_english_restore_hotkey_ = false; }
    ~ImeOwner() { value->Deactivate(); value->Release(); }
    vn_ime::VietnameseIME* operator->() const { return value; }
};

// Stands in for UI Automation's IsPassword, and counts how often it is asked.
namespace uia_probe {
inline unsigned calls = 0;
inline std::optional<bool> answer;
// What the host gets done while UI Automation is being waited for.
inline std::function<void()> meanwhile;
std::optional<bool> Probe() { ++calls; if (meanwhile) meanwhile(); return answer; }
void Reset(std::optional<bool> value) { calls = 0; answer = value; meanwhile = nullptr; }
}  // namespace uia_probe

void TestScopeFixture() {
    fixture::Reset();
    Context number(IS_NUMBER);
    ImeOwner ime;
    ime->OnPushContext(&number);
    Expect(ime->EnsureInputScopeCheckedForTextKey(&number),
           "numeric scope read is accepted");
    Expect(ime->is_plain_keys_field_, "numeric scope read through real CheckPassword edit session");
    Expect(!ime->is_password_field_, "numeric scope is not password scope");
    Expect(fixture::input_requests == 0 && fixture::message_requests == 0,
           "scope inspection never sends input or window messages");
}

void TestPoppedRestrictiveScope() {
    for (const InputScope scope : {IS_NUMBER, IS_PASSWORD}) {
        fixture::Reset();
        Context old(scope), current;
        ImeOwner ime;
        ime->OnPushContext(&old);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&old), "restrictive scope is read");
        Expect(ime->is_password_field_ || ime->is_plain_keys_field_, "old context is restrictive");
        ime->OnPopContext(&old);
        Expect(!ime->is_password_field_ && !ime->is_plain_keys_field_, "pop clears old password and plain flags");
        Expect(ime->input_scope_check_pending_ && ime->IsSecureInputContext(), "popped scope remains unknown and fail closed");
        Expect(ime->EnsureInputScopeForKey(&current, 'A', true), "standalone first letter refreshes new context");
        Expect(!ime->input_scope_check_pending_ && !ime->IsSecureInputContext(), "ordinary field recovers after pop without restart");
    }
}

void TestLateScopeRead() {
    for (const auto scopes : {std::pair{IS_NUMBER, IS_DEFAULT},
                             std::pair{IS_PASSWORD, IS_DEFAULT},
                             std::pair{IS_DEFAULT, IS_PASSWORD}}) {
        fixture::Reset();
        Context old(scopes.first), current(scopes.second);
        ImeOwner ime;
        ime->MarkInputScopeCheckPending(&old);
        vn_ime::ComPtr<vn_ime::EditSession> delayed;
        delayed.Attach(new vn_ime::EditSession(ime.value, &old, vn_ime::EditAction::CheckPassword));
        HRESULT result = E_FAIL;
        old.RequestEditSession(1, delayed.Get(), TF_ES_ASYNC | TF_ES_READ, &result);
        Expect(result == TF_S_ASYNC, "old scope read is really deferred");
        ime->OnPushContext(&current);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&current), "new context read completes before old callback");
        const bool password = ime->is_password_field_;
        const bool plain = ime->is_plain_keys_field_;
        const auto generation = ime->input_scope_generation_;
        old.RunQueued();
        Expect(!delayed->action_succeeded(), "late old-context edit session is rejected");
        Expect(ime->is_password_field_ == password && ime->is_plain_keys_field_ == plain &&
               ime->input_scope_generation_ == generation && !ime->input_scope_check_pending_,
               "late old-context result cannot change the current verdict");
    }

    fixture::Reset();
    Context same(IS_NUMBER);
    ImeOwner ime;
    ime->MarkInputScopeCheckPending(&same);
    vn_ime::ComPtr<vn_ime::EditSession> delayed;
    delayed.Attach(new vn_ime::EditSession(ime.value, &same, vn_ime::EditAction::CheckPassword));
    HRESULT result = E_FAIL;
    same.RequestEditSession(1, delayed.Get(), TF_ES_ASYNC | TF_ES_READ, &result);
    ime->MarkInputScopeCheckPending(&same);
    same.property.scope.value = IS_PASSWORD;
    Expect(ime->EnsureInputScopeCheckedForTextKey(&same) && ime->is_password_field_, "new generation on same context is password");
    same.property.scope.value = IS_DEFAULT;
    same.RunQueued();
    Expect(!delayed->action_succeeded() && ime->is_password_field_,
           "old generation cannot clear current password even when context identity is reused");
}

void TestReentrantScopeRead() {
    fixture::Reset();
    Context old(IS_NUMBER), current(IS_PASSWORD);
    ImeOwner ime;
    ime->MarkInputScopeCheckPending(&old);
    old.property.on_read = [&] {
        ime->OnPushContext(&current);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&current), "reentrant new context read completes");
    };
    vn_ime::ComPtr<vn_ime::EditSession> session;
    session.Attach(new vn_ime::EditSession(ime.value, &old, vn_ime::EditAction::CheckPassword));
    session->DoEditSession(1);
    Expect(!session->action_succeeded() && ime->is_password_field_ && !ime->is_plain_keys_field_,
           "focus change during GetValue rejects the old result after COM returns");
}

// A field TSF gives no input scope for - the read refused, only queued, or run
// and failed - is asked through UI Automation once, and typed as ordinary text
// when nothing answers (the choice made for Word and Notepad, which blocked
// every key). A TSF read that runs later still settles the field.
void TestRefusedAndPendingScopeReads() {
    fixture::Reset();
    Context context;
    ImeOwner ime;
    ime->focused_is_password_probe_ = &uia_probe::Probe;
    uia_probe::Reset(std::nullopt);
    context.refuse_sync = context.refuse_async = true;
    BOOL eaten = FALSE;
    ime->OnTestKeyDown(&context, 'A', 0, &eaten);
    // At least two requests: the immediate read, and the same read asked for
    // again without insisting on now - which this host refuses as well. The
    // key then goes on, and may ask the host for more.
    Expect(context.reads >= 2 && uia_probe::calls == 1,
           "a refused read is asked again, and the field is asked through UI Automation");
    Expect(!ime->input_scope_check_pending_ && !ime->IsSecureInputContext(),
           "nothing answered: the field is typed as ordinary text");
    ime->OnKeyDown(&context, 'A', 0, &eaten);
    Expect(uia_probe::calls == 1, "UI Automation is asked once per field, not per key");
    context.refuse_sync = context.refuse_async = false;
    Expect(ime->EnsureInputScopeForKey(&context, 'A', true), "the next key types");
    Expect(!ime->input_scope_check_pending_ && !ime->IsSecureInputContext(), "and stays ordinary text");

    uia_probe::Reset(true);
    ime->MarkInputScopeCheckPending(&context);
    context.defer_sync = true;
    Expect(ime->EnsureInputScopeCheckedForTextKey(&context) && ime->IsSecureInputContext() &&
               uia_probe::calls == 1,
           "queued-only read: UI Automation's password answer holds until the read runs");
    context.defer_sync = false;
    context.RunQueued();
    Expect(!ime->input_scope_check_pending_ && !ime->is_password_field_ &&
               !ime->IsSecureInputContext(),
           "the TSF read settles the field when it runs");

    for (const HRESULT unavailable : {E_NOTIMPL, E_NOINTERFACE}) {
        ime->MarkInputScopeCheckPending(&context);
        context.property_result = unavailable;
        Expect(ime->EnsureInputScopeCheckedForTextKey(&context) && !ime->IsSecureInputContext(),
               "host without input scope support can still type");
    }
    context.property_result = E_FAIL;
    uia_probe::Reset(std::nullopt);
    ime->MarkInputScopeCheckPending(&context);
    Expect(ime->EnsureInputScopeCheckedForTextKey(&context) && !ime->IsSecureInputContext() &&
               uia_probe::calls == 1,
           "a failed read nothing else can answer is typed as ordinary text");
    uia_probe::Reset(true);
    ime->MarkInputScopeCheckPending(&context);
    Expect(ime->EnsureInputScopeCheckedForTextKey(&context) && ime->IsSecureInputContext(),
           "a failed read where UI Automation reports a password stays secure");
    uia_probe::Reset(false);
    ime->MarkInputScopeCheckPending(&context);
    Expect(ime->EnsureInputScopeCheckedForTextKey(&context) && !ime->IsSecureInputContext(),
           "a failed read where UI Automation reports ordinary text types");
}

// The read the host only queued runs while UI Automation is being asked. What
// TSF says of the field stands, whatever UI Automation answers after it: none,
// or "not a password", took the mark off a password field just found.
void TestReadDuringUiaQuestion() {
    for (const InputScope scope : {IS_PASSWORD, IS_NUMBER, IS_DEFAULT}) {
        for (const std::optional<bool> says :
             {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}}) {
            fixture::Reset();
            Context context(scope);
            ImeOwner ime;
            ime->focused_is_password_probe_ = &uia_probe::Probe;
            ime->MarkInputScopeCheckPending(&context);
            uia_probe::Reset(says);
            uia_probe::meanwhile = [&] { context.defer_sync = false; context.RunQueued(); };
            context.defer_sync = true;
            BOOL eaten = FALSE;
            ime->OnTestKeyDown(&context, 'A', 1, &eaten);
            Expect(uia_probe::calls == 1 && !ime->input_scope_check_pending_ &&
                       ime->is_password_field_ == (scope == IS_PASSWORD) &&
                       ime->is_plain_keys_field_ == (scope == IS_NUMBER) &&
                       (eaten != FALSE) == (scope == IS_DEFAULT),
                   "a read that runs while UI Automation is asked has the last word");
            uia_probe::Reset(std::nullopt);
        }
    }
}

// Opera, the new Outlook and WhatsApp refused the immediate read now and then
// while focus moved, and four keys in a row reached Opera unmarked. The read is
// queued and still settles the field when it runs; meanwhile UI Automation is
// asked, and here it does not answer, so the key is typed.
void TestRefusedReadIsAskedAgain() {
    for (const InputScope scope : {IS_DEFAULT, IS_PASSWORD}) {
        fixture::Reset();
        Context context(scope);
        ImeOwner ime;
        ime->focused_is_password_probe_ = &uia_probe::Probe;
        uia_probe::Reset(std::nullopt);
        ime->MarkInputScopeCheckPending(&context);
        context.refuse_sync = true;
        BOOL eaten = FALSE;
        ime->OnTestKeyDown(&context, 'A', 0, &eaten);
        Expect(!context.queued.empty(),
               "a refused read is asked for again without insisting on now");
        Expect(!ime->input_scope_check_pending_ && !ime->IsSecureInputContext(),
               "meanwhile nothing answered, so the field is typed as ordinary text");
        context.RunQueued();
        Expect(!ime->input_scope_check_pending_, "the queued read settles the scope");
        Expect(ime->is_password_field_ == (scope == IS_PASSWORD) &&
                   ime->IsSecureInputContext() == (scope == IS_PASSWORD),
               "a password field is still found by the queued read");
        const unsigned reads = context.reads;
        Expect(ime->EnsureInputScopeForKey(&context, 'B', true) && context.reads == reads,
               "the next key uses the queued answer without reading again");
    }

    fixture::Reset();
    Context context;
    ImeOwner ime;
    ime->focused_is_password_probe_ = &uia_probe::Probe;
    uia_probe::Reset(std::nullopt);
    ime->MarkInputScopeCheckPending(&context);
    context.refuse_sync = true;
    BOOL eaten = TRUE;
    ime->OnTestKeyDown(&context, 'A', 0, &eaten);
    ime->MarkInputScopeCheckPending(&context);
    context.RunQueued();
    Expect(ime->input_scope_check_pending_ && ime->IsSecureInputContext(),
           "a queued read from before a focus change is discarded");
}

// Word's document answered TS_E_NOSELECTION before its caret was placed. The
// scope is then read from the start of the document, not left unknown.
void TestNoSelectionStillReadsScope() {
    for (const InputScope scope : {IS_DEFAULT, IS_PASSWORD}) {
        fixture::Reset();
        Context context(scope);
        context.selection_result = TS_E_NOSELECTION;
        ImeOwner ime;
        ime->MarkInputScopeCheckPending(&context);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&context),
               "no selection yet: the scope is read from the start of the document");
        Expect(ime->is_password_field_ == (scope == IS_PASSWORD) &&
                   ime->IsSecureInputContext() == (scope == IS_PASSWORD),
               "a password field read that way is still a password field");
    }
}

// Word's document and Windows 11's Notepad failed every scope read with
// E_FAIL. Word's document is ordinary text without asking anyone. Notepad's
// RichEdit is asked the password question itself, and the fixture's window
// cannot answer, so it stays secure. A browser is asked through UI Automation:
// its answer is used, and with no answer the field is typed.
void TestFailedScopeReadByWindow() {
    struct Case {
        const wchar_t* process;
        const wchar_t* window;
        std::optional<bool> uia;
        bool secure;
        unsigned uia_calls;
        const char* what;
    };
    for (const Case& c : {Case{L"winword.exe", L"_WwG", std::nullopt, false, 0,
                               "Word's document types after a failed read"},
                          Case{L"notepad.exe", L"RichEditD2DPT", std::nullopt, true, 0,
                               "Notepad's RichEdit still answers the password question"},
                          Case{L"opera.exe", L"Chrome_WidgetWin_1", true, true, 1,
                               "a browser field UI Automation calls a password stays secure"},
                          Case{L"opera.exe", L"Chrome_WidgetWin_1", false, false, 1,
                               "a browser field UI Automation calls ordinary text types"},
                          Case{L"opera.exe", L"Chrome_WidgetWin_1", std::nullopt, false, 1,
                               "a browser field nothing answers for is typed and logged"}}) {
        fixture::Reset();
        fixture::process_name = c.process;
        fixture::window_class = c.window;
        Context context;
        context.property.fail_value = true;
        ImeOwner ime;
        ime->focused_is_password_probe_ = &uia_probe::Probe;
        uia_probe::Reset(c.uia);
        ime->MarkInputScopeCheckPending(&context);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&context) &&
                   ime->IsSecureInputContext() == c.secure &&
                   uia_probe::calls == c.uia_calls,
               c.what);
    }
}

// A password field on a Chromium page reports IS_PRIVATE and nothing else, the
// same as any field in a private window. Chromium turns the keyboard off in its
// context, and that is what tells it: measured in Chromium 159, "ma1" went into
// one as "m\u00E1".
void TestChromiumPasswordField() {
    struct Case {
        const wchar_t* window;
        InputScope scope;
        std::optional<long> keyboard_disabled, empty_context;
        bool secure;
        const char* what;
    };
    constexpr const wchar_t* kChromium = L"Chrome_WidgetWin_1";
    for (const bool asks_first : {false, true}) {
        for (const Case& c : {
                 Case{kChromium, IS_PRIVATE, 1, 1, true,
                      "password field: Chromium's, as it is"},
                 Case{kChromium, IS_PRIVATE, 1, std::nullopt, true,
                      "password field: the keyboard off is enough"},
                 Case{kChromium, IS_DEFAULT, std::nullopt, 1, true,
                      "password field: nothing behind the context is enough"},
                 Case{kChromium, IS_PRIVATE, std::nullopt, std::nullopt, false,
                      "password field: a private window's text field is typed in"},
                 Case{kChromium, IS_PRIVATE, 0, 0, false,
                      "password field: turned off and on again is on"},
                 Case{L"Qt5156QWindowIcon", IS_DEFAULT, 1, 1, false,
                      "password field: only Chromium is taken at its word here"}}) {
            fixture::Reset();
            fixture::process_name = L"opera.exe";
            fixture::window_class = c.window;
            fixture::config.input_method = vn_ime::core::InputMethod::VNI;
            TextContext context;
            context.property.scope.value = c.scope;
            context.compartments.keyboard_disabled.value = c.keyboard_disabled;
            context.compartments.empty_context.value = c.empty_context;
            context.Show(L"|");
            ImeOwner ime;
            ime->host_process_name_ = L"opera.exe";
            ime->engine_.SetInputMethod(vn_ime::core::InputMethod::VNI);
            ime->OnPushContext(&context);
            unsigned taken = 0;
            for (const wchar_t key : std::wstring_view(L"MA1")) {
                BOOL eaten = TRUE;
                fixture::tick += 100;
                if (asks_first) ime->OnTestKeyDown(&context, key, 1, &eaten);
                if (eaten) ime->OnKeyDown(&context, key, 1, &eaten);
                taken += eaten != FALSE;
            }
            Expect(ime->IsSecureInputContext() == c.secure &&
                       taken == (c.secure ? 0u : 3u) &&
                       ime->engine_.HasPendingRaw() != c.secure &&
                       context.text == (c.secure ? L"" : L"m\u00E1"),
                   c.what);
        }
    }

    // The scope could not be read: still a password field, and UI Automation
    // is not asked. The read that was queued does not take it back.
    for (const bool refused : {true, false}) {
        fixture::Reset();
        fixture::process_name = L"opera.exe";
        fixture::window_class = kChromium;
        Context context(IS_PRIVATE);
        context.compartments.keyboard_disabled.value = 1;
        context.refuse_sync = refused;
        context.property.fail_value = !refused;
        ImeOwner ime;
        ime->focused_is_password_probe_ = &uia_probe::Probe;
        uia_probe::Reset(false);
        ime->MarkInputScopeCheckPending(&context);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&context) &&
                   ime->IsSecureInputContext() && uia_probe::calls == 0,
               "password field: found without reading the scope");
        context.RunQueued();
        Expect(ime->IsSecureInputContext() && !ime->input_scope_check_pending_,
               "password field: still one after the queued read");
        // Tab to the next field of the form.
        Context next;
        ime->OnPushContext(&next);
        Expect(ime->EnsureInputScopeForKey(&next, 'A', true) &&
                   !ime->IsSecureInputContext(),
               "password field: the field after it is typed in");
    }
}

void TestRepeatedBrowserFocusPreservesWord() {
    fixture::Reset();
    fixture::process_name = L"opera.exe";
    fixture::window_class = L"Chrome_WidgetWin_1";
    Context context;
    Document document(context);
    Composition composition(context.range);
    ImeOwner ime;
    ime->OnPushContext(&context);
    Expect(ime->EnsureInputScopeCheckedForTextKey(&context), "browser word has a verified scope");
    ime->active_composition_ = vn_ime::ComPtr<ITfComposition>(&composition);
    ime->engine_.ProcessKey(L'a');
    const auto generation = ime->input_scope_generation_;
    ime->OnSetFocus(&document, &document);
    Expect(ime->HasActiveComposition() && ime->engine_.GetRawString() == L"a" &&
           ime->input_scope_generation_ == generation && !ime->input_scope_check_pending_,
           "duplicate browser focus callback preserves the in-flight word and verified scope");
}

void TestReconversionScopePreflight() {
    fixture::Reset();
    Context ordinary, password(IS_PASSWORD), background;
    Document focused(ordinary);
    ThreadManager manager;
    manager.focused_document = &focused;
    ImeOwner ime;
    ime->thread_mgr_ = vn_ime::ComPtr<ITfThreadMgr>(&manager);
    BOOL convertible = TRUE;
    ITfRange* output = nullptr;
    Expect(SUCCEEDED(ime->QueryRange(&ordinary.range, &output, &convertible)) &&
           ordinary.reads >= 1 && !ime->input_scope_check_pending_,
           "reconversion before the first key verifies the focused scope");
    Expect(!convertible && !output, "empty ordinary range is not spuriously reconvertible");
    const auto generation = ime->input_scope_generation_;
    const unsigned reads = background.reads;
    ime->QueryRange(&background.range, &output, &convertible);
    Expect(background.reads == reads && ime->input_scope_generation_ == generation,
           "background reconversion range cannot replace the focused scope");

    focused.context = &password;
    ime->MarkInputScopeCheckPending(&password);
    ITfCandidateList* candidates = nullptr;
    Expect(FAILED(ime->GetReconversion(&password.range, &candidates)) && !candidates &&
           ime->is_password_field_, "candidate-list service rejects a verified password scope");
    Expect(FAILED(ime->Reconvert(&password.range)), "reconversion apply rejects password scope");
    focused.context = &ordinary;
    ordinary.refuse_sync = true;
    ime->focused_is_password_probe_ = &uia_probe::Probe;
    uia_probe::Reset(true);
    ime->MarkInputScopeCheckPending(&ordinary);
    Expect(FAILED(ime->Reconvert(&ordinary.range)) && ime->is_password_field_,
           "a refused read where UI Automation reports a password still refuses reconversion");
}

void OffProfile(vn_ime::AppInputProfileOrigin origin) {
    fixture::config.app_input_profiles = {
        {fixture::process_name, false, vn_ime::core::InputMethod::VNI, origin}};
}

void TestRestoreAfterBackgroundActivation() {
    for (const bool use_key : {false, true}) {
        fixture::Reset();
        fixture::foreground = false;
        OffProfile(vn_ime::AppInputProfileOrigin::Automatic);
        ThreadManager manager;
        Context context(IS_NUMBER); // the test key need not mutate a document
        ImeOwner ime;
        Expect(SUCCEEDED(ime->ActivateEx(&manager, 1, 0)), "actual background activation succeeds");
        Expect(ime->automatic_profile_restore_.Pending() && fixture::restore_requests == 0 &&
               ime->typing_mode_ == 1, "background activation defers Automatic Off restore");
        fixture::foreground = true;
        if (use_key) {
            BOOL eaten = TRUE;
            ime->OnTestKeyDown(&context, 'A', 0, &eaten);
        } else {
            ime->OnSetThreadFocus();
        }
        Expect(fixture::restore_requests == 1 && !ime->automatic_profile_restore_.Pending() &&
               ime->typing_mode_ == 0 && fixture::config.app_input_profiles[0].enabled,
               "first real key or thread focus restores the deferred automatic profile");
        ime->OnSetThreadFocus();
        ime->CheckAndReloadConfig();
        Expect(fixture::restore_requests == 1, "successful restore is not repeated by later focus or keys");
    }
}

void TestRestoreRetryAndManualOff() {
    fixture::Reset();
    fixture::tray_available = false;
    OffProfile(vn_ime::AppInputProfileOrigin::Automatic);
    ThreadManager manager;
    ImeOwner ime;
    ime->ActivateEx(&manager, 1, 0);
    Expect(fixture::restore_requests == 1 && ime->automatic_profile_restore_.Pending(), "failed IPC preserves the activation intent");
    fixture::tray_available = true;
    fixture::tick += 499;
    ime->OnSetThreadFocus();
    Expect(fixture::restore_requests == 1 && ime->typing_mode_ == 1, "busy tray retry does not run on every key");
    fixture::tick += 1;
    fixture::query_available = false;
    ime->CheckAndReloadConfig();
    Expect(fixture::restore_requests == 2 && !ime->automatic_profile_restore_.Pending(), "failed IPC retries after its bounded interval");
    Expect(ime->typing_mode_ == 1, "unavailable profile query preserves the last authoritative Off reply");
    fixture::query_available = true;
    fixture::tick += 500;
    ime->CheckAndReloadConfig();
    Expect(ime->typing_mode_ == 0, "next successful query observes the restored Vietnamese profile");

    ime->Deactivate();
    fixture::Reset();
    fixture::foreground = false;
    OffProfile(vn_ime::AppInputProfileOrigin::Manual);
    ime->ActivateEx(&manager, 1, 0);
    fixture::foreground = true;
    ime->OnSetThreadFocus();
    Expect(fixture::restore_requests == 1 && !ime->automatic_profile_restore_.Pending() &&
           ime->typing_mode_ == 1 && !fixture::config.app_input_profiles[0].enabled &&
           fixture::config.app_input_profiles[0].origin == vn_ime::AppInputProfileOrigin::Manual,
           "acknowledged restore cannot enable a Manual Off profile");
}

void TestRestoreOwnershipAndCancellation() {
    fixture::Reset();
    fixture::foreground_thread_matches = false;
    OffProfile(vn_ime::AppInputProfileOrigin::Automatic);
    ThreadManager manager;
    ImeOwner ime;
    ime->ActivateEx(&manager, 1, 0);
    Expect(fixture::restore_requests == 0 && ime->automatic_profile_restore_.Pending(),
           "another UI thread in the same process cannot consume the restore intent");
    fixture::foreground_thread_matches = true;
    ime->OnSetThreadFocus();
    Expect(fixture::restore_requests == 1 && ime->typing_mode_ == 0,
           "owning thread retries immediately after foreground ownership matches");
    ime->Deactivate();

    fixture::Reset();
    fixture::foreground = false;
    OffProfile(vn_ime::AppInputProfileOrigin::Automatic);
    ime->ActivateEx(&manager, 1, 0);
    ime->Deactivate();
    fixture::foreground = true;
    ime->OnSetThreadFocus();
    ime->CheckAndReloadConfig();
    Expect(!ime->automatic_profile_restore_.Pending() && fixture::restore_requests == 0,
           "deactivation cancels a restore that never reached the foreground");

    fixture::foreground = false;
    ime->ActivateEx(&manager, 1, 0);
    fixture::tray_available = false;
    ime->ToggleTypingMode();
    fixture::tray_available = fixture::foreground = true;
    fixture::tick += 1000;
    ime->OnSetThreadFocus();
    Expect(!ime->automatic_profile_restore_.Pending() && fixture::restore_requests == 0,
           "explicit toggle cancels the older restore intent even when its IPC fails");
}

void TestTrayChoiceDuringPendingRestore() {
    for (bool explicit_menu_off : {false, true}) {
        fixture::Reset();
        fixture::foreground = false;
        OffProfile(vn_ime::AppInputProfileOrigin::Automatic);
        fixture::config.app_input_profiles[0].enabled = !explicit_menu_off;
        ThreadManager manager;
        ImeOwner ime;
        ime->ActivateEx(&manager, 1, 0);
        Expect(ime->automatic_profile_restore_.Pending() && fixture::restore_requests == 0,
               "background activation leaves a restore pending before a tray choice");
        // The tray/global hotkey uses these server helpers directly, without
        // calling VietnameseIME::ToggleTypingMode on this instance.
        const auto choice = explicit_menu_off
            ? vn_ime::ApplyUserSelectedInputMode(
                  fixture::config, L"chatgpt.exe", vn_ime::AppInputMode::Off)
            : vn_ime::ToggleUserInputMode(fixture::config, L"chatgpt.exe");
        Expect(choice.changed &&
                   fixture::config.app_input_profiles[0].origin == vn_ime::AppInputProfileOrigin::Manual,
               "newer tray Off takes ownership of an existing automatic profile");
        fixture::foreground = true;
        ime->OnSetThreadFocus();
        Expect(fixture::restore_requests == 1 && !ime->automatic_profile_restore_.Pending() &&
                   !fixture::config.app_input_profiles[0].enabled && ime->typing_mode_ == 1,
               "actual delayed IME restore cannot reverse explicit tray Off");
    }
}

void TestFailedLocalRestorePersistence() {
    fixture::Reset();
    fixture::packaged = fixture::tray_available = fixture::save_succeeds = false;
    OffProfile(vn_ime::AppInputProfileOrigin::Automatic);
    ThreadManager manager;
    ImeOwner ime;
    ime->ActivateEx(&manager, 1, 0);
    Expect(fixture::save_requests == 1 && ime->automatic_profile_restore_.Pending() &&
           !fixture::config.app_input_profiles[0].enabled,
           "failed local fallback save does not mark restoration complete");
    fixture::save_succeeds = true;
    fixture::tick += 500;
    ime->CheckAndReloadConfig();
    Expect(fixture::save_requests == 2 && !ime->automatic_profile_restore_.Pending() &&
           ime->typing_mode_ == 0 && fixture::config.app_input_profiles[0].enabled,
           "local fallback retries persistence before enabling Vietnamese");
}
}

// "thuwr" typed fast at the start of a cell: the u arrived before the
// Backspace erasing Excel's own "t". It is held and joins the word.
void TestExcelKeyOvertakingErase() {
    fixture::Reset();
    Context cell;
    ImeOwner ime;
    ime->OnPushContext(&cell);
    vn_ime::VietnameseIME::ExcelEditEntryResume entry;
    entry.raw_keys = L"th";
    entry.display_text = L"th";
    entry.erase_chars = 1;
    entry.phase = vn_ime::VietnameseIME::ExcelEditEntryPhase::Erasing;
    ime->excel_edit_entry_resume_ = std::move(entry);
    ime->excel_edit_entry_pending_backspaces_ = 1;

    const wchar_t u = ime->ExcelEditEntryKeyToHold('U', 0);
    Expect(u == L'u', "Excel: a letter that overtakes the erase is held");
    ime->HoldKeyBehindExcelEditEntryErase(u);
    Expect(ime->excel_edit_entry_resume_->raw_keys == L"thu" &&
               ime->excel_edit_entry_resume_->display_text == L"thu",
           "Excel: the held letter joins the word put back");
    ime->HoldKeyBehindExcelEditEntryErase(ime->ExcelEditEntryKeyToHold('W', 0));
    Expect(ime->excel_edit_entry_resume_->display_text == L"thư",
           "Excel: and the word reads on with it (thư)");
    Expect(ime->engine_.GetRawString().empty(),
           "Excel: the engine holds nothing while the sequence runs");
    Expect(ime->ExcelEditEntryKeyToHold(VK_SPACE, 0) == 0,
           "Excel: a space is not held");
    ime->excel_edit_entry_pending_backspaces_ = 0;
    Expect(ime->ExcelEditEntryKeyToHold('R', 0) == 0,
           "Excel: once the erase has come back, letters carry on as usual");
    // The word stays in the cell as it is in English and in a password field:
    // a key typed there is the application's.
    ime->excel_edit_entry_pending_backspaces_ = 1;
    Expect(ime->ExcelEditEntryKeyToHold('R', 0) == L'r',
           "Excel: with the erase still out, a letter is held");
    ime->typing_mode_ = 1;
    Expect(ime->ExcelEditEntryKeyToHold('R', 0) == 0,
           "Excel: no letter is held in English mode");
    ime->typing_mode_ = 0;
    ime->is_password_field_ = true;
    Expect(ime->ExcelEditEntryKeyToHold('R', 0) == 0,
           "Excel: nor in a password field");
    ime->is_password_field_ = false;
    ime->ClearExcelEditEntryResume();
}

// The sequence holds a reference of its own, and it can be the last one: the
// object goes with it, and nothing of it is touched afterwards (which only a
// build with AddressSanitizer sees).
void TestExcelSequenceHoldsLastReference() {
    for (const bool settle : {false, true}) {
        fixture::Reset();
        Context cell;
        const ULONG before = vn_ime::ClassFactory::GetActiveObjects();
        auto* const ime = new vn_ime::VietnameseIME;
        vn_ime::VietnameseIME::ExcelEditEntryResume entry;
        entry.raw_keys = L"thuwowng";
        entry.display_text = L"th\u01B0\u01A1ng";
        entry.phase = vn_ime::VietnameseIME::ExcelEditEntryPhase::Erasing;
        ime->excel_edit_entry_resume_ = std::move(entry);
        ime->excel_edit_entry_ref_held_ = true;
        if (settle) {
            ime->SettleExcelEditEntryResume(&cell);
        } else {
            ime->ClearExcelEditEntryResume();
        }
        Expect(vn_ime::ClassFactory::GetActiveObjects() == before,
               "Excel: the last reference going takes the service with it");
    }
}

// `="Việt"`: the word still being composed when the string is closed counts
// as quoted text, so two Backspaces stay inside the string.
void TestExcelClosingQuoteCountsComposingWord() {
    fixture::Reset();
    Context cell;
    ImeOwner ime;
    ime->OnPushContext(&cell);
    ime->host_process_name_ = L"excel.exe";
    Expect(ime->IsExcelApp(), "Excel: the fixture is Excel");
    ime->excel_formula_state_ = vn_ime::core::ExcelFormulaSessionState::QuotedText;
    ime->excel_formula_chars_ = 2;
    ime->excel_quote_chars_ = 0;
    for (const wchar_t key : std::wstring(L"Vieetj")) {
        ime->engine_.ProcessKey(key);
    }
    Expect(ime->engine_.GetDisplayString() == L"Việt", "Excel: Việt is being composed");
    ime->PrepareExcelFormulaSession(&cell, VK_OEM_7, 0, true);
    Expect(ime->excel_formula_state_ == vn_ime::core::ExcelFormulaSessionState::FormulaSyntax &&
               ime->last_quoted_chars_ == 4,
           "Excel: the closing quote counts the composed word");
    ime->engine_.SecureClear();
    ime->PrepareExcelFormulaSession(&cell, VK_BACK, 0, true);
    Expect(ime->excel_formula_state_ == vn_ime::core::ExcelFormulaSessionState::QuotedText &&
               ime->excel_quote_chars_ == 4,
           "Excel: Backspace over the quote is back inside the string");
    ime->PrepareExcelFormulaSession(&cell, VK_BACK, 0, true);
    Expect(ime->excel_formula_state_ == vn_ime::core::ExcelFormulaSessionState::QuotedText &&
               ime->excel_quote_chars_ == 3,
           "Excel: and the next Backspace takes a letter, not the opening quote");
}

// A shortcut on a word written straight into the field ends it; a modifier
// pressed on its own does not.
void TestShortcutEndsDirectInlineWord() {
    fixture::Reset();
    ImeOwner ime;
    for (const wchar_t key : std::wstring(L"tieengs")) {
        ime->engine_.ProcessKey(key);
    }
    ime->direct_inline_display_length_ = 5;
    ime->win32_direct_inline_caret_ = 12;
    ime->EndDirectInlineWordForShortcut(VK_CONTROL, L"test");
    Expect(ime->direct_inline_display_length_ == 5,
           "shortcut: Ctrl on its own keeps the word");
    ime->EndDirectInlineWordForShortcut('Z', L"test");
    Expect(ime->direct_inline_display_length_ == 0 &&
               ime->win32_direct_inline_caret_ == vn_ime::kNoDirectInlineCaret &&
               ime->engine_.GetRawString().empty(),
           "shortcut: Ctrl+Z ends the word");
}

// An empty field in a working store reads as "no text" as well, which is all a
// stub store ever says. UI Automation is asked once per key rather than once
// per sink, and no longer once the store has described text.
void TestUiaReconversionOnEmptyFields() {
    fixture::Reset();
    Context field;
    ImeOwner ime;
    ime->OnPushContext(&field);
    ime->input_scope_check_pending_ = false;
    ime->is_password_field_ = false;
    ime->NoteHostTextStoreProbe(true, false);
    Expect(ime->UiaReconversionMayHelp(),
           "UIA: a store that has never described text may be a stub");

    const auto asks = [&](bool apply, wchar_t key = L's') {
        vn_ime::uia::ReleaseThreadAutomation();
        const unsigned before = fixture::automation_requests;
        (void)ime->TryUiaReconversion(&field, key, apply);
        return fixture::automation_requests - before;
    };
    Expect(asks(false) == 1 && ime->uia_probe_found_nothing_.has_value(),
           "UIA: the test phase asks, and remembers it found nothing");
    Expect(asks(true) == 0 && !ime->uia_probe_found_nothing_.has_value(),
           "UIA: the act for the same key takes that answer");
    Expect(asks(true) == 1, "UIA: with no answer to take, the act asks");
    (void)asks(false);
    fixture::tick += 1000;
    Expect(asks(true) == 1, "UIA: an answer from long ago is not taken");
    (void)asks(false);
    Expect(asks(true, L'f') == 1, "UIA: nor one for another key");

    ime->NoteHostTextStoreProbe(false, true);
    ime->NoteHostTextStoreProbe(true, false);
    Expect(!ime->UiaReconversionMayHelp(),
           "UIA: a store that has described text is taken at its word");
    // Telegram opens a file dialog: its boxes describe their text, and that
    // says nothing about the chat box, which never does.
    fixture::window_class = L"Qt51517QWindowIcon";
    ime->NoteHostTextStoreProbe(true, false);
    Expect(ime->UiaReconversionMayHelp(),
           "UIA: another kind of window is judged by its own store");
    fixture::window_class = L"LifecycleTestControl";
    ime->NoteHostTextStoreProbe(true, false);
    Expect(!ime->UiaReconversionMayHelp(),
           "UIA: and the first kind is still known to describe text");
    for (int i = 0; i < 100; ++i) {
        fixture::window_class = L"Made" + std::to_wstring(i);
        ime->NoteHostTextStoreProbe(false, true);
    }
    Expect(ime->window_classes_with_text_.size() <= 32,
           "UIA: the list of kinds does not grow without end");
    vn_ime::uia::ReleaseThreadAutomation();
}

// {{SELECTION}} with no selection from TSF: only an Edit's own selection, and
// never a password field's.
void TestShorthandSelectionFromEdit() {
    fixture::Reset();
    ImeOwner ime;
    fixture::window_class = L"Edit";
    fixture::window_visible = true;
    fixture::edit_answers = true;
    fixture::edit_selection_start = 2;
    fixture::edit_selection_end = 5;
    const HWND field = reinterpret_cast<HWND>(1);
    DWORD start = 0;
    DWORD end = 0;
    Expect(ime->ReadNonPasswordEditSelection(field, &start, &end) &&
               start == 2 && end == 5,
           "selection: an Edit's selection is read");
    fixture::edit_password_char = L'*';
    Expect(!ime->ReadNonPasswordEditSelection(field, &start, &end),
           "selection: a password character makes it a password field");
    fixture::edit_password_char = 0;
    fixture::edit_answers = false;
    Expect(!ime->ReadNonPasswordEditSelection(field, &start, &end),
           "selection: a control that does not answer is treated as a password field");
    fixture::edit_answers = true;
    fixture::edit_selection_end = 2;
    Expect(!ime->ReadNonPasswordEditSelection(field, &start, &end),
           "selection: an empty selection gives nothing");
    fixture::edit_selection_end = 5;
    Expect(!ime->ReadNonPasswordEditSelection(reinterpret_cast<HWND>(2), &start, &end),
           "selection: another process's window gives nothing");
    fixture::window_visible = false;
    Expect(!ime->ReadNonPasswordEditSelection(field, &start, &end),
           "selection: a hidden window gives nothing");
    fixture::window_visible = true;
    fixture::window_class = L"LifecycleTestControl";
    Expect(!ime->ReadNonPasswordEditSelection(field, &start, &end),
           "selection: a control that is not an Edit gives nothing");
}

// A key-up Neokey sent itself, in the middle of a rewrite, does not reload the
// settings under it; the user's own key-up does.
void TestInjectedKeyUpKeepsSettings() {
    fixture::Reset();
    fixture::packaged = false;
    Context field;
    ImeOwner ime;
    ime->OnPushContext(&field);
    BOOL eaten = FALSE;
    ime->config_changed_ = true;
    fixture::extra_info = static_cast<LPARAM>(0xDEADC0DEu);
    (void)ime->OnTestKeyUp(&field, 'A', 0, &eaten);
    (void)ime->OnKeyUp(&field, 'A', 0, &eaten);
    Expect(ime->config_changed_.load(),
           "key-up: Neokey's own key does not reload the settings");
    fixture::extra_info = 0;
    (void)ime->OnTestKeyUp(&field, 'A', 0, &eaten);
    Expect(!ime->config_changed_.load(),
           "key-up: the user's key does");
}

// Scintilla messages carry pointers into this process; a window of that class
// in another process is not one of ours to send them to.
void TestScintillaInAnotherProcess() {
    fixture::Reset();
    fixture::window_class = L"Scintilla";
    const HWND own = reinterpret_cast<HWND>(1);
    const HWND foreign = reinterpret_cast<HWND>(2);
    Expect(vn_ime::IsOwnScintillaWindow(own) &&
               !vn_ime::IsOwnScintillaWindow(foreign),
           "Scintilla: only a window of this process counts");
    ImeOwner ime;
    ime->engine_.ProcessKey(L'b');
    ime->scintilla_direct_inline_byte_length_ = 1;
    ime->direct_inline_display_length_ = 1;
    Expect(!ime->ProcessScintillaDirectBackspace(foreign) &&
               !ime->ReplaceDirectInlineWordWithKeys(foreign, L"b"),
           "Scintilla: nothing is sent to a window in another process");
}

// A read-only session cannot end a composition. When TSF keeps it, so does
// Neokey: the word is still there to be committed by the next session.
void TestEndCompositionFailureKeepsWord() {
    fixture::Reset();
    Context context;
    Composition composition(context.range);
    ImeOwner ime;
    ime->active_composition_ = vn_ime::ComPtr<ITfComposition>(&composition);
    ime->engine_.ProcessKey(L'a');
    composition.end_result = TF_E_NOLOCK;
    Expect(FAILED(ime->EndComposition(1, false)) &&
               ime->HasActiveComposition() &&
               ime->engine_.GetRawString() == L"a",
           "EndComposition: a refused end keeps the composition and its word");
    composition.end_result = S_OK;
    Expect(SUCCEEDED(ime->EndComposition(1, false)) &&
               !ime->HasActiveComposition() &&
               ime->engine_.GetRawString().empty() &&
               composition.end_requests == 2,
           "EndComposition: an accepted end forgets it");
}

// A sink called with no context has no document to write to: every key goes
// to the host as typed, and nothing is committed into nowhere.
void TestKeysWithoutContextPassThrough() {
    fixture::Reset();
    Context context;
    Composition composition(context.range);
    ImeOwner ime;
    ime->active_composition_ = vn_ime::ComPtr<ITfComposition>(&composition);
    ime->engine_.ProcessKey(L'a');
    BOOL eaten = TRUE;
    Expect(SUCCEEDED(ime->OnTestKeyDown(nullptr, 'S', 0, &eaten)) && !eaten,
           "null context: OnTestKeyDown lets the key through");
    eaten = TRUE;
    Expect(SUCCEEDED(ime->OnKeyDown(nullptr, 'S', 0, &eaten)) && !eaten,
           "null context: OnKeyDown lets the key through");
    ime->CommitCompositionAsync(nullptr);
    Expect(!ime->CommitCompositionSync(nullptr) &&
               composition.end_requests == 0 && ime->HasActiveComposition(),
           "null context: no commit is attempted");
    ime->active_composition_.Reset();
}

// A box in a Chromium page, typed into through OnKeyDown. The document is
// Chromium's text store, which keeps the word it was handed whatever becomes
// of the page; fixture::page is what the renderer last reported.
struct ComposedBox {
    TextContext context;
    ImeOwner ime;
    explicit ComposedBox(std::wstring_view shown,
                         const wchar_t* window = L"Chrome_WidgetWin_1") {
        fixture::Reset();
        fixture::process_name = L"chatgpt.exe";
        fixture::window_class = window;
        fixture::config.input_method = vn_ime::core::InputMethod::VNI;
        ime->host_process_name_ = L"chatgpt.exe";
        ime->engine_.SetInputMethod(vn_ime::core::InputMethod::VNI);
        ime->OnPushContext(&context);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&context) &&
                   !ime->IsSecureInputContext(),
               "emptied box: the fixture is an ordinary field");
        context.Show(shown);
        PageCatchesUp();
    }
    void PageCatchesUp() {
        fixture::page = context.composed
            ? fixture::Page{context.text, context.composed->first,
                            context.composed->second - context.composed->first}
            : fixture::Page{context.text, context.caret, 0};
    }
    void PageShows(std::wstring_view value) {
        const size_t at = value.find(L'|');
        std::wstring text(value);
        text.erase(at, 1);
        fixture::page = fixture::Page{std::move(text), at, 0};
    }
    // True when the service took the key; the host types it otherwise.
    bool Press(WPARAM key) {
        BOOL eaten = FALSE;
        fixture::tick += 100;
        ime->OnKeyDown(&context, key, 1, &eaten);
        if (!eaten && (key == VK_SPACE || (key >= L'0' && key <= L'9'))) {
            context.text.insert(context.caret, 1, static_cast<wchar_t>(key));
            ++context.caret;
        }
        return eaten != FALSE;
    }
    void Type(const wchar_t* keys, bool page_follows = true) {
        for (; *keys; ++keys) {
            Press(static_cast<WPARAM>(*keys));
            if (page_follows) PageCatchesUp();
        }
    }
    std::wstring Shown() const { return ime->engine_.GetDisplayString(); }
};

// The host refused the commit's lock and the session was queued. What the
// engine held is kept with it, so a focus change that clears the engine
// before it runs does not leave the word judged as having no keys.
void TestQueuedCommitKeepsKeys() {
    fixture::Reset();
    Context context;
    context.refuse_sync = true;
    Composition composition(context.range);
    ImeOwner ime;
    ime->active_composition_ = vn_ime::ComPtr<ITfComposition>(&composition);
    ime->engine_.ProcessKey(L'a');
    ime->engine_.ProcessKey(L's');
    Expect(ime->CommitCompositionSync(&context) && context.queued.size() == 1,
           "queued commit: a refused sync commit is queued");
    if (context.queued.size() == 1) {
        auto* session = static_cast<vn_ime::EditSession*>(context.queued[0].Get());
        const auto& queued = session->queued_commit_input();
        Expect(queued.raw == L"as" &&
                   queued.display == ime->engine_.GetDisplayString(),
               "queued commit: the keys and the word are kept with it");
    }
    ime->engine_.SecureClear();
    context.RunQueued();
    Expect(!ime->HasActiveComposition(),
           "queued commit: the queued session still ends the composition");
}

// "oww" is ow with the horn taken back, and stays ow at Space. Queued, with the
// engine cleared before it ran, the word was taken for a slip and became
// "\u1EDB".
void TestQueuedCommitKeepsSpelling() {
    for (const bool cleared : {false, true}) {
        fixture::Reset();
        fixture::process_name = L"notepad.exe";
        fixture::config.input_method = vn_ime::core::InputMethod::Telex;
        TextContext context;
        context.transitory = false;
        context.Show(L"|");
        ImeOwner ime;
        ime->host_process_name_ = L"notepad.exe";
        ime->engine_.SetInputMethod(vn_ime::core::InputMethod::Telex);
        ime->OnPushContext(&context);
        for (const WPARAM key : {'O', 'W', 'W'}) {
            BOOL eaten = FALSE;
            fixture::tick += 100;
            ime->OnKeyDown(&context, key, 1, &eaten);
        }
        Expect(context.composed && context.text == L"ow" &&
                   ime->engine_.KeepsTypedSpelling(),
               "queued commit: the fixture shows ow, kept as spelled");
        context.refuse_sync = true;
        Expect(ime->CommitCompositionSync(&context, 0, L' ') &&
                   context.queued.size() == 1,
               "queued commit: the commit of ow is queued");
        if (cleared) ime->engine_.SecureClear();
        context.refuse_sync = false;
        context.RunQueued();
        Expect(!context.composed && context.text == L"ow",
               cleared ? "queued commit: ow stays ow with the engine cleared"
                       : "queued commit: ow stays ow");
    }
}

// Switched off in the middle of a word, the service ends its composition: the
// word stays as it reads, and no composition is left open behind it.
void TestDeactivateEndsComposition() {
    for (const bool refused : {false, true}) {
        ComposedBox box(L"xin |", L"LifecycleTestControl");
        fixture::page.reset();
        box.context.transitory = false;
        ThreadManager manager;
        box.ime->ActivateEx(&manager, 1, 0);
        box.Type(L"A1", false);
        Expect(box.context.composed && box.context.text == L"xin \u00E1",
               "deactivate: the fixture has a word being composed");
        box.context.refuse_sync = refused;
        box.ime->Deactivate();
        Expect(!box.ime->HasActiveComposition() &&
                   box.context.text == L"xin \u00E1",
               "deactivate: the word stays as it reads");
        if (refused) {
            // Nothing more can be done from here, and nothing goes wrong.
            box.context.RunQueued();
            Expect(box.context.text == L"xin \u00E1",
                   "deactivate: a refused end leaves the text alone");
        } else {
            Expect(!box.context.composed &&
                       box.context.left_behind ==
                           std::vector<std::wstring>{L"\u00E1"},
                   "deactivate: its composition is ended");
        }
    }
}

// An application asks for a word to be reopened, and the caret cannot be put
// back in it: it is told so, and no composition is left open behind.
void TestReconvertWithoutSelection() {
    for (const bool refused : {false, true}) {
        fixture::Reset();
        fixture::process_name = L"notepad.exe";
        TextContext context;
        context.transitory = false;
        context.Show(L"ti\u1EBFng|");
        Document focused(context);
        ThreadManager manager;
        manager.focused_document = &focused;
        ImeOwner ime;
        ime->host_process_name_ = L"notepad.exe";
        ime->thread_mgr_ = vn_ime::ComPtr<ITfThreadMgr>(&manager);
        ime->OnPushContext(&context);
        context.set_selection_result = refused ? E_FAIL : S_OK;
        vn_ime::ComPtr<ITfRange> word;
        word.Attach(new TextContext::TextRange(context, 0, 5));
        const HRESULT hr = ime->Reconvert(word.Get());
        Expect(context.text == L"ti\u1EBFng", "reconvert: the word reads as it did");
        if (refused) {
            Expect(FAILED(hr) && !ime->HasActiveComposition() &&
                       !context.composed && ime->engine_.GetRawString().empty(),
                   "reconvert: a failed one leaves no word open");
        } else {
            Expect(SUCCEEDED(hr) && ime->HasActiveComposition() &&
                       context.composed.has_value(),
                   "reconvert: the word is reopened");
        }
        ime->thread_mgr_.Reset();
    }
}

// A field that takes its keys as typed is left alone by a request from outside
// as well.
void TestReconversionInPlainKeysField() {
    for (const InputScope scope : {IS_DEFAULT, IS_NUMBER}) {
        fixture::Reset();
        Context field(scope);
        ImeOwner ime;
        ime->OnPushContext(&field);
        Expect(ime->EnsureInputScopeForReconversion(&field) == (scope == IS_DEFAULT),
               "reconversion: declined in a field for numbers only");
    }
}

// How much text there is before the caret matters in a transitory store only,
// and nothing is read from any other for a Backspace.
void TestBackspaceReadsOnlyTransitoryText() {
    for (const bool transitory : {false, true}) {
        ComposedBox box(L"xin |");
        box.context.transitory = transitory;
        const unsigned before = box.context.reads;
        box.ime->NoteLastKeyInDocument(&box.context, VK_BACK, 0, false);
        Expect((box.context.reads != before) == transitory,
               "Backspace: the text before the caret is read where it is used");
    }
}

// Esc on a word typed with injected keys, and Windows takes none of them. The
// guard waiting for them to come back would take the user's next keys.
void TestEscRefusedLeavesNoGuard() {
    fixture::Reset();
    fixture::process_name = L"anydesk.exe";
    Context field;
    ImeOwner ime;
    ime->host_process_name_ = L"anydesk.exe";
    ime->OnPushContext(&field);
    ime->input_scope_check_pending_ = false;
    Expect(ime->IsFakeBackspaceApp(), "Esc: the fixture is typed with injected keys");
    const auto word = [&] {
        ime->engine_.SetInputMethod(vn_ime::core::InputMethod::Telex);
        for (const wchar_t key : {L'a', L's'}) ime->engine_.ProcessKey(key);
        ime->direct_inline_display_length_ = 1;
    };
    std::vector<INPUT> sent;
    fixture::delivered_input = &sent;
    word();
    (void)ime->TryProcessDirectCommitEsc(&field);
    Expect(!sent.empty() && ime->synthetic_edit_echo_.IsPending(fixture::tick),
           "Esc: keys that went out are waited for");
    ime->synthetic_edit_echo_.Clear();
    fixture::delivered_input = nullptr;
    const auto requests = fixture::total_input_or_message_requests;
    word();
    (void)ime->TryProcessDirectCommitEsc(&field);
    Expect(fixture::total_input_or_message_requests != requests &&
               !ime->synthetic_edit_echo_.IsPending(fixture::tick),
           "Esc: keys that never went are not");
    fixture::total_input_or_message_requests = requests;
}

// Word now and then allows no edit at once. Typed keys are queued then; Esc was
// dropped, and the word stayed as it was with its marks.
void TestEscInWordIsQueued() {
    fixture::Reset();
    fixture::process_name = L"winword.exe";
    TextContext context;
    context.transitory = false;
    context.Show(L"\u00E1|");
    ImeOwner ime;
    ime->host_process_name_ = L"winword.exe";
    ime->OnPushContext(&context);
    ime->input_scope_check_pending_ = false;
    ime->engine_.SetInputMethod(vn_ime::core::InputMethod::Telex);
    for (const wchar_t key : {L'a', L's'}) ime->engine_.ProcessKey(key);
    ime->direct_inline_display_length_ = 1;
    context.refuse_sync = true;
    context.refusal = TF_E_SYNCHRONOUS;
    Expect(ime->TryProcessDirectCommitEsc(&context) && context.queued.size() == 1,
           "Esc in Word: a refused edit is queued");
    context.RunQueued();
    Expect(context.text == L"as", "Esc in Word: and gives the keys back");
}

// TSF walks the display attributes with these.
void TestDisplayAttributeEnumerator() {
    vn_ime::ComPtr<IEnumTfDisplayAttributeInfo> list;
    list.Attach(new vn_ime::VietnameseEnumDisplayAttributeInfo(TF_LS_DOT));
    ITfDisplayAttributeInfo* found[2] = {};
    ULONG count = 9;
    Expect(list->Next(2, found, &count) == S_FALSE && count == 1 && found[0],
           "display attributes: asked for two, one is given and said to be short");
    if (found[0]) found[0]->Release();
    found[0] = nullptr;
    vn_ime::ComPtr<IEnumTfDisplayAttributeInfo> copy;
    Expect(list->Clone(copy.GetAddressOf()) == S_OK &&
               copy->Next(1, found, &count) == S_FALSE && count == 0,
           "display attributes: a copy goes on from where the list was");
    if (found[0]) found[0]->Release();
    found[0] = nullptr;
    Expect(list->Skip(0xFFFFFFFFu) == S_FALSE &&
               list->Next(1, found, &count) == S_FALSE && count == 0,
           "display attributes: skipping past the end stays at the end");
    if (found[0]) found[0]->Release();
    found[0] = nullptr;
    list->Reset();
    Expect(list->Skip(1) == S_OK && list->Skip(1) == S_FALSE,
           "display attributes: there is one to skip");
    list->Reset();
    Expect(list->Next(1, found, &count) == S_OK && count == 1,
           "display attributes: and one to give after a reset");
    if (found[0]) found[0]->Release();
}

// An application asks the function provider for ITfFnReconversion the way TSF
// documents it: group GUID_NULL, the interface's own IID. The IID used to be a
// made-up one and the group had to be that IID, so no caller ever got it.
void TestExternalReconversionReachable() {
    fixture::Reset();
    constexpr IID kSdkFnReconversion = {
        0x4cea93c0, 0x0a58, 0x11d3, {0x8d, 0xf0, 0x00, 0x10, 0x5a, 0x27, 0x99, 0xb5}};
    Expect(IID_ITfFnReconversion == kSdkFnReconversion,
           "reconversion: ITfFnReconversion is the SDK's interface");
    Context context;
    ImeOwner ime;
    IUnknown* function = nullptr;
    Expect(SUCCEEDED(ime->GetFunction(GUID_NULL, IID_ITfFnReconversion, &function)) &&
               function != nullptr,
           "reconversion: GetFunction(GUID_NULL, ITfFnReconversion) hands it out");
    if (function) function->Release();
    function = nullptr;
    Expect(ime->GetFunction(IID_ITfFnReconversion, IID_ITfFnReconversion, &function) ==
                   E_NOINTERFACE && !function &&
               ime->GetFunction(GUID_NULL, IID_ITfCandidateList, &function) ==
                   E_NOINTERFACE && !function,
           "reconversion: any other group or interface is not offered");
    ITfFnReconversion* reconversion = nullptr;
    Expect(SUCCEEDED(ime->QueryInterface(IID_ITfFnReconversion,
                                         reinterpret_cast<void**>(&reconversion))) &&
               reconversion != nullptr,
           "reconversion: QueryInterface answers the SDK's IID");
    if (reconversion) reconversion->Release();
}

// Only where Neokey types with an ordinary composition. In an app typed with
// synthetic keys or written into directly, the request is declined before the
// document is read.
void TestExternalReconversionLimitedToCompositionHosts() {
    for (const wchar_t* name : {L"coreldrw.exe", L"inkscape.exe",
                                L"mumuplayer.exe", L"idea64.exe",
                                L"excel.exe", L"winword.exe"}) {
        fixture::Reset();
        fixture::process_name = name;
        Context context;
        Document focused(context);
        ThreadManager manager;
        manager.focused_document = &focused;
        ImeOwner ime;
        ime->thread_mgr_ = vn_ime::ComPtr<ITfThreadMgr>(&manager);
        IUnknown* function = nullptr;
        BOOL convertible = TRUE;
        ITfRange* output = nullptr;
        const unsigned reads = context.reads;
        const bool declined =
            ime->GetFunction(GUID_NULL, IID_ITfFnReconversion, &function) ==
                E_NOINTERFACE && !function &&
            SUCCEEDED(ime->QueryRange(&context.range, &output, &convertible)) &&
            !convertible && !output &&
            FAILED(ime->Reconvert(&context.range)) && context.reads == reads;
        Expect(declined, "reconversion: declined in an app not typed with a composition");
        if (!declined) {
            std::printf("    (in %ls)\n", name);
        }
        ime->thread_mgr_.Reset();
    }
}

// Explorer's rename box: a real Edit control, the keys through both sinks, and
// a key nobody claims typed by the control itself.
void TestExplorerRenameTypesDigit() {
    struct Case {
        const wchar_t* name;
        DWORD caret;
        const wchar_t* keys;  // virtual keys; VK_LEFT and VK_RIGHT move
        vn_ime::core::InputMethod method;
        const wchar_t* expected;
        const char* message;
    };
    const wchar_t moved[] = {L'1', VK_LEFT, VK_RIGHT, L'1', 0};
    const wchar_t shifted[] = {L'1', VK_SHIFT, L'1', 0};
    const auto vni = vn_ime::core::InputMethod::VNI;
    const auto telex = vn_ime::core::InputMethod::Telex;
    const Case cases[] = {
        {L"DUKT_DSA_Dec0_2026_rev01.xlsx", 12, L"1", vni,
         L"DUKT_DSA_D\u00E9c0_2026_rev01.xlsx", "rename: Dec + 1 is the tone"},
        {L"DUKT_DSA_Dec0_2026_rev01.xlsx", 12, L"11", vni,
         L"DUKT_DSA_Dec10_2026_rev01.xlsx", "rename: Dec + 11 types the 1"},
        {L"DUKT_DSA_Dec_2026_rev01.xlsx", 12, L"110", vni,
         L"DUKT_DSA_Dec10_2026_rev01.xlsx", "rename: Dec + 110 is Dec10"},
        {L"DUKT_DSA_Dec_2026_rev01.xlsx", 12, L"1111", vni,
         L"DUKT_DSA_Dec111_2026_rev01.xlsx", "rename: further 1s are 1s"},
        {L"Bao_cao_do.txt", 10, L"SS", telex,
         L"Bao_cao_dos.txt", "rename: Telex do + ss is dos"},
        {L"DUKT_DSA_Dec_2026.xlsx", 12, moved, vni,
         L"DUKT_DSA_Dec_2026.xlsx",
         "rename: after moving the caret, 1 takes the tone off as before"},
        {L"DUKT_DSA_Dec_2026.xlsx", 12, shifted, vni,
         L"DUKT_DSA_Dec1_2026.xlsx", "rename: a Shift in between changes nothing"},
    };
    for (const Case& c : cases) {
        fixture::Reset();
        fixture::process_name = L"explorer.exe";
        fixture::window_class = L"Edit";
        fixture::config.input_method = c.method;
        const HWND edit = ::CreateWindowExW(
            0, L"Edit", c.name, WS_POPUP | ES_AUTOHSCROLL, 0, 0, 800, 40,
            nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
        Expect(edit != nullptr, "rename: the Edit control is created");
        if (!edit) return;
        fixture::focus_window = edit;
        fixture::edit_answers = true;  // no password character
        ::SendMessageW(edit, EM_SETSEL, c.caret, c.caret);
        {
            Context context;
            ImeOwner ime;
            ime->host_process_name_ = L"explorer.exe";
            ime->engine_.SetInputMethod(c.method);
            ime->OnPushContext(&context);
            for (const wchar_t* key = c.keys; *key; ++key) {
                BOOL eaten = FALSE;
                ime->OnTestKeyDown(&context, *key, 0, &eaten);
                if (eaten) {
                    ime->OnKeyDown(&context, *key, 0, &eaten);
                }
                if (eaten) continue;
                if (*key == VK_LEFT || *key == VK_RIGHT) {
                    ::SendMessageW(edit, WM_KEYDOWN, *key, 0);
                } else if (*key >= L'0') {
                    ::SendMessageW(edit, WM_CHAR, *key, 0);
                }
            }
        }
        wchar_t text[128] = {};
        ::SendMessageW(edit, WM_GETTEXT, std::size(text),
                       reinterpret_cast<LPARAM>(text));
        const bool as_expected = std::wstring(text) == c.expected;
        Expect(as_expected, c.message);
        if (!as_expected) {
            std::printf("    (got ");
            for (const wchar_t* ch = text; *ch; ++ch) {
                std::printf(*ch < 0x80 ? "%c" : "\\u%04X", static_cast<int>(*ch));
            }
            std::printf(")\n");
        }
        fixture::focus_window = nullptr;
        ::DestroyWindow(edit);
    }
}

// As much of Scintilla as TryScintillaReconversion asks for: a UTF-8 document
// and a selection, both counted in bytes.
namespace tiny_scintilla {
inline std::string text;
inline size_t start = 0;
inline size_t end = 0;
bool Continues(size_t at) {
    return at < text.size() &&
        (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80;
}
LRESULT CALLBACK Proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    size_t at = static_cast<size_t>(wparam);
    switch (message) {
        case 2006: return static_cast<LRESULT>(text.size());
        case 2007: return at < text.size() ? text[at] : 0;
        case 2137: return 65001;
        case 2143: return static_cast<LRESULT>(start);
        case 2145: return static_cast<LRESULT>(end);
        case 2160:
            start = at;
            end = static_cast<size_t>(lparam);
            return 0;
        case 2162: {
            struct Span { LONG_PTR from, to; char* into; };
            const auto& span = *reinterpret_cast<const Span*>(lparam);
            const std::string part = text.substr(static_cast<size_t>(span.from), static_cast<size_t>(span.to - span.from));
            std::memcpy(span.into, part.c_str(), part.size() + 1);
            return static_cast<LRESULT>(part.size());
        }
        case 2170: {
            const char* with = reinterpret_cast<const char*>(lparam);
            text.replace(start, end - start, with);
            start = end = start + std::strlen(with);
            return 0;
        }
        case 2417:
            if (at == 0) return 0;
            do { --at; } while (at > 0 && Continues(at));
            return static_cast<LRESULT>(at);
        case 2418:
            if (at >= text.size()) return static_cast<LRESULT>(text.size());
            do { ++at; } while (Continues(at));
            return static_cast<LRESULT>(at);
    }
    return ::DefWindowProcW(window, message, wparam, lparam);
}
}  // namespace tiny_scintilla

// Notepad++: the same second press, where the caret is counted in bytes and
// the toned word is longer than the plain one.
void TestScintillaSecondPressTypesDigit() {
    fixture::Reset();
    fixture::process_name = L"notepad++.exe";
    fixture::window_class = L"Scintilla";
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = tiny_scintilla::Proc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"NeokeyTinyScintilla";
    ::RegisterClassW(&window_class);
    const HWND editor = ::CreateWindowExW(
        0, window_class.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr,
        nullptr, window_class.hInstance, nullptr);
    Expect(editor != nullptr, "Scintilla: the stand-in window is created");
    if (!editor) return;
    fixture::focus_window = editor;
    fixture::edit_answers = true;  // no password character
    {
        Context context;
        ImeOwner ime;
        ime->host_process_name_ = L"notepad++.exe";
        ime->engine_.SetInputMethod(vn_ime::core::InputMethod::VNI);
        ime->OnPushContext(&context);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&context) &&
                   !ime->IsSecureInputContext(),
               "Scintilla: the fixture is an ordinary field");
        // "Việt Dec|_x": the letters before the word are two and three bytes.
        tiny_scintilla::text = "Vi\xE1\xBB\x87t Dec_x";
        tiny_scintilla::start = tiny_scintilla::end = 10;
        Expect(ime->TryScintillaReconversion(L'1', false) &&
                   ime->TryScintillaReconversion(L'1', true) &&
                   tiny_scintilla::text == "Vi\xE1\xBB\x87t D\xC3\xA9" "c_x" &&
                   tiny_scintilla::end == 11,
               "Scintilla: Dec + 1 is the tone");
        Expect(ime->TryScintillaReconversion(L'1', false) &&
                   ime->TryScintillaReconversion(L'1', true) &&
                   tiny_scintilla::text == "Vi\xE1\xBB\x87t Dec1_x" &&
                   tiny_scintilla::start == 11 && tiny_scintilla::end == 11,
               "Scintilla: Dec + 11 types the 1");
        Expect(!ime->TryScintillaReconversion(L'1', false),
               "Scintilla: the next 1 is left to be typed");
    }
    fixture::focus_window = nullptr;
    ::DestroyWindow(editor);
    ::UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
}

// ChatGPT's suggested reply, "... minh", is text before the caret to the
// store, and 2 typed to start a message came out mình. Each case: the last
// key, what the box held as it was pressed, what it shows afterwards, and
// whether the key typed next goes to the word before the caret.
void TestSuggestionBeforeCaretIsLeftAlone() {
    const auto vni = vn_ime::core::InputMethod::VNI;
    const auto telex = vn_ime::core::InputMethod::Telex;
    constexpr wchar_t kSuggestion[] = L"vi\u1EBFt ti\u1EBFp cho minh|\n";
    constexpr wchar_t kOwnText[] = L"xin cho minh|\n\n";
    constexpr wchar_t kSuggestionMinh[] =
        L"vi\u1EBFt ti\u1EBFp cho m\u00ECnh|\n";
    constexpr wchar_t kSuggestionInEditor[] =
        L"vi\u1EBFt ti\u1EBFp cho m\u00ECnh|\uFFFC\n\n";
    struct Case {
        WPARAM last_key;          // 0: none in this document yet
        int held_key;
        const wchar_t* before;    // "|" is the caret
        const wchar_t* after;
        wchar_t key;
        vn_ime::core::InputMethod method;
        bool rewrites;
        const char* message;
        const wchar_t* typed = L"";  // the keys of the word being typed
        const wchar_t* window = L"Chrome_WidgetWin_1";
    };
    const Case cases[] = {
        {0, 0, L"|", kSuggestion, L'2', vni, false,
         "suggestion: 2 is a 2 in a box just clicked"},
        {VK_RETURN, 0, L"cam on|", kSuggestion, L'2', vni, false,
         "suggestion: 2 is a 2 after a message sent with Enter"},
        {VK_RETURN, 0, L"cam on|", kSuggestion, L'f', telex, false,
         "suggestion: Telex f is an f"},
        {'N', 0, L"cam o|", kSuggestion, L'2', vni, false,
         "suggestion: 2 is a 2 after a message sent with the mouse", L"on"},
        {VK_BACK, 0, L"a|\n", kSuggestion, L'2', vni, false,
         "suggestion: 2 is a 2 after the box was emptied with Backspace"},
        {VK_BACK, VK_CONTROL, kOwnText, kSuggestion, L'2', vni, false,
         "suggestion: 2 is a 2 after the box was emptied with Ctrl+Backspace"},
        {VK_RETURN, 0, L"cam on|", L"nh\u00E9|\n", L't', vni, false,
         "suggestion: t is a t after a word it could end"},
        {VK_BACK, 0, L"a|\n", L"cho t\u00F4i nh\u00E9|\n", L't', vni, false,
         "suggestion: t is a t after the box was emptied"},
        {'2', 0, L"xin cho m\u00ECnh|\n\n", kSuggestionMinh, L'1', vni, false,
         "suggestion: 1 is a 1 after a message ending in the same word",
         L"minh2"},
        {'H', 0, L"ch\u00E0o anh|\n\n", kSuggestionMinh, L'1', vni, false,
         "suggestion: 1 is a 1 after a message ending in the same letter",
         L"anh"},
        {'H', 0, L"cho m\u00ECn|\n\n", kSuggestionMinh, L'1', vni, false,
         "suggestion: the same last words in front are not the same text",
         L"minh2"},

        // ChatGPT's editor has an empty picture behind the suggestion.
        {VK_RETURN, 0, L"cam on|", kSuggestionInEditor, L'1', vni, false,
         "suggestion: 1 is a 1 with the editor's picture behind it"},
        {0, 0, L"|", kSuggestionInEditor, L'1', vni, false,
         "suggestion: the same in a new chat"},
        {VK_RETURN, 0, L"cam on|", kSuggestionInEditor, L's', telex, false,
         "suggestion: Telex s is an s there"},
        {VK_RETURN, 0, L"cam on|", L"cho m\u00ECnh|\u200B\n", L'1', vni, false,
         "suggestion: 1 is a 1 with a zero-width space behind it"},
        {VK_RETURN, 0, L"cam on|", L"cho m\u00ECnh|\u2028", L'1', vni, false,
         "suggestion: 1 is a 1 with a line separator behind it"},
        {VK_RIGHT, 0, kSuggestionInEditor, kSuggestionInEditor, L'1', vni, true,
         "own text: accepted with Right, the picture still there"},
        {'H', 0, L"xin cho min|\uFFFC\n", L"xin cho minh|\uFFFC\n", L'2', vni,
         true, "own text: the word just typed, before a picture", L"minh"},
        {0, 0, L"|", L"xin cho minh| \n", L'2', vni, true,
         "own text: clicked back to, before the space typed after it"},
        {0, 0, L"|", L"xin cho minh|\uFFFC nh\u00E9\n", L'2', vni, true,
         "own text: clicked into, with a picture and text after the caret"},

        {VK_BACK, 0, L"xin cho minhh|\n\n", kOwnText, L'2', vni, true,
         "own text: minhh, Backspace, 2 is the tone"},
        {VK_BACK, 0, L"v\u01A1i|\n", L"v\u01A1|\n", L'i', vni, true,
         "own text: Backspace, then a letter goes on with the word"},
        {'H', 0, L"xin cho min|\n\n", kOwnText, L'2', vni, true,
         "own text: the word just typed, after a click", L"minh"},
        {'2', 0, L"xin cho m\u00ECnh|\n\n", L"xin cho m\u00ECnh|\n\n", L'1',
         vni, true, "own text: m\u00ECnh and 1 after a click", L"minh2"},
        {'H', 0, L"xin\u00A0m\u00ECn|\n", L"xin m\u00ECnh|\n", L'1', vni, true,
         "own text: the space in front turned into an ordinary one",
         L"minh2"},
        {'6', 0, L"xin co|\n", L"xin c\u00F4|\n", L'1', vni, true,
         "own text: a marked letter is the letter it was", L"co6"},
        {VK_RIGHT, 0, kSuggestion, kSuggestion, L'2', vni, true,
         "own text: the suggestion accepted with Right"},
        {VK_TAB, 0, kSuggestion, kSuggestion, L'2', vni, true,
         "own text: the suggestion accepted with Tab"},
        {'V', VK_CONTROL, L"|\n", kOwnText, L'2', vni, true,
         "own text: pasted"},
        {0, 0, L"|", L"xin cho minh| nh\u00E9\n", L'2', vni, true,
         "own text: clicked into, with text after the caret"},
        {0, 0, L"|", L"xin cho minh|\n\nc\u1EA3m \u01A1n", L'2', vni, true,
         "own text: clicked into, at the end of a line that is not the last"},
        {0, 0, L"|", L"minh|", L'2', vni, true,
         "own text: another transitory host is as before", L"", L"CDRWnd"},
    };
    for (const Case& c : cases) {
        fixture::Reset();
        fixture::process_name = L"chatgpt.exe";
        fixture::window_class = c.window;
        fixture::config.input_method = c.method;
        TextContext context;
        ImeOwner ime;
        ime->host_process_name_ = L"chatgpt.exe";
        ime->engine_.SetInputMethod(c.method);
        ime->OnPushContext(&context);
        Expect(ime->EnsureInputScopeCheckedForTextKey(&context) &&
                   !ime->IsSecureInputContext(),
               "suggestion: the fixture is an ordinary field");
        context.Show(c.before);
        if (*c.typed) {
            // The word as the composition held it when a click ended it.
            for (const wchar_t* ch = c.typed; *ch; ++ch) {
                ime->engine_.ProcessKey(*ch);
            }
            ime->NoteKeyOutcome(&context, c.last_key, 0, true);
            ime->engine_.Clear();
        } else if (c.last_key != 0) {
            fixture::held_key = c.held_key;
            BOOL eaten = TRUE;
            ime->OnTestKeyDown(&context, c.last_key, 0, &eaten);
            Expect(!eaten, "suggestion: the key before goes to the host");
            fixture::held_key = 0;
        }
        fixture::tick += 1000;
        context.Show(c.after);
        Expect(ime->TryReconversion(&context, c.key, false) == c.rewrites,
               c.message);
        if (c.method == vni && c.key == L'2') {
            BOOL eaten = FALSE;
            ime->OnTestKeyDown(&context, c.key, 0, &eaten);
            Expect((eaten != FALSE) == c.rewrites, c.message);
        }
    }
}

// The whole of it, as the user reported it: a message typed and sent with
// Enter, the suggestion drawn, and 1 to start the next message. The 1 is the
// application's, no Backspace goes out and the text stands.
void TestFirstKeyAfterSentMessage() {
    for (const bool asks_first : {false, true}) {
        for (const wchar_t* message : {L"CAM5", L"MINH2", L""}) {
            ComposedBox box(L"|");
            std::vector<INPUT> sent;
            fixture::delivered_input = &sent;
            box.Type(message);
            const auto press = [&](WPARAM key) {
                BOOL eaten = TRUE;
                if (asks_first) box.ime->OnTestKeyDown(&box.context, key, 1, &eaten);
                if (eaten) box.ime->OnKeyDown(&box.context, key, 1, &eaten);
                return eaten != FALSE;
            };
            fixture::tick += 100;
            Expect(!press(VK_RETURN), "sent message: Enter goes to the page");
            sent.clear();
            const std::wstring_view suggestion =
                L"vi\u1EBFt ti\u1EBFp cho m\u00ECnh|\uFFFC\n\n";
            box.context.Show(suggestion);
            box.PageShows(suggestion);
            const std::wstring before = box.context.text;
            fixture::tick += 1000;
            Expect(!press(L'1') && sent.empty() && box.context.text == before,
                   "sent message: 1 after it is a 1");
            fixture::delivered_input = nullptr;
        }
    }
}

// "minh" and 2 in Chromium goes out as four Backspaces and "m\u00ECnh", and one
// of them may come back without its marker. Taken for the user's, the first
// Backspace took the h off the word and was answered with another one, behind
// the new word: mm\u00ECn. Whichever key loses its marker, all of them are the
// host's, and the Backspace the user presses next is not.
void TestRewriteSurvivesLostMarker() {
    constexpr int kAllMarked = -1;
    constexpr int kNoneMarked = 8;
    for (int lost = kAllMarked; lost <= kNoneMarked; ++lost) {
        fixture::Reset();
        fixture::process_name = L"msedgewebview2.exe";
        fixture::window_class = L"Chrome_WidgetWin_1";
        fixture::config.input_method = vn_ime::core::InputMethod::VNI;
        std::vector<INPUT> sent;
        fixture::delivered_input = &sent;
        TextContext context;
        ImeOwner ime;
        ime->host_process_name_ = L"msedgewebview2.exe";
        ime->engine_.SetInputMethod(vn_ime::core::InputMethod::VNI);
        ime->OnPushContext(&context);
        // An edit before this one brought its marker back.
        ime->synthetic_edit_echo_.NoteMarkerSeen(VK_BACK);
        context.Show(L"xin cho minh| nh\u00E9\n");
        BOOL eaten = FALSE;
        ime->OnKeyDown(&context, L'2', 0, &eaten);
        Expect(eaten && sent.size() == 16 &&
                   ime->engine_.GetDisplayString() == L"m\u00ECnh",
               "lost marker: minh + 2 goes out as eight keys");
        const std::vector<INPUT> rewrite = sent;
        sent.clear();
        bool all_to_host = true;
        for (int i = 0; i < static_cast<int>(rewrite.size() / 2); ++i) {
            const KEYBDINPUT& key = rewrite[static_cast<size_t>(i) * 2].ki;
            const bool marked = lost != i && lost != kNoneMarked;
            fixture::extra_info =
                marked ? static_cast<LPARAM>(key.dwExtraInfo) : 0;
            fixture::tick += 1;
            eaten = TRUE;
            ime->OnKeyDown(&context, key.wVk ? key.wVk : VK_PACKET, 1, &eaten);
            all_to_host = all_to_host && !eaten;
        }
        fixture::extra_info = 0;
        const bool kept = all_to_host && sent.empty() &&
            ime->engine_.GetDisplayString() == L"m\u00ECnh";
        Expect(kept, "lost marker: the rewrite's keys all reach the host");
        if (!kept) std::printf("    (key %d without its marker)\n", lost);

        fixture::tick += 5;
        ime->OnKeyDown(&context, VK_BACK, 1, &eaten);
        Expect(eaten && ime->engine_.GetDisplayString() == L"m\u00ECn",
               "lost marker: the user's own Backspace is still the user's");
        fixture::delivered_input = nullptr;
    }
}

// A page may send the message and empty the box by itself, no click and no key
// ending the word. Chromium's text store does not say so: "cam on" and then 1
// was "\u00F3n" in the empty box, and Enter sent "on" again. The old word is
// typed over and not cleared first: before a suggested reply that left the
// page with no selection, and keys typed nothing.
void TestWordThePageEmptiedAway() {
    constexpr wchar_t kSuggestion[] = L"vi\u1EBFt ti\u1EBFp cho m\u00ECnh|\n";
    struct Emptied {
        const wchar_t* typed;
        const wchar_t* page;
        WPARAM key;
        const wchar_t* written;  // in place of the old word; null: the host's
        const wchar_t* word;     // being composed after the key
        const char* message;
    };
    const Emptied emptied[] = {
        {L"ON", L"|\n", L'1', L"1", L"", "emptied box: 1 is a 1"},
        {L"ON", L"|", L'1', L"1", L"", "emptied box: 1 is a 1 in a textarea"},
        {L"MINH2", kSuggestion, L'1', L"1", L"",
         "emptied box: 1 is a 1 before a suggestion ending in the same word"},
        {L"ON", kSuggestion, L'1', L"1", L"",
         "emptied box: 1 is a 1 before another suggestion"},
        {L"ON", L"|\n", VK_SPACE, L" ", L"", "emptied box: Space is a space"},
        {L"ON", L"|\n", L'C', L"c", L"c", "emptied box: a letter starts a word"},
        {L"ON", L"|\n", VK_BACK, nullptr, L"",
         "emptied box: Backspace is the page's"},
        {L"ON", L"|\n", VK_RETURN, nullptr, L"",
         "emptied box: Enter is the page's"},
    };
    for (const Emptied& c : emptied) {
        ComposedBox box(L"xin |");
        box.Type(c.typed);
        Expect(box.context.composed.has_value() && !box.Shown().empty(),
               "emptied box: the word is being composed");
        const std::wstring old_text = box.context.text;
        const size_t before = box.context.left_behind.size();
        box.PageShows(c.page);
        BOOL tested = FALSE;
        box.ime->OnTestKeyDown(&box.context, c.key, 1, &tested);
        Expect(box.context.text == old_text &&
                   (tested != FALSE) == (c.written != nullptr),
               "emptied box: the test answers as the key will, and writes nothing");
        const bool eaten = box.Press(c.key);
        const bool ended = box.context.left_behind.size() > before;
        Expect(eaten == (c.written != nullptr) && box.Shown() == c.word &&
                   box.context.text ==
                       (c.written ? L"xin " + std::wstring(c.written) : old_text),
               c.message);
        // Ended with what the key typed in it, or not ended at all.
        Expect(ended == (c.written && !*c.word) &&
                   (!ended || box.context.left_behind.back() == c.written),
               "emptied box: no composition ends empty, or with the old word");
        if (!c.written) {
            box.Press(L'A');
            Expect(box.Shown() == L"a" && box.context.text == L"xin a",
                   "emptied box: a letter after the page's key starts a word");
        }
    }
    {
        ComposedBox box(L"xin |");
        box.Type(L"ON");
        box.PageShows(L"|\n");
        box.Press(L'C');
        fixture::page = fixture::Page{L"c", 0, 1};
        box.Press(L'H');
        box.Press(L'A');
        box.Press(L'O');
        Expect(box.Press(L'2') && box.Shown() == L"ch\u00E0o" &&
                   box.context.text == L"xin ch\u00E0o",
               "emptied box: the next word takes its marks");
    }
    {
        // Emptied again under the word typed over the first one: the store
        // still has "xin " in front of it, and the page has nothing.
        ComposedBox box(L"xin |");
        box.Type(L"ON");
        box.PageShows(L"|\n");
        box.Press(L'C');
        fixture::page = fixture::Page{L"c", 0, 1};
        box.Press(L'H');
        fixture::page = fixture::Page{L"ch", 0, 2};
        box.Press(L'A');
        box.PageShows(kSuggestion);
        Expect(box.Press(L'1') && box.Shown().empty() &&
                   box.context.text == L"xin 1",
               "emptied twice: 1 is a 1 the second time too");
    }
    {
        // The same, on a page that shows nothing of the new word yet.
        ComposedBox box(L"xin |");
        box.Type(L"ON");
        box.PageShows(L"|\n");
        box.Press(L'C');
        box.Press(L'A');
        Expect(box.Press(L'1') && box.Shown() == L"c\u00E1",
               "emptied box, slow page: 1 is the new word's tone");
    }
    {
        // Whatever else ends it - a click, the switch to English - the old
        // word is not written back.
        ComposedBox box(L"xin |");
        box.Type(L"ON");
        box.PageShows(L"|\n");
        fixture::held_key = VK_CONTROL;
        Expect(!box.Press(L'A') && box.context.text == L"xin on",
               "emptied box: a shortcut is the page's");
        fixture::held_key = 0;
        box.ime->CommitCompositionSync(&box.context);
        Expect(!box.context.composed && box.context.text == L"xin ",
               "emptied box: a commit writes nothing back");
    }
    {
        // Neokey turned off, or a field it types nothing in: the keys are the
        // page's, and nothing ends the composition. In Telex w was ư.
        enum { English, Password, PlainKeys };
        for (const int off : {English, Password, PlainKeys}) {
            ComposedBox box(L"xin |");
            fixture::config.input_method = vn_ime::core::InputMethod::Telex;
            box.ime->engine_.SetInputMethod(vn_ime::core::InputMethod::Telex);
            box.Type(L"ON");
            box.PageShows(L"|\n");
            box.Press(VK_BACK);
            // In the settings too: they are read again every two seconds.
            box.ime->typing_mode_ = fixture::config.typing_mode =
                off == English ? 1 : 0;
            box.ime->is_password_field_ = off == Password;
            box.ime->is_plain_keys_field_ = off == PlainKeys;
            for (const WPARAM key : {WPARAM{'W'}, WPARAM{VK_SPACE}, WPARAM{'1'}}) {
                BOOL tested = TRUE;
                box.ime->OnTestKeyDown(&box.context, key, 1, &tested);
                Expect(!tested && !box.Press(key) && box.Shown().empty() &&
                           box.context.composed.has_value(),
                       "emptied box: a key Neokey does not type is the page's");
                // The page typed it; the store still has the old word.
                box.context.text = L"xin on";
                box.context.caret = box.context.text.size();
            }
            box.ime->typing_mode_ = fixture::config.typing_mode = 0;
            box.ime->is_password_field_ = box.ime->is_plain_keys_field_ = false;
            Expect(box.Press(L'W') && box.Shown() == L"\u01B0" &&
                       box.context.text == L"xin \u01B0",
                   "emptied box: and Neokey's again once it types");
        }
    }
    for (const int modifier : {VK_CONTROL, VK_SHIFT}) {
        // Pressed on its own, or for a shortcut.
        ComposedBox box(L"xin |");
        box.Type(L"ON");
        box.PageShows(L"|\n");
        fixture::held_key = modifier;
        Expect(!box.Press(static_cast<WPARAM>(modifier)) &&
                   box.context.composed.has_value(),
               "emptied box: a modifier ends nothing");
        fixture::held_key = 0;
        Expect(box.Press(L'1') && box.context.text == L"xin 1",
               "emptied box: 1 after a modifier is a 1");
    }
    {
        // The box refuses the edit: the key is typed by the page.
        ComposedBox box(L"xin |");
        box.Type(L"ON");
        box.PageShows(L"|\n");
        box.context.refuse_sync = true;
        Expect(!box.Press(L'1') && box.Shown().empty(),
               "emptied box: a refused edit leaves the key to the page");
    }

    // The page still has the word, or has not said a thing about it yet.
    const auto goes_on = [](ComposedBox& box, const char* message) {
        const size_t before = box.context.left_behind.size();
        Expect(box.Press(L'1') && box.Shown() == L"\u00F3n" &&
                   box.context.left_behind.size() == before,
               message);
    };
    {
        ComposedBox box(L"xin |");
        box.Type(L"ON");
        goes_on(box, "composed word: 1 is its tone");
        Expect(fixture::page_requests > 0, "composed word: the page is asked");
    }
    {
        ComposedBox box(L"xin |");
        box.Type(L"ON", false);
        goes_on(box, "slow page: nothing said of the word yet");
    }
    {
        ComposedBox box(L"xin |");
        box.Type(L"O");
        box.Type(L"N", false);
        goes_on(box, "slow page: a letter behind");
    }
    {
        // The word before reads the same, and it is that one the page shows.
        ComposedBox box(L"ha on on |");
        box.Press(L'O');
        fixture::page = fixture::Page{L"ha on", 3, 1};
        box.Press(L'N');
        fixture::page = fixture::Page{L"ha on ", 6, 0};
        goes_on(box, "slow page: still at the same word before");
    }
    {
        ComposedBox box(L"xin |");
        box.Type(L"ON");
        box.PageShows(L"xin on|\n");
        goes_on(box, "a word the page finished and left standing is not gone");
    }
    // However long the word, and whatever stands in front of it: Chromium
    // gives twenty characters, and a word standing there takes some of them.
    for (const wchar_t* in_front :
         {L"", L"cho toi hoi ", L"cho toi hoi v ", L"Toi muon hoi ve ",
          L"cho toi muon hoi ve ", L"hom nay toi muon hoi ve ", L"a, b. c, d. e, f. g, "}) {
        for (const wchar_t* typed :
             {L"ON", L"NGUY", L"KHONG", L"NGHIEN", L"NGHIENG", L"NGHIENGN",
              L"KHONGPHAINGHIENG", L"KHONGPHAINGHIENGNGANGNGUA"}) {
            ComposedBox box(std::wstring(in_front) + L"|");
            box.Type(typed);
            const std::wstring word = box.Shown();
            const auto ask = [&] {
                return vn_ime::AskPageComposition(
                    fixture::GetForegroundWindow(), word,
                    box.ime->last_key_in_document_->text_before_word);
            };
            Expect(ask() == vn_ime::PageComposition::ShowsWord,
                   "page answer: the word being composed is seen");
            box.PageShows(std::wstring(in_front) + word + L"|\n");
            Expect(ask() == vn_ime::PageComposition::Unknown,
                   "page answer: the word left standing is not gone");
            box.PageShows(L"|\n");
            Expect(ask() == vn_ime::PageComposition::Gone,
                   "page answer: the word is gone from an empty box");
            box.PageShows(L"xin chao cac ban, toi la |\n");
            Expect(ask() == vn_ime::PageComposition::Gone,
                   "page answer: the word is gone from a box with other text");
        }
    }
    {
        ComposedBox box(L"xin |");
        fixture::page.reset();
        box.Type(L"ON", false);
        goes_on(box, "no answer: the word goes on");
    }
    {
        // The answer comes through a pointer: never asked of another thread's
        // window, never read past what was given.
        ComposedBox box(L"xin |");
        const auto fingerprint = std::optional<std::uint64_t>(1);
        const HWND window = fixture::GetForegroundWindow();
        using vn_ime::PageComposition;
        box.PageShows(L"abc|");
        fixture::page_offset_error = 2;
        Expect(vn_ime::AskPageComposition(window, L"on", fingerprint) ==
                   PageComposition::Unknown,
               "page answer: text past its end is not read");
        fixture::page_offset_error = 0;
        Expect(vn_ime::AskPageComposition(window, L"on", fingerprint) ==
                   PageComposition::Gone,
               "page answer: read when it is whole");
        const unsigned asked = fixture::page_requests;
        fixture::foreground_thread_matches = false;
        Expect(vn_ime::AskPageComposition(window, L"on", fingerprint) ==
                       PageComposition::Unknown &&
                   fixture::page_requests == asked,
               "page answer: another thread's window is not asked");
        fixture::foreground_thread_matches = true;
    }
    {
        ComposedBox box(L"xin |", L"CDRWnd");
        box.Type(L"ON");
        Expect(fixture::page_requests == 0,
               "page answer: asked of Chromium only");
    }
}

// An edit too long for one SendInput call goes out in several. One of 128
// characters or more, or as many Backspaces, called itself until the stack ran
// out, in the application being typed into: a long expansion in AnyDesk.
void TestLongEditGoesOutInParts() {
    struct Edit { size_t backspaces; size_t chars; };
    for (const Edit& edit : {Edit{5, 100}, Edit{0, 127}, Edit{0, 128}, Edit{5, 125},
                             Edit{128, 0}, Edit{3, 1000}, Edit{300, 300}}) {
        fixture::Reset();
        std::vector<INPUT> sent;
        fixture::delivered_input = &sent;
        std::wstring text;
        for (size_t i = 0; i < edit.chars; ++i) {
            text.push_back(static_cast<wchar_t>(L'a' + i % 26));
        }
        vn_ime::fake_backspace::EditDelivery delivered;
        const auto outcome = vn_ime::fake_backspace::DispatchSyntheticEdit(
            edit.backspaces, text, nullptr, false, false, &delivered);
        size_t backspaces = 0;
        std::wstring typed;
        bool in_order = true;
        for (const INPUT& input : sent) {
            if ((input.ki.dwFlags & KEYEVENTF_KEYUP) != 0) continue;
            if ((input.ki.dwFlags & KEYEVENTF_UNICODE) != 0) {
                typed.push_back(static_cast<wchar_t>(input.ki.wScan));
            } else {
                in_order = in_order && input.ki.wVk == VK_BACK && typed.empty();
                ++backspaces;
            }
        }
        Expect(outcome == vn_ime::fake_backspace::EditDispatchOutcome::Complete &&
                   in_order && backspaces == edit.backspaces && typed == text &&
                   sent.size() == (edit.backspaces + edit.chars) * 2 &&
                   delivered.backspaces == edit.backspaces &&
                   delivered.chars == edit.chars,
               "a long edit goes out whole, Backspaces first");
        fixture::delivered_input = nullptr;
    }
}

// The capital goes to the word being committed, never to the text after it.
void TestAutoCapitalLeavesTextAfterCaret() {
    const auto open = [](ComposedBox& box) {
        box.context.transitory = false;
        fixture::page.reset();
        fixture::config.enable_auto_capitalize = true;
        box.ime->enable_auto_capitalize_ = true;
        Expect(box.Press(L'A') && box.context.composed.has_value(),
               "auto-capital: a letter before other text is composed");
    };
    {
        ComposedBox box(L"Xong. |hello", L"LifecycleTestControl");
        open(box);
        Expect(box.Press(VK_BACK) && !box.context.composed &&
                   box.context.text == L"Xong. hello",
               "auto-capital: a letter taken back leaves the next word as it was");
    }
    {
        // A console's Esc gives the word up with this delimiter.
        ComposedBox box(L"Xong. |hello", L"LifecycleTestControl");
        open(box);
        vn_ime::ComPtr<vn_ime::EditSession> session;
        session.Attach(new vn_ime::EditSession(
            box.ime.operator->(), &box.context, vn_ime::EditAction::Commit,
            L'\xffff'));
        HRESULT hr = E_FAIL;
        box.context.RequestEditSession(
            1, session.Get(), TF_ES_SYNC | TF_ES_READWRITE, &hr);
        Expect(!box.context.composed && box.context.text == L"Xong. hello",
               "auto-capital: a word given up leaves the next word as it was");
    }
    {
        ComposedBox box(L"Xong. |hello", L"LifecycleTestControl");
        open(box);
        box.ime->CommitCompositionSync(&box.context);
        Expect(!box.context.composed && box.context.text == L"Xong. Ahello",
               "auto-capital: a word committed at a sentence start has its capital");
    }
}

// An application that asks OnTestKeyDown first and types a key nobody claims
// by itself, as WPF does. '_' is Space and '<' Backspace; a
// letter is its key.
struct TestFirstBox {
    TextContext context;
    ImeOwner ime;
    TestFirstBox(const wchar_t* host, vn_ime::core::InputMethod method) {
        fixture::Reset();
        fixture::process_name = host;
        fixture::config.input_method = method;
        context.transitory = false;
        context.Show(L"|");
        ime->host_process_name_ = host;
        ime->engine_.SetInputMethod(method);
        ime->OnPushContext(&context);
    }
    // True when the service took the last of the keys.
    bool Type(std::wstring_view keys) {
        BOOL eaten = FALSE;
        for (const wchar_t key : keys) {
            const WPARAM vk = key == L'_' ? VK_SPACE : key == L'<' ? VK_BACK
                : key >= L'a' && key <= L'z' ? key - L'a' + L'A' : key;
            fixture::tick += 100;
            eaten = FALSE;
            ime->OnTestKeyDown(&context, vk, 1, &eaten);
            if (eaten) ime->OnKeyDown(&context, vk, 1, &eaten);
            if (!eaten) HostTypes(key);
        }
        return eaten != FALSE;
    }
    bool ClaimsBackspace() {
        BOOL eaten = FALSE;
        fixture::tick += 100;
        ime->OnTestKeyDown(&context, VK_BACK, 1, &eaten);
        return eaten != FALSE;
    }
    void HostTypes(wchar_t key) {
        if (key == L'<') {
            if (context.caret) context.text.erase(--context.caret, 1);
            return;
        }
        context.text.insert(context.caret, 1, key == L'_' ? L' ' : key);
        ++context.caret;
    }
};

// A commit the host queued belongs to the word it was asked for. Run after that
// word was closed some other way, it closed the one begun since, whose next key
// then started a word of its own.
void TestQueuedCommitIsForItsOwnWord() {
    enum class Next { AnotherWord, NoWord, SameWord };
    for (const int kind : {0, 1, 2, 3}) {
        for (const Next next : {Next::AnotherWord, Next::NoWord, Next::SameWord}) {
            TestFirstBox box(L"notepad.exe", vn_ime::core::InputMethod::Telex);
            std::vector<INPUT> sent;
            fixture::delivered_input = &sent;
            box.Type(L"a");
            box.context.refuse_sync = true;
            switch (kind) {
                case 0: box.ime->CommitCompositionSync(&box.context); break;
                case 1: box.ime->FinishCompositionAsShown(&box.context); break;
                case 2: box.ime->QueueFinishCompositionAsShown(); break;
                case 3: box.ime->CommitCompositionSync(&box.context, VK_LEFT); break;
            }
            box.context.refuse_sync = false;
            Expect(box.context.queued.size() == 1 && box.ime->HasActiveComposition(),
                   "late commit: the fixture has a commit queued");
            if (next != Next::SameWord) {
                box.ime->EndComposition(1, false);
                box.HostTypes(L'_');
            }
            if (next == Next::AnotherWord) box.Type(L"ba");
            sent.clear();
            box.context.RunQueued();
            const bool replayed = !sent.empty();
            if (next == Next::AnotherWord) {
                Expect(box.ime->HasActiveComposition() && !replayed &&
                           box.ime->engine_.GetRawString() == L"ba",
                       "late commit: the word begun since is left open, and no key lands in it");
                box.Type(L"s");
                Expect(box.context.text == L"a b\u00E1",
                       "late commit: the next key goes on with that word");
                // A commit queued for this word closes it.
                box.context.refuse_sync = true;
                box.ime->CommitCompositionSync(&box.context);
                box.context.refuse_sync = false;
                box.context.RunQueued();
                Expect(!box.ime->HasActiveComposition() && box.context.text == L"a b\u00E1",
                       "late commit: one queued for the new word closes it");
            } else {
                Expect(!box.ime->HasActiveComposition() && replayed == (kind == 3),
                       "late commit: its own word is closed and its key replayed");
            }
            fixture::delivered_input = nullptr;
        }
    }
}

// A letter typed inside a word on screen goes in at the caret. It was read at
// the end of the word when the word allowed it there: h in b|an gave banh.
void TestLetterInsideWord() {
    using vn_ime::core::InputMethod;
    struct Case { InputMethod method; const wchar_t* shown; const wchar_t* keys; const wchar_t* text; };
    for (const wchar_t* host : {L"wpfapp.exe", L"notepad.exe", L"winword.exe", L"opera.exe"}) {
        for (const Case& c : {Case{InputMethod::Telex, L"b|an", L"h", L"bhan"},
                              Case{InputMethod::VNI, L"b|an", L"h", L"bhan"},
                              Case{InputMethod::VNI, L"s|a", L"p", L"spa"},
                              Case{InputMethod::Telex, L"tr|o", L"a", L"trao"},
                              Case{InputMethod::Telex, L"t|ra", L"o", L"tora"},
                              Case{InputMethod::Telex, L"t|an", L"h", L"than"},
                              Case{InputMethod::Telex, L"h|oang", L"f", L"ho\u00E0ng"},
                              Case{InputMethod::VNI, L"h|oang", L"2", L"ho\u00E0ng"}}) {
            TestFirstBox box(host, c.method);
            box.context.Show(c.shown);
            box.Type(c.keys);
            const bool right = box.context.text == c.text;
            Expect(right, "inside a word: the letter goes in at the caret");
            if (!right) std::printf("    (%ls in %ls gave %ls)\n", c.keys, c.shown, box.context.text.c_str());
        }
    }
}

// "emmk" and a Backspace is emm, the user's own spelling. Reopened with
// Backspace and closed again with Space, nothing typed in between, it was em:
// the last letter was taken for a key that had bounced.
void TestReopenedWordKeepsItsSpelling() {
    using vn_ime::core::InputMethod;
    struct Case { const wchar_t* keys; const wchar_t* text; };
    for (const wchar_t* host : {L"wpfapp.exe", L"notepad.exe"}) {
        for (const InputMethod method :
             {InputMethod::Telex, InputMethod::SimpleTelex, InputMethod::VNI}) {
            for (const Case& c : {Case{L"emmk<_", L"emm "}, Case{L"emmk<_<_", L"emm "},
                                  Case{L"emmk<_<_<_", L"emm "}, Case{L"bannk<_<_", L"bann "},
                                  Case{L"emmk<_<<_", L"em "},
                                  // A key typed after it was reopened: a word like any other.
                                  Case{L"emmk<_<<m_", L"em "},
                                  Case{L"emm_", L"em "}}) {
                TestFirstBox box(host, method);
                box.Type(c.keys);
                const bool right = box.context.text == c.text;
                Expect(right, "reopened word: closed again, it is spelled as the user left it");
                if (!right) std::printf("    (%ls in %ls gave %ls)\n", c.keys, host, box.context.text.c_str());
            }
        }
    }
}

// Two keys pressed almost together are put in order, except with correction
// off: that is to change nothing that was typed.
void TestKeyOrderWithCorrectionOff() {
    using vn_ime::core::CorrectionLevel;
    for (const CorrectionLevel level : {CorrectionLevel::Off, CorrectionLevel::Normal}) {
        TestFirstBox box(L"notepad.exe", vn_ime::core::InputMethod::Telex);
        fixture::config.auto_correct_level = level;
        box.ime->engine_.SetCorrectionLevel(level);
        const wchar_t* keys = L"GNU";
        for (const unsigned gap : {300u, 12u, 300u}) {
            BOOL eaten = FALSE;
            fixture::tick += gap;
            box.ime->OnKeyDown(&box.context, static_cast<WPARAM>(*keys++), 1, &eaten);
        }
        Expect(box.context.text == (level == CorrectionLevel::Off ? L"gnu" : L"ngu"),
               "correction off: keys stay in the order they came");
    }
}

// Space typed in the middle of a word and taken back with Backspace. The keys
// that follow read as if the space had not been there: the application used to
// take it off by itself, and the next key had only the text to go by.
void TestBackspaceReopensWordInOrdinaryApps() {
    using vn_ime::core::InputMethod;
    struct Case { InputMethod method; const wchar_t* keys; const wchar_t* text; };
    for (const Case& c : {
             Case{InputMethod::Telex, L"dduw_<owcj", L"\u0111\u01B0\u1EE3c"},
             Case{InputMethod::Telex, L"nguwo_<wif", L"ng\u01B0\u1EDDi"},
             Case{InputMethod::Telex, L"tieeng_<s", L"ti\u1EBFng"},
             Case{InputMethod::Telex, L"coff_<ee", L"coffee"},
             Case{InputMethod::Telex, L"test_<s", L"tests"},
             Case{InputMethod::Telex, L"wi_<ndow", L"window"},
             Case{InputMethod::VNI, L"ngu7_<o7i2", L"ng\u01B0\u1EDDi"},
             Case{InputMethod::VNI, L"d9u7o_<75c", L"\u0111\u01B0\u1EE3c"}}) {
        TestFirstBox box(L"wpfapp.exe", c.method);
        box.Type(L"xin_");
        box.Type(c.keys);
        const bool right = box.context.text == std::wstring(L"xin ") + c.text;
        Expect(right, "space taken back: the word reads as typed without it");
        if (!right) std::printf("    (keys %ls)\n", c.keys);
    }
    {
        TestFirstBox box(L"wpfapp.exe", InputMethod::Telex);
        box.Type(L"tieengs_");
        Expect(box.Type(L"<") && box.context.composed &&
                   box.context.text == L"ti\u1EBFng" && box.context.caret == 5,
               "space taken back: the word is open again, the space gone");
        box.Type(L"<<<<<<<");
        Expect(box.context.text.empty() && !box.ime->HasActiveComposition(),
               "space taken back: Backspace held down takes the whole word off");
    }

    // What is before the caret is not the word and its space: the Backspace is
    // the application's, and is not claimed first and declined after.
    const auto left_to_app = [](const wchar_t* shown, size_t selected, const char* what) {
        TestFirstBox box(L"wpfapp.exe", vn_ime::core::InputMethod::Telex);
        box.Type(L"tieengs_");
        box.context.Show(shown);
        box.context.selected = selected;
        Expect(box.ime->last_commit_undo_ && !box.ClaimsBackspace(), what);
    };
    left_to_app(L"ti\u1EBFng|", 0, "space taken back: not with the caret right after the word");
    left_to_app(L"ti\u1EBFng  |", 0, "space taken back: not after a second space");
    left_to_app(L"ti\u1EBFng.|", 0, "space taken back: not after a full stop");
    left_to_app(L"ti\u1EC1n |", 0, "space taken back: not after another word");
    left_to_app(L"g |", 0, "space taken back: not where less text stands");
    left_to_app(L"|ti\u1EBFng ", 0, "space taken back: not from before the word");
    left_to_app(L"ti\u1EBFng abc|", 3, "space taken back: not over a selection");
    {
        // The application took the space off, and the next one takes a letter.
        TestFirstBox box(L"wpfapp.exe", InputMethod::Telex);
        box.Type(L"tieengs__<");
        Expect(box.context.text == L"ti\u1EBFng ",
               "space taken back: the second of two spaces is the application's");
        box.Type(L"<<");
        Expect(box.context.text == L"ti\u1EBFn",
               "space taken back: no Backspace is lost after it");
    }
    {
        TestFirstBox box(L"wpfapp.exe", InputMethod::Telex);
        box.Type(L"tieengs_");
        fixture::held_key = VK_SHIFT;
        Expect(!box.ClaimsBackspace(), "space taken back: not with Shift held");
        fixture::held_key = 0;
        box.context.refuse_sync = true;
        Expect(!box.ClaimsBackspace(), "space taken back: not when the text cannot be read");
        box.context.refuse_sync = false;
        Expect(box.ClaimsBackspace(), "space taken back: the fixture's Backspace is claimed");
        box.ime->last_commit_undo_->transform_kind =
            vn_ime::CommitUndoEntry::TransformKind::SpellerCorrection;
        fixture::config.enable_smart_undo = false;
        box.ime->enable_smart_undo_ = false;
        Expect(!box.ClaimsBackspace(),
               "space taken back: a corrected word stays corrected with Smart Undo off");
        box.ime->last_commit_undo_->transform_kind =
            vn_ime::CommitUndoEntry::TransformKind::None;
        fixture::tick += 10000;
        Expect(!box.ClaimsBackspace(), "space taken back: not after ten seconds");
    }

    // The application refuses the reopened word: it takes the space off itself,
    // and the word stays as it reads - not as its keys.
    for (const bool start : {true, false}) {
        TestFirstBox box(L"wpfapp.exe", InputMethod::Telex);
        box.Type(L"tieengs_");
        (start ? box.context.start_composition_result : box.context.set_text_result) = E_FAIL;
        Expect(!box.Type(L"<") && box.context.text == L"ti\u1EBFng" &&
                   !box.context.composed && !box.ime->HasActiveComposition() &&
                   box.ime->engine_.GetRawString().empty(),
               start ? "space taken back: a refused composition leaves the word"
                     : "space taken back: a refused rewrite leaves the word");
    }

    // Where it is not done: Word and Excel go their own ways, and Explorer and
    // Firefox are left as they were.
    for (const wchar_t* name : {L"winword.exe", L"excel.exe", L"explorer.exe",
                                L"firefox.exe", L"coreldrw.exe"}) {
        TestFirstBox box(L"wpfapp.exe", InputMethod::Telex);
        box.Type(L"tieengs_");
        fixture::process_name = name;
        box.ime->host_process_name_ = name;
        const bool claimed = box.ClaimsBackspace();
        Expect(!claimed, "space taken back: left to an application of another kind");
        if (claimed) std::printf("    (in %ls)\n", name);
    }
    {
        TestFirstBox box(L"wpfapp.exe", InputMethod::Telex);
        box.Type(L"tieengs_");
        box.context.transitory = true;
        Expect(!box.ClaimsBackspace(),
               "space taken back: left to an application with a transitory store");
    }
}

// A word that ended without a space - an arrow key, a click - and Backspace
// right after it. The word used to be reopened and the key eaten, in an
// application that calls only OnKeyDown: Chromium and RichEdit (Notepad).
void TestBackspaceAfterWordWithoutSpace() {
    for (const bool transitory : {true, false}) {
        ComposedBox box(L"xin |", transitory ? L"Chrome_WidgetWin_1" : L"LifecycleTestControl");
        box.context.transitory = transitory;
        if (!transitory) fixture::page.reset();
        box.Type(L"NGUOI72", transitory);
        box.ime->CommitCompositionSync(&box.context);
        if (transitory) box.PageCatchesUp();
        Expect(!box.context.composed && box.ime->last_commit_undo_ &&
                   box.context.text == L"xin ng\u01B0\u1EDDi",
               "Backspace, no space: the fixture has a word that has ended");
        Expect(!box.Press(VK_BACK) && !box.ime->HasActiveComposition() &&
                   box.ime->engine_.GetRawString().empty() &&
                   box.context.text == L"xin ng\u01B0\u1EDDi",
               transitory ? "Backspace, no space: the page's own in Chromium"
                          : "Backspace, no space: the application's own in RichEdit");
    }
    {
        // Esc does want the word there: it gives its keys back.
        ComposedBox box(L"xin |", L"LifecycleTestControl");
        fixture::page.reset();
        box.context.transitory = false;
        box.Type(L"NGUOI72", false);
        box.ime->CommitCompositionSync(&box.context);
        Expect(box.ime->TryRestoreLastCommittedRaw(1, &box.context, false, true) &&
                   box.context.text == L"xin nguoi72",
               "Backspace, no space: the keys are still given back on request");
    }
}

// Notepad++, typed into directly, asks OnTestKeyDown first and loses a key that
// is claimed there and then declined. With the caret right after the word the
// Backspace put the word's keys in its place.
void TestBackspaceInScintillaNeedsTheSpace() {
    fixture::Reset();
    fixture::process_name = L"notepad++.exe";
    fixture::window_class = L"Scintilla";
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = tiny_scintilla::Proc;
    window_class.hInstance = ::GetModuleHandleW(nullptr);
    window_class.lpszClassName = L"NeokeyTinyScintilla";
    ::RegisterClassW(&window_class);
    const HWND editor = ::CreateWindowExW(
        0, window_class.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10, nullptr,
        nullptr, window_class.hInstance, nullptr);
    Expect(editor != nullptr, "Backspace in Scintilla: the stand-in window is created");
    if (!editor) return;
    fixture::focus_window = editor;
    fixture::edit_answers = true;  // no password character
    struct Case { const char* text; size_t caret; bool claimed; const char* after; const char* what; };
    // "ng\u01B0\u1EDDi" is eight bytes.
    const char* const word = "ng\xC6\xB0\xE1\xBB\x9Di ";
    for (const Case& c : {
             Case{word, 9, true, "ng\xC6\xB0\xE1\xBB\x9Di", "Backspace in Scintilla: the space after the word goes"},
             Case{word, 8, false, word, "Backspace in Scintilla: not right after the word"},
             Case{word, 7, false, word, "Backspace in Scintilla: not inside the word"},
             Case{"ng\xC6\xB0\xE1\xBB\x9Di  ", 10, false, "ng\xC6\xB0\xE1\xBB\x9Di  ", "Backspace in Scintilla: not after a second space"},
             Case{"ng\xC6\xB0\xE1\xBB\x9Di.", 9, false, "ng\xC6\xB0\xE1\xBB\x9Di.", "Backspace in Scintilla: not after a full stop"},
             Case{"ng\xC6\xB0\xE1\xBB\x9Dn ", 9, false, "ng\xC6\xB0\xE1\xBB\x9Dn ", "Backspace in Scintilla: not after another word"}}) {
        for (const bool asked_first : {true, false}) {
            tiny_scintilla::text = c.text;
            tiny_scintilla::start = tiny_scintilla::end = c.caret;
            Context context;
            ImeOwner ime;
            ime->host_process_name_ = L"notepad++.exe";
            ime->engine_.SetInputMethod(vn_ime::core::InputMethod::VNI);
            ime->OnPushContext(&context);
            vn_ime::CommitUndoEntry entry;
            entry.raw_keys = L"nguoi72";
            entry.display_text = L"ng\u01B0\u1EDDi";
            entry.method = vn_ime::core::InputMethod::VNI;
            entry.committed_tick = fixture::tick;
            entry.hwnd = editor;
            entry.is_tsf = false;
            entry.expected_caret_offset = 8;
            ime->last_commit_undo_ = entry;
            BOOL eaten = FALSE;
            fixture::tick += 100;
            if (asked_first) ime->OnTestKeyDown(&context, VK_BACK, 1, &eaten);
            const bool claimed = eaten != FALSE;
            if (claimed || !asked_first) ime->OnKeyDown(&context, VK_BACK, 1, &eaten);
            Expect((!asked_first || claimed == c.claimed) &&
                       (eaten != FALSE) == c.claimed &&
                       tiny_scintilla::text == c.after, c.what);
        }
    }
    fixture::focus_window = nullptr;
    ::DestroyWindow(editor);
    ::UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
}

// The Notepad of before Windows 11: an Edit control, typed into directly.
void TestBackspaceInDirectEditNeedsTheSpace() {
    fixture::Reset();
    fixture::process_name = L"notepad.exe";
    fixture::window_class = L"Edit";
    const HWND edit = ::CreateWindowExW(
        0, L"Edit", L"", WS_POPUP | ES_MULTILINE, 0, 0, 800, 40, nullptr,
        nullptr, ::GetModuleHandleW(nullptr), nullptr);
    fixture::focus_window = edit;
    fixture::edit_answers = true;
    struct Case { const wchar_t* text; int from; int to; bool stands; };
    for (const Case& c : {Case{L"ng\u01B0\u1EDDi ", 6, 6, true},
                          Case{L"ng\u01B0\u1EDDi ", 5, 5, false},
                          Case{L"ng\u01B0\u1EDDi  ", 7, 7, false},
                          Case{L"ng\u01B0\u1EDDi.", 6, 6, false},
                          Case{L"ng\u01B0\u1EDDn ", 6, 6, false},
                          Case{L"ng\u01B0\u1EDDi ", 2, 6, false}}) {
        ::SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(c.text));
        ::SendMessageW(edit, EM_SETSEL, c.from, c.to);
        Context context;
        ImeOwner ime;
        ime->host_process_name_ = L"notepad.exe";
        ime->engine_.SetInputMethod(vn_ime::core::InputMethod::VNI);
        ime->OnPushContext(&context);
        vn_ime::CommitUndoEntry entry;
        entry.raw_keys = L"nguoi72";
        entry.display_text = L"ng\u01B0\u1EDDi";
        entry.method = vn_ime::core::InputMethod::VNI;
        entry.committed_tick = fixture::tick;
        entry.hwnd = edit;
        entry.is_tsf = false;
        entry.expected_caret_offset = 5;
        ime->last_commit_undo_ = entry;
        BOOL eaten = FALSE;
        fixture::tick += 100;
        ime->OnTestKeyDown(&context, VK_BACK, 1, &eaten);
        Expect((eaten != FALSE) == c.stands,
               "Backspace in an Edit: claimed only after the word and its space");
        if (eaten) ime->OnKeyDown(&context, VK_BACK, 1, &eaten);
        wchar_t shown[16] = {};
        ::SendMessageW(edit, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(shown));
        Expect(std::wstring_view(shown) ==
                   (c.stands ? std::wstring_view(L"ng\u01B0\u1EDDi")
                             : std::wstring_view(c.text)),
               "Backspace in an Edit: the word is never replaced with its keys");
    }
    fixture::focus_window = nullptr;
    ::DestroyWindow(edit);
}

int main() {
    TestScopeFixture();
    TestPoppedRestrictiveScope();
    TestLateScopeRead();
    TestReentrantScopeRead();
    TestRefusedAndPendingScopeReads();
    TestRefusedReadIsAskedAgain();
    TestReadDuringUiaQuestion();
    TestNoSelectionStillReadsScope();
    TestFailedScopeReadByWindow();
    TestChromiumPasswordField();
    TestRepeatedBrowserFocusPreservesWord();
    TestReconversionScopePreflight();
    TestRestoreAfterBackgroundActivation();
    TestRestoreRetryAndManualOff();
    TestRestoreOwnershipAndCancellation();
    TestTrayChoiceDuringPendingRestore();
    TestFailedLocalRestorePersistence();
    TestExcelKeyOvertakingErase();
    TestExcelSequenceHoldsLastReference();
    TestExcelClosingQuoteCountsComposingWord();
    TestShortcutEndsDirectInlineWord();
    TestUiaReconversionOnEmptyFields();
    TestShorthandSelectionFromEdit();
    TestInjectedKeyUpKeepsSettings();
    TestScintillaInAnotherProcess();
    TestEndCompositionFailureKeepsWord();
    TestKeysWithoutContextPassThrough();
    TestQueuedCommitKeepsKeys();
    TestQueuedCommitKeepsSpelling();
    TestQueuedCommitIsForItsOwnWord();
    TestDeactivateEndsComposition();
    TestReconvertWithoutSelection();
    TestReconversionInPlainKeysField();
    TestBackspaceReadsOnlyTransitoryText();
    TestEscRefusedLeavesNoGuard();
    TestEscInWordIsQueued();
    TestDisplayAttributeEnumerator();
    TestExternalReconversionReachable();
    TestExternalReconversionLimitedToCompositionHosts();
    TestExplorerRenameTypesDigit();
    TestScintillaSecondPressTypesDigit();
    TestSuggestionBeforeCaretIsLeftAlone();
    TestFirstKeyAfterSentMessage();
    TestRewriteSurvivesLostMarker();
    TestWordThePageEmptiedAway();
    TestLongEditGoesOutInParts();
    TestAutoCapitalLeavesTextAfterCaret();
    TestLetterInsideWord();
    TestBackspaceReopensWordInOrdinaryApps();
    TestBackspaceAfterWordWithoutSpace();
    TestBackspaceInScintillaNeedsTheSpace();
    TestBackspaceInDirectEditNeedsTheSpace();
    TestReopenedWordKeepsItsSpelling();
    TestKeyOrderWithCorrectionOff();
    Expect(fixture::total_input_or_message_requests == 0,
           "lifecycle tests never dispatch synthetic input or window messages");
    std::printf("IME lifecycle integration: %u passed, %u failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
