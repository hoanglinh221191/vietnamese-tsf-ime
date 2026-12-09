#pragma once

#include <windows.h>
#include <msctf.h>
#include <atomic>
#include <optional>
#include <unordered_map>
#include <string>
#include <vector>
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
#include "automatic_profile_restore.hpp"

// Define ITfTextInputProcessorEx manually as it might be missing in some MinGW headers
#ifndef __ITfTextInputProcessorEx_INTERFACE_DEFINED__
#define __ITfTextInputProcessorEx_INTERFACE_DEFINED__

inline constexpr IID IID_ITfTextInputProcessorEx = {
    0x191d9630, 0xa2a4, 0x11e0, { 0xba, 0xad, 0x00, 0x21, 0x8a, 0x29, 0x6d, 0x22 }
};

MIDL_INTERFACE("191d9630-a2a4-11e0-baad-00218a296d22")
ITfTextInputProcessorEx : public ITfTextInputProcessor
{
public:
    virtual HRESULT STDMETHODCALLTYPE ActivateEx( 
        ITfThreadMgr *ptm,
        TfClientId tid,
        DWORD dwFlags) = 0;
};

#endif

// Define ITfDisplayAttributeProvider manually if missing in MinGW headers
#ifndef __ITfDisplayAttributeProvider_INTERFACE_DEFINED__
#define __ITfDisplayAttributeProvider_INTERFACE_DEFINED__

inline constexpr IID IID_ITfDisplayAttributeProvider = {
    0xfee47777, 0x163c, 0x4769, { 0x99, 0x6a, 0x6e, 0x9c, 0x50, 0xad, 0x8f, 0x54 }
};

MIDL_INTERFACE("fee47777-163c-4769-996a-6e9c50ad8f54")
ITfDisplayAttributeProvider : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE EnumDisplayAttributeInfo( 
        IEnumTfDisplayAttributeInfo **ppEnum) = 0;
        
    virtual HRESULT STDMETHODCALLTYPE GetDisplayAttributeInfo( 
        REFGUID guid,
        ITfDisplayAttributeInfo **ppInfo) = 0;
};

#endif

#ifndef __ITfFunction_INTERFACE_DEFINED__
#define __ITfFunction_INTERFACE_DEFINED__

inline constexpr IID IID_ITfFunction = {
    0xe4b24c9c, 0x09d1, 0x4dbd, { 0x96, 0xe5, 0x35, 0x79, 0x7f, 0x90, 0x4b, 0x61 }
};

MIDL_INTERFACE("e4b24c9c-09d1-4dbd-96e5-35797f904b61")
ITfFunction : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE GetDisplayName(BSTR *pbstrName) = 0;
};

#endif

#ifndef __ITfCandidateString_INTERFACE_DEFINED__
#define __ITfCandidateString_INTERFACE_DEFINED__

inline constexpr IID IID_ITfCandidateString = {
    0x581f317e, 0xfd9d, 0x443f, { 0xb9, 0x72, 0xed, 0x00, 0x46, 0x7c, 0x5d, 0x40 }
};

MIDL_INTERFACE("581f317e-fd9d-443f-b972-ed00467c5d40")
ITfCandidateString : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE GetString(BSTR *pbstr) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetIndex(ULONG *pnIndex) = 0;
};

#endif

#ifndef __IEnumTfCandidates_INTERFACE_DEFINED__
#define __IEnumTfCandidates_INTERFACE_DEFINED__

inline constexpr IID IID_IEnumTfCandidates = {
    0xdefb1926, 0x6c80, 0x4ce8, { 0x87, 0xd4, 0xd6, 0xb7, 0x2b, 0x81, 0x2b, 0xde }
};

MIDL_INTERFACE("defb1926-6c80-4ce8-87d4-d6b72b812bde")
IEnumTfCandidates : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE Clone(IEnumTfCandidates **ppEnum) = 0;
    virtual HRESULT STDMETHODCALLTYPE Next(ULONG ulCount, ITfCandidateString **ppCand, ULONG *pcFetched) = 0;
    virtual HRESULT STDMETHODCALLTYPE Reset() = 0;
    virtual HRESULT STDMETHODCALLTYPE Skip(ULONG ulCount) = 0;
};

#endif

#ifndef __ITfCandidateList_INTERFACE_DEFINED__
#define __ITfCandidateList_INTERFACE_DEFINED__

inline constexpr IID IID_ITfCandidateList = {
    0xa3ad50fb, 0x9bdb, 0x49e3, { 0xa8, 0x43, 0x6c, 0x76, 0x52, 0x0f, 0xbf, 0x5d }
};

struct ITfCandidateString;
struct IEnumTfCandidates;

MIDL_INTERFACE("a3ad50fb-9bdb-49e3-a843-6c76520fbf5d")
ITfCandidateList : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE EnumCandidates(IEnumTfCandidates **ppEnum) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCandidate(ULONG nIndex, ITfCandidateString **ppCand) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCandidateNum(ULONG *pnCnt) = 0;
    
    typedef enum {
        CAND_FINALIZED = 0x0,
        CAND_SELECTED  = 0x1,
        CAND_CANCELED  = 0x2,
    } TfCandidateResult;

    virtual HRESULT STDMETHODCALLTYPE SetResult(ULONG nIndex, TfCandidateResult imcr) = 0;
};

#endif

#ifndef __ITfFnReconversion_INTERFACE_DEFINED__
#define __ITfFnReconversion_INTERFACE_DEFINED__

inline constexpr IID IID_ITfFnReconversion = {
    0x4ea48a35, 0x6085, 0x4285, { 0xa1, 0x3c, 0x07, 0x02, 0x93, 0x1d, 0x38, 0x0b }
};

MIDL_INTERFACE("4ea48a35-6085-4285-a13c-0702931d380b")
ITfFnReconversion : public ITfFunction
{
public:
    virtual HRESULT STDMETHODCALLTYPE QueryRange(
        ITfRange *pRange,
        ITfRange **ppNewRange,
        BOOL *pfConvertible) = 0;
        
    virtual HRESULT STDMETHODCALLTYPE GetReconversion(
        ITfRange *pRange,
        ITfCandidateList **ppCandList) = 0;
        
    virtual HRESULT STDMETHODCALLTYPE Reconvert(
        ITfRange *pRange) = 0;
};

#endif

#ifndef __ITfSourceSingle_INTERFACE_DEFINED__
#define __ITfSourceSingle_INTERFACE_DEFINED__

inline constexpr IID IID_ITfSourceSingle = {
    0x4e6350d1, 0xa74b, 0x11d2, { 0x8b, 0x10, 0x00, 0x10, 0x5a, 0x27, 0x99, 0xb5 }
};

MIDL_INTERFACE("4e6350d1-a74b-11d2-8b10-00105a2799b5")
ITfSourceSingle : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE AdviseSingleSink(
        TfClientId tid,
        REFIID riid,
        IUnknown *punk) = 0;
        
    virtual HRESULT STDMETHODCALLTYPE UnadviseSingleSink(
        TfClientId tid,
        REFIID riid) = 0;
};

#endif

#ifndef __ITfFunctionProvider_INTERFACE_DEFINED__
#define __ITfFunctionProvider_INTERFACE_DEFINED__

inline constexpr IID IID_ITfFunctionProvider = {
    0x101d8641, 0x6011, 0x11d2, { 0x83, 0xc0, 0x00, 0x10, 0x5a, 0x27, 0x99, 0xb5 }
};

MIDL_INTERFACE("101d8641-6011-11d2-83c0-00105a2799b5")
ITfFunctionProvider : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE GetType(
        GUID *pguid) = 0;
        
    virtual HRESULT STDMETHODCALLTYPE GetDescription(
        BSTR *pbstrDesc) = 0;
        
    virtual HRESULT STDMETHODCALLTYPE GetFunction(
        REFGUID rguid,
        REFIID riid,
        IUnknown **ppunk) = 0;
};

#endif


