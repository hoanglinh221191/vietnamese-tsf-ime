#include "fake_backspace_handler.hpp"
#include "browser_interaction.hpp"
#include "logger.hpp"
#include "secure_text.hpp"
#include <algorithm>

namespace vn_ime::fake_backspace {

namespace {

inline bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.length() != b.length()) {
        return false;
    }
    return _wcsnicmp(a.data(), b.data(), a.length()) == 0;
}

inline std::wstring_view ExtractFileName(std::wstring_view path) noexcept {
    size_t last_slash = path.find_last_of(L"\\/");
    if (last_slash != std::wstring_view::npos) {
        return path.substr(last_slash + 1);
    }
    return path;
}

inline constexpr ULONG_PTR kSyntheticMarker = 0xDEADC0DEu;

inline void FillKeyInputPair(INPUT& down, INPUT& up, WORD vk) noexcept {
    const WORD scan_code = static_cast<WORD>(::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    down = INPUT{};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = vk;
    down.ki.wScan = scan_code;
    down.ki.dwExtraInfo = kSyntheticMarker;
    up = down;
    up.ki.dwFlags = KEYEVENTF_KEYUP;
}

inline void FillCharInputPair(INPUT& down, INPUT& up, wchar_t ch) noexcept {
    down = INPUT{};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = 0;
    down.ki.wScan = static_cast<WORD>(ch);
    down.ki.dwFlags = KEYEVENTF_UNICODE;
    down.ki.dwExtraInfo = kSyntheticMarker;
    up = down;
    up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
}

inline void SecureClearString(std::wstring& str) noexcept {
    if (!str.empty()) {
        SecureZeroMemory(str.data(), str.size() * sizeof(wchar_t));
        str.clear();
    }
}

} // namespace

bool IsCorelDrawProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring_view filename = ExtractFileName(process_name);
    if (EqualsIgnoreCase(filename, L"coreldrw.exe") ||
        EqualsIgnoreCase(filename, L"coreldraw.exe")) {
        return true;
    }
    std::wstring lower;
    lower.reserve(filename.length());
    for (wchar_t c : filename) {
        lower.push_back(static_cast<wchar_t>(::towlower(c)));
    }
    return lower.find(L"coreldrw") != std::wstring::npos ||
           lower.find(L"coreldraw") != std::wstring::npos;
}

// Photoshop's type tool draws its own text, so it has no Edit or Scintilla
// control to write into and it renders a TSF composition in a separate box -
// the word only lands on the canvas once it is committed. Typing it as real
// keystrokes leaves nothing composing, so no box appears.
bool IsPhotoshopProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    return EqualsIgnoreCase(ExtractFileName(process_name), L"photoshop.exe");
}

bool IsTerminalProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring_view filename = ExtractFileName(process_name);
    return EqualsIgnoreCase(filename, L"windowsterminal.exe") ||
           EqualsIgnoreCase(filename, L"openconsole.exe") ||
           EqualsIgnoreCase(filename, L"powershell.exe") ||
           EqualsIgnoreCase(filename, L"pwsh.exe") ||
           EqualsIgnoreCase(filename, L"cmd.exe") ||
           EqualsIgnoreCase(filename, L"conhost.exe") ||
           EqualsIgnoreCase(filename, L"wt.exe") ||
           EqualsIgnoreCase(filename, L"wsl.exe") ||
           EqualsIgnoreCase(filename, L"wslhost.exe") ||
           EqualsIgnoreCase(filename, L"bash.exe") ||
           EqualsIgnoreCase(filename, L"ssh.exe") ||
           EqualsIgnoreCase(filename, L"anydesk.exe") ||
           EqualsIgnoreCase(filename, L"pymol.exe") ||
           EqualsIgnoreCase(filename, L"mintty.exe") ||
           // Terminals that are not Windows' own, asked for with VS Code's.
           // WezTerm's window is wezterm-gui.exe; wezterm.exe is the command
           // that starts it. Tabby is an Electron program.
           EqualsIgnoreCase(filename, L"wezterm-gui.exe") ||
           EqualsIgnoreCase(filename, L"wezterm.exe") ||
           EqualsIgnoreCase(filename, L"alacritty.exe") ||
           EqualsIgnoreCase(filename, L"tabby.exe");
}

bool IsVisualStudioProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring_view filename = ExtractFileName(process_name);
    return EqualsIgnoreCase(filename, L"devenv.exe");
}

// VS Code and the editors built from it. Typed with a composition, the word
// sits under the underline VS Code draws for any composition, whatever line
// style Neokey hands out; a user asked for it to go, in the editor and in its
// terminal. Visual Studio is typed with real keys and shows none, so these
// are now typed the same way. The integrated terminal is the same process.
bool IsVsCodeFamilyProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    const std::wstring_view filename = ExtractFileName(process_name);
    static constexpr std::wstring_view kNames[] = {
        L"code.exe",
        L"code - insiders.exe",
        L"vscodium.exe",
        L"cursor.exe",
        L"windsurf.exe",
        L"antigravity.exe",
        L"kiro.exe",
        L"trae.exe",
    };
    return std::any_of(std::begin(kNames), std::end(kNames),
                       [filename](std::wstring_view name) noexcept {
                           return EqualsIgnoreCase(filename, name);
                       });
}