namespace vn_ime {

// Categories for Display Attributes
#ifndef GUID_TFCAT_PROPSTYLE_CUSTOM
inline constexpr GUID GUID_TFCAT_PROPSTYLE_CUSTOM = {
    0x24af3031, 0x852d, 0x40a2, { 0xbc, 0x09, 0x89, 0x92, 0x89, 0x8c, 0xe7, 0x22 }
};
#endif

#ifndef GUID_TFCAT_DISPLAYATTRIBUTEPROPERTY
inline constexpr GUID GUID_TFCAT_DISPLAYATTRIBUTEPROPERTY = {
    0xb95f181b, 0xea4c, 0x4af1, { 0x80, 0x56, 0x7c, 0x32, 0x1a, 0xbb, 0xb0, 0x91 }
};
#endif

// Legacy bogus category GUID to clean up from previous registrations
inline constexpr GUID GUID_TFCAT_DISPLAYATTRIBUTE_LEGACY = {
    0x191d9630, 0xa2a4, 0x11d0, { 0xb1, 0x18, 0x00, 0xaa, 0x00, 0xba, 0x76, 0x61 }
};

inline constexpr GUID GUID_PROP_INPUTSCOPE_LOCAL = {
    0x1713dd5a, 0x68e7, 0x4a5b, { 0x9a, 0xf6, 0x59, 0x2a, 0x59, 0x5c, 0x77, 0x8d }
};

inline constexpr IID IID_ITfInputScope_LOCAL = {
    0xfde1eaee, 0x6924, 0x4cdf, { 0x91, 0xe7, 0xda, 0x38, 0xcf, 0xf5, 0x55, 0x9d }
};

// Main CLSID of our Vietnamese IME
// {A85F2C8C-7DE6-4F7F-9B67-4EBEA54D4A4B}
inline constexpr CLSID CLSID_VietnameseIME = { 
    0xa85f2c8c, 0x7de6, 0x4f7f, { 0x9b, 0x67, 0x4e, 0xbe, 0xa5, 0x4d, 0x4a, 0x4b } 
};

// Profile GUID for the Vietnamese layout
// {4B6925B4-1E4E-40BC-BDD3-C26BA333CD12}
inline constexpr GUID GUID_VietnameseProfile = {
    0x4b6925b4, 0x1e4e, 0x40bc, { 0xbd, 0xd3, 0xc2, 0x6b, 0xa3, 0x33, 0xcd, 0x12 }
};

// Display Attribute GUID for Vietnamese text composition styling
// {C5D6C58B-E20C-4BEF-903D-94D93C0C4623}
inline constexpr GUID GUID_VietnameseDisplayAttribute = {
    0xc5d6c58b, 0xe20c, 0x4bef, { 0x90, 0x3d, 0x94, 0xd9, 0x3c, 0x0c, 0x46, 0x23 }
};

// Preserved key for Alt+Backspace, which gives a word back as its keys. A key
// with Alt held arrives as a system key, and TSF does not hand system keys to
// ITfKeyEventSink - measured in Excel and Notepad, where the key sink never saw
// Alt+Backspace and the host undid instead. A preserved key is how a text
// service gets one.
// {7E3A9C41-5B2D-4F68-9A1E-3C8D0B6F2A57}
inline constexpr GUID GUID_NeokeyEnglishRestoreKey = {
    0x7e3a9c41, 0x5b2d, 0x4f68, { 0x9a, 0x1e, 0x3c, 0x8d, 0x0b, 0x6f, 0x2a, 0x57 }
};
inline constexpr TF_PRESERVEDKEY kEnglishRestorePreservedKey = {
    VK_BACK, TF_MOD_ALT
};

class VietnameseIME : public ITfTextInputProcessorEx,
                      public ITfKeyEventSink,
                      public ITfThreadMgrEventSink,
                      public ITfThreadFocusSink,
                      public ITfDisplayAttributeProvider,
                      public ITfCompositionSink,
                      public ITfFunctionProvider,
                      public ITfFnReconversion,
                      public ITfMouseSink,
                      public ITfTextEditSink {
    friend class EditSession;
public:
    enum class VisualStudioFocusKind {
        NotVisualStudio,
        ShellNativeSurface,
        TsfTextInput,
    };

    enum class NativeKeyReplayKind {
        CommitOnly,
        ReplayNativeKey,
    };

    VietnameseIME() noexcept;
    virtual ~VietnameseIME() noexcept;

    // IUnknown methods
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // ITfTextInputProcessor methods
    STDMETHODIMP Activate(ITfThreadMgr* ptm, TfClientId tid) override;
    STDMETHODIMP Deactivate() override;

    // ITfTextInputProcessorEx methods
    STDMETHODIMP ActivateEx(ITfThreadMgr* ptm, TfClientId tid, DWORD dwFlags) override;

    // ITfKeyEventSink methods
    STDMETHODIMP OnSetFocus(BOOL fForeground) override;
    STDMETHODIMP OnTestKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnKeyDown(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnTestKeyUp(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnKeyUp(ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten) override;
    STDMETHODIMP OnPreservedKey(ITfContext* pic, REFGUID rguid, BOOL* pfEaten) override;

    // ITfThreadMgrEventSink methods
    STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr* pdm) override;
    STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr* pdm) override;
    STDMETHODIMP OnSetFocus(ITfDocumentMgr* pdmFocus, ITfDocumentMgr* pdmPrevFocus) override;
    STDMETHODIMP OnPushContext(ITfContext* pic) override;
    STDMETHODIMP OnPopContext(ITfContext* pic) override;

    // ITfThreadFocusSink methods. ITfThreadMgrEventSink::OnSetFocus only fires
    // when the focus document manager changes WITHIN this thread, and
    // ITfKeyEventSink::OnSetFocus in practice only fires around activation - so
    // neither of them notices the user alt-tabbing away and back. This sink is
    // the one that does.
    STDMETHODIMP OnSetThreadFocus() override;
    STDMETHODIMP OnKillThreadFocus() override;

    // ITfDisplayAttributeProvider methods
    STDMETHODIMP EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** ppEnum) override;
    STDMETHODIMP GetDisplayAttributeInfo(REFGUID guid, ITfDisplayAttributeInfo** ppInfo) override;

    // ITfCompositionSink methods
    STDMETHODIMP OnCompositionTerminated(TfEditCookie ecWrite, ITfComposition *pComposition) override;

    // ITfFunctionProvider methods
    STDMETHODIMP GetType(GUID* pguid) override;
    STDMETHODIMP GetDescription(BSTR* pbstrDesc) override;
    STDMETHODIMP GetFunction(REFGUID rguid, REFIID riid, IUnknown** ppunk) override;

    // ITfFunction methods (base of ITfFnReconversion)
    STDMETHODIMP GetDisplayName(BSTR* pbstrName) override;

    // ITfFnReconversion methods
    STDMETHODIMP QueryRange(ITfRange* pRange, ITfRange** ppNewRange, BOOL* pfConvertible) override;
    STDMETHODIMP GetReconversion(ITfRange* pRange, ITfCandidateList** ppCandList) override;
    STDMETHODIMP Reconvert(ITfRange* pRange) override;

    // ITfMouseSink methods
    STDMETHODIMP OnMouseEvent(ULONG uEdge, ULONG uQuadrant, DWORD dwBtnStatus, BOOL* pfEaten) override;

    // ITfTextEditSink methods
    STDMETHODIMP OnEndEdit(ITfContext* pic, TfEditCookie ecReadOnly, ITfEditRecord* pEditRecord) override;

    // Composition management helpers (public so EditSession can access them)
    HRESULT StartComposition(
        TfEditCookie ec, ITfContext* pic, ITfRange* range,
        bool allow_live_range_fallback = false);
    HRESULT EndComposition(
        TfEditCookie ec, bool apply_commit_transforms = true);
    HRESULT UpdateCompositionText(TfEditCookie ec, ITfContext* pic, ITfRange* range, const std::wstring& text);
    void CommitCompositionAsync(ITfContext* pic, WORD replay_vk = 0);
    // True when the commit happened or the host queued it; false when the
    // host refused it both now and for later, and nothing - the replay of
    // `replay_vk` included - will happen.
    bool CommitCompositionSync(
        ITfContext* pic, WORD replay_vk = 0,
        wchar_t host_owned_commit_delimiter = L'\0');
    // Ends the composition with the text it shows and no commit transform -
    // no shorthand, no repair. Tried at once, and queued when the host
    // refuses an edit now. True when it happened at once.
    bool FinishCompositionAsShown(ITfContext* pic);
    // The same, queued with a write lock on the composition's own document,
    // for when the session asking may only read (CheckPassword).
    void QueueFinishCompositionAsShown();
    void CommitActiveCompositionFromHook();
    void ClearSensitiveState(bool reset_composition) noexcept;
    HRESULT ReplaceDirectInlineText(
        TfEditCookie ec, ITfContext* pic, ITfRange* caret_range,
        const std::wstring& text, const std::wstring& old_text = L"",
        wchar_t ch = 0, bool* text_applied = nullptr,
        ITfRange** applied_range = nullptr);
    void EndDirectInlineWordForShortcut(WPARAM wParam,
                                        const wchar_t* sink);
    void ResetDirectInlineState(
        bool preserve_pending_shorthand_selection = false) noexcept;

    // Get current engine reference
    core::Engine& GetEngine() noexcept { return engine_; }
    
    // Check if composition is active
    bool HasActiveComposition() const noexcept { return active_composition_.Get() != nullptr; }
    // Whether this service's open composition lives in `pic`.
    bool ActiveCompositionIsIn(ITfContext* pic) const noexcept;

    // Client ID getter
    TfClientId GetClientId() const noexcept { return client_id_; }