// The IntelliJ family, Android Studio among it. A Java program, reached
// through the IMM32 bridge, so it draws its own underline under a composition
// and the line style Neokey hands out never reaches it; with real keys there
// is no composition to underline. Its terminal is the same process. Only the
// 64-bit launchers: the 32-bit ones are gone from current releases, and a
// bare "studio.exe" or "gateway.exe" could be anybody's.
bool IsJetBrainsIdeProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    const std::wstring_view filename = ExtractFileName(process_name);
    static constexpr std::wstring_view kNames[] = {
        L"idea64.exe",
        L"webstorm64.exe",
        L"pycharm64.exe",
        L"phpstorm64.exe",
        L"clion64.exe",
        L"goland64.exe",
        L"rider64.exe",
        L"rubymine64.exe",
        L"datagrip64.exe",
        L"dataspell64.exe",
        L"rustrover64.exe",
        L"aqua64.exe",
        L"writerside64.exe",
        L"studio64.exe",
        L"gateway64.exe",
        L"jetbrains_client64.exe",
    };
    return std::any_of(std::begin(kNames), std::end(kNames),
                       [filename](std::wstring_view name) noexcept {
                           return EqualsIgnoreCase(filename, name);
                       });
}

bool IsConsoleProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring_view filename = ExtractFileName(process_name);
    return EqualsIgnoreCase(filename, L"cmd.exe") ||
           EqualsIgnoreCase(filename, L"conhost.exe") ||
           EqualsIgnoreCase(filename, L"wt.exe") ||
           EqualsIgnoreCase(filename, L"windowsterminal.exe") ||
           EqualsIgnoreCase(filename, L"openconsole.exe") ||
           EqualsIgnoreCase(filename, L"powershell.exe") ||
           EqualsIgnoreCase(filename, L"pwsh.exe") ||
           EqualsIgnoreCase(filename, L"wsl.exe") ||
           EqualsIgnoreCase(filename, L"wslhost.exe") ||
           EqualsIgnoreCase(filename, L"bash.exe") ||
           EqualsIgnoreCase(filename, L"ssh.exe") ||
           EqualsIgnoreCase(filename, L"mintty.exe");
}

bool IsExcelProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring_view filename = ExtractFileName(process_name);
    return EqualsIgnoreCase(filename, L"excel.exe");
}

bool IsOutlookProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring_view filename = ExtractFileName(process_name);
    if (EqualsIgnoreCase(filename, L"olk.exe") ||
        EqualsIgnoreCase(filename, L"outlook.exe")) {
        return true;
    }
    if (EqualsIgnoreCase(filename, L"msedgewebview2.exe")) {
        const wchar_t* cmdline = ::GetCommandLineW();
        if (cmdline) {
            std::wstring_view cmd(cmdline);
            if (cmd.find(L"olk.exe") != std::wstring_view::npos ||
                cmd.find(L"\\Microsoft\\Olk\\") != std::wstring_view::npos ||
                cmd.find(L"Microsoft.OutlookForWindows") != std::wstring_view::npos) {
                return true;
            }
        }
    }
    return false;
}

// MuMu Player, NetEase's Android emulator, by the process that owns the
// emulator's window: MuMuNxDevice.exe in the current MuMu 12, MuMuPlayer.exe
// in earlier 12 builds, NemuPlayer.exe before that. It draws no composition
// of its own, so Windows shows the word in a small box beside the input and
// the emulator only receives it on commit - reported on a second machine,
// the same shape of fault as Photoshop's type tool. Typed as real keys there
// is nothing composing and no box. Not verified on MuMu from here; if the
// keys do not arrive, "app.exe:composition" in the direct-app list brings the
// composition back without a build.
bool IsAndroidEmulatorProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring_view filename = ExtractFileName(process_name);
    return EqualsIgnoreCase(filename, L"mumunxdevice.exe") ||
           EqualsIgnoreCase(filename, L"mumuplayer.exe") ||
           EqualsIgnoreCase(filename, L"nemuplayer.exe");
}

// PDF-XChange Editor 11, which renamed PDFXEdit.exe to PXCEditor.exe. Its
// search box (a PXE:{...} window) drew a line under the word being typed
// while Neokey handed out TF_LS_NONE, and Enter had to be pressed twice: the
// first only committed the word, since under its new name the program had
// dropped out of IsNativeEnterReplayTargetApp. Typed as real keys there is no
// composition to underline or to commit, and Enter reaches the box at once.
// PDFXEdit.exe keeps its composition and its Enter replay; it was not looked
// at again.
bool IsPdfXChangeEditor11Process(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    return EqualsIgnoreCase(ExtractFileName(process_name), L"pxceditor.exe");
}

// Hosts that hand most injected keys back to TSF with the 0xDEADC0DE marker
// and the odd one without it, so a key that came back marked proves nothing
// about the next (SyntheticEditEchoState::marker_unreliable). MuMu Player does
// it with Backspace. So does IntelliJ: typed in VNI, "kiểm tra gõ" came out
// "kiêểm tra goõ", and in its log each of the two words that came out wrong
// has one key eaten as the user's Backspace 1-2 ms after the key that sent
// it - the tone's own Backspace, never delivered. A Java program reaches TSF
// through the IMM32 bridge, where GetMessageExtraInfo can describe another
// message than the one being handled.
bool LosesInjectedKeyMarker(std::wstring_view process_name) noexcept {
    return IsAndroidEmulatorProcess(process_name) ||
           IsJetBrainsIdeProcess(process_name);
}