    // Password field getter/setter
    void SetPasswordField(bool is_password) noexcept {
        is_password_field_ = is_password;
        if (is_password && browser_url_native_mode_active_) {
            ResetDirectInlineState();
        }
        if (is_password && telegram_boundary_resume_state_.IsPending()) {
            ClearLastCommitUndo();
        }
        if (is_password && telegram_raw_replay_state_.IsPending()) {
            ClearTelegramRawReplay();
        }
        // The last word typed, kept to undo or reopen it, has no business
        // in memory while a password is typed.
        if (is_password) {
            ClearLastCommitUndo();
            ClearFakeBackspaceResume();
        }
    }
    bool IsPasswordField() const noexcept { return is_password_field_; }
    // An email, phone or number field; see vn_ime::InputScopesTakePlainKeys.
    void SetPlainKeysField(bool plain_keys) noexcept {
        is_plain_keys_field_ = plain_keys;
    }
    bool IsPlainKeysField() const noexcept { return is_plain_keys_field_; }
    bool IsSecureInputContext() const noexcept;
    bool HasDirectInlineState() const noexcept { return direct_inline_display_length_ > 0 || scintilla_direct_inline_byte_length_ > 0 || engine_.HasPendingRaw(); }
    bool IsInkscapeKeySuppressed(WPARAM wParam) const;
    bool IsBrowserProcess() const;
    bool IsWebRichTextHostProcess() const;

private:
    enum class KeyAction {
        PassThrough,
        ProcessChar,
        Backspace,
        CommitSpace,
        CommitChar,
        DirectProcessChar,
        DirectBackspace,
        DirectCommitSpace,
        DirectCommitChar,
        Reconvert,
        ExplorerEditReconvert,
        // Scintilla keeps its document in UTF-8 and answers about it in byte
        // offsets, so it needs its own read and its own write even though the
        // decision in between is the same one every other path makes.
        ScintillaReconvert,
        InkscapePostKey,
        // A word-ending character (space, punctuation) that the service emits
        // itself instead of letting the host insert it, so it cannot overtake
        // the text still travelling through SendInput.
        FakeBackspaceBoundaryChar,
        // Same rule for a key that moves the caret rather than typing: it is
        // replayed as itself, after the text, instead of racing it.
        FakeBackspaceBoundaryKey,
        // The first character of an Excel cell, handed to the host so that
        // Excel opens its in-cell editor around a character it inserted itself.
        ExcelHostTypesFirstChar,
        // The second key of that cell: it takes the character back off the
        // screen and carries on as an ordinary composition.
        ExcelAdoptNativePrefix,
    };

    enum class ExplorerFocusKind {
        NotExplorer,
        NativeSurface,
        Win32Edit,
        TsfTextInput,
    };


    struct KeyDecision {
        bool eat = false;
        bool is_modifier = false;
        bool commit_existing_before_host = false;
        bool clear_sensitive_before_host = false;
        bool replay_native_after_commit = false;
        bool fallback_to_direct_process_char = false;
        bool fallback_to_process_char = false;
        bool pass_to_host_after_action = false;
        bool observe_excel_char_after_commit = false;
        KeyAction action = KeyAction::PassThrough;
        wchar_t ch = 0;
        wchar_t excel_observed_char = 0;
        wchar_t host_owned_commit_delimiter = L'\0';
        WORD replay_vk = 0;
    };

    HRESULT InitKeySink();
    void UninitKeySink();
    HRESULT InitThreadMgrEventSink();
    void UninitThreadMgrEventSink();
    bool IsModifierKey(WPARAM wParam) const noexcept;
    void MarkExternalCaretMoved(const wchar_t* source) noexcept;
    KeyDecision MakeKeyDecision(ITfContext* pic, WPARAM wParam, LPARAM lParam);
    // Measures how long before this keystroke the previous one arrived and
    // hands it to the engine, which uses it to recognise a transposed onset.
    void NoteRealKeyInterval(WPARAM wParam, LPARAM lParam);
    bool IsActiveCompositionSelectionAtEnd(ITfContext* pic, bool* known);

    bool TryReconversion(ITfContext* pic, wchar_t ch, bool apply);
    // The test sink's probe found no word to reconvert for this key, in this
    // document; the act for the same key then skips its own read. The context
    // is compared, never used.
    struct ReconversionProbeMemo {
        ITfContext* context = nullptr;
        wchar_t ch = 0;
        ULONGLONG tick = 0;
    };
    std::optional<ReconversionProbeMemo> reconversion_probe_found_nothing_;
    // The same for UI Automation's read (TryUiaReconversion).
    std::optional<ReconversionProbeMemo> uia_probe_found_nothing_;
    static constexpr ULONGLONG kReconversionProbeMemoMs = 50;
    bool IsKeyFiltered(WPARAM wParam, LPARAM lParam) const noexcept;
    bool IsCurrentAppBlocked(ITfContext* pic = nullptr) const;
    bool IsDirectCommitApp() const;
    bool IsNativeEnterReplayApp() const;
    NativeKeyReplayKind GetNativeKeyReplayKind(ITfContext* pic, WPARAM wParam);
    bool ContextHasNativeKeyReplayInputScope(ITfContext* pic);
    std::optional<BrowserTextInputMode> DetectBrowserTextInputMode(
        ITfContext* pic);
    bool PassKeyToPlainKeysField(ITfContext* pic);
    void LogKeyboardLayoutIfChanged() noexcept;
    HKL last_logged_keyboard_layout_ = nullptr;
    bool IsBrowserUrlNativeModeActiveForContext(
        ITfContext* pic) const noexcept;
    void ResetBrowserUrlNativeMode() noexcept;
    bool HandleBrowserUrlTestKeyDown(
        ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten);
    bool HandleBrowserUrlKeyDown(
        ITfContext* pic, WPARAM wParam, LPARAM lParam, BOOL* pfEaten);
    bool KeyWouldOvertakeUrlRetype(WPARAM wParam) const noexcept;
    // True when the key went out; false leaves it for the host to type.
    bool ReplayKeyBehindUrlRetype(WORD vk) noexcept;
    bool TryBrowserUrlTypedReconversion(
        ITfContext* pic, wchar_t ch, bool apply);
    void ClearBrowserUrlPendingReconversion() noexcept;
    void MarkInputScopeCheckPending(ITfContext* pic) noexcept;
    void ResetInputScopeCheck() noexcept;
    bool IsInputScopeContextCurrent(
        ITfContext* pic) const noexcept;
    bool CanApplyInputScopeResult(
        ITfContext* pic, ULONGLONG generation) const noexcept;
    bool EnsureInputScopeCheckedForTextKey(ITfContext* pic);
    // When a key finds the field's input scope still unread - the host refused
    // the read, only queued it, or ran it and failed - the field is asked
    // another way, and if nothing answers it is typed as ordinary text and the
    // log says so. See the definition.
    bool ResolveInputScopeWithoutRead(ITfContext* pic);
    bool EnsureInputScopeForKey(ITfContext* pic, WPARAM key, bool test_sink);
    bool EnsureInputScopeForReconversion(ITfContext* pic);
    bool IsExcelApp() const;
    // A text box that suggests as it is typed into: Office's NetUI boxes, the
    // font box among them. See core::DecideCompletingBoxKey.
    bool IsCompletingTextBox() const;
    // Whether `keys`, run through the engine, come out exactly as typed.
    bool SpelledByItsKeys(std::wstring_view keys);
    bool IsOutlookApp() const;
    bool IsLibreOfficeApp() const;
    std::optional<core::ExcelFormulaInputKind> GetExcelFormulaInputKind(ITfContext* pic);
    core::ExcelFormulaSessionState GetExcelFormulaSessionState(ITfContext* pic) const;
    void PrepareExcelFormulaSession(
        ITfContext* pic, WPARAM wParam, LPARAM lParam, bool from_test_sink);
    bool TryAdoptPendingExcelFormulaContext(ITfContext* pic);
    void ObserveExcelNativeChar(ITfContext* pic, WPARAM wParam, LPARAM lParam, const wchar_t* source);
    void ObserveExcelNativeChar(ITfContext* pic, wchar_t ch, const wchar_t* source);
    void SetExcelFormulaSessionState(ITfContext* pic, core::ExcelFormulaSessionState state, const wchar_t* source);
    void ResetExcelFormulaSession(const wchar_t* reason) noexcept;
    bool IsWordTsfInlineApp() const;
    bool IsWordTsfInlineActive() const;
    bool IsTelegramProcess() const;
    bool IsConsoleProcess() const;
    bool IsVisualStudioProcess() const;
    bool IsVisualStudioShellNativeSurfaceFocused(ITfContext* pic) const;
    VisualStudioFocusKind GetVisualStudioFocusKind(ITfContext* pic);
    bool IsExplorerProcess() const;
    bool IsExplorerWin32EditFocused() const;
    // Records what the reconversion probe saw, so the keystroke path can tell a
    // host whose text store describes the control from one whose store is a
    // stub. Keyed by window: the verdict from one control says nothing about
    // the next, and a stale yes would divert a healthy field to direct writes.
    void NoteHostTextStoreProbe(bool host_reported_no_text,
                                bool host_described_text);
    bool HostTextStoreContradictsControl() const;
    HWND host_store_probe_hwnd_ = nullptr;
    bool host_store_probe_saw_no_text_ = false;
    // Some probe on this thread has read text through the host's store, so its
    // store is a real one and "no text" from it means an empty field. Never
    // cleared: the service lives in one process, and a stub store (Telegram's)
    // never describes text at all.
    bool host_store_has_described_text_ = false;
    bool IsExplorerNativeSurfaceFocused(ITfContext* pic) const;
    // The user-listed counterpart of IsExplorerNativeSurfaceWindow, so a file
    // manager with its own list control needs a settings line rather than a
    // build. Stored lower-cased by NormalizeWindowClassList.
    bool IsConfiguredNativeSurfaceWindow(HWND hwnd) const;
    std::vector<std::wstring> native_surface_classes_;
    // Programs the user has told us need Enter handed back. Read with
    // the rest of the configuration, so a report becomes a setting
    // rather than a build.
    std::vector<std::wstring> native_enter_apps_;
    bool ExplorerFocusedThreadHasCaret() const;
    bool ExplorerContextHasTextInputScope(ITfContext* pic);
    ExplorerFocusKind GetExplorerFocusKind(ITfContext* pic);
    bool IsNotepadPlusPlusDirectInlineFocused() const;
    bool HasNotepadPlusPlusNativeSelection() const;
    bool ProcessNotepadPlusPlusDirectChar(wchar_t ch);
    bool ProcessNotepadPlusPlusDirectBackspace();
    bool ProcessNotepadPlusPlusDirectCommitChar(wchar_t ch);
    bool ProcessWin32EditDirectChar(HWND hwnd, wchar_t ch);
    bool ProcessWin32EditDirectBackspace(HWND hwnd);
    bool ProcessWin32EditDirectCommitChar(HWND hwnd, wchar_t ch);
    bool ProcessScintillaDirectChar(HWND hwnd, wchar_t ch);
    bool ProcessScintillaDirectBackspace(HWND hwnd);
    bool ReplaceDirectInlineWordWithKeys(HWND hwnd, const std::wstring& keys);
    bool ProcessScintillaDirectCommitChar(HWND hwnd, wchar_t ch);
    bool ProcessExplorerEditChar(wchar_t ch);
    bool ProcessExplorerEditBackspace();
    bool TryExplorerEditReconversion(wchar_t ch, bool apply);
    bool TryScintillaReconversion(wchar_t ch, bool apply);
    // UI Automation is asked only for a host whose store described nothing
    // around the caret this time and has never described text: an empty field
    // in a working store looks the same, and is far more common.
    bool UiaReconversionMayHelp() const noexcept;
    bool TryUiaReconversion(ITfContext* pic, wchar_t ch, bool apply);
    std::wstring GetFocusedProcessName() const;
    wchar_t TranslateKey(WPARAM wParam, LPARAM lParam) const;
    // Whether the numeric keypad carries VNI tones. Off by default; see
    // IMEConfig::enable_vni_numpad.
    bool enable_vni_numpad_ = false;
    // Alt+Backspace hands the word back as the keys that typed it; see
    // IMEConfig::enable_english_restore_hotkey.
    bool enable_english_restore_hotkey_ = true;

    bool IsValidCompositionKey(WPARAM wParam, core::InputMethod method) const;
    // The Telex [ or ] key, with no Ctrl or Alt held, whatever is being typed.
    // IsValidCompositionKey also asks the engine whether a bracket can be a
    // letter here; the address bar, which keeps no engine state, asks this
    // and lets the word in the box decide.
    bool IsTelexBracketKey(WPARAM wParam, core::InputMethod method) const;
    bool IsSmartContextContinuationKey(WPARAM wParam, LPARAM lParam) const noexcept;
    void SendSyntheticNativeKey(WORD vk);
    bool IsInkscapeApp() const;
    bool IsFakeBackspaceApp() const;
    bool IsCorelDrawApp() const;
    // MuMu Player's emulator window; its rewrites are paced.
    bool IsAndroidEmulatorHost() const;
    // A host whose rewrites send their Backspaces first and their text a gap
    // later: MuMu and the JetBrains IDEs.
    bool IsPacedRewriteHost() const;
    // A paced rewrite is still waiting in the queue, so a key the host would
    // act on by itself has to be replayed behind it.
    bool IsBehindPacedEmulatorEdit() const;
    void LogUnreliableMarkerEcho(
        WPARAM wParam, ULONG_PTR extra_info, bool counted) const;
    // True when CorelDRAW inline edits should go through a TSF range edit
    // instead of synthetic backspaces. Requires a live context; the caller
    // still falls back to the synthetic path if the edit session is refused.
    bool UseCorelTsfInline(ITfContext* pic) const;
    // Called when the host refuses to move a range back over text this service
    // just inserted. Such a host cannot support range-replace editing at all, so
    // the TSF path turns itself off for the rest of the process.
    void NoteCorelTsfRangeEditUnsupported();
    // Ends the inline word when the user clicked between two keystrokes.
    void DropDirectInlineOnPointerBoundary() noexcept;

    // --- Auto-capitalisation fallback -------------------------------------
    // Hosts on the IMM32 bridge expose no text before the caret, so the
    // sentence boundary is tracked from the keys this service sees instead.
    // See auto_capitalize_context.hpp for why that is the only evidence left.
    auto_capitalize::TypedContextTracker typed_context_;
    // OnTestKeyDown and OnKeyDown both fire for a key the service eats, and
    // some hosts call only one of them. Counting a keystroke twice moves the
    // sentence state on by one key and loses the boundary, so the test sink
    // records that it has already spoken for this virtual key.
    KeySinkDeduplicator typed_context_sinks_;
    // The window that owned the caret for the previous keystroke. Focus sinks
    // cannot stand in for this on the IMM32 bridge, where a transitory document
    // manager comes and goes around every composition.
    HWND typed_context_window_ = nullptr;
    // Feeds one real keystroke to the tracker, before the host applies it.
    void NoteTypedContextKey(WPARAM wParam, LPARAM lParam,
                             bool from_test_sink);
    // True when the key being processed right now starts a new sentence
    // according to the keys typed since the caret was last moved.
    [[nodiscard]] bool TypedContextStartsSentence() const noexcept;
    // The character a word-ending key should emit through the synthetic stream,
    // or 0 to let the host insert the key itself.
    wchar_t FakeBackspaceBoundaryCharFor(WPARAM wParam, LPARAM lParam) const;
    bool ReplaysBoundaryBehindEdits() const;
    bool ProcessFakeBackspaceBoundaryChar(wchar_t ch);
    bool ProcessFakeBackspaceBoundaryKey(WORD vk);
    void InstallPointerBoundaryHook() noexcept;
    void RemovePointerBoundaryHook() noexcept;
    // Returns true when the keystroke should go to the synthetic path.
    bool NoteCorelTsfInlineValidationOutcome(
        bool valid, bool range_api_refused);

    // --- Paced synthetic edits -------------------------------------------
    // CorelDRAW drops one of two Backspace keydowns that arrive together, so an
    // edit that rewrites earlier characters is emitted one key at a time from a
    // WM_TIMER. WM_TIMER is the lowest-priority message in a thread queue, so it
    // only fires once the host has drained and processed everything already
    // queued - the pacing the old nested message pump achieved, without ever
    // re-entering the key sink.
    bool ShouldPaceSyntheticEdit(size_t backspace_count) const noexcept;
    // True where a rewrite should replace through a selection instead of
    // sending Backspaces. See BuildSyntheticEditInputs.
    bool ShouldReplaceBySelection() const noexcept;
    bool EnqueuePacedNativeKey(WORD vk);
    bool EnqueuePacedSyntheticEdit(
        size_t backspace_count, std::wstring_view chars);
    size_t FoldRewriteIntoWaitingText(
        size_t& backspace_count, std::wstring_view chars, std::wstring& text);
    // Selection replacement, in two halves a timer apart: the Shift+Left run
    // goes out now, the replacement text once the host has had a pump iteration
    // to apply the selection. See BuildSelectionPrefixInputs for the
    // measurement this is answering.
    bool DispatchSplitSelectionReplace(
        size_t select_count, std::wstring_view chars);
    // Minimum spacing between two synthetic bursts, and the helpers that hold
    // a burst back until the host has had it. Zero everywhere but CorelDRAW.
    // `next` is the emulator lane of the burst about to go; see
    // EmulatorInputLane.
    UINT SyntheticBurstGapMs(
        vn_ime::fake_backspace::EmulatorInputLane next) const noexcept;
    UINT SyntheticBurstWaitMs(
        vn_ime::fake_backspace::EmulatorInputLane next) const noexcept;
    bool SyntheticBurstDue(
        vn_ime::fake_backspace::EmulatorInputLane next) const noexcept;
    vn_ime::fake_backspace::EmulatorInputLane NextQueuedBurstLane() const noexcept;
    void NoteBurstSent(const INPUT* records, size_t count) noexcept;
    bool HasQueuedSyntheticBurst() const noexcept;
    // Appends the records of one SendInput call to the queue, then sends
    // whatever is now due.
    void OpenKeyboardCompartment() noexcept;
    bool QueueSyntheticBurst(const INPUT* records, size_t count);
    void PumpSyntheticBursts() noexcept;
    void FlushPacedSyntheticEdit() noexcept;
    void EmitNextPacedSyntheticKey() noexcept;
    bool PacedEditTargetHasFocus() const noexcept;
    void DropPacedSyntheticEdit(const wchar_t* reason) noexcept;
    void EndWordAfterUndeliveredEdit() noexcept;
    static void ReleaseUndeliveredKeyUp(
        const INPUT* records, size_t count, UINT sent) noexcept;
    bool ArmPacedSyntheticEditTimer(UINT delay_ms) noexcept;
    void CancelPacedSyntheticEditTimer() noexcept;
    static VOID CALLBACK PacedSyntheticEditTimerProc(
        HWND hwnd, UINT message, UINT_PTR timer_id, DWORD time);
    // Diagnostic only: records which signals distinguish "CorelDRAW is editing
    // text" from "CorelDRAW has objects selected on the canvas", so single-letter
    // shortcuts can be left alone. Costs nothing unless logging is enabled.
    void LogCorelDrawKeyContext(
        ITfContext* pic, WPARAM wParam, wchar_t ch, bool has_inline);
    bool ProcessFakeBackspaceEditChar(
        wchar_t ch, WORD identity_replay_vk = 0);
    // The virtual key to replay when the edit is a plain append, or 0 to keep
    // dispatching unicode packets.
    WORD IdentityReplayVirtualKey(WPARAM wParam) const;
    bool ProcessFakeBackspaceEditBackspace();
    bool ProcessInkscapeNonCompositionKey(WPARAM wParam, LPARAM lParam);
    void SendSyntheticUnicodeChar(wchar_t ch);
    // Dispatches N backspaces followed by `chars` as one atomic input batch.
    // True when every keystroke went out.
    bool SendSyntheticEditBatch(size_t backspace_count, std::wstring_view chars);
    void EnsureInkscapeSubclassed();