// Hosts whose rewrites go as their Backspaces first and their text a gap
// later; see VietnameseIME::IsPacedRewriteHost for IntelliJ. Of these, only
// the emulator also waits between Vietnamese and ASCII letters.
bool PacesRewrites(std::wstring_view process_name) noexcept {
    return IsAndroidEmulatorProcess(process_name) ||
           IsJetBrainsIdeProcess(process_name);
}

bool IsFakeBackspaceTargetApp(
    std::wstring_view host_process,
    std::wstring_view focused_process) noexcept {
    return IsAndroidEmulatorProcess(host_process) ||
           IsAndroidEmulatorProcess(focused_process) ||
           IsTerminalProcess(host_process) ||
           IsTerminalProcess(focused_process) ||
           IsVisualStudioProcess(host_process) ||
           IsVisualStudioProcess(focused_process) ||
           IsVsCodeFamilyProcess(host_process) ||
           IsVsCodeFamilyProcess(focused_process) ||
           IsJetBrainsIdeProcess(host_process) ||
           IsJetBrainsIdeProcess(focused_process) ||
           IsConsoleProcess(host_process) ||
           IsConsoleProcess(focused_process) ||
           IsCorelDrawProcess(host_process) ||
           IsCorelDrawProcess(focused_process) ||
           IsPhotoshopProcess(host_process) ||
           IsPhotoshopProcess(focused_process) ||
           IsPdfXChangeEditor11Process(host_process) ||
           IsPdfXChangeEditor11Process(focused_process) ||
           IsOutlookProcess(host_process) ||
           IsOutlookProcess(focused_process);
}

bool IsLibreOfficeProcess(std::wstring_view process_name) noexcept {
    if (process_name.empty()) {
        return false;
    }
    std::wstring_view filename = ExtractFileName(process_name);
    return EqualsIgnoreCase(filename, L"soffice.bin") ||
           EqualsIgnoreCase(filename, L"soffice.exe") ||
           EqualsIgnoreCase(filename, L"scalc.exe") ||
           EqualsIgnoreCase(filename, L"swriter.exe") ||
           EqualsIgnoreCase(filename, L"simpress.exe") ||
           EqualsIgnoreCase(filename, L"sdraw.exe") ||
           EqualsIgnoreCase(filename, L"sbase.exe") ||
           EqualsIgnoreCase(filename, L"smath.exe");
}

bool IsNativeEnterReplayTargetApp(
    std::wstring_view host_process,
    std::wstring_view focused_process) noexcept {
    if (IsExcelProcess(host_process) || IsExcelProcess(focused_process) ||
        IsLibreOfficeProcess(host_process) || IsLibreOfficeProcess(focused_process)) {
        return true;
    }
    auto is_target = [](std::wstring_view process) noexcept {
        if (process.empty()) {
            return false;
        }
        std::wstring_view file = ExtractFileName(process);
        if (file.empty()) {
            return false;
        }
        // PDF-XChange builds its own controls: the box it searches from and the
        // box it takes annotations in are both "UIX:Window", so there is nothing
        // in the window to tell a single-line field from a multi-line one, and
        // it declares no input scope either. Naming the program is what is left.
        //
        // Replaying costs it nothing. The Enter was eaten to commit the word and
        // never reached the program, so what goes back is the one keystroke that
        // was taken - a search in the search box, a new line in an annotation.
        // The hazard with Enter is order rather than count, and the delay below
        // for these same programs is what answers that.
        //
        // PXCEditor.exe is the same program from version 11. It is typed with
        // real keys now (IsPdfXChangeEditor11Process), so nothing is composing
        // when Enter comes; it stays here for "pxceditor.exe:composition" in
        // the direct-app list, which brings the composition back.
        if (EqualsIgnoreCase(file, L"telegram.exe") ||
            EqualsIgnoreCase(file, L"viber.exe") ||
            EqualsIgnoreCase(file, L"notepad++.exe") ||
            EqualsIgnoreCase(file, L"pdfxedit.exe") ||
            EqualsIgnoreCase(file, L"pxceditor.exe")) {
            return true;
        }
        // Every web browser, which for a while was only Firefox. The names were
        // taken off after an audit found that Firefox replayed for a documented
        // reason and the Chromium browsers had nothing but the name behind
        // them, and that the Electron programs built on the same engine - same
        // Chrome_WidgetWin_ window class - matched none of the names and were
        // fine without it. The reasoning was sound and the conclusion was
        // wrong: Gemini in Opera then needed Enter pressed twice to send a
        // message, and the log says why.
        //
        //   NativeKeyReplayKind=CommitOnly key=0x000D process=opera.exe
        //   native_app=FALSE focus_single_line_edit=FALSE
        //   context_single_line_edit=FALSE replay_scope=FALSE
        //
        // Nothing was eaten there - the key was handed to the host after the
        // commit, and the page ignored it. A web page decides for itself what
        // Enter means, and the usual way it is written is
        //
        //   if (event.key === 'Enter' && !event.isComposing) send();
        //
        // A key pressed while a composition is still open carries
        // isComposing = true no matter how quickly the composition is closed
        // inside the same event, so the page throws it away. The second press
        // has no composition and sends. Replaying steps out of that event: the
        // composition is committed first and a fresh Enter follows it, by which
        // time isComposing is false.
        //
        // So the property that matters is not the engine but who wrote the
        // page. A browser runs pages it did not write and cannot know what any
        // of them does with Enter; an Electron program ships its own input
        // handling, which is why Claude and Zalo were right to be left alone.
        // Both were true at once, and the difference between them was the
        // reason rather than the mistake.
        std::wstring lower(file);
        for (wchar_t& c : lower) {
            c = static_cast<wchar_t>(::towlower(c));
        }
        return IsBrowserExecutableName(lower);
    };

    return is_target(host_process) || is_target(focused_process);
}