    std::atomic<ULONG> ref_count_{1};
    
    ComPtr<ITfThreadMgr> thread_mgr_;
    TfClientId client_id_ = 0;
    DWORD thread_mgr_cookie_ = 0;
    DWORD thread_focus_cookie_ = 0;
    
    bool is_active_ = false;
    bool is_password_field_ = false;
    bool is_plain_keys_field_ = false;

    // Core Vietnamese IME state
    core::Engine engine_;
    ComPtr<ITfComposition> active_composition_;
    TfGuidAtom display_attribute_atom_ = 0;
    DWORD mouse_cookie_ = 0;

    // Registry watching
    HANDLE registry_thread_ = nullptr;
    HANDLE registry_shutdown_event_ = nullptr;
    HANDLE registry_watch_event_ = nullptr;
    std::atomic<bool> config_changed_;
    // The saved revision this copy of the config was loaded from, and when the
    // registry was last asked for it. The notification above does not reach an
    // application inside an MSIX container, so the revision is polled as well -
    // rarely, because a reload is not free and the answer only changes when
    // somebody presses Save. See CheckAndReloadConfig.
    ULONGLONG config_revision_ = 0;
    std::optional<ResolvedAppInputProfile> tray_input_profile_;
    ULONGLONG tray_query_retry_tick_ = 0;
    ULONGLONG last_revision_poll_tick_ = 0;
    bool enable_app_input_profiles_ = true;
    bool enable_auto_app_input_profiles_ = true;
    bool enable_shorthand_ = false;
    bool enable_auto_capitalize_ = false;
    bool enable_smart_undo_ = true;
    bool enable_auto_word_segmentation_ = false;
    bool enable_auto_synthetic_fallback_ = false;
    bool enable_fuzzy_input_ = false;
    core::FuzzyInputFlags fuzzy_input_flags_ = 0;
    std::vector<AppInputProfile> app_input_profiles_;
    core::InputMethod global_input_method_ = core::InputMethod::VNI;
    DWORD global_typing_mode_ = 0;
    std::wstring effective_process_name_;
    bool current_app_explicitly_disabled_ = false;
    struct DirectAppConfig {
        std::wstring process_name;
        DirectAppMode mode = DirectAppMode::Inline;
    };
    std::vector<DirectAppConfig> direct_apps_;
    bool IsCustomDirectApp(DirectAppMode* mode = nullptr) const;
    bool activation_ready_for_auto_exclude_ = false;
    std::wstring host_process_name_;
    // The host's full image path, recorded with any rule this service creates.
    std::wstring host_process_path_;
    mutable DWORD cached_process_id_ = 0;
    mutable std::wstring cached_process_name_;
    DWORD typing_mode_ = 0;
    DWORD hotkey_mode_ = 1;  // Alt+Z - matches IMEConfig::hotkey_mode.
    DWORD corel_inline_mode_ = 0;
    DWORD corel_paced_edit_ = 1;
    // See REG_VAL_EMULATOR_BACKSPACE_GAP_MS.
    DWORD emulator_backspace_gap_ms_ = 60;
    // See REG_VAL_JETBRAINS_BACKSPACE_GAP_MS.
    DWORD jetbrains_backspace_gap_ms_ = 30;
    // The wait between a paced rewrite's Backspaces and its text in this host.
    DWORD RewriteBackspaceGapMs() const noexcept;
    // See REG_VAL_COMPOSITION_UNDERLINE. Read through
    // ResolveCompositionUnderline(): ITfDisplayAttributeMgr may CoCreate a
    // provider instance that never goes through Activate/ReloadConfig.
    DWORD composition_underline_ = kCompositionUnderlineNone;
    bool config_loaded_ = false;
    DWORD ResolveCompositionUnderline();
    bool corel_tsf_range_edit_unsupported_ = false;
    // Two in a row is enough: the first can be the user moving the caret, the
    // second on the very next keystroke cannot.
    static constexpr unsigned kMaxCorelTsfInlineValidationFailures = 2;
    unsigned corel_tsf_inline_validation_failures_ = 0;
    // Down/up pairs still to emit, oldest first. Edits are relative and
    // sequential, so a newer edit simply appends and the order stays correct.
    std::vector<INPUT> paced_edit_inputs_;
    void ClearPacedEditInputs() noexcept;
    size_t paced_edit_next_ = 0;
    UINT_PTR paced_edit_timer_id_ = 0;
    // When the last synthetic edit went out, so the next one can tell whether
    // it is crowding it.
    ULONGLONG last_synthetic_edit_tick_ = 0;
    DWORD paced_edit_thread_id_ = 0;
    // How the queued records divide into bursts: one entry per SendInput call
    // still to make, in order. paced_edit_next_ is the record offset of the
    // burst at paced_group_next_.
    std::vector<size_t> paced_edit_groups_;
    size_t paced_group_next_ = 0;
    // The process whose window had the keyboard when the queue's first burst
    // went in, or 0 if that could not be read. See PacedEditTargetHasFocus.
    DWORD paced_edit_target_process_id_ = 0;
    // When the last burst actually went out, so the next one can hold back
    // until the host has had its gap.
    ULONGLONG last_burst_tick_ = 0;
    // Whether that burst carried a Backspace. In an emulator only text sent
    // after a Backspace has to wait; see IsAndroidEmulatorHost.
    bool last_burst_had_backspace_ = false;
    // The lane its last record took into an emulator. A burst in the other
    // lane waits emulator_text_gap_ms_; see EmulatorInputLane.
    vn_ime::fake_backspace::EmulatorInputLane last_burst_lane_ =
        vn_ime::fake_backspace::EmulatorInputLane::None;
    // See REG_VAL_EMULATOR_TEXT_GAP_MS.
    DWORD emulator_text_gap_ms_ = 25;
    // Identity and arrival time of the last physical keystroke, so the two key
    // sinks do not double-count it.
    WPARAM last_real_key_vk_ = 0;
    LPARAM last_real_key_lparam_ = 0;
    ULONGLONG last_real_key_tick_ = 0;
    unsigned last_real_key_interval_ms_ = core::Engine::kUnknownKeyInterval;
    HotkeyToggleState hotkey_toggle_state_;
    size_t direct_inline_display_length_ = 0;
    size_t scintilla_direct_inline_byte_length_ = 0;
    size_t scintilla_direct_inline_start_ = 0;
    // Where a Win32 Edit's caret was left by the last write of the word, which
    // the next key must find it at to go on with it. See
    // CanContinueWin32EditDirectInline.
    size_t win32_direct_inline_caret_ = kNoDirectInlineCaret;
    bool word_reconversion_composition_active_ = false;
    core::ExcelFormulaSessionState ComputeExcelFormulaStateFromBuffer() const noexcept;
    core::ExcelFormulaSessionState excel_formula_state_ = core::ExcelFormulaSessionState::Idle;
    size_t excel_formula_chars_ = 0;
    size_t excel_quote_chars_ = 0;
    size_t last_quoted_chars_ = 0;
    size_t excel_formula_chars_after_closed_quote_ = 0;
    // --- Excel cell-edit entry -------------------------------------------
    // Excel is not in edit mode when the first key of a cell arrives, so the
    // composition starts on the grid's document. Excel then builds the in-cell
    // editor and swaps the focused document manager, which commits that
    // composition and clears the engine: the first character is stranded
    // outside the word. With VNI nothing after it can take a mark any more,
    // because the word now begins with a digit - "D9o6c5" instead of "Độc".
    //
    // The new document reads back empty however much the cell holds, so the
    // character cannot be adopted back. It has to be erased with synthetic
    // Backspaces and composed again, and those Backspaces only reach the host
    // after this call returns - hence the timer. WM_TIMER is the lowest
    // priority message in a thread queue, so it arrives once the host has
    // drained everything already sent to it.
    // The transition runs on two timer ticks, because both orderings have to be
    // waited for and WM_TIMER is the only thing that waits for either: it is
    // delivered once the thread queue is empty, so the host has finished
    // whatever was already sent to it.
    //
    //   WaitingToErase   nothing sent yet - the commit is still on its way into
    //                    the cell. Erasing now hits an editor that has not taken
    //                    the character, so it survives and the word is composed
    //                    on top of it ("tthử", "ggõ").
    //   Erasing          Backspaces sent, waiting to see them come back.
    //   WaitingToCompose every Backspace echoed; one more tick and the host has
    //                    applied them, so the word can go back.
    enum class ExcelEditEntryPhase : uint8_t {
        WaitingToErase,
        Erasing,
        WaitingToCompose,
    };
    struct ExcelEditEntryResume {
        std::wstring raw_keys;
        std::wstring display_text;
        // Characters already on screen that the composition will replace. Not
        // the same as display_text: the host may hold only the first character
        // of a word whose display has since grown.
        size_t erase_chars = 0;
        // Excel answers the first character of a cell with an AutoComplete
        // suggestion drawn from the column above, left selected after the
        // caret. A Backspace would only take that suggestion off, leaving the
        // character it was suggesting for - and the composition then lands
        // after it ("ggo"). Delete removes the selection instead, and the
        // Backspaces that follow remove what the user actually typed. Harmless
        // when there is no suggestion: the caret is then at the end of a cell
        // that held nothing a keystroke ago, and Delete has nothing to take.
        bool clear_selection_first = false;
        ULONGLONG captured_tick = 0;
        ExcelEditEntryPhase phase = ExcelEditEntryPhase::WaitingToErase;
    };
    std::optional<ExcelEditEntryResume> excel_edit_entry_resume_;
    ComPtr<ITfContext> excel_edit_entry_resume_context_;
    UINT_PTR excel_edit_entry_resume_timer_id_ = 0;
    DWORD excel_edit_entry_resume_thread_id_ = 0;
    // Synthetic Backspaces sent but not yet seen coming back. The word must not
    // be composed again until the host has been handed every one of them, or
    // the last Backspace erases the composition instead of the commit.
    size_t excel_edit_entry_pending_backspaces_ = 0;
    void CaptureExcelEditEntryResume();
    // Sends the Backspaces once the host has settled, and moves to Erasing.
    void SendExcelEditEntryErase();
    // Restarts the wait without touching the COM reference the sequence holds.
    bool RearmExcelEditEntryTimer() noexcept;
    // One reference is taken when the sequence is armed and released when it
    // ends, however many timer ticks it takes.
    bool excel_edit_entry_ref_held_ = false;
    // Erases what the switch committed and arms the timer that composes it
    // again. Sends nothing unless the timer was armed first, so a refused
    // timer leaves the cell exactly as it is today.
    // host_settled says the host is known to have finished putting the
    // characters on screen - true when this follows a keystroke the host
    // already handled, false when it follows a focus switch whose timing is
    // Excel's own and has to be waited out.
    void BeginExcelEditEntryResume(ITfContext* pic, bool host_settled);
    void ClearExcelEditEntryResume() noexcept;
    // Puts the word back, as a composition if the host allows one and as plain
    // text if it does not. Never leaves the erased characters missing.
    bool RequestExcelEditEntryResume(ITfContext* pic);
    [[nodiscard]] bool HasPendingExcelEditEntryResume() const noexcept {
        return excel_edit_entry_resume_.has_value();
    }
    // True once characters have been taken off the screen and owe a restore.
    [[nodiscard]] bool HasErasedExcelEditEntryResume() const noexcept {
        return excel_edit_entry_resume_.has_value() &&
               excel_edit_entry_resume_->phase !=
                   ExcelEditEntryPhase::WaitingToErase;
    }
    // Drops a capture whose characters are still on screen, and puts the word
    // back when they are not. Safe to call on any path that abandons the
    // transition.
    void SettleExcelEditEntryResume(ITfContext* pic);
    // Counts one synthetic Backspace back off the list, and once the last one
    // has been seen restarts the timer from that moment.
    void NoteExcelEditEntryBackspaceEcho(WPARAM wParam) noexcept;
    // A letter typed while the Backspaces erasing the host's characters are
    // still on their way: the character it types, or 0 when the key is not
    // one to hold. See HoldKeyBehindExcelEditEntryErase.
    wchar_t ExcelEditEntryKeyToHold(WPARAM wParam, LPARAM lParam);
    void HoldKeyBehindExcelEditEntryErase(wchar_t ch);
    static VOID CALLBACK ExcelEditEntryResumeTimerProc(
        HWND hwnd, UINT message, UINT_PTR timer_id, DWORD time);

    // Characters this service has put into the current cell edit, not counting
    // the word still being composed. Excel hands back an empty document however
    // much the cell holds, so this is the only thing that knows whether the
    // caret is still at the start of the cell.
    size_t excel_cell_chars_ = 0;
    KeySinkDeduplicator excel_key_sinks_;
    // The keys Excel was left to type itself at the start of a cell, one
    // character each. Empty except between the first keystroke in a cell and
    // the next one, which either takes them into a composition or lets them
    // stand as plain text.
    std::wstring excel_native_prefix_keys_;
    ULONGLONG excel_native_prefix_tick_ = 0;
    // Excel's in-cell editor window, learned the moment Excel opens it around a
    // handed-over character. While the focus is on it the cell is already being
    // edited, and the first character of a word must not be handed over.
    HWND excel_cell_editor_hwnd_ = nullptr;
    // Set when Excel opened its cell editor for that handed-over character.
    // That is the proof the cell was empty a keystroke ago, so anything now
    // sitting after the caret is Excel's own AutoComplete suggestion.
    bool excel_native_prefix_opened_editor_ = false;
    void ClearExcelNativePrefix(const wchar_t* reason) noexcept;
    // Records the handed-over key, or drops a prefix the current key ends.
    void NoteExcelNativePrefixKey(const KeyDecision& decision, bool eaten);
    // Erases the handed-over characters and composes the word they start.
    bool AdoptExcelNativePrefix(ITfContext* pic, wchar_t ch);
    bool excel_has_closed_quote_ = false;
    ComPtr<IUnknown> excel_formula_context_identity_;
    bool excel_formula_observation_latched_ = false;
    WPARAM excel_formula_observation_vk_ = 0;
    CommitCaretPolicy pending_commit_caret_policy_ = CommitCaretPolicy::MoveToCompositionEnd;
    bool mouse_commit_pending_ = false;
    bool external_caret_moved_ = false;
    unsigned long long selection_generation_ = 0;
    unsigned long long composition_selection_generation_ = 0;
    std::vector<HWND> subclassed_hwnds_;
    HWND active_subclassed_hwnd_ = nullptr;
    HWND active_subclassed_root_hwnd_ = nullptr;
    WPARAM last_inkscape_commit_vk_ = 0;
    ULONGLONG last_inkscape_commit_time_ = 0;
    bool is_updating_selection_ = false;
    bool composition_commit_pending_ = false;
    bool browser_url_native_mode_active_ = false;
    ComPtr<ITfContext> browser_url_native_mode_context_;
    // A browser field whose input scope hid its type and that UI Automation
    // then said was not an address bar; not asked again until the focus moves.
    ComPtr<ITfContext> browser_not_address_bar_context_;
    ComPtr<ITfContext> browser_url_pending_context_;
    std::wstring browser_url_pending_token_;
    std::wstring browser_url_pending_replacement_;
    wchar_t browser_url_pending_key_ = 0;
    // The keys behind the word in the address bar, so a correction written
    // there can be overturned by the next key the way a composition's can.
    // Kept across keys, unlike the pending fields above; cleared with the
    // native mode, which is set once on entering the box, not on every key.
    core::BrowserUrlTypedKeys browser_url_typed_keys_;
    core::InputMethod browser_url_pending_method_ =
        core::InputMethod::Telex;
    core::CorrectionLevel browser_url_pending_correction_level_ =
        core::CorrectionLevel::Normal;
    core::EnglishProtectionLevel browser_url_pending_english_level_ =
        core::EnglishProtectionLevel::Balanced;
    bool browser_url_pending_smart_context_protection_ = true;
    // Input scopes belong to one context and one focus generation. A queued
    // read from an older field must not change how the current field types.
    ULONGLONG input_scope_generation_ = 0;
    bool input_scope_check_pending_ = true;
    bool input_scope_test_gate_attempted_ = false;
    ComPtr<ITfContext> input_scope_context_;
    // How the last read of this generation failed, for the log line that says
    // a field was typed without an answer.
    HRESULT input_scope_failure_hr_ = S_OK;
    const wchar_t* input_scope_failure_step_ = L"not read";
    // UI Automation's answer, asked at most once per generation: it is slow,
    // and Chromium turns on its accessibility tree for whoever asks.
    ULONGLONG uia_password_generation_ = 0;
    std::optional<bool> uia_password_answer_;
    // Stands in for uia::FocusedIsPassword in tests.
    std::optional<bool> (*focused_is_password_probe_)() = nullptr;
    DWORD text_edit_cookie_ = 0;
    ComPtr<ITfContext> selection_context_;
    void UnadviseSelectionSink();