namespace {

bool IsSameKeyboardKey(const KEYBDINPUT& a, const KEYBDINPUT& b) noexcept {
    const bool a_unicode = (a.dwFlags & KEYEVENTF_UNICODE) != 0;
    const bool b_unicode = (b.dwFlags & KEYEVENTF_UNICODE) != 0;
    if (a_unicode != b_unicode) {
        return false;
    }
    return a_unicode ? a.wScan == b.wScan : a.wVk == b.wVk;
}

}  // namespace

size_t BuildReleaseOfHalfSentKeys(
    const INPUT* records,
    size_t sent,
    INPUT* out,
    size_t capacity) noexcept {
    if (!records || !out || capacity == 0) {
        return 0;
    }
    size_t count = 0;
    for (size_t i = sent; i > 0 && count < capacity; --i) {
        const INPUT& press = records[i - 1];
        if (press.type != INPUT_KEYBOARD ||
            (press.ki.dwFlags & KEYEVENTF_KEYUP) != 0) {
            continue;
        }
        bool owed = true;
        for (size_t j = i; j < sent && owed; ++j) {
            owed = !(records[j].type == INPUT_KEYBOARD &&
                     (records[j].ki.dwFlags & KEYEVENTF_KEYUP) != 0 &&
                     IsSameKeyboardKey(press.ki, records[j].ki));
        }
        for (size_t k = 0; k < count && owed; ++k) {
            owed = !IsSameKeyboardKey(press.ki, out[k].ki);
        }
        if (!owed) {
            continue;
        }
        out[count] = press;
        out[count].ki.dwFlags |= KEYEVENTF_KEYUP;
        out[count].ki.time = 0;
        ++count;
    }
    return count;
}

void ReleaseHalfSentKeys(const INPUT* records, size_t sent) noexcept {
    INPUT releases[8]{};
    const size_t count = BuildReleaseOfHalfSentKeys(
        records, sent, releases, std::size(releases));
    if (count > 0) {
        const UINT released = ::SendInput(
            static_cast<UINT>(count), releases, sizeof(INPUT));
        logger::LogFormat(
            logger::Level::Warning,
            L"Released %u of %zu key(s) a partial SendInput left down",
            released, count);
    }
    SecureZeroMemory(releases, sizeof(releases));
}

EditDispatchOutcome SendSyntheticNativeKey(
    WORD vk,
    HWND target_hwnd,
    bool is_direct_post) {
    if (is_direct_post && target_hwnd) {
        UINT scanCode = ::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        LPARAM downLParam = 1 | (scanCode << 16) | (1 << 28);
        LPARAM upLParam = 0xC0000001 | (scanCode << 16) | (1 << 28);
        if (!::PostMessageW(target_hwnd, WM_KEYDOWN, vk, downLParam)) {
            return EditDispatchOutcome::NothingSent;
        }
        ::PostMessageW(target_hwnd, WM_KEYUP, vk, upLParam);
        return EditDispatchOutcome::Complete;
    }

    INPUT inputs[2]{};
    FillKeyInputPair(inputs[0], inputs[1], vk);

    UINT sent = ::SendInput(2, inputs, sizeof(INPUT));
    if (sent != 2) {
        logger::LogFormat(logger::Level::Warning, L"SendSyntheticNativeKey sent %u of 2 inputs", sent);
        ReleaseHalfSentKeys(inputs, sent);
    }
    return ClassifyEditDispatch(2, sent);
}

size_t BuildSyntheticNativeKeyInputs(
    WORD virtual_key,
    bool extended,
    INPUT* out,
    size_t capacity) noexcept {
    if (!out || capacity < 2 || virtual_key == 0) {
        return 0;
    }
    FillKeyInputPair(out[0], out[1], virtual_key);
    if (extended) {
        out[0].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        out[1].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    return 2;
}

size_t BuildAltReleaseInputs(
    bool right_alt,
    INPUT* out,
    size_t capacity) noexcept {
    if (!out || capacity < 3) {
        return 0;
    }
    FillKeyInputPair(out[0], out[1], kMenuMaskVirtualKey);
    INPUT unused{};
    FillKeyInputPair(unused, out[2], right_alt ? VK_RMENU : VK_LMENU);
    if (right_alt) {
        out[2].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    return 3;
}

void SendAltRelease(bool right_alt) {
    INPUT inputs[3]{};
    const size_t count = BuildAltReleaseInputs(right_alt, inputs, 3);
    const UINT sent = ::SendInput(static_cast<UINT>(count), inputs, sizeof(INPUT));
    if (sent != count) {
        logger::LogFormat(logger::Level::Warning,
                          L"SendAltRelease sent %u of %zu inputs", sent, count);
        ReleaseHalfSentKeys(inputs, sent);
    }
}

size_t BuildSelectionPrefixInputs(
    size_t select_count,
    INPUT* out,
    size_t capacity) noexcept {
    if (!out || select_count == 0) {
        return 0;
    }
    const size_t required = select_count * 2 + 2;
    if (required > capacity) {
        return 0;
    }
    size_t index = 0;
    INPUT shift_down{};
    INPUT shift_up{};
    FillKeyInputPair(shift_down, shift_up, VK_SHIFT);
    out[index++] = shift_down;
    for (size_t i = 0; i < select_count; ++i) {
        FillKeyInputPair(out[index], out[index + 1], VK_LEFT);
        // Left is an extended key; without the flag lParam claims the numeric
        // keypad and a host that tells them apart moves nothing.
        out[index].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        out[index + 1].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        index += 2;
    }
    out[index++] = shift_up;
    return index;
}

size_t BuildSyntheticEditInputs(
    size_t backspace_count,
    std::wstring_view chars,
    INPUT* out,
    size_t capacity,
    bool prefer_selection_replace) noexcept {
    if (!out) {
        return 0;
    }
    const size_t classic_required = (backspace_count + chars.size()) * 2;
    if (classic_required == 0) {
        return 0;
    }

    // Shift down, one Left per character being replaced, Shift up, then the
    // replacement: two extra records over the Backspace form.
    const bool selection_form =
        prefer_selection_replace && backspace_count > 0 && !chars.empty();
    const size_t selection_required = classic_required + 2;
    if (selection_form && selection_required <= capacity) {
        size_t index = 0;
        INPUT shift_down{};
        INPUT shift_up{};
        FillKeyInputPair(shift_down, shift_up, VK_SHIFT);
        out[index++] = shift_down;
        for (size_t i = 0; i < backspace_count; ++i) {
            FillKeyInputPair(out[index], out[index + 1], VK_LEFT);
            // Left is an extended key; without the flag lParam claims the
            // numeric keypad and a host that tells them apart moves nothing.
            out[index].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
            out[index + 1].ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
            index += 2;
        }
        out[index++] = shift_up;
        for (wchar_t ch : chars) {
            FillCharInputPair(out[index], out[index + 1], ch);
            index += 2;
        }
        return index;
    }

    if (classic_required > capacity) {
        return 0;
    }
    size_t index = 0;
    for (size_t i = 0; i < backspace_count; ++i) {
        FillKeyInputPair(out[index], out[index + 1], VK_BACK);
        index += 2;
    }
    for (wchar_t ch : chars) {
        FillCharInputPair(out[index], out[index + 1], ch);
        index += 2;
    }
    return index;
}

WaitingTextMerge MergeRewriteIntoWaitingText(
    std::wstring_view waiting,
    size_t backspace_count,
    std::wstring_view chars) {
    WaitingTextMerge merge;
    if (backspace_count <= waiting.size()) {
        merge.text.reserve(waiting.size() - backspace_count + chars.size());
        merge.text.append(waiting.substr(0, waiting.size() - backspace_count));
    } else {
        merge.backspaces = backspace_count - waiting.size();
        merge.text.reserve(chars.size());
    }
    merge.text.append(chars);
    return merge;
}

RevertEdit PlanRevertToKeys(std::wstring_view shown, std::wstring_view keys) {
    size_t common = 0;
    const size_t max_len = (std::min)(shown.size(), keys.size());
    while (common < max_len && shown[common] == keys[common]) {
        ++common;
    }
    RevertEdit edit;
    edit.backspaces = shown.size() - common;
    edit.text.assign(keys.substr(common));
    return edit;
}

bool ReadUnicodeTextBurst(
    const INPUT* records, size_t count, std::wstring& text) {
    SecureClearString(text);
    if (!records || count == 0 || count % 2 != 0) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        const KEYBDINPUT& key = records[i].ki;
        const bool up = (key.dwFlags & KEYEVENTF_KEYUP) != 0;
        if (records[i].type != INPUT_KEYBOARD || key.wVk != 0 ||
            (key.dwFlags & KEYEVENTF_UNICODE) == 0 || up != (i % 2 == 1)) {
            SecureClearString(text);
            return false;
        }
        if (!up) {
            text.push_back(static_cast<wchar_t>(key.wScan));
        }
    }
    return true;
}

EmulatorInputLane EmulatorLaneOfChar(wchar_t ch) noexcept {
    return ch < 0x80 ? EmulatorInputLane::Key : EmulatorInputLane::Text;
}

EmulatorInputLane EmulatorLaneOf(const INPUT& record) noexcept {
    if (record.type != INPUT_KEYBOARD) {
        return EmulatorInputLane::None;
    }
    if (record.ki.wVk == 0 && (record.ki.dwFlags & KEYEVENTF_UNICODE) != 0) {
        return EmulatorLaneOfChar(static_cast<wchar_t>(record.ki.wScan));
    }
    return EmulatorInputLane::Key;
}

size_t EmulatorSameLaneRunLength(const INPUT* records, size_t count) noexcept {
    if (!records || count == 0) {
        return 0;
    }
    EmulatorInputLane lane = EmulatorInputLane::None;
    for (size_t i = 0; i < count; ++i) {
        if ((records[i].ki.dwFlags & KEYEVENTF_KEYUP) != 0) {
            continue;
        }
        const EmulatorInputLane here = EmulatorLaneOf(records[i]);
        if (lane == EmulatorInputLane::None) {
            lane = here;
        } else if (here != lane) {
            return i;
        }
    }
    return count;
}

unsigned EmulatorGapBetween(
    EmulatorInputLane last,
    bool last_had_backspace,
    EmulatorInputLane next,
    unsigned backspace_gap,
    unsigned lane_gap) noexcept {
    if (last_had_backspace) {
        return backspace_gap;
    }
    if (last != EmulatorInputLane::None && next != EmulatorInputLane::None &&
        last != next) {
        return lane_gap;
    }
    return 0;
}

bool IsBackspaceBurst(const INPUT* records, size_t count) noexcept {
    if (!records || count == 0) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (records[i].type != INPUT_KEYBOARD || records[i].ki.wVk != VK_BACK) {
            return false;
        }
    }
    return true;
}