    // Commit undo support for Esc restore raw
    struct DirectCommitTransformDecision {
        core::CommitTransformDecision decision;
        std::optional<size_t> caret_offset;
    };

    struct AppliedCompositionTransform {
        CommitUndoEntry::TransformKind transform_kind =
            CommitUndoEntry::TransformKind::None;
        std::wstring original_text;
        std::wstring display_text;
        ComPtr<ITfRange> committed_range;
    };

    // What the engine held for a word whose commit had to be queued rather
    // than run at once. By the time the queued session runs, a focus change
    // may have cleared the engine; the word is then judged from this, as it
    // would have been had the host granted the lock straight away.
    struct QueuedCommitInput {
        std::wstring raw;
        std::wstring pre_speller;
        std::wstring display;
        QueuedCommitInput() = default;
        QueuedCommitInput(const QueuedCommitInput&) = delete;
        QueuedCommitInput& operator=(const QueuedCommitInput&) = delete;
        ~QueuedCommitInput() {
            core::ZeroText(raw);
            core::ZeroText(pre_speller);
            core::ZeroText(display);
        }
    };

    enum class ShorthandCaretTransactionResult {
        Prepared,
        Applied,
        RolledBack,
        MutationRetained,
    };

    AppliedCompositionTransform ApplyCompositionCommitTransforms(
        TfEditCookie ec, ITfContext* pic, wchar_t delimiter,
        bool allow_cursor = true,
        const QueuedCommitInput* queued = nullptr);
    DirectCommitTransformDecision BuildDirectCommitTransformDecision(
        std::wstring_view raw_token,
        std::wstring_view display_token,
        std::wstring_view pre_speller_token,
        wchar_t delimiter,
        std::wstring_view previous_token = {},
        bool allow_previous_token_rewrite = false,
        bool allow_cursor = true);
    ShorthandCaretTransactionResult PrepareShorthandCaretTransaction(
        TfEditCookie ec, ITfContext* context,
        ITfRange* replacement_range,
        std::wstring_view original_text,
        size_t caret_offset);
    ShorthandCaretTransactionResult FinalizeShorthandCaretTransaction(
        TfEditCookie ec, ITfContext* context);
    void ClearShorthandCaretTransaction() noexcept;
    [[nodiscard]] bool HasPendingShorthandCaretTransaction() const noexcept {
        return shorthand_caret_transaction_active_;
    }
    void CaptureCommitUndo(
        TfEditCookie ec, ITfContext* pic,
        CommitUndoEntry::TransformKind transform_kind,
        std::wstring_view original_text = {},
        std::wstring_view display_override = {},
        ITfRange* committed_range_override = nullptr);
    void CaptureCommitUndoDirectInline(
        HWND hwnd, bool is_scintilla,
        std::wstring_view committed_display = {},
        CommitUndoEntry::TransformKind transform_kind =
            CommitUndoEntry::TransformKind::None,
        std::wstring_view original_text = {},
        std::optional<size_t> expected_caret_override = std::nullopt);
    void CaptureCommitUndoDirectInlineTsf(
        TfEditCookie ec, ITfContext* pic,
        std::wstring_view committed_display,
        CommitUndoEntry::TransformKind transform_kind,
        std::wstring_view original_text = {},
        ITfRange* committed_range_override = nullptr);
    HRESULT AbortComposition(TfEditCookie ec, bool clear_text = true);
    // `as_typed`: write the keys in place of the word and keep the space after
    // it (Alt+Backspace), rather than reopen the word as a composition (Esc).
    bool TryRestoreLastCommittedRaw(
        TfEditCookie ec, ITfContext* pic, bool from_backspace,
        bool as_typed = false);
    bool CollapseTelegramNativeSelection(TfEditCookie ec, ITfContext* pic);
    bool CancelTelegramNativeSelectionForRealKey(ITfContext* pic);
    UINT SendTelegramBoundarySelectionSequence() noexcept;
    bool SendTelegramSelectionCollapseRight() noexcept;
    bool ScheduleTelegramRawReplay(
        ITfContext* pic, std::vector<TelegramRawReplayKey>&& plan,
        bool caps_lock_on) noexcept;
    bool DispatchTelegramRawReplay() noexcept;
    bool CancelTelegramRawReplayTimer() noexcept;
    void ClearTelegramRawReplay() noexcept;
    // True when the whole keystroke went out. `key_pressed`, when given, says
    // whether at least the key's own press did - the host has typed it then.
    bool SendTelegramRawReplayKey(
        const TelegramRawReplayKey& key,
        bool* key_pressed = nullptr) noexcept;
    static VOID CALLBACK TelegramRawReplayTimerProc(
        HWND hwnd, UINT message, UINT_PTR timer_id, DWORD time);
    bool TryRestoreLastCommittedRawDirectInline(HWND hwnd, bool resume_after_boundary);
    bool TrySmartUndoLastCommittedCorrection(
        TfEditCookie ec, ITfContext* pic);
    bool TrySmartUndoLastCommittedCorrectionDirectInline(HWND hwnd);
    bool TryProcessDirectCommitEsc(ITfContext* pic);
    void ClearLastCommitUndo() noexcept;
    // Puts the last committed word back into the engine to resume it. A plain
    // commit comes back as it was on screen (Engine::RestoreWord); a commit
    // the transform changed comes back from its keys, as before.
    void ReplayCommittedWord(const CommitUndoEntry& entry);

    // Editing committed text in a transitory store (Chromium and what is
    // built on it): TryRestoreLastCommittedRaw and Smart Undo verify the text
    // and leave this, and OnKeyDown then sends the host real Backspaces for
    // the matched text, followed by the word's keys (to type it again) or by
    // literal text (to put back what was typed). See TryRestoreLastCommittedRaw.
    struct NativeResumePlan {
        size_t deletes = 0;      // Delete, for text right of the caret
        size_t backspaces = 0;
        std::vector<TelegramRawReplayKey> keys;
        std::wstring literal;
        size_t lefts = 0;        // Left, to put the caret back inside a word
    };
    std::optional<NativeResumePlan> pending_native_resume_;
    NativeResumeOutcome DispatchNativeResume() noexcept;
    // Set the first time this host refuses injected input (SendInput sends
    // nothing), and kept for the life of the service in this thread: no word
    // is rewritten with real keys here again. See IsInjectedInputRefused.
    bool injected_input_refused_ = false;
    void NoteInjectedInputRefused(const wchar_t* where, DWORD error) noexcept;
    // A word reopened in a transitory store - by Space and Backspace, or by a
    // key that reconverts it - edited without a composition. See
    // BeginPassiveWord.
    bool passive_word_active_ = false;
    ComPtr<ITfContext> passive_word_context_;
    NativeResumePlan BeginPassiveWord(
        ITfContext* pic, const CommitUndoEntry& entry,
        size_t matched_length, bool has_trailing_space);
    NativeResumePlan BeginPassiveReconvertedWord(
        ITfContext* pic, const std::wstring& raw_keys,
        const std::wstring& word, size_t replaced_length);
    void EnterPassiveWord(
        ITfContext* pic, size_t shown_length,
        const NativeResumePlan& plan) noexcept;
    void EndPassiveWord() noexcept;
    bool PassiveWordIsIn(ITfContext* pic) const noexcept;
    bool PassiveWordContinues(ITfContext* pic, WPARAM wParam) const noexcept;
    // A word this service is in the middle of in `pic`: an open composition,
    // or a passive word.
    bool WordInFlightIn(ITfContext* pic) const noexcept;
    // Set when DispatchNativeResume has typed keys again: the first of them
    // is not to be read as reconversion (see TryReconversion). Cleared by the
    // next reconversion attempt, and only honoured for a short while.
    static constexpr ULONGLONG kNativeReplayReconversionWindowMs = 1000;
    bool native_replay_skip_reconversion_ = false;
    ULONGLONG native_replay_dispatched_tick_ = 0;
    // The last real key ending a word - Space, punctuation, Enter, Tab - that
    // was left to the host to type, while nothing has come after it. The
    // context is compared, never used. See vn_ime::IsHostBoundaryInFlight.
    struct HostBoundaryHandedOn {
        ITfContext* context = nullptr;
        ULONGLONG tick = 0;
    };
    std::optional<HostBoundaryHandedOn> host_boundary_handed_on_;
    // The last real key that is not a modifier, and in which document. See
    // vn_ime::AppendOnlyReconversionAllowed. The context is compared, never
    // used.
    struct LastKeyInDocument {
        ITfContext* context = nullptr;
        bool edited_back = false;  // Backspace or Delete
        bool typed_word = false;   // a letter this service took for a word
    };
    std::optional<LastKeyInDocument> last_key_in_document_;
    [[nodiscard]] bool AppendOnlyReconversionAllowed(
        ITfContext* pic) const noexcept;
    // Called as a key sink lets go of a real key: `eaten` or left to the host.
    void NoteKeyOutcome(
        ITfContext* pic, WPARAM wParam, LPARAM lParam, bool eaten);
    // The word before the caret in `pic` is not reread and rewritten for the
    // key being handled: the key that ended it may not have reached the text.
    bool HostBoundaryStillInFlight(ITfContext* pic) const noexcept;