bool SendSyntheticEditBatch(
    size_t backspace_count,
    std::wstring_view chars,
    HWND target_hwnd,
    bool is_direct_post,
    bool prefer_selection_replace) {
    return DispatchSyntheticEdit(
               backspace_count, chars, target_hwnd, is_direct_post,
               prefer_selection_replace) == EditDispatchOutcome::Complete;
}

EditDispatchOutcome DispatchSyntheticEdit(
    size_t backspace_count,
    std::wstring_view chars,
    HWND target_hwnd,
    bool is_direct_post,
    bool prefer_selection_replace,
    EditDelivery* delivery) {
    if (backspace_count == 0 && chars.empty()) {
        return EditDispatchOutcome::Complete;
    }
    const auto note_all_delivered = [&] {
        if (delivery) {
            delivery->backspaces += backspace_count;
            delivery->chars += chars.size();
        }
    };

    // The direct-post path addresses one window queue, which already preserves
    // ordering, so keep dispatching message by message there.
    if (is_direct_post && target_hwnd) {
        for (size_t i = 0; i < backspace_count; ++i) {
            SendSyntheticNativeKey(VK_BACK, target_hwnd, true);
        }
        for (wchar_t ch : chars) {
            SendSyntheticUnicodeChar(ch, target_hwnd, true);
        }
        note_all_delivered();
        return EditDispatchOutcome::Complete;
    }

    // One SendInput call is what makes the edit atomic. Windows never
    // intersperses the events of a single array with real keystrokes, so the
    // host cannot see a half-applied backspace run even while the user keeps
    // typing. Oversized edits fall back to chunking, which no inline word
    // reaches in practice.
    // Oversized edits keep the Backspace form: chunking already splits them
    // across several SendInput calls, so the atomicity a selection buys is gone
    // either way, and no inline word reaches this size in practice.
    if ((backspace_count + chars.size()) * 2 + 2 > kMaxSyntheticEditInputs) {
        // What the test above lets through. A chunk any larger came straight
        // back here, over and over, until the stack ran out.
        constexpr size_t chunk = (kMaxSyntheticEditInputs - 2) / 2;
        bool all_sent = true;
        bool any_sent = false;
        const auto note = [&all_sent, &any_sent](EditDispatchOutcome outcome) {
            all_sent = all_sent && outcome == EditDispatchOutcome::Complete;
            any_sent = any_sent || outcome != EditDispatchOutcome::NothingSent;
        };
        size_t remaining = backspace_count;
        while (remaining > 0) {
            const size_t take = (std::min)(remaining, chunk);
            note(DispatchSyntheticEdit(
                take, std::wstring_view{}, target_hwnd, false, false,
                delivery));
            remaining -= take;
        }
        size_t offset = 0;
        while (offset < chars.size()) {
            const size_t take = (std::min)(chars.size() - offset, chunk);
            note(DispatchSyntheticEdit(
                0, chars.substr(offset, take), target_hwnd, false, false,
                delivery));
            offset += take;
        }
        if (all_sent) {
            return EditDispatchOutcome::Complete;
        }
        return any_sent ? EditDispatchOutcome::Partial
                        : EditDispatchOutcome::NothingSent;
    }

    INPUT inputs[kMaxSyntheticEditInputs]{};
    const size_t count = BuildSyntheticEditInputs(
        backspace_count, chars, inputs, kMaxSyntheticEditInputs,
        prefer_selection_replace);
    if (count == 0) {
        return EditDispatchOutcome::Complete;
    }
    const UINT sent = ::SendInput(
        static_cast<UINT>(count), inputs, sizeof(INPUT));
    if (sent >= count) {
        note_all_delivered();
    } else {
        const DWORD error = ::GetLastError();
        logger::LogFormat(
            logger::Level::Warning,
            L"SendSyntheticEditBatch sent %u of %zu inputs (backspaces=%zu, chars=%zu, error=%lu)",
            sent, count, backspace_count, chars.size(), error);
        // The selection form leaves Shift down when it stops before the
        // Lefts are done; any form can stop between a press and its release.
        ReleaseHalfSentKeys(inputs, sent);
        if (delivery) {
            for (size_t i = 0; i < sent; ++i) {
                const KEYBDINPUT& key = inputs[i].ki;
                if ((key.dwFlags & KEYEVENTF_KEYUP) != 0) {
                    continue;
                }
                if ((key.dwFlags & KEYEVENTF_UNICODE) != 0) {
                    ++delivery->chars;
                } else if (key.wVk == VK_BACK) {
                    ++delivery->backspaces;
                }
            }
        }
        // What callers read next is why the send stopped.
        ::SetLastError(error);
    }
    // Replacement text lives in wScan, so scrub the staging buffer.
    SecureZeroMemory(inputs, sizeof(inputs));
    return ClassifyEditDispatch(count, sent);
}

void SendSyntheticUnicodeChar(
    wchar_t ch,
    HWND target_hwnd,
    bool is_direct_post) {
    if (is_direct_post && target_hwnd) {
        SHORT vkState = ::VkKeyScanW(ch);
        UINT scanCode = 0;
        if (vkState != -1) {
            scanCode = ::MapVirtualKeyW(LOBYTE(vkState), MAPVK_VK_TO_VSC);
        }
        LPARAM charLParam = 1 | (scanCode << 16) | (1 << 28);
        ::PostMessageW(target_hwnd, WM_CHAR, ch, charLParam);
        return;
    }

    INPUT inputs[2]{};
    FillCharInputPair(inputs[0], inputs[1], ch);

    UINT sent = ::SendInput(2, inputs, sizeof(INPUT));
    if (sent != 2) {
        logger::LogFormat(logger::Level::Warning, L"SendSyntheticUnicodeChar sent %u of 2 inputs", sent);
        ReleaseHalfSentKeys(inputs, sent);
    }
    SecureZeroMemory(inputs, sizeof(inputs));
}

namespace {

// Mirrors exactly what ProcessFakeBackspaceChar computes, on a copy of the
// engine, so the caller can decide how to dispatch before any state moves.
struct PlannedEdit {
    size_t backspaces = 0;
    std::wstring new_chars;
    bool valid = false;
    PlannedEdit() = default;
    PlannedEdit(const PlannedEdit&) = default;
    PlannedEdit& operator=(const PlannedEdit&) = default;
    ~PlannedEdit() { SecureClearString(new_chars); }
};

PlannedEdit PlanFakeBackspaceEdit(
    const core::Engine& engine,
    wchar_t ch,
    size_t direct_inline_length) {
    PlannedEdit plan;
    if (ch == 0) {
        return plan;
    }
    core::Engine probe = engine;  // two short strings; cheap enough per key
    std::wstring old_display = probe.GetDisplayString();
    std::wstring display;
    const core::TextsZeroedOnExit erased_copies(old_display, display);
    const bool can_replace_previous = direct_inline_length > 0;
    if (!can_replace_previous) {
        probe.Clear();
        SecureClearString(old_display);
    }
    probe.ProcessKey(ch);
    display = probe.GetDisplayString();
    if (display.empty()) {
        return plan;
    }
    size_t common_len = 0;
    if (can_replace_previous) {
        const size_t max_len = (std::min)(old_display.length(), display.length());
        while (common_len < max_len &&
               old_display[common_len] == display[common_len]) {
            ++common_len;
        }
    }
    plan.backspaces = old_display.length() - common_len;
    plan.new_chars = display.substr(common_len);
    plan.valid = true;
    return plan;
}

} // namespace

PlannedEditShape PlanFakeBackspaceEditShape(
    const core::Engine& engine,
    wchar_t ch,
    size_t direct_inline_length) {
    PlannedEdit plan = PlanFakeBackspaceEdit(engine, ch, direct_inline_length);
    PlannedEditShape shape;
    shape.valid = plan.valid;
    shape.backspaces = plan.backspaces;
    shape.appended = plan.new_chars.length();
    // Clamped: a host/engine desync could otherwise underflow this size_t.
    const size_t kept = plan.backspaces >= direct_inline_length
        ? 0
        : direct_inline_length - plan.backspaces;
    shape.resulting_length = plan.valid ? kept + plan.new_chars.length() : 0;
    SecureClearString(plan.new_chars);
    return shape;
}

bool IsIdentityAppendEdit(
    const core::Engine& engine,
    wchar_t ch,
    size_t direct_inline_length) {
    const PlannedEdit plan =
        PlanFakeBackspaceEdit(engine, ch, direct_inline_length);
    return plan.valid && plan.backspaces == 0 &&
           plan.new_chars.length() == 1 && plan.new_chars[0] == ch;
}