    std::optional<CommitUndoEntry> last_commit_undo_;
    struct FakeBackspaceResumeEntry {
        std::wstring raw_keys;
        std::wstring display_text;
        core::InputMethod method = core::InputMethod::Telex;
        ULONGLONG committed_tick = 0;
        HWND hwnd = nullptr;
        bool has_trailing_space = false;
    };
    std::optional<FakeBackspaceResumeEntry> fake_backspace_resume_entry_;
    void CaptureFakeBackspaceResume(bool has_trailing_space);
    void ClearFakeBackspaceResume() noexcept;
    bool TryResumeFakeBackspaceOnBackspace();
    TelegramBoundaryResumeState telegram_boundary_resume_state_;
    TelegramSyntheticSelectionSuppressionState
        telegram_synthetic_selection_suppression_;
    // Recognises the service's own injected inline edit when the host loses the
    // 0xDEADC0DE marker (see SyntheticEditEchoState).
    SyntheticEditEchoState synthetic_edit_echo_;
    ComPtr<ITfContext> telegram_boundary_resume_context_;
    bool telegram_swallow_real_keydown_ = false;
    TelegramRawReplayState telegram_raw_replay_state_;
    std::vector<TelegramRawReplayKey> telegram_raw_replay_plan_;
    ComPtr<ITfContext> telegram_raw_replay_context_;
    UINT_PTR telegram_raw_replay_timer_id_ = 0;
    DWORD telegram_raw_replay_thread_id_ = 0;
    HWND telegram_raw_replay_foreground_ = nullptr;
    core::InputMethod telegram_raw_replay_method_ = core::InputMethod::Telex;
    bool telegram_raw_replay_caps_lock_on_ = false;


    static DWORD WINAPI RegistryWatchThreadProc(LPVOID lpParam);
    static LRESULT CALLBACK MouseHookSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData);
    void CheckAndReloadConfig();
    bool RetryAutomaticProfileRestore();
    AutomaticProfileRestoreRetry automatic_profile_restore_;
    // Whether this commit will read the token before it. See the definition:
    // Fuzzy Input used to be the only reader, and the corrector at Experimental
    // now needs it as well.
    bool WantsPreviousToken() const noexcept;
    // Records what this host can do with a composition, once per
    // composition. Diagnosis only - see the definition for why it does
    // not decide anything yet.
    void LogHostCompositionCapability(ITfContext* pic) const;
    HWND FindThreadImeUiWindow() const;
    // Silent unless the system is drawing the composition instead of
    // the host, which is the floating input box being reported.
    void NoteImeUiWindowIfVisible() const;
    // Where the host says the composition is, against where the caret
    // is. Once per composition; see the definition for why the flag
    // words were not enough.
    void NoteCompositionPlacement(
        TfEditCookie ec, ITfContext* pic, ITfRange* range);
    unsigned composition_placement_empty_streak_ = 0;
    // The composition being typed has been placed once; NoteCompositionPlacement
    // stops asking until the next one.
    bool composition_placed_ = false;
    // Set once this surface has shown it cannot say where a
    // composition is; cleared on every focus change, because the next
    // surface is a different question.
    bool host_cannot_place_composition_ = false;
    static constexpr unsigned kMaxCompositionPlacementFailures = 2;
    void ReloadConfig();

    bool ShouldClaimHotkeyTestEvent(
        WPARAM wParam, bool is_key_down) const noexcept;
    bool DispatchHotkeyEvent(
        WPARAM wParam, LPARAM lParam, bool is_key_down, BOOL* pfEaten);
    void ToggleTypingMode();

    // Alt+Backspace: what Esc does, for where Esc is not to hand. Whether this
    // key is the hotkey, whether there is a word before the caret that Neokey
    // changed and can give back, and the giving back. When there is nothing to
    // give back the key is the application's.
    bool IsEnglishRestoreHotkey(WPARAM wParam) const noexcept;
    bool HasEnglishRestoreTarget(ITfContext* pic);
    bool DirectInlineCommitCaretIntact();
    bool RestoreEnglishForHotkey(ITfContext* pic);
    // Whether Esc has keys to give back here, so that it is Neokey's rather
    // than the application's. See the definition.
    bool EscapeGivesBackKeys(ITfContext* pic) const;
    // A preserved key the service declines is not passed on by TSF - measured:
    // "an" and Alt+Backspace did nothing in Notepad. So a declined one is
    // handed to the host by hand: the key is unpreserved, sent again while Alt
    // is still held, and preserved again at the next real key.
    void SetEnglishRestoreKeyPreserved(bool preserve);
    void HandEnglishRestoreKeyToHost();
    bool english_restore_key_preserved_ = false;
    bool english_restore_key_handed_back_ = false;
    // Set by TryRestoreLastCommittedRaw when the host would not let the text
    // before the caret be read at all, rather than it being different.
    bool last_restore_host_unreadable_ = false;

    // Asks the tray to remember something about this application.
    //
    // The service does not write settings itself - see tray_ipc.hpp for what a
    // packaged host does to a write, and what it did to Windows Terminal.
    // Returns true when the tray took the request. False means the caller may
    // write directly, but only if this process is outside a package.
    bool AskTrayToRemember(vn_ime::tray_ipc::RequestKind kind,
                           const std::wstring& process_name) const;

    // Shorthand typing support
    std::unordered_map<std::wstring, std::wstring> shorthand_map_;
    // The first letters of the rules that use the selection, worked out when
    // the rules load. See HasSelectionShorthandStartingWith.
    std::wstring selection_shorthand_first_chars_;
    // The first letters of every rule, worked out at the same time. See
    // HasShorthandStartingWith.
    std::wstring shorthand_first_chars_;
    void NoteSelectionShorthandFirstChars();
    [[nodiscard]] bool HasShorthandStartingWith(wchar_t first_char) const;
    // The key, a VNI digit with no word to mark, goes to the host as typed.
    // See vn_ime::DigitGoesStraightToApp. Asked once reconversion has found
    // no word for it.
    [[nodiscard]] bool DigitGoesStraightToApp(
        ITfContext* pic, wchar_t ch) const;
    std::wstring shorthand_file_path_;
    std::optional<ShorthandFileVersion> shorthand_file_version_;
    ULONGLONG shorthand_file_checked_tick_ = 0;
    ComPtr<ITfRange> shorthand_transaction_range_;
    ComPtr<ITfRange> shorthand_caret_range_;
    std::wstring shorthand_transaction_original_text_;
    std::optional<std::wstring> pending_shorthand_selection_;
    bool shorthand_caret_transaction_active_ = false;
    bool shorthand_host_delimiter_consumed_ = false;
    void RefreshShorthandRulesIfChanged();
    void LoadShorthandRules();
    void ClearPendingShorthandSelection() noexcept;
    [[nodiscard]] bool HasSelectionShorthandStartingWith(
        wchar_t first_char) const;
    [[nodiscard]] bool CaptureTsfShorthandSelection(
        TfEditCookie ec, ITfRange* selection_range,
        wchar_t first_char);
    [[nodiscard]] bool CaptureFocusedWin32ShorthandSelection(
        ITfContext* pic, wchar_t first_char);
    bool ReadNonPasswordEditSelection(
        HWND hwnd, DWORD* selection_start, DWORD* selection_end) const;
    void CaptureWin32ShorthandSelection(
        HWND hwnd, size_t selection_start, size_t selection_end,
        wchar_t first_char);
    void CaptureScintillaShorthandSelection(
        HWND hwnd, size_t selection_start, size_t selection_end,
        wchar_t first_char);
    std::optional<DynamicShorthandResult> LookUpShorthand(
        const std::wstring& shortcut,
        bool allow_cursor = true);
};

// Registration helper functions (defined in register.cpp)
HRESULT RegisterCOMServer(HINSTANCE hInst);
HRESULT UnregisterCOMServer();
HRESULT RegisterTSFProfile();
HRESULT UnregisterTSFProfile();

} // namespace vn_ime