bool ProcessFakeBackspaceChar(
    core::Engine& engine,
    wchar_t ch,
    size_t& direct_inline_length,
    HWND target_hwnd,
    bool is_direct_post,
    HostInputDispatch dispatch,
    EditDispatchObserver* observer,
    WORD identity_replay_virtual_key,
    bool prefer_selection_replace) {
    if (ch == 0) {
        return false;
    }

    std::wstring old_display = engine.GetDisplayString();
    const bool can_replace_previous = direct_inline_length > 0;

    if (!can_replace_previous) {
        engine.Clear();
        direct_inline_length = 0;
        SecureClearString(old_display);
    }

    engine.ProcessKey(ch);
    std::wstring display = engine.GetDisplayString();
    if (display.empty()) {
        SecureClearString(display);
        SecureClearString(old_display);
        return false;
    }

    size_t common_len = 0;
    if (can_replace_previous) {
        size_t max_len = (std::min)(old_display.length(), display.length());
        while (common_len < max_len && old_display[common_len] == display[common_len]) {
            common_len++;
        }
    }

    size_t backspaces_to_send = old_display.length() - common_len;
    std::wstring new_chars = display.substr(common_len);
    EditDispatchOutcome outcome = EditDispatchOutcome::Complete;
    if (dispatch != HostInputDispatch::SuppressForTesting) {
        const bool refuse = dispatch == HostInputDispatch::RefuseForTesting;
        const bool identity_append =
            identity_replay_virtual_key != 0 && backspaces_to_send == 0 &&
            new_chars.length() == 1 && new_chars[0] == ch;
        // Arm before dispatching: the host may route the injected keys back
        // into this service before the dispatch call even returns.
        if (identity_append) {
            const bool taken_over =
                observer && observer->OnBeforeSyntheticNativeKey(
                                identity_replay_virtual_key);
            if (!taken_over) {
                outcome = refuse
                    ? EditDispatchOutcome::NothingSent
                    : SendSyntheticNativeKey(
                          identity_replay_virtual_key, target_hwnd,
                          is_direct_post);
                if (outcome == EditDispatchOutcome::NothingSent && observer) {
                    observer->OnSyntheticNativeKeyNotSent(
                        identity_replay_virtual_key);
                }
            }
        } else {
            const bool taken_over =
                observer && observer->OnBeforeSyntheticEdit(
                                backspaces_to_send, new_chars);
            if (!taken_over) {
                outcome = refuse
                    ? EditDispatchOutcome::NothingSent
                    : DispatchSyntheticEdit(
                          backspaces_to_send, new_chars, target_hwnd,
                          is_direct_post, prefer_selection_replace);
                if (outcome == EditDispatchOutcome::NothingSent && observer) {
                    observer->OnSyntheticEditNotSent(
                        backspaces_to_send, new_chars);
                }
            }
        }
    }

    // Nothing reached the host, so on screen the key did nothing: the caller
    // hands it on to be typed as it is. Reported as handled, it was lost, and
    // the word went on here while the screen kept the old one.
    const bool sent = outcome != EditDispatchOutcome::NothingSent;
    if (sent) {
        direct_inline_length = display.length();
    }
    SecureClearString(new_chars);
    SecureClearString(display);
    SecureClearString(old_display);
    return sent;
}

bool ProcessFakeBackspaceBackspace(
    core::Engine& engine,
    size_t& direct_inline_length,
    HWND target_hwnd,
    bool is_direct_post,
    HostInputDispatch dispatch,
    EditDispatchObserver* observer,
    bool prefer_selection_replace) {
    if (direct_inline_length == 0) {
        return false;
    }

    std::wstring old_display = engine.GetDisplayString();

    engine.BackspaceDisplayChar();
    std::wstring raw = engine.GetRawString();
    std::wstring display = engine.GetDisplayString();

    size_t common_len = 0;
    size_t max_len = (std::min)(old_display.length(), display.length());
    while (common_len < max_len && old_display[common_len] == display[common_len]) {
        common_len++;
    }

    size_t backspaces_to_send = old_display.length() - common_len;
    std::wstring new_chars = display.substr(common_len);
    EditDispatchOutcome outcome = EditDispatchOutcome::Complete;
    if (dispatch != HostInputDispatch::SuppressForTesting) {
        // Arm before dispatching: the host may route the injected keys back
        // into this service before DispatchSyntheticEdit even returns.
        const bool taken_over =
            observer && observer->OnBeforeSyntheticEdit(
                            backspaces_to_send, new_chars);
        if (!taken_over) {
            outcome = dispatch == HostInputDispatch::RefuseForTesting
                ? EditDispatchOutcome::NothingSent
                : DispatchSyntheticEdit(
                      backspaces_to_send, new_chars, target_hwnd,
                      is_direct_post, prefer_selection_replace);
            if (outcome == EditDispatchOutcome::NothingSent && observer) {
                observer->OnSyntheticEditNotSent(backspaces_to_send, new_chars);
            }
        }
    }

    const bool sent = outcome != EditDispatchOutcome::NothingSent;
    if (sent) {
        if (raw.empty() || display.empty()) {
            direct_inline_length = 0;
        } else {
            direct_inline_length = display.length();
        }
    }

    SecureClearString(new_chars);
    SecureClearString(old_display);
    SecureClearString(raw);
    SecureClearString(display);
    // As for a character: the Backspace goes to the host as it is, and takes
    // off the character the user meant it for.
    return sent;
}

} // namespace vn_ime::fake_backspace
