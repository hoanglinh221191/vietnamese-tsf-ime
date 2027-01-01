#include <iostream>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <cassert>
#include <chrono>
#include <utility>
#include <vector>
#include <thread>
#include <future>
#include <atomic>
#include <windows.h>
#include <msctf.h>
#include "engine.hpp"
#include "free_typing_repair.hpp"
#include "rules.hpp"
#include "speller.hpp"
#include "speller_data.hpp"
#include "english_lexicon_generated.hpp"
#include "config.hpp"
#include "tray_ipc.hpp"
#include "shorthand_reload.hpp"
#include "shorthand_template.hpp"
#include "commit_undo.hpp"
#include "commit_transform.hpp"
#include "fuzzy_input.hpp"
#include "dialog_layout.hpp"
#include "browser_interaction.hpp"
#include "hotkey_toggle_state.hpp"
#include "scintilla_text.hpp"
#include "tray_glyph.hpp"
#include "tray_click_state.hpp"
#include "direct_app_mode.hpp"
#include "global_hotkey_state.hpp"
#include "word_inline_policy.hpp"
#include "key_translation.hpp"
#include "fake_backspace_handler.hpp"
#include "password_context_policy.hpp"
#include "auto_capitalize_context.hpp"
#include "key_dispatch_policy.hpp"
#include "uia_text.hpp"
#include "automatic_profile_restore_tests.hpp"
#include "tray_config_cache_tests.hpp"

using namespace vn_ime::core;

int g_tests_passed = 0;
int g_tests_failed = 0;

std::string to_utf8(const std::wstring& wstr) {
    if (wstr.empty()) return "";
    int size_needed = WideCharToMultiByte(CP_UTF8, 0, &wstr[0], (int)wstr.size(), NULL, 0, NULL, NULL);
    std::string strTo(size_needed, 0);
    WideCharToMultiByte(CP_UTF8, 0, &wstr[0], (int)wstr.size(), &strTo[0], size_needed, NULL, NULL);
    return strTo;
}

void assert_eq(const std::wstring& actual, const std::wstring& expected, const std::string& test_name) {
    if (actual == expected) {
        std::cout << "  [PASS] " << test_name << ": " << to_utf8(actual) << std::endl;
        g_tests_passed++;
    } else {
        std::cout << "  [FAIL] " << test_name
                  << ": expected \"" << to_utf8(expected) << "\", got \"" << to_utf8(actual) << "\"" << std::endl;
        g_tests_failed++;
    }
}

void assert_true(bool condition, const std::string& test_name);

void type_string(Engine& engine, std::wstring_view keys) {
    for (wchar_t c : keys) {
        engine.ProcessKey(c);
    }
}

void assert_engine_output(InputMethod method, std::wstring_view keys, const std::wstring& expected, const std::string& test_name) {
    Engine engine(method);
    type_string(engine, keys);
    assert_eq(engine.GetDisplayString(), expected, test_name);
}

std::wstring type_text_committing_on_spaces(InputMethod method, std::wstring_view keys) {
    Engine engine(method);
    std::wstring output;

    for (wchar_t c : keys) {
        if (c == L' ') {
            output += engine.GetDisplayString();
            output.push_back(L' ');
            engine.Clear();
        } else {
            engine.ProcessKey(c);
        }
    }

    output += engine.GetDisplayString();
    return output;
}

void test_telex_tones() {
    std::cout << "\nRunning test_telex_tones..." << std::endl;
    Engine engine(InputMethod::Telex);

    // hoáng (sắc)
    engine.Clear();
    type_string(engine, L"hoangs");
    assert_eq(engine.GetDisplayString(), L"hoáng", "hoang + s -> hoáng");

    // hoàng (huyền)
    engine.Clear();
    type_string(engine, L"hoangf");
    assert_eq(engine.GetDisplayString(), L"hoàng", "hoang + f -> hoàng");

    // hoảng (hỏi)
    engine.Clear();
    type_string(engine, L"hoangr");
    assert_eq(engine.GetDisplayString(), L"hoảng", "hoang + r -> hoảng");

    // hoãng (ngã)
    engine.Clear();
    type_string(engine, L"hoangx");
    assert_eq(engine.GetDisplayString(), L"hoãng", "hoang + x -> hoãng");

    // hoạng (nặng)
    engine.Clear();
    type_string(engine, L"hoangj");
    assert_eq(engine.GetDisplayString(), L"hoạng", "hoang + j -> hoạng");

    // hoang (remove tone)
    engine.Clear();
    type_string(engine, L"hoangs");
    engine.ProcessKey(L'z');
    assert_eq(engine.GetDisplayString(), L"hoang", "hoangs + z -> hoang");

}

void test_telex_modifications() {
    std::cout << "\nRunning test_telex_modifications..." << std::endl;
    Engine engine(InputMethod::Telex);

    // a + a -> â
    engine.Clear();
    type_string(engine, L"aa");
    assert_eq(engine.GetDisplayString(), L"â", "a + a -> â");

    // e + e -> ê
    engine.Clear();
    type_string(engine, L"ee");
    assert_eq(engine.GetDisplayString(), L"ê", "e + e -> ê");

    // o + o -> ô
    engine.Clear();
    type_string(engine, L"oo");
    assert_eq(engine.GetDisplayString(), L"ô", "o + o -> ô");

    // d + d -> đ
    engine.Clear();
    type_string(engine, L"dd");
    assert_eq(engine.GetDisplayString(), L"đ", "d + d -> đ");

    // A lone w is ư in Telex, as it is in every Telex people learn on: "wf"
    // is ừ. It used to stay a w, which left ừ, ưa, ước and ướt untypable that
    // way. Simple Telex is where a lone w stays a w - see
    // test_standalone_w_is_u_horn.
    engine.Clear();
    type_string(engine, L"w");
    assert_eq(engine.GetDisplayString(), L"ư", "single w is u-horn in Telex");

    // uw -> ư
    engine.Clear();
    type_string(engine, L"uw");
    assert_eq(engine.GetDisplayString(), L"ư", "uw -> ư");

    // uow -> ươ
    engine.Clear();
    type_string(engine, L"uow");
    assert_eq(engine.GetDisplayString(), L"ươ", "uow -> ươ");

    // tuyee + t + s -> tuyết
    engine.Clear();
    type_string(engine, L"tuyeets");
    assert_eq(engine.GetDisplayString(), L"tuyết", "tuyeets -> tuyết");

    // duong -> đường
    // Test typing order dduwongf (u and o horn typed via w after u)
    engine.Clear();
    type_string(engine, L"dduwongf");
    assert_eq(engine.GetDisplayString(), L"đường", "dduwongf -> đường");

    // Test typing order dduongwf (horn typed at the end of the vowel group)
    engine.Clear();
    type_string(engine, L"dduongwf");
    assert_eq(engine.GetDisplayString(), L"đường", "dduongwf -> đường");

    engine.Clear();
    type_string(engine, L"huuw");
    assert_eq(engine.GetDisplayString(), L"h\u01B0u", "huuw -> huu with first-u horn");

    engine.Clear();
    type_string(engine, L"buouw");
    assert_eq(engine.GetDisplayString(), L"b\u01B0\u01A1u", "buouw -> buou with horn pair");

    engine.Clear();
    type_string(engine, L"quowr");
    assert_eq(engine.GetDisplayString(), L"qu\u1EDF", "quowr -> quo with horn, qu glide unchanged");

    engine.Clear();
    type_string(engine, L"quawn");
    assert_eq(engine.GetDisplayString(), L"qu\u0103n", "quawn -> quan with early breve");

    engine.Clear();
    type_string(engine, L"queen");
    assert_eq(engine.GetDisplayString(), L"qu\u00EAn", "queen -> quen with circumflex");

    // Free-position modifier coverage: shape key before later vowels or codas.
    engine.Clear();
    type_string(engine, L"tuwngf");
    assert_eq(engine.GetDisplayString(), L"t\u1EEBng", "tuwngf -> tung with early horn");

    engine.Clear();
    type_string(engine, L"chawn");
    assert_eq(engine.GetDisplayString(), L"ch\u0103n", "chawn -> chan with early breve");

    engine.Clear();
    type_string(engine, L"thuwa");
    assert_eq(engine.GetDisplayString(), L"th\u01B0a", "thuwa -> thua with early horn");

    engine.Clear();
    type_string(engine, L"cuwoif");
    assert_eq(engine.GetDisplayString(), L"c\u01B0\u1EDDi", "cuwoif -> cuoi with early horn");

    engine.Clear();
    type_string(engine, L"giuwa");
    assert_eq(engine.GetDisplayString(), L"gi\u01B0a", "giuwa -> giua preview with early horn");

    engine.Clear();
    type_string(engine, L"gieeu");
    assert_eq(engine.GetDisplayString(), L"gi\u00EAu", "gieeu -> gieu keeps i in the vowel group");

    engine.Clear();
    type_string(engine, L"giuwax");
    assert_eq(engine.GetDisplayString(), L"gi\u1EEFa", "giuwax -> giua with early horn");

    engine.Clear();
    type_string(engine, L"buowu");
    assert_eq(engine.GetDisplayString(), L"b\u01B0\u01A1u", "buowu -> buou with embedded horn");

    engine.Clear();
    type_string(engine, L"nguwoif");
    assert_eq(engine.GetDisplayString(), L"ng\u01B0\u1EDDi", "nguwoif -> nguoi with early horn");

    // Post-rhyme modifier coverage: shape key after the vowel group or coda.
    engine.Clear();
    type_string(engine, L"tungwf");
    assert_eq(engine.GetDisplayString(), L"t\u1EEBng", "tungwf -> tung with horn after coda");

    engine.Clear();
    type_string(engine, L"chanw");
    assert_eq(engine.GetDisplayString(), L"ch\u0103n", "chanw -> chan with breve after coda");

    engine.Clear();
    type_string(engine, L"thuaw");
    assert_eq(engine.GetDisplayString(), L"th\u01B0a", "thuaw -> thua with horn after vowel group");

    engine.Clear();
    type_string(engine, L"cuoiwf");
    assert_eq(engine.GetDisplayString(), L"c\u01B0\u1EDDi", "cuoiwf -> cuoi with horn after vowel group");

    engine.Clear();
    type_string(engine, L"giuawx");
    assert_eq(engine.GetDisplayString(), L"gi\u1EEFa", "giuawx -> giua with horn after vowel group");

    engine.Clear();
    type_string(engine, L"buouw");
    assert_eq(engine.GetDisplayString(), L"b\u01B0\u01A1u", "buouw -> buou with horn after vowel group");

    engine.Clear();
    type_string(engine, L"nguoiwf");
    assert_eq(engine.GetDisplayString(), L"ng\u01B0\u1EDDi", "nguoiwf -> nguoi with horn after vowel group");

    engine.Clear();
    type_string(engine, L"tuyeen");
    assert_eq(engine.GetDisplayString(), L"tuy\u00EAn", "tuyeen -> tuyen with circumflex after vowel group");

    // Free-position tone coverage: tone before later letters or before shape.
    engine.Clear();
    type_string(engine, L"tufngw");
    assert_eq(engine.GetDisplayString(), L"t\u1EEBng", "tufngw -> tung with early tone and late horn");

    engine.Clear();
    type_string(engine, L"hofang");
    assert_eq(engine.GetDisplayString(), L"ho\u00E0ng", "hofang -> hoang with early tone");

    engine.Clear();
    type_string(engine, L"gixuaw");
    assert_eq(engine.GetDisplayString(), L"gi\u1EEFa", "gixuaw -> giua with early tone and late horn");

    engine.Clear();
    type_string(engine, L"ngufoiw");
    assert_eq(engine.GetDisplayString(), L"ng\u01B0\u1EDDi", "ngufoiw -> nguoi with early tone and late horn");

    engine.Clear();
    type_string(engine, L"thuowr");
    assert_eq(engine.GetDisplayString(), L"thu\u1EDF", "thuowr -> thuở, not thửơ");

    engine.Clear();
    type_string(engine, L"thuwor");
    assert_eq(engine.GetDisplayString(), L"thu\u1EDF", "thuwor -> thuở, not thửơ");

    // Free-style modifications
    engine.Clear();
    type_string(engine, L"vietje");
    assert_eq(engine.GetDisplayString(), L"việt", "vietje -> việt");

    engine.Clear();
    type_string(engine, L"vietes");
    assert_eq(engine.GetDisplayString(), L"vi\u1EBFt", "vietes -> viet acute");

    engine.Clear();
    type_string(engine, L"kieemr");
    assert_eq(engine.GetDisplayString(), L"ki\u1EC3m", "kieemr -> kiem hook");

    engine.Clear();
    type_string(engine, L"kireem");
    assert_eq(engine.GetDisplayString(), L"ki\u1EC3m", "kireem -> kiem hook with early tone");

    engine.Clear();
    type_string(engine, L"Kireem");
    assert_eq(engine.GetDisplayString(), L"Ki\u1EC3m", "Kireem -> Kiem hook with early tone");

    engine.Clear();
    type_string(engine, L"ddere");
    assert_eq(engine.GetDisplayString(), L"để", "ddere -> để");
}

void test_vni() {
    std::cout << "\nRunning test_vni..." << std::endl;
    Engine engine(InputMethod::VNI);

    // hoang + 2 -> hoàng
    engine.Clear();
    type_string(engine, L"hoang2");
    assert_eq(engine.GetDisplayString(), L"hoàng", "hoang + 2 -> hoàng");

    // tuyet + 6 + 1 -> tuyết
    engine.Clear();
    type_string(engine, L"tuyet61");
    assert_eq(engine.GetDisplayString(), L"tuyết", "tuyet + 6 + 1 -> tuyết");

    // d + 9 -> đ
    engine.Clear();
    type_string(engine, L"d9");
    assert_eq(engine.GetDisplayString(), L"đ", "d + 9 -> đ");

    // d + 9 + u + o + n + g + 7 + 2 -> đường
    engine.Clear();
    type_string(engine, L"d9uong72");
    assert_eq(engine.GetDisplayString(), L"đường", "d9uong72 -> đường");

    engine.Clear();
    type_string(engine, L"huu7");
    assert_eq(engine.GetDisplayString(), L"h\u01B0u", "huu7 -> huu with first-u horn");

    engine.Clear();
    type_string(engine, L"buou7");
    assert_eq(engine.GetDisplayString(), L"b\u01B0\u01A1u", "buou7 -> buou with horn pair");

    engine.Clear();
    type_string(engine, L"muoi72");
    assert_eq(engine.GetDisplayString(), L"m\u01B0\u1EDDi", "muoi72 -> muoi with horn pair and grave");

    engine.Clear();
    type_string(engine, L"quo73");
    assert_eq(engine.GetDisplayString(), L"qu\u1EDF", "quo73 -> quo with horn, qu glide unchanged");

    engine.Clear();
    type_string(engine, L"qua8n");
    assert_eq(engine.GetDisplayString(), L"qu\u0103n", "qua8n -> quan with early breve");

    engine.Clear();
    type_string(engine, L"que6n");
    assert_eq(engine.GetDisplayString(), L"qu\u00EAn", "que6n -> quen with circumflex");

    // Free-position modifier coverage: shape digit before later vowels or codas.
    engine.Clear();
    type_string(engine, L"tu7ng2");
    assert_eq(engine.GetDisplayString(), L"t\u1EEBng", "tu7ng2 -> tung with early horn");

    engine.Clear();
    type_string(engine, L"cha8n");
    assert_eq(engine.GetDisplayString(), L"ch\u0103n", "cha8n -> chan with early breve");

    engine.Clear();
    type_string(engine, L"thu7a");
    assert_eq(engine.GetDisplayString(), L"th\u01B0a", "thu7a -> thua with early horn");

    engine.Clear();
    type_string(engine, L"cu7oi2");
    assert_eq(engine.GetDisplayString(), L"c\u01B0\u1EDDi", "cu7oi2 -> cuoi with early horn");

    engine.Clear();
    type_string(engine, L"giu7a");
    assert_eq(engine.GetDisplayString(), L"gi\u01B0a", "giu7a -> giua preview with early horn");

    engine.Clear();
    type_string(engine, L"gieu6");
    assert_eq(engine.GetDisplayString(), L"gi\u00EAu", "gieu6 -> gieu keeps i in the vowel group");

    engine.Clear();
    type_string(engine, L"giu7a4");
    assert_eq(engine.GetDisplayString(), L"gi\u1EEFa", "giu7a4 -> giua with early horn");

    engine.Clear();
    type_string(engine, L"buo7u");
    assert_eq(engine.GetDisplayString(), L"b\u01B0\u01A1u", "buo7u -> buou with embedded horn");

    engine.Clear();
    type_string(engine, L"ngu7oi2");
    assert_eq(engine.GetDisplayString(), L"ng\u01B0\u1EDDi", "ngu7oi2 -> nguoi with early horn");

    engine.Clear();
    type_string(engine, L"tuye6n1");
    assert_eq(engine.GetDisplayString(), L"tuy\u1EBFn", "tuye6n1 -> tuyen with early circumflex");

    // Post-rhyme modifier coverage: shape digit after the vowel group or coda.
    engine.Clear();
    type_string(engine, L"tung72");
    assert_eq(engine.GetDisplayString(), L"t\u1EEBng", "tung72 -> tung with horn after coda");

    engine.Clear();
    type_string(engine, L"chan8");
    assert_eq(engine.GetDisplayString(), L"ch\u0103n", "chan8 -> chan with breve after coda");

    engine.Clear();
    type_string(engine, L"thua7");
    assert_eq(engine.GetDisplayString(), L"th\u01B0a", "thua7 -> thua with horn after vowel group");

    engine.Clear();
    type_string(engine, L"cuoi72");
    assert_eq(engine.GetDisplayString(), L"c\u01B0\u1EDDi", "cuoi72 -> cuoi with horn after vowel group");

    engine.Clear();
    type_string(engine, L"giua74");
    assert_eq(engine.GetDisplayString(), L"gi\u1EEFa", "giua74 -> giua with horn after vowel group");

    engine.Clear();
    type_string(engine, L"buou7");
    assert_eq(engine.GetDisplayString(), L"b\u01B0\u01A1u", "buou7 -> buou with horn after vowel group");

    engine.Clear();
    type_string(engine, L"nguoi72");
    assert_eq(engine.GetDisplayString(), L"ng\u01B0\u1EDDi", "nguoi72 -> nguoi with horn after vowel group");

    engine.Clear();
    type_string(engine, L"tuyen61");
    assert_eq(engine.GetDisplayString(), L"tuy\u1EBFn", "tuyen61 -> tuyen with circumflex after vowel group");

    // Free-position tone coverage: tone before later letters or before shape.
    engine.Clear();
    type_string(engine, L"tu2ng7");
    assert_eq(engine.GetDisplayString(), L"t\u1EEBng", "tu2ng7 -> tung with early tone and late horn");

    engine.Clear();
    type_string(engine, L"ho2ang");
    assert_eq(engine.GetDisplayString(), L"ho\u00E0ng", "ho2ang -> hoang with early tone");

    engine.Clear();
    type_string(engine, L"gi4ua7");
    assert_eq(engine.GetDisplayString(), L"gi\u1EEFa", "gi4ua7 -> giua with early tone and late horn");

    engine.Clear();
    type_string(engine, L"ngu2oi7");
    assert_eq(engine.GetDisplayString(), L"ng\u01B0\u1EDDi", "ngu2oi7 -> nguoi with early tone and late horn");

    // roi62 -> rồi (free-style modifier circumflex + tone)
    engine.Clear();
    type_string(engine, L"roi62");
    assert_eq(engine.GetDisplayString(), L"rồi", "roi62 -> rồi");

    // dong9 -> đong
    engine.Clear();
    type_string(engine, L"dong9");
    assert_eq(engine.GetDisplayString(), L"đong", "dong9 -> đong");

    // dong69 -> đông (free-style d-bar + circumflex)
    engine.Clear();
    type_string(engine, L"dong69");
    assert_eq(engine.GetDisplayString(), L"đông", "dong69 -> đông");

    // d9ong6 -> đông
    engine.Clear();
    type_string(engine, L"d9ong6");
    assert_eq(engine.GetDisplayString(), L"đông", "d9ong6 -> đông");

    // a68 -> ă (override circumflex with breve)
    engine.Clear();
    type_string(engine, L"a68");
    assert_eq(engine.GetDisplayString(), L"ă", "a68 -> ă");

    // a86 -> â (override breve with circumflex)
    engine.Clear();
    type_string(engine, L"a86");
    assert_eq(engine.GetDisplayString(), L"â", "a86 -> â");

    // Free-position tone improvements: tone before vowel group
    // tr2o -> trò
    engine.Clear();
    type_string(engine, L"tr2o");
    assert_eq(engine.GetDisplayString(), L"trò", "tr2o -> trò");

    // ch1o -> chó
    engine.Clear();
    type_string(engine, L"ch1o");
    assert_eq(engine.GetDisplayString(), L"chó", "ch1o -> chó");

    // tr1 -> tr1, then tr1o -> tró
    engine.Clear();
    type_string(engine, L"tr1");
    assert_eq(engine.GetDisplayString(), L"tr1", "tr1 -> tr1 (no vowel, literal)");
    type_string(engine, L"o");
    assert_eq(engine.GetDisplayString(), L"tró", "tr1o -> tró (vowel typed after tone)");

    // 123 -> 123
    engine.Clear();
    type_string(engine, L"123");
    assert_eq(engine.GetDisplayString(), L"123", "123 -> 123");

    // 2a -> 2a
    engine.Clear();
    type_string(engine, L"2a");
    assert_eq(engine.GetDisplayString(), L"2a", "2a -> 2a");

    // VNI double modification escape sequence tests
    // u77 -> u7
    engine.Clear();
    type_string(engine, L"u77");
    assert_eq(engine.GetDisplayString(), L"u7", "u77 -> u7");

    // a88 -> a8
    engine.Clear();
    type_string(engine, L"a88");
    assert_eq(engine.GetDisplayString(), L"a8", "a88 -> a8");

    // a66 -> a6
    engine.Clear();
    type_string(engine, L"a66");
    assert_eq(engine.GetDisplayString(), L"a6", "a66 -> a6");

    // d99 -> d9
    engine.Clear();
    type_string(engine, L"d99");
    assert_eq(engine.GetDisplayString(), L"d9", "d99 -> d9");

    // u777 -> ư7
    engine.Clear();
    type_string(engine, L"u777");
    assert_eq(engine.GetDisplayString(), L"ư7", "u777 -> ư7");

    // a888 -> ă8
    engine.Clear();
    type_string(engine, L"a888");
    assert_eq(engine.GetDisplayString(), L"ă8", "a888 -> ă8");

    // d999 -> đ9
    engine.Clear();
    type_string(engine, L"d999");
    assert_eq(engine.GetDisplayString(), L"đ9", "d999 -> đ9");

    // e110 -> e10
    engine.Clear();
    type_string(engine, L"e110");
    assert_eq(engine.GetDisplayString(), L"e10", "e110 -> e10");

    // e1107 -> e107
    engine.Clear();
    type_string(engine, L"e1107");
    assert_eq(engine.GetDisplayString(), L"e107", "e1107 -> e107");

    // u770 -> u70
    engine.Clear();
    type_string(engine, L"u770");
    assert_eq(engine.GetDisplayString(), L"u70", "u770 -> u70");
}

void test_backspace_undo() {
    std::cout << "\nRunning test_backspace_undo..." << std::endl;
    Engine engine(InputMethod::Telex);

    // Raw backspace keeps the old engine behavior for low-level callers.
    engine.Clear();
    type_string(engine, L"hoangs");
    assert_eq(engine.GetDisplayString(), L"hoáng", "Pre-backspace: hoáng");
    
    engine.Backspace();
    assert_eq(engine.GetDisplayString(), L"hoang", "Backspace once -> hoang");

    engine.Backspace();
    assert_eq(engine.GetDisplayString(), L"hoan", "Backspace twice -> hoan");

    // IME backspace deletes the displayed character, including its accent.
    engine.Clear();
    type_string(engine, L"hoangs");
    assert_eq(engine.GetDisplayString(), L"hoáng", "Pre-display-backspace: hoáng");

    engine.BackspaceDisplayChar();
    assert_eq(engine.GetDisplayString(), L"hoán", "Display backspace once -> hoán");

    engine.BackspaceDisplayChar();
    // With the n gone the mark has nothing after it, so it moves to the a in
    // the default new-style placement - see test_tone_placement_style.
    assert_eq(engine.GetDisplayString(), L"hoá", "Display backspace twice -> hoá");

    engine.Clear();
    type_string(engine, L"as");
    assert_eq(engine.GetDisplayString(), L"á", "Pre-display-backspace: á");

    engine.BackspaceDisplayChar();
    assert_eq(engine.GetDisplayString(), L"", "Display backspace removes accented single char");
}

void test_telex_escapes() {
    std::cout << "\nRunning test_telex_escapes..." << std::endl;
    Engine engine(InputMethod::Telex);

    // a + s + s -> as
    engine.Clear();
    type_string(engine, L"ass");
    assert_eq(engine.GetDisplayString(), L"as", "a + s + s -> as");

    // hoang + f + f -> hoangf
    engine.Clear();
    type_string(engine, L"hoangff");
    assert_eq(engine.GetDisplayString(), L"hoangf", "hoang + f + f -> hoangf");

    // The second s takes back the tone the first one put on - but "tesla" is
    // on screen as its keys by then, the tone was never shown, and taking it
    // back cost the word a letter: "teslas" read "telas".
    for (const auto& [keys, expected] :
         {std::pair<std::wstring_view, std::wstring_view>{L"teslas", L"teslas"},
          {L"Teslas", L"Teslas"},
          {L"aardvark", L"aardvark"},
          {L"arbor", L"arbor"},
          {L"abrasives", L"abrasives"}}) {
        engine.Clear();
        type_string(engine, std::wstring(keys));
        assert_eq(engine.GetDisplayString(), std::wstring(expected),
                  "A mark key repeated after the word showed its keys is a letter");
    }
    // A mark that was on screen is still taken back by its key.
    for (const auto& [keys, expected] :
         {std::pair<std::wstring_view, std::wstring_view>{L"tess", L"tes"},
          {L"toanss", L"toans"},
          {L"tieengss", L"tiêngs"}}) {
        engine.Clear();
        type_string(engine, std::wstring(keys));
        assert_eq(engine.GetDisplayString(), std::wstring(expected),
                  "A mark key repeated on a word showing the mark takes it back");
    }
}

void test_english_bypass() {
    std::cout << "\nRunning test_english_bypass..." << std::endl;
    Engine engine(InputMethod::Telex);

    // github -> github (invalid Vietnamese, contains g-i-t-h-u-b)
    engine.Clear();
    type_string(engine, L"github");
    assert_eq(engine.GetDisplayString(), L"github", "github -> github (bypass)");

    // win -> win (contains w, not a Vietnamese word)
    engine.Clear();
    type_string(engine, L"win");
    assert_eq(engine.GetDisplayString(), L"win", "win -> win (bypass)");

    // param -> param
    engine.Clear();
    type_string(engine, L"param");
    assert_eq(engine.GetDisplayString(), L"param", "param -> param (bypass)");
}

void test_speller_corrections() {
    std::cout << "\nRunning test_speller_corrections..." << std::endl;
    Engine engine(InputMethod::Telex);

    // IsInDictionary check directly
    bool is_sorted = true;
    for (size_t i = 1; i < vn_ime::core::speller::DICTIONARY_SIZE; ++i) {
        if (!(vn_ime::core::speller::DICTIONARY[i-1] <
              vn_ime::core::speller::DICTIONARY[i])) {
            std::cout << "Dictionary NOT sorted at index " << i << ": " 
                      << to_utf8(std::wstring(vn_ime::core::speller::DICTIONARY[i-1])) << " > " 
                      << to_utf8(std::wstring(vn_ime::core::speller::DICTIONARY[i])) << std::endl;
            is_sorted = false;
            break;
        }
    }
    if (is_sorted) {
        std::cout << "  [PASS] DICTIONARY is sorted and unique" << std::endl;
        g_tests_passed++;
    } else {
        std::cout << "  [FAIL] DICTIONARY is NOT sorted and unique!" << std::endl;
        g_tests_failed++;
    }

    // The edit-distance rule holds one flattened copy of every entry, and sizes
    // each of them for the longest syllable there is - seven characters, which
    // is "nghiêng". A longer entry would be left out of that rule rather than
    // overflow it, silently, so the bound is asserted here instead.
    {
        size_t longest = 0;
        for (size_t i = 0; i < vn_ime::core::speller::DICTIONARY_SIZE; ++i) {
            longest = (std::max)(longest,
                                 vn_ime::core::speller::DICTIONARY[i].length());
        }
        assert_true(longest <= 7,
                    "no dictionary syllable is longer than seven characters");
    }

    bool is_viet = vn_ime::core::speller::IsInDictionary(L"việt");
    bool is_eng = vn_ime::core::speller::IsInDictionary(L"github");
    if (is_viet && !is_eng) {
        std::cout << "  [PASS] IsInDictionary check: 'việt' is true, 'github' is false" << std::endl;
        g_tests_passed++;
    } else {
        std::cout << "  [FAIL] IsInDictionary check" << std::endl;
        g_tests_failed++;
    }

    assert_true(speller::IsInDictionary(L"alo") &&
                    speller::IsInDictionary(L"lao"),
                "Vietnamese dictionary contains both alo and lao");

    bool alo_preserved = true;
    for (const InputMethod method : {
             InputMethod::Telex,
             InputMethod::SimpleTelex,
             InputMethod::VNI}) {
        for (const CorrectionLevel correction : {
                 CorrectionLevel::Normal,
                 CorrectionLevel::Advanced,
                 CorrectionLevel::Experimental}) {
            for (const EnglishProtectionLevel bilingual_level : {
                     EnglishProtectionLevel::Off,
                     EnglishProtectionLevel::Balanced,
                     EnglishProtectionLevel::EnglishFirst}) {
                for (const std::wstring_view input : {L"alo", L"Alo"}) {
                    Engine alo_engine(method);
                    alo_engine.SetCorrectionLevel(correction);
                    alo_engine.SetEnglishProtectionLevel(bilingual_level);
                    type_string(alo_engine, input);
                    if (alo_engine.GetDisplayString() != input) {
                        alo_preserved = false;
                    }
                }
            }
        }
    }
    assert_true(alo_preserved,
                "alo remains Vietnamese in every method, correction and bilingual mode");

    // 1. Tone shifting / correction: hòa -> hoà
    engine.Clear();
    type_string(engine, L"hoaf"); // default engine output will be "hòa" (no final consonant, tone on o)
    assert_eq(engine.GetDisplayString(), L"hoà", "hoaf -> hoà (tone shift to matching dictionary syllable)");

    // 2. Typo correction: thuyes -> thuyết
    engine.Clear();
    type_string(engine, L"thuyes");
    assert_eq(engine.GetDisplayString(), L"thuyết", "thuyes -> thuyết (missing t correction)");

    engine.Clear();
    type_string(engine, L"vies");
    assert_eq(engine.GetDisplayString(), L"viết", "vies -> viết (missing t correction)");

    engine.Clear();
    type_string(engine, L"khuyes");
    assert_eq(engine.GetDisplayString(), L"khuyết", "khuyes -> khuyết (generalized suffix missing t correction)");

    engine.Clear();
    type_string(engine, L"tuyes");
    assert_eq(engine.GetDisplayString(), L"tuyết", "tuyes -> tuyết (generalized suffix missing t correction)");

    Engine engine_vni(InputMethod::VNI);

    // 3. Typo correction whitelist depends on input method but shares the same target family.
    engine.Clear();
    type_string(engine, L"tuyetn");
    assert_eq(engine.GetDisplayString(), L"tuyền", "Telex Normal: tuyetn -> tuyền via tone-key adjacency");

    engine.Clear();
    type_string(engine, L"vietn");
    assert_eq(engine.GetDisplayString(), L"vi\u1EC1n", "Telex Normal: vietn -> vienf candidate");

    engine.Clear();
    type_string(engine, L"thietn");
    assert_eq(engine.GetDisplayString(), L"thi\u1EC1n", "Telex Normal: thietn -> thienf candidate");

    engine.Clear();
    type_string(engine, L"kietn");
    assert_eq(engine.GetDisplayString(), L"kietn", "Telex Normal: kietn stays raw outside whitelist");

    // VNI had a copy of that whitelist, and the general adjacent-key rule
    // reached "kietn" too: the t sits under the 6 that makes the circumflex.
    // But none of these has a digit in it, and the user's choice is that VNI
    // does not read a letter as a mark in a word typed without one - the same
    // reading made h\u1EA1 of "hat" and C\u1ECE of "CEO". They stay as typed.
    for (const wchar_t* keys : {L"tuyetn", L"vietn", L"thietn", L"kietn"}) {
        engine_vni.Clear();
        type_string(engine_vni, keys);
        assert_eq(engine_vni.GetDisplayString(), std::wstring(keys),
                  "VNI Normal: a word with no digit is not read as marked");
    }
    // A word that has a digit still has its letters read: the t of "d9etp"
    // is the 5 above it.
    engine_vni.Clear();
    type_string(engine_vni, L"d9etp");
    assert_eq(engine_vni.GetDisplayString(), L"đẹp", "VNI Normal: d9etp is đẹp");

    // 4. Typo correction: dduocj -> duoc vowel substitution.
    engine.Clear();
    type_string(engine, L"dduocj");
    assert_eq(engine.GetDisplayString(), L"được", "dduocj -> được (vowel substitution uo -> ươ)");

    // Test overrides for uo -> uô/ươ prioritization conflicts
    engine.Clear();
    type_string(engine, L"muons");
    assert_eq(engine.GetDisplayString(), L"muốn", "muons -> muốn");

    engine.Clear();
    type_string(engine, L"cuocj");
    assert_eq(engine.GetDisplayString(), L"cuộc", "cuocj -> cuộc");

    engine.Clear();
    type_string(engine, L"luonf");
    assert_eq(engine.GetDisplayString(), L"luồn", "luonf -> luồn");

    // Test dduwocj -> được
    engine.Clear();
    type_string(engine, L"dduwocj");
    assert_eq(engine.GetDisplayString(), L"được", "dduwocj -> được");

    // Test casing: Dduocj -> Được
    engine.Clear();
    type_string(engine, L"Dduocj");
    assert_eq(engine.GetDisplayString(), L"Được", "Dduocj -> Được");

    // Test casing: DDUOCJ -> ĐƯỢC
    engine.Clear();
    type_string(engine, L"DDUOCJ");
    assert_eq(engine.GetDisplayString(), L"ĐƯỢC", "DDUOCJ -> ĐƯỢC");

    // 5. English bypass: qtr, hng, github, win
    engine.Clear();
    type_string(engine, L"qtr");
    assert_eq(engine.GetDisplayString(), L"qtr", "qtr -> qtr (bypass)");

    engine.Clear();
    type_string(engine, L"hng");
    assert_eq(engine.GetDisplayString(), L"hng", "hng -> hng (bypass)");

    // 6. Phonotactic spelling bypass for invalid combinations
    //
    // "anhw" no longer reaches that bypass. The w makes "ănh", which is not a
    // syllable, and with the adjacent-key rule at Normal the corrector now
    // answers first: w sits directly above s, and "anhs" is "ánh". The bypass
    // still catches what nothing can repair - qtr and hng above it are
    // untouched - but a token one key from a real word is now a repair rather
    // than a passthrough. This is the behaviour change to watch for in use.
    engine.Clear();
    type_string(engine, L"anhw");
    assert_eq(engine.GetDisplayString(), L"ánh", "anhw -> ánh (w is one key from s)");

    engine_vni.Clear();
    type_string(engine_vni, L"anh8");
    assert_eq(engine_vni.GetDisplayString(), L"anh8", "anh8 -> anh8 (bypass invalid ănh)");

    engine.Clear();
    type_string(engine, L"khoas");
    assert_eq(engine.GetDisplayString(), L"kho\u00E1", "khoas -> khoa acute without missing-t correction");

    engine_vni.Clear();
    type_string(engine_vni, L"khoa1");
    assert_eq(engine_vni.GetDisplayString(), L"kho\u00E1", "khoa1 -> khoa acute without missing-t correction");

    // 7. Informal slang retention
    engine.Clear();
    type_string(engine, L"cumr");
    assert_eq(engine.GetDisplayString(), L"củm", "cumr -> củm (informal slang retained)");

    engine_vni.Clear();
    type_string(engine_vni, L"cum3");
    assert_eq(engine_vni.GetDisplayString(), L"củm", "cum3 -> củm (informal slang retained)");

    // Test progression of in-progress word containing tone keys
    // e.g. tiees (Telex) -> tiết, but tieesp -> tiếp
    engine.Clear();
    type_string(engine, L"tiees");
    assert_eq(engine.GetDisplayString(), L"tiết", "tiees -> tiết (missing t typo correction)");
    type_string(engine, L"p");
    assert_eq(engine.GetDisplayString(), L"tiếp", "tieesp -> tiếp (progression works)");

    engine_vni.Clear();
    type_string(engine_vni, L"tie61");
    assert_eq(engine_vni.GetDisplayString(), L"tiết", "tie61 -> tiết (missing t typo correction)");
    type_string(engine_vni, L"p");
    assert_eq(engine_vni.GetDisplayString(), L"tiếp", "tie61p -> tiếp (progression works)");

    engine_vni.Clear();
    type_string(engine_vni, L"khuye1");
    assert_eq(engine_vni.GetDisplayString(), L"khuyết", "khuye1 -> khuyết (generalized suffix VNI missing t correction)");

    engine_vni.Clear();
    type_string(engine_vni, L"tuye1");
    assert_eq(engine_vni.GetDisplayString(), L"tuyết", "tuye1 -> tuyết (generalized suffix VNI missing t correction)");

    // muon1 (VNI) -> muốn
    engine_vni.Clear();
    type_string(engine_vni, L"muon1");
    assert_eq(engine_vni.GetDisplayString(), L"muốn", "muon1 -> muốn");

    // vnd9 (VNI) -> vnđ
    engine_vni.Clear();
    type_string(engine_vni, L"vnd9");
    assert_eq(engine_vni.GetDisplayString(), L"vnđ", "vnd9 -> vnđ");

    // qd9 (VNI) -> qđ
    engine_vni.Clear();
    type_string(engine_vni, L"qd9");
    assert_eq(engine_vni.GetDisplayString(), L"qđ", "qd9 -> qđ");

    // vndd (Telex) -> vnđ
    engine.Clear();
    type_string(engine, L"vndd");
    assert_eq(engine.GetDisplayString(), L"vnđ", "vndd -> vnđ");

    // qdd (Telex) -> qđ
    engine.Clear();
    type_string(engine, L"qdd");
    assert_eq(engine.GetDisplayString(), L"qđ", "qdd -> qđ");

    // Backspace on abbreviation: vndd -> Backspace -> vnd
    engine.Clear();
    type_string(engine, L"vndd");
    engine.Backspace();
    assert_eq(engine.GetDisplayString(), L"vnd", "vndd -> Backspace -> vnd");

    engine.Clear();
    type_string(engine, L"gius");
    assert_eq(engine.GetDisplayString(), L"gi\u00FA", "gius keeps giu acute preview, not giut");
    type_string(engine, L"p");
    assert_eq(engine.GetDisplayString(), L"gi\u00FAp", "giusp progresses to giup");

    engine_vni.Clear();
    type_string(engine_vni, L"giu1");
    assert_eq(engine_vni.GetDisplayString(), L"gi\u00FA", "giu1 keeps giu acute preview, not giut");
    type_string(engine_vni, L"p");
    assert_eq(engine_vni.GetDisplayString(), L"gi\u00FAp", "giu1p progresses to giup");

    engine_vni.Clear();
    type_string(engine_vni, L"thuo6");
    assert_eq(engine_vni.GetDisplayString(), L"thu\u00F4", "thuo6 keeps uo circumflex preview, not thuo hook autocorrect");
    type_string(engine_vni, L"c5");
    assert_eq(engine_vni.GetDisplayString(), L"thu\u1ED9c", "thuo6c5 progresses to thuoc dot");

    engine_vni.Clear();
    type_string(engine_vni, L"thuoc65");
    assert_eq(engine_vni.GetDisplayString(), L"thu\u1ED9c", "thuoc65 progresses to thuoc dot");

    engine_vni.Clear();
    type_string(engine_vni, L"thuoc6");
    assert_eq(engine_vni.GetDisplayString(), L"thu\u00F4c", "thuoc6 keeps circumflex before final tone");
    type_string(engine_vni, L"5");
    assert_eq(engine_vni.GetDisplayString(), L"thu\u1ED9c", "thuoc6 then 5 progresses to thuoc dot");

    engine_vni.Clear();
    type_string(engine_vni, L"thuo7c65");
    assert_eq(engine_vni.GetDisplayString(), L"thu\u1ED9c", "thuo7c65 overrides horn pair to circumflex and dot");

    engine_vni.Clear();
    type_string(engine_vni, L"hon7");
    assert_eq(engine_vni.GetDisplayString(), L"h\u01A1n", "hon7 -> hon horn");
    type_string(engine_vni, L"6");
    assert_eq(engine_vni.GetDisplayString(), L"h\u00F4n", "hon7 then 6 overrides horn to circumflex");

    engine_vni.Clear();
    type_string(engine_vni, L"thuo73");
    assert_eq(engine_vni.GetDisplayString(), L"thu\u1EDF", "thuo73 still supports thuo -> thuo horn hook");

    engine_vni.Clear();
    type_string(engine_vni, L"thuo37");
    assert_eq(engine_vni.GetDisplayString(), L"thu\u1EDF", "thuo37 still supports early hook then horn");
}


void assert_true(bool condition, const std::string& test_name) {
    if (condition) {
        std::cout << "  [PASS] " << test_name << std::endl;
        g_tests_passed++;
    } else {
        std::cout << "  [FAIL] " << test_name << ": expected true, got false" << std::endl;
        g_tests_failed++;
    }
}

void test_browser_url_native_reconversion_policy() {
    std::cout << "\nRunning test_browser_url_native_reconversion_policy..." << std::endl;

    assert_true(
        vn_ime::IsBrowserExecutableName(L"opera.exe") &&
            vn_ime::IsBrowserExecutableName(L"msedge.exe") &&
            !vn_ime::IsBrowserExecutableName(L"codex.exe") &&
            vn_ime::IsWebRichTextHostExecutableName(L"codex.exe") &&
            !vn_ime::IsWebRichTextHostExecutableName(L"notepad.exe"),
        "Web rich-text host policy includes browsers and Codex without widening browser input-scope detection");
    assert_true(
        vn_ime::ShouldPassWebRichTextBoundaryToHost(
            true, true, true, false, false, false, L' ') &&
            vn_ime::ShouldPassWebRichTextBoundaryToHost(
                true, true, false, false, false, false, L'.') &&
            vn_ime::ShouldPassWebRichTextBoundaryToHost(
                true, true, false, false, false, false, L','),
        "Web rich-text Space and ordinary punctuation commit then stay host-native");
    assert_true(
        !vn_ime::ShouldPassWebRichTextBoundaryToHost(
            true, true, false, true, false, false, L'\b') &&
            !vn_ime::ShouldPassWebRichTextBoundaryToHost(
                true, true, false, false, true, false, L'a') &&
            !vn_ime::ShouldPassWebRichTextBoundaryToHost(
                true, true, false, false, false, true, L'@') &&
            !vn_ime::ShouldPassWebRichTextBoundaryToHost(
                true, true, false, false, false, true, L'.') &&
            !vn_ime::ShouldPassWebRichTextBoundaryToHost(
                false, true, true, false, false, false, L' ') &&
            !vn_ime::ShouldPassWebRichTextBoundaryToHost(
                true, false, true, false, false, false, L' '),
        "Backspace, Vietnamese keys, URL/email continuation, non-web and idle states keep existing routing");

    const InputScope url_scope[] = {IS_URL};
    const InputScope search_scope[] = {IS_SEARCH};
    const InputScope default_scope[] = {IS_DEFAULT};
    const InputScope email_scope[] = {IS_EMAIL_SMTPEMAILADDRESS};
    const InputScope password_scope[] = {IS_PASSWORD};
    const InputScope url_and_password[] = {IS_URL, IS_PASSWORD};

    // A sign-up form's email, phone and number fields take no Vietnamese; its
    // name and address fields do.
    {
        const InputScope phone_scope[] = {IS_TELEPHONE_FULLTELEPHONENUMBER};
        const InputScope number_scope[] = {IS_NUMBER};
        const InputScope digits_scope[] = {IS_DIGITS};
        const InputScope name_scope[] = {IS_PERSONALNAME_FULLNAME};
        const InputScope email_and_text[] = {IS_EMAIL_SMTPEMAILADDRESS, IS_DEFAULT};
        assert_true(vn_ime::InputScopesTakePlainKeys(email_scope) &&
                        vn_ime::InputScopesTakePlainKeys(phone_scope) &&
                        vn_ime::InputScopesTakePlainKeys(number_scope) &&
                        vn_ime::InputScopesTakePlainKeys(digits_scope),
                    "Email, phone and number fields take the keys as typed");
        assert_true(!vn_ime::InputScopesTakePlainKeys(default_scope) &&
                        !vn_ime::InputScopesTakePlainKeys(name_scope) &&
                        !vn_ime::InputScopesTakePlainKeys(search_scope) &&
                        !vn_ime::InputScopesTakePlainKeys(url_scope),
                    "Text, name, search and URL fields keep Vietnamese");
        assert_true(!vn_ime::InputScopesTakePlainKeys(email_and_text) &&
                        !vn_ime::InputScopesTakePlainKeys(
                            std::span<const InputScope>()),
                    "A field that also takes text, or says nothing, keeps Vietnamese");
    }

    assert_true(
        vn_ime::SelectBrowserTextInputMode(
            true, false, url_scope) ==
            vn_ime::BrowserTextInputMode::UrlNativeReconversion,
        "Browser IS_URL selects native typed-reconversion mode");
    assert_true(
        vn_ime::SelectBrowserTextInputMode(
            false, false, url_scope) ==
            vn_ime::BrowserTextInputMode::NativeComposition &&
        vn_ime::SelectBrowserTextInputMode(
            true, true, url_scope) ==
            vn_ime::BrowserTextInputMode::NativeComposition,
        "Non-browser and secure URL scopes fail closed to native composition");
    assert_true(
        vn_ime::SelectBrowserTextInputMode(
            true, false, search_scope) ==
            vn_ime::BrowserTextInputMode::NativeComposition &&
        vn_ime::SelectBrowserTextInputMode(
            true, false, default_scope) ==
            vn_ime::BrowserTextInputMode::NativeComposition &&
        vn_ime::SelectBrowserTextInputMode(
            true, false, email_scope) ==
            vn_ime::BrowserTextInputMode::NativeComposition,
        "Search, default, and email browser inputs retain native composition");
    assert_true(
        vn_ime::SelectBrowserTextInputMode(
            true, false, password_scope) ==
            vn_ime::BrowserTextInputMode::NativeComposition &&
        vn_ime::SelectBrowserTextInputMode(
            true, false, url_and_password) ==
            vn_ime::BrowserTextInputMode::NativeComposition,
        "Password scope wins over URL native-reconversion mode");

    // Chromium blanks the scope of a field that opts out of learning to
    // IS_PRIVATE alone - Opera's address field reports so - and the focused
    // control's class is what is asked then.
    const InputScope private_scope[] = {IS_PRIVATE};
    const InputScope default_and_private[] = {IS_DEFAULT, IS_PRIVATE};
    assert_true(
        vn_ime::InputScopesHideFieldType(private_scope) &&
            vn_ime::SelectBrowserTextInputMode(
                true, false, private_scope) ==
                vn_ime::BrowserTextInputMode::NativeComposition,
        "IS_PRIVATE alone hides the field type and selects nothing by itself");
    assert_true(
        !vn_ime::InputScopesHideFieldType(default_scope) &&
            !vn_ime::InputScopesHideFieldType(url_scope) &&
            !vn_ime::InputScopesHideFieldType(default_and_private) &&
            !vn_ime::InputScopesHideFieldType(
                std::span<const InputScope>()),
        "A scope that names anything besides IS_PRIVATE is taken at its word");
    assert_true(
        vn_ime::IsBrowserAddressBarClassName(L"AddressTextfieldView") &&
            vn_ime::IsBrowserAddressBarClassName(L"AddressBarView") &&
            vn_ime::IsBrowserAddressBarClassName(L"OmniboxViewViews"),
        "Opera's and Chromium's address bars are recognised by class");
    assert_true(
        !vn_ime::IsBrowserAddressBarClassName(L"") &&
            !vn_ime::IsBrowserAddressBarClassName(L"Textfield") &&
            !vn_ime::IsBrowserAddressBarClassName(L"Chrome_WidgetWin_1") &&
            !vn_ime::IsBrowserAddressBarClassName(L"addresstextfieldview"),
        "Other views text fields and page content are not address bars");

    using FocusRefreshPolicy =
        vn_ime::InputScopeFocusRefreshPolicy;
    assert_true(
        vn_ime::SelectInputScopeFocusRefreshPolicy(true) ==
            FocusRefreshPolicy::DeferToTextKeySyncOnly &&
        vn_ime::SelectInputScopeFocusRefreshPolicy(false) ==
            FocusRefreshPolicy::ImmediateSyncWithLegacyFallback,
        "Browser focus defers scope refresh while non-browser fallback stays unchanged");
    assert_true(
        vn_ime::ShouldRequestBrowserInputScopeCheck(
            true, true, true, true, false) &&
        vn_ime::ShouldRequestBrowserInputScopeCheck(
            true, true, false, false, false) &&
        !vn_ime::ShouldRequestBrowserInputScopeCheck(
            true, false, true, true, false) &&
        !vn_ime::ShouldRequestBrowserInputScopeCheck(
            true, true, true, true, true) &&
        vn_ime::ShouldRequestBrowserInputScopeCheck(
            true, true, true, false, true) &&
        !vn_ime::ShouldRequestBrowserInputScopeCheck(
            false, true, true, true, false),
        "Only a real browser text key checks pending state and replacement contexts are rechecked");

    const auto scope_check_success =
        vn_ime::DecideBrowserInputScopeCheck(
            true, true, true, true);
    assert_true(
        scope_check_success.continue_key &&
            scope_check_success.clear_pending &&
            !scope_check_success.clear_sensitive_state,
        "Successful synchronous browser scope check continues the first key");

    const auto scope_request_failure =
        vn_ime::DecideBrowserInputScopeCheck(
            true, false, false, false);
    const auto scope_execution_failure =
        vn_ime::DecideBrowserInputScopeCheck(
            true, true, true, false);
    assert_true(
        !scope_request_failure.continue_key &&
            !scope_request_failure.clear_pending &&
            scope_request_failure.clear_sensitive_state &&
        !scope_execution_failure.continue_key &&
            !scope_execution_failure.clear_pending &&
            scope_execution_failure.clear_sensitive_state,
        "Failed browser scope request or execution passes the key and clears sensitive state");

    // Opera, after a native resume: Chromium, still busy with the keys it was
    // sent, refuses the check while this service has the word open in that
    // very context. The word and the key are kept; the check waits.
    const auto scope_refused_mid_word =
        vn_ime::DecideBrowserInputScopeCheck(
            true, false, false, false, true);
    const auto scope_failed_mid_word =
        vn_ime::DecideBrowserInputScopeCheck(
            true, true, true, false, true);
    assert_true(
        scope_refused_mid_word.continue_key &&
            !scope_refused_mid_word.clear_pending &&
            !scope_refused_mid_word.clear_sensitive_state &&
        scope_failed_mid_word.continue_key &&
            !scope_failed_mid_word.clear_pending &&
            !scope_failed_mid_word.clear_sensitive_state,
        "A refused browser scope check mid-word keeps the word and the key, and asks again");
    const auto scope_success_mid_word =
        vn_ime::DecideBrowserInputScopeCheck(
            true, true, true, true, true);
    assert_true(
        scope_success_mid_word.continue_key &&
            scope_success_mid_word.clear_pending &&
            !scope_success_mid_word.clear_sensitive_state,
        "A successful check mid-word clears the pending check as usual");

    // A word reopened by Space and Backspace in Chromium is edited without a
    // composition until a new word or another field takes over.
    assert_true(
        vn_ime::ShouldPassiveWordContinue(true, true, false, false) &&
            vn_ime::ShouldPassiveWordContinue(true, false, true, true) &&
            !vn_ime::ShouldPassiveWordContinue(true, false, false, true) &&
            !vn_ime::ShouldPassiveWordContinue(true, false, true, false) &&
            !vn_ime::ShouldPassiveWordContinue(false, true, false, false) &&
            !vn_ime::ShouldPassiveWordContinue(false, false, true, true),
        "A passive word goes on in its own field while in flight, or for the Backspace after its Space");

    assert_true(
        vn_ime::IsFocusStayingOnDocument(true, true, false) &&
            vn_ime::IsFocusStayingOnDocument(true, false, true) &&
            !vn_ime::IsFocusStayingOnDocument(true, false, false) &&
            !vn_ime::IsFocusStayingOnDocument(false, true, true),
        "Focus back on the same document, or on the one holding the open composition, is no focus change");

    // Zalo (WebView2): after each message the focus moved, the first word was
    // measured again, Chromium said "not laid out yet" twice, and the surface
    // went over to synthetic keys in the middle of that word. The next key -
    // the tone of "có" - committed "co" and reached the chat as "1".
    assert_true(
        vn_ime::IsChromiumWindowClassName(L"Chrome_WidgetWin_1") &&
            !vn_ime::IsChromiumWindowClassName(L"Chrome_WidgetWin_0") &&
            !vn_ime::IsChromiumWindowClassName(L"gdkWindowToplevel") &&
            !vn_ime::IsChromiumWindowClassName(L""),
        "Chromium's window class is told apart from others");
    assert_true(
        vn_ime::ShouldTypeUnplaceableSurfaceSynthetically(true, false) &&
            !vn_ime::ShouldTypeUnplaceableSurfaceSynthetically(true, true) &&
            !vn_ime::ShouldTypeUnplaceableSurfaceSynthetically(false, false),
        "A surface that cannot place a composition types synthetically from the next word, not under the open one");

    const auto no_scope_check =
        vn_ime::DecideBrowserInputScopeCheck(
            false, false, false, false);
    assert_true(
        no_scope_check.continue_key &&
            !no_scope_check.clear_pending &&
            !no_scope_check.clear_sensitive_state,
        "Checked browser context does not gate later text keys");

    using UrlAction = vn_ime::BrowserUrlKeyAction;
    using TextMode = vn_ime::BrowserTextInputMode;
    assert_true(
        vn_ime::DecideBrowserUrlKeyAction(
            TextMode::UrlNativeReconversion, false, true, false) ==
            UrlAction::NativeHostKey &&
        vn_ime::DecideBrowserUrlKeyAction(
            TextMode::UrlNativeReconversion, false, false, false) ==
            UrlAction::NativeHostKey,
        "Literal URL keys and native boundaries stay host-owned at TestKeyDown");
    assert_true(
        vn_ime::DecideBrowserUrlKeyAction(
            TextMode::UrlNativeReconversion, false, true, true) ==
            UrlAction::ApplyTypedReconversion,
        "Only an actual transformed candidate is claimed");
    assert_true(
        vn_ime::DecideBrowserUrlKeyAction(
            TextMode::NativeComposition, false, true, true) ==
            UrlAction::NativeComposition &&
        vn_ime::DecideBrowserUrlKeyAction(
            TextMode::UrlNativeReconversion, true, true, true) ==
            UrlAction::NativeComposition,
        "Non-URL scopes and existing compositions keep the legacy path");

    // As ResolveBrowserUrlTokenBeforeCaret reads the box: the word before the
    // caret and the character in front of it, or - with the caret right after
    // a dot - the word before the dot, dot included.
    struct TokenBeforeCaret {
        std::wstring_view token;
        wchar_t before = 0;
        bool ends_with_dot = false;
    };
    const auto token_before_caret = [](std::wstring_view text) {
        TokenBeforeCaret resolved;
        size_t start = text.length();
        while (start > 0 && rules::IsWordChar(text[start - 1])) {
            --start;
        }
        if (start == text.length() && text.length() >= 2 &&
            text.back() == L'.') {
            size_t word_start = text.length() - 1;
            while (word_start > 0 && rules::IsWordChar(text[word_start - 1])) {
                --word_start;
            }
            if (word_start < text.length() - 1) {
                start = word_start;
                resolved.ends_with_dot = true;
            }
        }
        resolved.token = text.substr(start);
        resolved.before = start > 0 ? text[start - 1] : 0;
        return resolved;
    };

    struct NativeUrlResult {
        std::wstring host_text;
        size_t native_key_count = 0;
        size_t readwrite_action_count = 0;
        size_t test_apply_disagreements = 0;
        // Esc keys left to the browser. Not modelled beyond the count: what
        // the browser does with one is its own business.
        size_t escapes_to_host = 0;
    };
    const auto run_native_url = [&](
        InputMethod method,
        std::wstring_view keys,
        CorrectionLevel correction = CorrectionLevel::Normal,
        EnglishProtectionLevel protection =
            EnglishProtectionLevel::Balanced) {
        NativeUrlResult result;
        // The DLL keeps one of these for the address bar and asks about a
        // claimed key twice, once to test and once to act. Asking twice here
        // too keeps the model honest about that; a key the test hands back to
        // the host is never acted on, so it is asked about once.
        BrowserUrlTypedKeys typed_keys;
        for (const wchar_t ch : keys) {
            // Only the keys the DLL asks about: letters, VNI's digits, the
            // Telex brackets and Esc. A space or a dot goes to the browser
            // untested - asked here, a space read "giá" plus a space back
            // into its keys.
            const bool asked_about =
                (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
                (method == InputMethod::VNI && ch >= L'0' && ch <= L'9') ||
                ch == L'[' || ch == L']' || ch == L'{' || ch == L'}' ||
                ch == kBrowserUrlRestoreKeysKey;
            if (!asked_about) {
                result.host_text.push_back(ch);
                ++result.native_key_count;
                continue;
            }
            const TokenBeforeCaret resolved =
                token_before_caret(result.host_text);
            const std::wstring_view token = resolved.token;
            const auto ask = [&](bool asking_again) {
                return resolved.ends_with_dot
                    ? BuildBrowserUrlDottedWordCandidate(
                          token, ch, &typed_keys, asking_again)
                    : BuildBrowserUrlTypedReconversionCandidate(
                          token, ch, method, correction, protection, true,
                          &typed_keys, asking_again, resolved.before);
            };
            auto tested = ask(false);
            auto candidate = tested;
            if (tested) {
                candidate = ask(true);
                if (tested != candidate) {
                    ++result.test_apply_disagreements;
                }
            }
            const auto action = vn_ime::DecideBrowserUrlKeyAction(
                TextMode::UrlNativeReconversion, false, true,
                candidate.has_value());
            if (action == UrlAction::ApplyTypedReconversion) {
                result.host_text.resize(
                    result.host_text.length() - token.length());
                result.host_text.append(*candidate);
                ++result.readwrite_action_count;
            } else if (ch == kBrowserUrlRestoreKeysKey) {
                ++result.escapes_to_host;
            } else {
                result.host_text.push_back(ch);
                ++result.native_key_count;
            }
        }
        return result;
    };

    // Esc hands back the keys as typed, as it does in a composing host, when
    // the box holds a word Telex changed; otherwise it is the browser's.
    {
        const std::wstring esc(1, kBrowserUrlRestoreKeysKey);
        for (const EnglishProtectionLevel protection : {
                 EnglishProtectionLevel::Balanced,
                 EnglishProtectionLevel::EnglishFirst}) {
            for (const std::wstring_view keys : {
                     std::wstring_view(L"or"), std::wstring_view(L"hangs"),
                     std::wstring_view(L"tieengs"),
                     std::wstring_view(L"room")}) {
                const NativeUrlResult restored = run_native_url(
                    InputMethod::Telex, std::wstring(keys) + esc,
                    CorrectionLevel::Normal, protection);
                assert_true(restored.host_text == keys &&
                                restored.escapes_to_host == 0 &&
                                restored.test_apply_disagreements == 0,
                            "URL Esc hands back the keys as typed");
            }
            const NativeUrlResult untouched = run_native_url(
                InputMethod::Telex, L"gen" + esc, CorrectionLevel::Normal,
                protection);
            assert_true(untouched.host_text == L"gen" &&
                            untouched.escapes_to_host == 1,
                        "URL Esc on a word nobody changed goes to the browser");
            const NativeUrlResult twice = run_native_url(
                InputMethod::Telex, L"or" + esc + esc,
                CorrectionLevel::Normal, protection);
            assert_true(twice.host_text == L"or" &&
                            twice.escapes_to_host == 1,
                        "URL second Esc, with the keys already back, goes to the browser");
        }
        assert_true(!BuildBrowserUrlTypedReconversionCandidate(
                        L"ỏ", kBrowserUrlRestoreKeysKey,
                        InputMethod::Telex, CorrectionLevel::Normal,
                        EnglishProtectionLevel::Balanced),
                    "URL Esc without a record does not guess the keys from the screen");
    }

    // An address typed without https:// or www. The part before the first dot
    // is typed before the dot can say what it is, and each part after it was
    // read as a word of its own: docs.google.com came out dóc.google.com,
    // hus.edu.vn hú.edu.vn, report.docx report.dõc.
    for (const EnglishProtectionLevel protection :
         {EnglishProtectionLevel::Balanced, EnglishProtectionLevel::EnglishFirst}) {
        for (const std::wstring_view address : {
                 std::wstring_view(L"docs.google.com"),
                 std::wstring_view(L"maps.google.com"),
                 std::wstring_view(L"vnexpress.net"),
                 std::wstring_view(L"shopee.vn"),
                 std::wstring_view(L"momo.vn"),
                 std::wstring_view(L"hus.edu.vn"),
                 std::wstring_view(L"hust.edu.vn"),
                 std::wstring_view(L"report.docx"),
                 std::wstring_view(L"test.py"),
                 std::wstring_view(L"facebook.com/groups/abc"),
                 std::wstring_view(L"https://docs.google.com"),
                 std::wstring_view(L"localhost:3000/docs")}) {
            const NativeUrlResult typed = run_native_url(
                InputMethod::Telex, address, CorrectionLevel::Experimental,
                protection);
            assert_eq(typed.host_text, std::wstring(address),
                      "An address without https:// keeps every part as typed");
            assert_true(typed.test_apply_disagreements == 0,
                        "and the test and the act of each key agree");
        }
        // A search is still Vietnamese, a dot at its end included: nothing
        // follows that dot, so the word before it stays.
        assert_eq(run_native_url(InputMethod::Telex, L"hoom nay awn gif.",
                                 CorrectionLevel::Experimental, protection)
                      .host_text,
                  L"hôm nay ăn gì.",
                  "A search ending with a dot keeps its last word");
        assert_eq(run_native_url(InputMethod::Telex, L"gias vangf",
                                 CorrectionLevel::Experimental, protection)
                      .host_text,
                  L"giá vàng", "A search is Vietnamese");
        assert_eq(run_native_url(InputMethod::Telex,
                                 L"thowif tieets haf nooij ngayf mai",
                                 CorrectionLevel::Experimental, protection)
                      .host_text,
                  L"thời tiết hà nội ngày mai",
                  "A longer search is Vietnamese word by word");
        assert_eq(run_native_url(InputMethod::Telex, L"cachs nauas phowr 2.0",
                                 CorrectionLevel::Experimental, protection)
                      .host_text,
                  L"cách nấu phở 2.0",
                  "A number with a dot in a search changes nothing around it");
    }
    {
        BrowserUrlTypedKeys keys;
        assert_true(!BuildBrowserUrlDottedWordCandidate(L"go.", L'g', &keys),
                    "A word Neokey left alone keeps its dot and letter");
        assert_true(!BuildBrowserUrlDottedWordCandidate(L"dóc.", L'g', nullptr),
                    "Without the record the keys are not guessed");
        assert_true(!BuildBrowserUrlTypedReconversionCandidate(
                        L"doc", L's', InputMethod::Telex, CorrectionLevel::Normal,
                        EnglishProtectionLevel::Balanced, true, nullptr, false, L'.'),
                    "A word after a dot takes no mark");
        assert_true(BuildBrowserUrlTypedReconversionCandidate(
                        L"doc", L's', InputMethod::Telex, CorrectionLevel::Normal,
                        EnglishProtectionLevel::Balanced, true, nullptr, false, L' ')
                        .has_value(),
                    "A word after a space still does");
    }

    const NativeUrlResult gen =
        run_native_url(InputMethod::Telex, L"gen");
    assert_true(
        gen.native_key_count == 3 &&
            gen.readwrite_action_count == 0 &&
            gen.host_text == L"gen",
        "Browser URL gen has three native TestKeyDown decisions and zero READWRITE actions");

    const NativeUrlResult vni =
        run_native_url(InputMethod::VNI, L"te1");
    assert_true(
        vni.native_key_count == 2 &&
            vni.readwrite_action_count == 1,
        "VNI URL te keeps t/e native and claims only tone key 1");
    assert_eq(vni.host_text, L"t\u00E9",
              "VNI URL typed reconversion te1 -> te acute");

    const NativeUrlResult telex =
        run_native_url(InputMethod::Telex, L"tes");
    assert_true(
        telex.native_key_count == 2 &&
            telex.readwrite_action_count == 1,
        "Telex URL te keeps t/e native and claims only tone key s");
    assert_eq(telex.host_text, L"t\u00E9",
              "Telex URL typed reconversion tes -> te acute");

    assert_eq(run_native_url(InputMethod::Telex, L"tee").host_text,
              L"t\u00EA", "Telex URL second e transforms te -> te circumflex");
    assert_eq(run_native_url(InputMethod::Telex, L"dd").host_text,
              L"\u0111", "Telex URL second d transforms d -> d stroke");
    assert_eq(run_native_url(InputMethod::Telex, L"hoaf").host_text,
              L"ho\u00E0", "Telex URL tone modifier transforms hoa -> hoa grave");
    assert_eq(run_native_url(InputMethod::SimpleTelex, L"tes").host_text,
              L"t\u00E9", "SimpleTelex URL typed reconversion parity");

    const NativeUrlResult telex_tone_escape =
        run_native_url(InputMethod::Telex, L"tess");
    assert_eq(telex_tone_escape.host_text, L"tes",
              "Telex URL repeated tone key escapes the applied tone");
    assert_true(telex_tone_escape.readwrite_action_count == 2,
                "Telex URL tone escape is applied as a second transformation");

    const NativeUrlResult telex_shape_escape =
        run_native_url(InputMethod::Telex, L"aww");
    assert_eq(telex_shape_escape.host_text, L"aw",
              "Telex URL repeated shape key escapes the applied shape");

    const NativeUrlResult vni_tone_escape =
        run_native_url(InputMethod::VNI, L"a11");
    assert_eq(vni_tone_escape.host_text, L"a1",
              "VNI URL repeated tone digit escapes the applied tone");

    // The address bar cannot be undone: what it writes is what the next key is
    // read against. A correction that reorders letters therefore takes the word
    // away rather than suggesting another - "ma" and 6 corrected to "am" with
    // the mark on the a is a real word, and from there "mau" with its marks is
    // out of reach, which is how typing it produced a different word entirely.
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Normal,
             CorrectionLevel::Advanced, CorrectionLevel::Experimental}) {
        assert_eq(run_native_url(InputMethod::VNI, L"ma6", level).host_text,
                  L"mâ",
                  "VNI URL ma6 keeps its letters in order at every correction level");
        assert_eq(run_native_url(InputMethod::VNI, L"ma8", level).host_text,
                  L"mă",
                  "VNI URL ma8 keeps its letters in order at every correction level");
        assert_eq(run_native_url(InputMethod::VNI, L"ma64u", level).host_text,
                  L"mẫu",
                  "VNI URL ma64u reaches mau with circumflex and tilde");
        assert_eq(run_native_url(InputMethod::VNI, L"mau64", level).host_text,
                  L"mẫu",
                  "VNI URL mau64 reaches the same word by the other order");
        assert_eq(run_native_url(InputMethod::Telex, L"maaux", level).host_text,
                  L"mẫu",
                  "Telex URL maaux reaches the same word");
    }

    // A letter key may still correct, and the next key has to be able to take
    // the correction back, as it can in a composition. Reported as "gmail"
    // coming out of Chrome and Edge as "gaml" with a breve: "gma" corrected to
    // "gam", then "gam" and i - i sits under the VNI breve key 8 - corrected
    // to a real word with a breve, and the l went in after it. Opera composes
    // and never showed it. The address bar now keeps the keys that were typed,
    // so it ends where a composition ends.
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Normal,
             CorrectionLevel::Advanced, CorrectionLevel::Experimental}) {
        for (const EnglishProtectionLevel protection : {
                 EnglishProtectionLevel::Off,
                 EnglishProtectionLevel::Balanced,
                 EnglishProtectionLevel::EnglishFirst}) {
            for (const InputMethod method : {
                     InputMethod::Telex, InputMethod::SimpleTelex,
                     InputMethod::VNI}) {
                const NativeUrlResult gmail =
                    run_native_url(method, L"gmail", level, protection);
                assert_eq(gmail.host_text, L"gmail",
                          "URL gmail is not taken over by a correction of its first letters");
                assert_true(gmail.test_apply_disagreements == 0,
                            "URL testing a key and applying it give the same answer");
            }
        }
    }
    // The same fault took ordinary addresses as well, from Normal up - these
    // were "gồle", "tịi", "viện" and "damin".
    for (const CorrectionLevel level : {
             CorrectionLevel::Normal, CorrectionLevel::Advanced,
             CorrectionLevel::Experimental}) {
        assert_eq(run_native_url(InputMethod::Telex, L"google", level).host_text,
                  L"google", "Telex URL google survives the circumflex of oo");
        assert_eq(run_native_url(InputMethod::Telex, L"tiki", level).host_text,
                  L"tiki", "Telex URL tiki survives the dot-below of j's neighbour");
        assert_eq(run_native_url(InputMethod::Telex, L"vietnam", level).host_text,
                  L"vietnam", "Telex URL vietnam is not cut to a word");
        assert_eq(run_native_url(InputMethod::Telex, L"admin", level).host_text,
                  L"admin", "Telex URL admin is not rearranged");
        // And Vietnamese still comes out Vietnamese.
        assert_eq(run_native_url(InputMethod::Telex, L"tieengs", level).host_text,
                  L"tiếng", "Telex URL tieengs still reaches tieng with its marks");
        assert_eq(run_native_url(InputMethod::VNI, L"vie65t", level).host_text,
                  L"việt", "VNI URL vie65t still reaches viet with its marks");
    }

    // A correction can supply letters the user is about to type. The key that
    // arrives for one of them belongs to the correction and is not typed
    // again - that turned "nguye64n" into "nguyen" with an extra n. Likewise a
    // second VNI horn key after both vowels of "uo" are already horned: VNI
    // typists write "duoc" that way, and the 7 came out as a digit.
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Normal,
             CorrectionLevel::Advanced, CorrectionLevel::Experimental}) {
        assert_eq(run_native_url(InputMethod::VNI, L"nguye64n", level).host_text,
                  L"nguyễn",
                  "VNI URL nguye64n does not repeat the n the correction supplied");
        assert_eq(run_native_url(InputMethod::VNI, L"d9u7o7c5", level).host_text,
                  L"được",
                  "VNI URL d9u7o7c5 takes the second horn key into the word");
        assert_eq(run_native_url(InputMethod::VNI, L"d9uo75c", level).host_text,
                  L"được",
                  "VNI URL d9uo75c reaches the same word");
    }

    // Telex brackets in the address bar: the word in the box decides, since
    // the text service keeps no engine state there to ask.
    for (const CorrectionLevel level : {
             CorrectionLevel::Normal, CorrectionLevel::Experimental}) {
        assert_eq(run_native_url(InputMethod::Telex, L"t[", level).host_text,
                  L"tơ", "Telex URL t[ is to with a horn");
        assert_eq(run_native_url(InputMethod::Telex, L"nh]ngx", level).host_text,
                  L"những", "Telex URL nh]ngx is nhung with a horn and tilde");
        assert_eq(run_native_url(InputMethod::Telex, L"a[", level).host_text,
                  L"a[", "Telex URL a[ keeps the bracket");
        // On a word with no Telex keys in it, so that only the bracket is
        // being tested: "arr" and "list" are the escape for the hook tone and
        // lít, whatever follows them.
        assert_eq(run_native_url(InputMethod::Telex, L"abc[0]", level).host_text,
                  L"abc[0]", "Telex URL abc[0] keeps the brackets");
        // A second w gives back the w that made a lone u-horn, here as
        // everywhere: "tww" is tww, not "tưw".
        assert_eq(run_native_url(InputMethod::Telex, L"tw", level).host_text,
                  L"tư", "Telex URL tw is tu with a horn");
        assert_eq(run_native_url(InputMethod::Telex, L"tww", level).host_text,
                  L"tww", "Telex URL tww gives the w back");
        assert_eq(run_native_url(InputMethod::Telex, L"www", level).host_text,
                  L"www", "Telex URL www is www");
        assert_eq(run_native_url(InputMethod::Telex, L"aww", level).host_text,
                  L"aw", "Telex URL aww still takes the breve back singly");
        assert_eq(run_native_url(InputMethod::Telex, L"[link]", level).host_text,
                  L"[link]", "Telex URL [link] keeps the brackets");
    }

    // The typed-key record trusts only the text it was last seen to produce.
    {
        BrowserUrlTypedKeys typed_keys;
        typed_keys.Expect(L"gam", L"gma");
        assert_true(!typed_keys.KeysFor(L"gom").has_value(),
                    "URL typed keys find nothing for text they did not produce");
        assert_true(!typed_keys.KeysFor(L"gam").has_value(),
                    "URL typed keys are dropped once other text has been seen");
        typed_keys.Expect(L"gam", L"gma");
        const auto first = typed_keys.KeysFor(L"gam");
        const auto second = typed_keys.KeysFor(L"gam");
        assert_true(first && second && *first == L"gma" && *second == L"gma",
                    "URL typed keys answer the same when asked twice about one key");
        typed_keys.Clear();
        assert_true(!typed_keys.KeysFor(L"gam").has_value(),
                    "URL typed keys are gone after Clear");
    }

    // A key that leaves the word exactly as it was has not been used, and
    // claiming it swallows the keystroke. Telex reads z as "take the tone off",
    // so on a word with no tone it gives the word straight back - and "vo"
    // stayed "vo" however many times z was pressed, which is a real word nobody
    // could type into the address bar.
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Experimental}) {
        assert_eq(run_native_url(InputMethod::Telex, L"voz", level).host_text,
                  L"voz", "Telex URL z on a word with no tone types the letter");
        assert_eq(run_native_url(InputMethod::Telex, L"vozz", level).host_text,
                  L"vozz", "Telex URL keeps typing z rather than eating each one");
        // And it still comes off a word that has one.
        assert_eq(run_native_url(InputMethod::Telex, L"vofz", level).host_text,
                  L"vo", "Telex URL z still takes an applied tone off");
        assert_eq(run_native_url(InputMethod::Telex, L"dduowcj", level).host_text,
                  L"được",
                  "Telex URL dduowcj reaches duoc with all of its marks");
        assert_eq(run_native_url(InputMethod::Telex, L"gox", level).host_text,
                  L"gõ", "Telex URL gox reaches go with its tilde");
    }

    const NativeUrlResult invalid_domain =
        run_native_url(InputMethod::Telex, L"https");
    assert_true(invalid_domain.host_text == L"https" &&
                    invalid_domain.readwrite_action_count == 0,
                "Invalid URL token remains fully native");
    assert_true(
        !BuildBrowserUrlTypedReconversionCandidate(
            L"t\u00E9", L'h', InputMethod::Telex,
            CorrectionLevel::Normal,
            EnglishProtectionLevel::Balanced),
        "Diacritic token does not bypass validation for a non-escape key");
    assert_true(
        !BuildBrowserUrlTypedReconversionCandidate(
            L"t\u00E9h", L's', InputMethod::Telex,
            CorrectionLevel::Normal,
            EnglishProtectionLevel::Balanced),
        "Invalid accented URL token cannot use repeated modifier escape");

    const NativeUrlResult normal_key_correction =
        run_native_url(InputMethod::Telex, L"tuyetn");
    assert_eq(normal_key_correction.host_text, L"tuy\u1EC1n",
              "URL non-modifier n preserves Normal typo correction");
    assert_true(normal_key_correction.readwrite_action_count == 1,
                "URL non-modifier correction claims only its transforming key");

    // In Telex the standard spelling of a syllable is that syllable, in the
    // address bar as anywhere: re+s is ré at both levels, and the English word
    // is the mark key doubled.
    for (const EnglishProtectionLevel protection : {
             EnglishProtectionLevel::Balanced,
             EnglishProtectionLevel::EnglishFirst}) {
        assert_eq(run_native_url(InputMethod::Telex, L"res",
                                 CorrectionLevel::Normal, protection)
                      .host_text,
                  L"ré", "URL re+s is re with an acute");
        assert_eq(run_native_url(InputMethod::Telex, L"ress",
                                 CorrectionLevel::Normal, protection)
                      .host_text,
                  L"res", "URL ress types the English res");
    }

    const auto vni_url_digit =
        BuildBrowserUrlTypedReconversionCandidate(
            L"win", L'1', InputMethod::VNI,
            CorrectionLevel::Normal,
            EnglishProtectionLevel::Balanced);
    assert_true(
        !vni_url_digit &&
        vn_ime::DecideBrowserUrlKeyAction(
            TextMode::UrlNativeReconversion, false, true, false) ==
            UrlAction::NativeHostKey,
        "VNI URL code digits remain native without a transformed candidate");

    assert_true(
        vn_ime::DecideBrowserUrlKeyAction(
            TextMode::UrlNativeReconversion, false, false, false) ==
            UrlAction::NativeHostKey,
        "URL path punctuation, Backspace, Space, and navigation stay native");

    const std::wstring long_token(
        kMaxRawKeysPerComposition + 1, L'a');
    const auto latency_start = std::chrono::steady_clock::now();
    size_t long_rejections = 0;
    for (size_t i = 0; i < 1000; ++i) {
        if (!BuildBrowserUrlTypedReconversionCandidate(
                long_token, L's', InputMethod::Telex,
                CorrectionLevel::Normal,
                EnglishProtectionLevel::Balanced)) {
            ++long_rejections;
        }
    }
    const auto latency_elapsed =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - latency_start);
    assert_true(
        long_rejections == 1000 && latency_elapsed.count() < 100000,
        "Browser URL long-token guard rejects quickly");
}

void test_key_translation_without_state_mutation() {
    std::cout << "\nRunning test_key_translation_without_state_mutation..." << std::endl;

    BYTE keyboard_state[256]{};
    assert_true(
        reinterpret_cast<ULONG_PTR>(vn_ime::UsKeyboardLayoutHandle()) ==
            vn_ime::kUsKeyboardLayoutHandleValue &&
            vn_ime::kUsKeyboardLayoutHandleValue == 0x04090409u,
        "Vietnamese TSF profile uses the standard US substitute HKL");

    const std::array<wchar_t, 10> vietnamese_number_row{
        L'\u0111', L'\u0103', L'\u00e2', L'\u00ea', L'\u00f4',
        L'\u0300', L'\u0309', L'\u0303', L'\u0301', L'\u0323'};
    bool all_vni_digits_protected = true;
    for (UINT virtual_key = static_cast<UINT>('0');
         virtual_key <= static_cast<UINT>('9'); ++virtual_key) {
        bool vietnamese_layout_called = false;
        const wchar_t protected_vni_digit =
            vn_ime::TranslateVirtualKeyForInputMethod(
                virtual_key, 0, keyboard_state,
                reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x042a042a)),
                false, true,
                [&](UINT key, UINT, const BYTE*, LPWSTR buffer, int, UINT, HKL) {
                    vietnamese_layout_called = true;
                    buffer[0] = vietnamese_number_row[key - static_cast<UINT>('0')];
                    return 1;
                });
        all_vni_digits_protected = all_vni_digits_protected &&
            protected_vni_digit == static_cast<wchar_t>(virtual_key) &&
            !vietnamese_layout_called;
    }
    assert_true(
        all_vni_digits_protected,
        "All VNI number-row keys remain ASCII before Vietnamese layout translation");

    const wchar_t non_vni_translation =
        vn_ime::TranslateVirtualKeyForInputMethod(
            static_cast<UINT>('1'), 0x02, keyboard_state,
            reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x042a042a)),
            false, false,
            [](UINT, UINT, const BYTE*, LPWSTR buffer, int, UINT, HKL) {
                buffer[0] = L'\u0103';
                return 1;
            });
    assert_true(
        non_vni_translation == L'\u0103',
        "Non-VNI input still follows the active keyboard layout");

    keyboard_state[VK_SHIFT] = 0x80;
    const wchar_t shifted_vni_translation =
        vn_ime::TranslateVirtualKeyForInputMethod(
            static_cast<UINT>('1'), 0x02, keyboard_state,
            reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x042a042a)),
            false, true,
            [](UINT, UINT, const BYTE*, LPWSTR buffer, int, UINT, HKL) {
                buffer[0] = L'!';
                return 1;
            });
    assert_true(
        shifted_vni_translation == L'!',
        "Modified VNI number-row keys remain host-layout owned");
    keyboard_state[VK_SHIFT] = 0;

    const HKL expected_layout =
        reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x1234));
    UINT observed_flags = 0;
    bool forwarded_arguments = false;
    const wchar_t translated =
        vn_ime::TranslateVirtualKeyWithoutStateMutation(
            static_cast<UINT>('A'), 0x1E, keyboard_state,
            expected_layout, false,
            [&](UINT virtual_key, UINT scan_code, const BYTE* state,
                LPWSTR buffer, int buffer_size, UINT flags, HKL layout) {
                observed_flags = flags;
                forwarded_arguments = virtual_key == static_cast<UINT>('A') &&
                    scan_code == 0x1E && state == keyboard_state &&
                    buffer_size == 4 && layout == expected_layout;
                buffer[0] = L'a';
                return 1;
            });
    assert_true(
        translated == L'a' && forwarded_arguments,
        "Key translation forwards layout/state and returns the translated character");
    assert_true(
        observed_flags == vn_ime::kToUnicodeDoNotChangeKeyboardState,
        "Key translation requests no mutation of the dead-key state");

    const wchar_t dead_key =
        vn_ime::TranslateVirtualKeyWithoutStateMutation(
            VK_OEM_7, 0, keyboard_state, expected_layout, false,
            [](UINT, UINT, const BYTE*, LPWSTR, int, UINT, HKL) {
                return -1;
            });
    assert_true(
        dead_key == L'\0',
        "Dead-key results remain host-owned instead of becoming IME text");

    const wchar_t numpad_digit =
        vn_ime::TranslateVirtualKeyWithoutStateMutation(
            VK_NUMPAD7, 0, keyboard_state, expected_layout, true,
            [](UINT, UINT, const BYTE*, LPWSTR, int, UINT, HKL) {
                return 0;
            });
    assert_true(
        numpad_digit == L'7',
        "NumLock fallback remains unchanged when translation returns no character");

    // Test Legacy Vietnamese layout detection & sanitization
    const HKL legacy_vntc_full = reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x042a042a));
    const HKL legacy_vntc_bare = reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x0000042a));
    const HKL us_layout = vn_ime::UsKeyboardLayoutHandle();
    const HKL french_layout = reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x040c040c));

    assert_true(vn_ime::IsLegacyVietnameseLayout(legacy_vntc_full),
                "IsLegacyVietnameseLayout detects 0x042a042a");
    assert_true(vn_ime::IsLegacyVietnameseLayout(legacy_vntc_bare),
                "IsLegacyVietnameseLayout detects 0x0000042a");
    assert_true(!vn_ime::IsLegacyVietnameseLayout(us_layout),
                "IsLegacyVietnameseLayout returns false for US layout");
    const HKL neokey_layout = reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x0409042a));
    assert_true(!vn_ime::IsLegacyVietnameseLayout(neokey_layout),
                "IsLegacyVietnameseLayout returns false for Neokey's 0x0409042a layout");
    assert_true(!vn_ime::IsLegacyVietnameseLayout(french_layout),
                "IsLegacyVietnameseLayout returns false for French layout");
    // The physical layout and the input language are independent halves of an
    // HKL. "English (US)" paired with the Vietnamese keyboard still types
    // ă â ê ô on the number row, so the layout half has to be checked on its
    // own - a language-only test let this configuration through.
    const HKL vn_layout_us_language =
        reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x042a0409));
    assert_true(vn_ime::IsLegacyVietnameseLayout(vn_layout_us_language),
                "IsLegacyVietnameseLayout detects the Vietnamese layout under a non-Vietnamese language");
    // The Telex bracket keys are asked of the sanitized layout. The legacy
    // Vietnamese layout puts u-horn and o-horn on them, and asking it directly
    // turned every bracket down - Telex [ and ] did nothing in Notepad.
    assert_true(vn_ime::IsBracketKeyForLayout(VK_OEM_4, legacy_vntc_full) &&
                    vn_ime::IsBracketKeyForLayout(VK_OEM_6, legacy_vntc_full) &&
                    vn_ime::IsBracketKeyForLayout(VK_OEM_4, neokey_layout) &&
                    vn_ime::IsBracketKeyForLayout(VK_OEM_6, us_layout) &&
                    vn_ime::IsBracketKeyForLayout(VK_OEM_4, vn_layout_us_language),
                "IsBracketKeyForLayout finds the brackets through the legacy Vietnamese layout");
    assert_true(!vn_ime::IsBracketKeyForLayout('A', neokey_layout) &&
                    !vn_ime::IsBracketKeyForLayout(VK_OEM_1, us_layout),
                "IsBracketKeyForLayout is only the two bracket keys");
    assert_true(vn_ime::SanitizeKeyboardLayoutForInputMethod(
                    vn_layout_us_language) == us_layout,
                "Vietnamese layout under a US language is sanitized to the US layout");
    const HKL vn_layout_french_language =
        reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x042a040c));
    assert_true(vn_ime::IsLegacyVietnameseLayout(vn_layout_french_language),
                "IsLegacyVietnameseLayout detects the Vietnamese layout under any other language");
    // Neokey over a keyboard chosen in the settings window
    // (keyboard_layouts.hpp): Vietnamese language, that layout's id above it.
    for (const vn_ime::KeyboardLayoutChoice& choice :
         vn_ime::kKeyboardLayoutChoices) {
        const HKL neokey_over_choice = vn_ime::NeokeyInputHandle(choice.id);
        assert_true(!vn_ime::IsLegacyVietnameseLayout(neokey_over_choice) &&
                        vn_ime::SanitizeKeyboardLayoutForInputMethod(
                            neokey_over_choice) == neokey_over_choice,
                    "Neokey over a chosen keyboard is not the legacy Vietnamese layout");
    }
    assert_true(vn_ime::NeokeyInputHandle(0x040C) ==
                        reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x040c042a)) &&
                    vn_ime::KeyboardLayoutHandle(0x040C) ==
                        reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x040c040c)) &&
                    vn_ime::KeyboardLayoutHandle(vn_ime::kDefaultKeyboardLayoutId) == us_layout,
                "keyboard handles put the layout id above the language");
    // A Vietnamese input over a layout that is not on the list is still taken
    // for the legacy one, as before the list existed.
    assert_true(vn_ime::IsLegacyVietnameseLayout(
                    reinterpret_cast<HKL>(static_cast<ULONG_PTR>(0x0411042a))),
                "IsLegacyVietnameseLayout still catches an unlisted layout under Vietnamese");
    assert_true(vn_ime::SanitizeKeyboardLayoutId(0x0411) == vn_ime::kDefaultKeyboardLayoutId &&
                    vn_ime::SanitizeKeyboardLayoutId(0x042a) == vn_ime::kDefaultKeyboardLayoutId &&
                    vn_ime::SanitizeKeyboardLayoutId(0x0807) == 0x0807,
                "a stored keyboard that is not on the list reads as US");

    // AZERTY types its digits with Shift - and, with Caps Lock on, without.
    // Asked of a stand-in that behaves like the French layout for VK '1'.
    const auto french_number_row =
        [](UINT virtual_key, UINT, const BYTE* state, LPWSTR buffer, int,
           UINT, HKL) {
            if (virtual_key != '1') {
                return 0;
            }
            const bool shift = (state[VK_SHIFT] & 0x80) != 0;
            const bool caps = (state[VK_CAPITAL] & 0x01) != 0;
            buffer[0] = shift != caps ? L'1' : L'&';
            return 1;
        };
    const auto us_number_row =
        [](UINT virtual_key, UINT, const BYTE* state, LPWSTR buffer, int,
           UINT, HKL) {
            if (virtual_key != '1') {
                return 0;
            }
            buffer[0] = (state[VK_SHIFT] & 0x80) != 0 ? L'!' : L'1';
            return 1;
        };
    const HKL french_neokey = vn_ime::NeokeyInputHandle(0x040C);
    assert_true(vn_ime::DigitsNeedShift(french_neokey, false, french_number_row) &&
                    !vn_ime::DigitsNeedShift(french_neokey, true, french_number_row),
                "DigitsNeedShift follows AZERTY and its Caps Lock");
    assert_true(!vn_ime::DigitsNeedShift(neokey_layout, false, us_number_row) &&
                    !vn_ime::DigitsNeedShift(neokey_layout, true, us_number_row),
                "DigitsNeedShift is false on US, Caps Lock or not");

    assert_true(vn_ime::SanitizeKeyboardLayoutForInputMethod(legacy_vntc_full) == us_layout,
                "SanitizeKeyboardLayoutForInputMethod maps legacy Vietnamese to US layout");
    assert_true(vn_ime::SanitizeKeyboardLayoutForInputMethod(legacy_vntc_bare) == us_layout,
                "SanitizeKeyboardLayoutForInputMethod maps bare 0x042a to US layout");
    assert_true(vn_ime::SanitizeKeyboardLayoutForInputMethod(neokey_layout) == neokey_layout,
                "SanitizeKeyboardLayoutForInputMethod preserves Neokey's layout");
    assert_true(vn_ime::SanitizeKeyboardLayoutForInputMethod(us_layout) == us_layout,
                "SanitizeKeyboardLayoutForInputMethod preserves US layout");
    assert_true(vn_ime::SanitizeKeyboardLayoutForInputMethod(french_layout) == french_layout,
                "SanitizeKeyboardLayoutForInputMethod preserves European layout");
}

void test_reconversion_helpers() {
    std::cout << "\nRunning test_reconversion_helpers..." << std::endl;

    // Test IsToneKey
    assert_true(rules::IsToneKey(L's', InputMethod::Telex), "IsToneKey(s, Telex)");
    assert_true(rules::IsToneKey(L'f', InputMethod::Telex), "IsToneKey(f, Telex)");
    assert_true(rules::IsToneKey(L'r', InputMethod::Telex), "IsToneKey(r, Telex)");
    assert_true(rules::IsToneKey(L'x', InputMethod::Telex), "IsToneKey(x, Telex)");
    assert_true(rules::IsToneKey(L'j', InputMethod::Telex), "IsToneKey(j, Telex)");
    assert_true(rules::IsToneKey(L'z', InputMethod::Telex), "IsToneKey(z, Telex)");
    assert_true(!rules::IsToneKey(L'a', InputMethod::Telex), "!IsToneKey(a, Telex)");
    
    assert_true(rules::IsToneKey(L'1', InputMethod::VNI), "IsToneKey(1, VNI)");
    assert_true(rules::IsToneKey(L'2', InputMethod::VNI), "IsToneKey(2, VNI)");
    assert_true(rules::IsToneKey(L'3', InputMethod::VNI), "IsToneKey(3, VNI)");
    assert_true(rules::IsToneKey(L'4', InputMethod::VNI), "IsToneKey(4, VNI)");
    assert_true(rules::IsToneKey(L'5', InputMethod::VNI), "IsToneKey(5, VNI)");
    assert_true(rules::IsToneKey(L'0', InputMethod::VNI), "IsToneKey(0, VNI)");
    assert_true(!rules::IsToneKey(L'6', InputMethod::VNI), "!IsToneKey(6, VNI)");

    // Test IsWordChar
    assert_true(rules::IsWordChar(L'a'), "IsWordChar(a)");
    assert_true(rules::IsWordChar(L'đ'), "IsWordChar(đ)");
    assert_true(rules::IsWordChar(L'ư'), "IsWordChar(ư)");
    assert_true(!rules::IsWordChar(L' '), "!IsWordChar(space)");
    assert_true(!rules::IsWordChar(L'.'), "!IsWordChar(dot)");

    // Test ReconstructRawKeys - Telex
    assert_eq(rules::ReconstructRawKeys(L"hoang", InputMethod::Telex), L"hoang", "ReconstructRawKeys: hoang");
    assert_eq(rules::ReconstructRawKeys(L"hoàng", InputMethod::Telex), L"hoangf", "ReconstructRawKeys: hoàng -> hoangf");
    assert_eq(rules::ReconstructRawKeys(L"đường", InputMethod::Telex), L"duongdwf", "ReconstructRawKeys: đường -> duongdwf");
    assert_eq(rules::ReconstructRawKeys(L"Đường", InputMethod::Telex), L"Duongdwf", "ReconstructRawKeys: Đường -> Duongdwf");
    
    // Test ReconstructRawKeys - VNI
    assert_eq(rules::ReconstructRawKeys(L"hoàng", InputMethod::VNI), L"hoang2", "ReconstructRawKeys: hoàng VNI -> hoang2");
    assert_eq(rules::ReconstructRawKeys(L"đường", InputMethod::VNI), L"duong972", "ReconstructRawKeys: đường VNI -> duong972");

    auto assert_span = [](std::wstring_view text, size_t sel_start, size_t sel_end,
                          size_t expected_start, size_t expected_end,
                          const std::string& name) {
        auto span = rules::ResolveReconversionSpan(text, sel_start, sel_end);
        assert_true(span.has_value(), name + " resolves");
        if (span) {
            assert_true(span->start == expected_start && span->end == expected_end, name + " selects whole word");
        }
    };

    assert_span(L"duong", 2, 2, 0, 5, "Caret inside duong");
    assert_span(L"duong", 0, 0, 0, 5, "Caret at start of duong");
    assert_span(L"duong", 5, 5, 0, 5, "Caret at end of duong");
    assert_span(L"nguoi", 3, 3, 0, 5, "Caret inside nguoi");
    assert_span(L"hoang", 2, 2, 0, 5, "Caret inside hoang");
    assert_span(L"giua", 2, 2, 0, 4, "Caret inside giua");
    assert_span(L"duong", 1, 4, 0, 5, "Selection within word");

    assert_true(!rules::ResolveReconversionSpan(L"hoang  ", 7, 7).has_value(), "No reconversion after spaces");
    assert_true(!rules::ResolveReconversionSpan(L"hoang\t", 6, 6).has_value(), "No reconversion after tab");
    assert_true(!rules::ResolveReconversionSpan(L"thị ", 4, 4).has_value(), "VNI digit after spaced toned word stays literal");
    assert_true(!rules::ResolveReconversionSpan(L"hoang.", 6, 6).has_value(), "No reconversion after punctuation");
    assert_true(!rules::ResolveReconversionSpan(L"hoang\n", 6, 6).has_value(), "No reconversion after newline");
    assert_true(!rules::ResolveReconversionSpan(L"duong dep", 1, 7).has_value(), "No multi-word reconversion selection");
    assert_true(!rules::ResolveReconversionSpan(L"duong", 2, 2, true, false).has_value(), "Reject left-truncated token");
    assert_true(!rules::ResolveReconversionSpan(L"duong", 2, 2, false, true).has_value(), "Reject right-truncated token");
    std::wstring long_token(kMaxRawKeysPerComposition + 1, L'a');
    assert_true(!rules::ResolveReconversionSpan(
                    long_token,
                    long_token.length() / 2,
                    long_token.length() / 2,
                    false,
                    false,
                    kMaxRawKeysPerComposition).has_value(),
                "Reject reconversion span that exceeds max token length");

    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
        const auto edit = BuildReconversionEdit(L"re", 2, 2, L's', method);
        assert_true(edit.has_value(),
                    "Explicit Vietnamese reconversion bypasses English protection");
        if (edit) {
            assert_eq(edit->replacement, L"r\u00E9",
                      "Committed re + s reconverts to Vietnamese re acute");
        }
    }
}

void test_golden_corpus() {
    std::cout << "\nRunning test_golden_corpus..." << std::endl;

    struct CorpusCase {
        InputMethod method;
        std::wstring_view keys;
        std::wstring expected;
        const char* name;
    };

    const std::vector<CorpusCase> cases = {
        {InputMethod::SimpleTelex, L"hoangs", L"ho\u00E1ng", "SimpleTelex: hoangs -> hoang acute"},
        {InputMethod::SimpleTelex, L"dduongwf", L"\u0111\u01B0\u1EDDng", "SimpleTelex: dduongwf -> duong"},
        {InputMethod::SimpleTelex, L"vietes", L"vi\u1EBFt", "SimpleTelex: vietes -> viet acute"},
        {InputMethod::Telex, L"cmd.exe", L"cmd.exe", "Punctuation bypass: cmd.exe"},
        {InputMethod::Telex, L"name@", L"name@", "Special char bypass: name@"},
        {InputMethod::Telex, L"vietes.", L"vietes.", "Core punctuation remains raw; TSF commits punctuation"},
        {InputMethod::Telex, L"github", L"github", "English mixed: github"},
        {InputMethod::Telex, L"CMake", L"CMake", "English mixed uppercase: CMake"},
        {InputMethod::Telex, L"Vietes", L"Vi\u1EBFt", "Uppercase mixed: Vietes -> Viet"},
        {InputMethod::Telex, L"HOANGF", L"HO\u00C0NG", "Uppercase mixed: HOANGF -> HOANG grave"},
        {InputMethod::Telex, L"kroong", L"kr\u00F4ng", "Telex place name: kroong -> krong circumflex"},
        {InputMethod::Telex, L"Buks", L"B\u00FAk", "Telex place name: Buks -> Buk acute"},
        {InputMethod::VNI, L"Viet61", L"Vi\u1EBFt", "VNI uppercase mixed: Viet61 -> Viet"},
        {InputMethod::VNI, L"krong6", L"kr\u00F4ng", "VNI place name: krong6 -> krong circumflex"},
        {InputMethod::VNI, L"Bu1k", L"B\u00FAk", "VNI place name: Bu1k -> Buk acute"},
    };

    for (const auto& c : cases) {
        assert_engine_output(c.method, c.keys, c.expected, c.name);
    }

    assert_eq(type_text_committing_on_spaces(InputMethod::Telex, L"vietes nam"), L"vi\u1EBFt nam", "Multi-word: vietes nam");
    assert_eq(type_text_committing_on_spaces(InputMethod::Telex, L"github vietes"), L"github vi\u1EBFt", "Multi-word mixed English/Vietnamese");
    assert_eq(type_text_committing_on_spaces(InputMethod::VNI, L"Krong6 Bu1k"),
              L"Kr\u00F4ng B\u00FAk",
              "Multi-word VNI place name: Krong6 Bu1k");
    assert_eq(type_text_committing_on_spaces(InputMethod::Telex, L"Kroong Buks"),
              L"Kr\u00F4ng B\u00FAk",
              "Multi-word Telex place name: Kroong Buks");
}

void test_reconversion_ad_hoc_corpus() {
    std::cout << "\nRunning test_reconversion_ad_hoc_corpus..." << std::endl;

    auto apply_reconversion_key = [](std::wstring& text, size_t& caret, wchar_t key, InputMethod method,
                                     const std::string& test_name) {
        auto edit = BuildReconversionEdit(text, caret, caret, key, method);
        assert_true(edit.has_value(), test_name + " has edit");
        if (!edit) {
            return;
        }
        text.replace(edit->start, edit->end - edit->start, edit->replacement);
        caret = edit->start + edit->selection_start;
    };

    auto assert_candidate = [](std::wstring_view committed_word, wchar_t key, InputMethod method,
                               const std::wstring& expected, const std::string& test_name) {
        auto candidate = BuildReconversionCandidate(committed_word, key, method);
        assert_true(candidate.has_value(), test_name + " has candidate");
        if (candidate) {
            assert_eq(*candidate, expected, test_name);
        }
    };

    assert_candidate(L"hoang", L's', InputMethod::Telex, L"ho\u00E1ng", "Ad-hoc reconversion: hoang + s");
    assert_candidate(L"hoang", L'f', InputMethod::Telex, L"ho\u00E0ng", "Ad-hoc reconversion: hoang + f");
    assert_candidate(L"ho\u00E0ng", L's', InputMethod::Telex, L"ho\u00E1ng", "Ad-hoc reconversion: hoang grave + s");
    assert_candidate(L"duong", L'w', InputMethod::Telex, L"d\u01B0\u01A1ng", "Ad-hoc reconversion: duong + w");
    assert_candidate(L"hoang", L'1', InputMethod::VNI, L"ho\u00E1ng", "Ad-hoc reconversion VNI: hoang + 1");
    assert_candidate(L"thuo", L'6', InputMethod::VNI, L"thu\u00F4", "Ad-hoc reconversion VNI: thuo + 6");
    assert_candidate(L"thuoc", L'6', InputMethod::VNI, L"thu\u00F4c", "Ad-hoc reconversion VNI: thuoc + 6");
    assert_candidate(L"nguoi", L'7', InputMethod::VNI, L"ng\u01B0\u01A1i", "Full-token reconversion VNI: nguoi + 7");
    assert_candidate(L"giua", L'7', InputMethod::VNI, L"gi\u01B0a", "Full-token reconversion VNI: giua + 7");
    assert_candidate(L"quo", L'7', InputMethod::VNI, L"qu\u01A1", "Full-token reconversion VNI: quo + 7");
    assert_candidate(L"hư", L'u', InputMethod::Telex, L"hưu", "Ad-hoc reconversion: hư + u");
    assert_candidate(L"hưu", L'x', InputMethod::Telex, L"hữu", "Ad-hoc reconversion: hưu + x");

    assert_candidate(L"chúc", L's', InputMethod::Telex, L"chuc", "Tone toggle: chúc + s -> chuc");
    assert_candidate(L"bạn", L'j', InputMethod::Telex, L"ban", "Tone toggle: bạn + j -> ban");
    assert_candidate(L"làm", L'f', InputMethod::Telex, L"lam", "Tone toggle: làm + f -> lam");
    assert_candidate(L"đường", L'w', InputMethod::Telex, L"đường", "Redundant modifier: đường + w -> đường");
    assert_candidate(L"người", L'w', InputMethod::Telex, L"người", "Redundant modifier: người + w -> người");
    assert_candidate(L"huế", L's', InputMethod::Telex, L"huê", "Tone toggle: huế + s -> huê");
    assert_candidate(L"huê", L's', InputMethod::Telex, L"huế", "Tone addition: huê + s -> huế");
    assert_candidate(L"thuở", L'r', InputMethod::Telex, L"thuơ", "Tone toggle: thuở + r -> thuơ");

    assert_true(!BuildReconversionCandidate(L"github", L's', InputMethod::Telex).has_value(),
                "Invalid English reconversion is rejected");

    auto rename_edit = BuildReconversionEdit(L"duong.txt", 2, 2, L'w', InputMethod::Telex);
    assert_true(rename_edit.has_value(), "Win32 edit reconversion resolves filename token");
    if (rename_edit) {
        assert_true(rename_edit->start == 0 && rename_edit->end == 5,
                    "Win32 edit reconversion replaces only filename stem");
        assert_true(rename_edit->selection_start == 2 && rename_edit->selection_end == 2,
                    "Win32 edit reconversion preserves caret offset");
        assert_eq(rename_edit->replacement, L"d\u01B0\u01A1ng", "Win32 edit reconversion replacement");
    }

    assert_true(!BuildReconversionEdit(L"tay", 0, 0, L'c', InputMethod::Telex).has_value(),
                "Typed c before tay starts new text instead of reconverting tay");
    assert_true(!BuildReconversionEdit(L"ray", 0, 0, L'c', InputMethod::Telex).has_value(),
                "Typed c before ray starts new text instead of reconverting ray");
    assert_true(!BuildReconversionEdit(L"may", 0, 0, L'c', InputMethod::Telex).has_value(),
                "Typed c before may starts new text instead of reconverting may");
    assert_true(!BuildReconversionEdit(L"tay", 0, 3, L'c', InputMethod::Telex).has_value(),
                "Typed c over selected tay replaces selection instead of reconverting");

    auto start_tone_edit = BuildReconversionEdit(L"hoang", 0, 0, L'f', InputMethod::Telex);
    assert_true(start_tone_edit.has_value(), "Tone reconversion at token start remains enabled");
    if (start_tone_edit) {
        assert_eq(start_tone_edit->replacement, L"ho\u00E0ng", "Tone reconversion at token start replacement");
    }

    auto selected_edit = BuildReconversionEdit(L"xx hoang yy", 3, 7, L'f', InputMethod::Telex);
    assert_true(selected_edit.has_value(), "Win32 edit reconversion expands selection inside token");
    if (selected_edit) {
        assert_true(selected_edit->start == 3 && selected_edit->end == 8,
                    "Win32 edit reconversion selection target bounds");
        assert_eq(selected_edit->replacement, L"ho\u00E0ng", "Win32 edit selected token replacement");
    }

    assert_true(!BuildReconversionEdit(L"duong dep", 1, 7, L'w', InputMethod::Telex).has_value(),
                "Win32 edit reconversion rejects multi-word selection");
    assert_true(!BuildReconversionEdit(L"duong", 2, 2, L'w', InputMethod::Telex, true, false).has_value(),
                "Win32 edit reconversion rejects left-truncated token");

    auto final_u_edit = BuildReconversionEdit(L"h\u01B0", 2, 2, L'u', InputMethod::Telex);
    assert_true(final_u_edit.has_value(), "Typed u at token end still supports hư -> hưu reconversion");
    if (final_u_edit) {
        assert_eq(final_u_edit->replacement, L"h\u01B0u", "Typed u at token end replacement");
        assert_true(final_u_edit->selection_start == 3 && final_u_edit->selection_end == 3,
                    "Typed u at token end moves caret after inserted u");
    }

    std::wstring vni_viet = L"v\u00EDt";
    size_t vni_viet_caret = 2;
    apply_reconversion_key(vni_viet, vni_viet_caret, L'e', InputMethod::VNI,
                           "VNI insert e before final t in vit");
    apply_reconversion_key(vni_viet, vni_viet_caret, L'6', InputMethod::VNI,
                           "VNI apply circumflex after inserted e in viet");
    assert_eq(vni_viet, L"vi\u1EBFt", "VNI caret edit: vit + e + 6 -> viet");

    std::wstring vni_doan = L"\u0111\u00F2n";
    size_t vni_doan_caret = 2;
    apply_reconversion_key(vni_doan, vni_doan_caret, L'a', InputMethod::VNI,
                           "VNI insert a before final n in don");
    assert_eq(vni_doan, L"\u0111o\u00E0n", "VNI caret edit: don + a -> doan");

    std::wstring vni_tien = L"t\u00EDn";
    size_t vni_tien_caret = 2;
    apply_reconversion_key(vni_tien, vni_tien_caret, L'e', InputMethod::VNI,
                           "VNI insert e before final n in tin");
    apply_reconversion_key(vni_tien, vni_tien_caret, L'6', InputMethod::VNI,
                           "VNI apply circumflex after inserted e in tien");
    assert_eq(vni_tien, L"ti\u1EBFn", "VNI caret edit: tin + e + 6 -> tien");

    std::wstring vni_upper_viet = L"V\u00EDt";
    size_t vni_upper_viet_caret = 2;
    apply_reconversion_key(vni_upper_viet, vni_upper_viet_caret, L'e', InputMethod::VNI,
                           "VNI insert e before final t in uppercase Vit");
    apply_reconversion_key(vni_upper_viet, vni_upper_viet_caret, L'6', InputMethod::VNI,
                           "VNI apply circumflex after inserted e in uppercase Viet");
    assert_eq(vni_upper_viet, L"Vi\u1EBFt", "VNI caret edit: Vit + e + 6 -> Viet");

    // "gửi" reconversion test case
    std::wstring vni_gui = L"g\u1EEDi"; // gửi
    size_t vni_gui_caret = 3;
    apply_reconversion_key(vni_gui, vni_gui_caret, L'1', InputMethod::VNI,
                           "VNI change tone of gửi to acute");
    assert_eq(vni_gui, L"g\u1EE9i", "VNI caret edit: gửi + 1 -> gứi");

    apply_reconversion_key(vni_gui, vni_gui_caret, L'0', InputMethod::VNI,
                           "VNI clear tone of gứi");
    assert_eq(vni_gui, L"g\u01B0i", "VNI caret edit: gứi + 0 -> gưi");

    // Start of word reconversion prevention tests
    assert_true(!BuildReconversionEdit(L"chu\u1ED7i", 0, 0, L'1', InputMethod::VNI).has_value(),
                "Typed VNI 1 before chuỗi does not trigger reconversion");
    assert_true(BuildReconversionEdit(L"chu\u1ED7i", 0, 0, L's', InputMethod::Telex).has_value(),
                "Typed Telex s before chuỗi triggers reconversion");

    std::wstring telex_viet = L"v\u00EDt";
    size_t telex_viet_caret = 2;
    apply_reconversion_key(telex_viet, telex_viet_caret, L'e', InputMethod::Telex,
                           "Telex insert e before final t in vit");
    apply_reconversion_key(telex_viet, telex_viet_caret, L'e', InputMethod::Telex,
                           "Telex apply circumflex after inserted e in viet");
    assert_eq(telex_viet, L"vi\u1EBFt", "Telex caret edit: vit + e + e -> viet");

    std::wstring telex_doan = L"\u0111\u00F2n";
    size_t telex_doan_caret = 2;
    apply_reconversion_key(telex_doan, telex_doan_caret, L'a', InputMethod::Telex,
                           "Telex insert a before final n in don");
    assert_eq(telex_doan, L"\u0111o\u00E0n", "Telex caret edit: don + a -> doan");
}

// A box rewritten in place, with nothing composing: Explorer's rename box,
// Scintilla, Telegram. `text` has a | where the caret is. Each key is given to
// the rules the way those paths do, and goes in as typed when they decline it.
std::wstring type_in_place(
    std::wstring text, std::wstring_view keys, InputMethod method,
    bool move_between_keys = false) {
    size_t caret = text.find(L'|');
    text.erase(caret, 1);
    ReconversionRepeat repeat;
    const int window = 0;
    for (const wchar_t key : keys) {
        std::optional<ReconversionEdit> edit =
            repeat.SecondPress(text, caret, caret, key, &window, caret);
        if (!edit) {
            edit = BuildReconversionEdit(text, caret, caret, key, method);
        }
        if (edit) {
            const std::wstring before = text;
            const size_t after = edit->start + edit->selection_end;
            text.replace(edit->start, edit->end - edit->start, edit->replacement);
            repeat.Remember(
                before, caret, caret, key, method, *edit, &window, after);
            caret = after;
        } else {
            repeat.Clear();
            text.insert(caret, 1, key);
            ++caret;
        }
        if (move_between_keys) {
            repeat.Clear();
        }
    }
    text.insert(caret, 1, L'|');
    return text;
}

// "Dec10" could not be typed into a file name: each 1 put the tone on Dec or
// took it off again. Pressed twice, a mark key is the key, as it is in a
// composition.
void test_reconversion_second_press() {
    std::cout << "\nRunning test_reconversion_second_press..." << std::endl;
    const InputMethod vni = InputMethod::VNI;
    const InputMethod telex = InputMethod::Telex;

    assert_eq(type_in_place(L"DUKT_DSA_Dec|0_2026_rev01.xlsx", L"1", vni),
              L"DUKT_DSA_D\u00E9c|0_2026_rev01.xlsx", "Dec + 1 is still the tone");
    assert_eq(type_in_place(L"DUKT_DSA_Dec|0_2026_rev01.xlsx", L"11", vni),
              L"DUKT_DSA_Dec1|0_2026_rev01.xlsx", "Dec + 11 types the 1");
    assert_eq(type_in_place(L"DUKT_DSA_Dec|_2026.xlsx", L"110", vni),
              L"DUKT_DSA_Dec10|_2026.xlsx", "Dec + 110 is Dec10");
    assert_eq(type_in_place(L"Dec|", L"1111", vni), L"Dec111|",
              "Every further 1 is a 1");

    assert_eq(type_in_place(L"thu|", L"77", vni), L"thu7|", "thu + 77 is thu7");
    assert_eq(type_in_place(L"tho|", L"66", vni), L"tho6|", "tho + 66 is tho6");
    assert_eq(type_in_place(L"do|", L"99", vni), L"do9|", "do + 99 is do9");
    assert_eq(type_in_place(L"do|", L"ss", telex), L"dos|", "do + ss is dos");
    assert_eq(type_in_place(L"do|", L"sS", telex), L"doS|",
              "The second key goes in with its own case");
    assert_eq(type_in_place(L"thu|", L"ww", telex), L"thuw|", "thu + ww is thuw");

    // The word as it was before the first press, marks and all.
    assert_eq(type_in_place(L"M\u1EE5c|.docx", L"5", vni), L"Muc|.docx",
              "The tone key a word already has takes the tone off");
    assert_eq(type_in_place(L"M\u1EE5c|.docx", L"55", vni),
              L"M\u1EE5c5|.docx", "A toned word + 55 is the same word and a 5");
    assert_eq(type_in_place(L"Ph\u01B0\u1EDDng|.docx", L"11", vni),
              L"Ph\u01B0\u1EDDng1|.docx", "Another tone is put back too");

    // With the caret inside the word the key goes in where the caret is.
    assert_eq(type_in_place(L"ho|ang", L"11", vni), L"ho1|ang",
              "Caret inside the word: the key goes in at the caret");

    // a, e, o, d and w go in as letters first; the next one is the mark.
    assert_eq(type_in_place(L"b|", L"aa", telex), L"b\u00E2|", "b + aa is a circumflex");
    assert_eq(type_in_place(L"b|", L"aaa", telex), L"baa|", "b + aaa is baa");
    assert_eq(type_in_place(L"vi|t", L"ee", telex), L"vi\u00EA|t",
              "vi|t + ee is still the circumflex");

    // Another key or a caret that moved makes it a first press again.
    assert_eq(type_in_place(L"hoang|", L"12", vni), L"ho\u00E0ng|",
              "A different tone key changes the tone");
    assert_eq(type_in_place(L"ma|", L"11", vni, true), L"ma|",
              "Forgotten in between, the key takes the tone off as before");

    ReconversionRepeat repeat;
    const int window = 0;
    const int other_window = 0;
    const auto edit = BuildReconversionEdit(L"Dec", 3, 3, L'1', vni);
    assert_true(edit.has_value(), "Dec + 1 reconverts");
    if (edit) {
        repeat.Remember(L"Dec", 3, 3, L'1', vni, *edit, &window, 3);
        const std::wstring after = L"D\u00E9c";
        assert_true(repeat.SecondPress(after, 3, 3, L'1', &window, 3).has_value() &&
                        repeat.SecondPress(after, 3, 3, L'1', &window, 3).has_value(),
                    "Asking does not use the answer up: the test sink asks first");
        assert_true(!repeat.SecondPress(after, 3, 3, L'2', &window, 3) &&
                        !repeat.SecondPress(after, 3, 3, L'1', &other_window, 3) &&
                        !repeat.SecondPress(after, 3, 3, L'1', &window, 8) &&
                        !repeat.SecondPress(after, 0, 3, L'1', &window, 3) &&
                        !repeat.SecondPress(L"D\u00E9n", 3, 3, L'1', &window, 3) &&
                        !repeat.SecondPress(L"D\u00E9ch", 3, 3, L'1', &window, 3) &&
                        !repeat.SecondPress(L"D\u00E9", 2, 2, L'1', &window, 3),
                    "Another key, window, caret, selection or word is not the second press");
        repeat.Clear();
        assert_true(!repeat.SecondPress(after, 3, 3, L'1', &window, 3),
                    "Cleared, nothing is remembered");
        repeat.Remember(L"Dec", 0, 3, L'1', vni, *edit, &window, 3);
        assert_true(!repeat.SecondPress(after, 3, 3, L'1', &window, 3),
                    "A key that replaced a selection is not remembered");
    }
}

void test_excel_formula_context() {
    std::cout << "\nRunning test_excel_formula_context..." << std::endl;

    assert_true(ClassifyExcelFormulaPrefix(L"=std") == ExcelFormulaInputKind::FormulaSyntax,
                "Excel formula function token is native syntax");
    assert_true(ClassifyExcelFormulaPrefix(L"=IF(A1,ST") == ExcelFormulaInputKind::FormulaSyntax,
                "Excel nested function token is native syntax");
    assert_true(ClassifyExcelFormulaPrefix(L"=\"kiemr") == ExcelFormulaInputKind::QuotedText,
                "Excel formula string permits Vietnamese composition");
    assert_true(ClassifyExcelFormulaPrefix(L"=IF(A1,\"kiemr") == ExcelFormulaInputKind::QuotedText,
                "Excel function string permits Vietnamese composition");
    assert_true(ClassifyExcelFormulaPrefix(L"=\"a\"\"kiemr") == ExcelFormulaInputKind::QuotedText,
                "Excel escaped quote remains inside string");
    assert_true(ClassifyExcelFormulaPrefix(L"=\"a\"\"\"") == ExcelFormulaInputKind::FormulaSyntax,
                "Excel closing quote returns to formula syntax");
    assert_true(ClassifyExcelFormulaPrefix(L"") == ExcelFormulaInputKind::NotFormula,
                "Excel empty cell prefix is not formula syntax");
    assert_true(ClassifyExcelFormulaPrefix(L"   ") == ExcelFormulaInputKind::NotFormula,
                "Excel whitespace only prefix is not formula syntax");
    assert_true(ClassifyExcelFormulaPrefix(L"SUM(A1)") == ExcelFormulaInputKind::NotFormula,
                "Excel formula name without equals is not formula syntax");
    assert_true(ClassifyExcelFormulaPrefix(L"x = y") == ExcelFormulaInputKind::NotFormula,
                "Excel equation with equals in middle is not formula syntax");
    assert_true(ClassifyExcelFormulaPrefix(L" =SUM(A1)") == ExcelFormulaInputKind::FormulaSyntax,
                "Excel formula with leading space before equals is formula syntax");
    assert_true(ClassifyExcelFormulaPrefix(L"kiemr") == ExcelFormulaInputKind::NotFormula,
                "Excel regular cell input is not formula syntax");
    assert_true(ClassifyExcelFormulaPrefix(L"=std", true) == ExcelFormulaInputKind::Unknown,
                "Excel truncated prefix is unknown");

    ExcelFormulaSessionState state = ExcelFormulaSessionState::Idle;
    state = AdvanceExcelFormulaSessionState(state, L'=');
    assert_true(state == ExcelFormulaSessionState::PendingFormulaStart,
                "Excel equals arms pending formula start");
    assert_true(MergeExcelFormulaSessionProbe(state, ExcelFormulaInputKind::Unknown) ==
                    ExcelFormulaSessionState::PendingFormulaStart,
                "Excel unknown TSF probe does not drop pending keyed state");
    state = AdoptPendingExcelFormulaSession(state);
    assert_true(state == ExcelFormulaSessionState::FormulaSyntax,
                "Excel pending formula adopts inline editor context");
    assert_true(AdoptPendingExcelFormulaSession(state) == ExcelFormulaSessionState::FormulaSyntax,
                "Excel formula context handoff is one-shot");
    state = AdvanceExcelFormulaSessionState(state, L's');
    assert_true(state == ExcelFormulaSessionState::FormulaSyntax,
                "Excel formula letters stay native syntax");
    state = AdvanceExcelFormulaSessionState(state, L'"');
    assert_true(state == ExcelFormulaSessionState::QuotedText,
                "Excel opening quote enables Vietnamese quoted text");
    state = AdvanceExcelFormulaSessionState(state, L'"');
    state = AdvanceExcelFormulaSessionState(state, L'"');
    assert_true(state == ExcelFormulaSessionState::QuotedText,
                "Excel escaped quote pair stays inside quoted text");
    state = AdvanceExcelFormulaSessionState(state, L'"');
    assert_true(state == ExcelFormulaSessionState::FormulaSyntax,
                "Excel closing quote returns to formula syntax mode");
    assert_true(MergeExcelFormulaSessionProbe(state, ExcelFormulaInputKind::Unknown) ==
                    ExcelFormulaSessionState::FormulaSyntax,
                "Excel unknown TSF probe does not drop keyed formula state");

    assert_true(
        ShouldStartExcelFormulaAtEntry(true),
        "Excel equals as the first printable entry starts formula mode");
    assert_true(
        !ShouldStartExcelFormulaAtEntry(false),
        "Excel equals after locally observed cell text stays ordinary text");

    assert_true(
        ShouldReenterExcelQuotedTextOnBackspace(true, 0),
        "Excel Backspace over the closing quote of an empty string re-enters quoted text");
    assert_true(
        !ShouldReenterExcelQuotedTextOnBackspace(true, 1),
        "Excel Backspace first removes formula syntax following a closed string");
    assert_true(
        !ShouldReenterExcelQuotedTextOnBackspace(false, 0),
        "Excel formula syntax without a closed string does not enter quoted text");

    state = AdvanceExcelFormulaSessionState(state, 0, true);
    assert_true(state == ExcelFormulaSessionState::Idle,
                "Excel reset event clears formula state");
    state = AdvanceExcelFormulaSessionState(ExcelFormulaSessionState::Idle, L'=');
    state = AdvanceExcelFormulaSessionState(state, 0, true);
    assert_true(state == ExcelFormulaSessionState::Idle,
                "Excel invalidating event clears pending handoff");
}

void test_reconstruct_roundtrip_corpus() {
    std::cout << "\nRunning test_reconstruct_roundtrip_corpus..." << std::endl;

    assert_eq(rules::ReconstructRawKeys(L"vi\u1EBFt", InputMethod::Telex), L"vietes", "Roundtrip raw Telex: viet");
    assert_eq(rules::ReconstructRawKeys(L"Vi\u1EBFt", InputMethod::Telex), L"Vietes", "Roundtrip raw Telex: Viet");
    assert_eq(rules::ReconstructRawKeys(L"\u0111\u01B0\u1EE3c", InputMethod::Telex), L"duocdwj", "Roundtrip raw Telex: duoc");
    assert_eq(rules::ReconstructRawKeys(L"vi\u1EBFt", InputMethod::VNI), L"viet61", "Roundtrip raw VNI: viet");
    assert_eq(rules::ReconstructRawKeys(L"\u0111\u01B0\u1EE3c", InputMethod::VNI), L"duoc975", "Roundtrip raw VNI: duoc");
}

void test_app_blocklist_config_helpers() {
    std::cout << "\nRunning test_app_blocklist_config_helpers..." << std::endl;
    using vn_ime::AppInputProfileOrigin;

    vn_ime::IMEConfig defaults;
    assert_true(defaults.enable_app_input_profiles &&
                    defaults.enable_auto_app_input_profiles &&
                    defaults.app_input_profiles.empty(),
                "Per-app profiles and automatic profile migration default safely enabled with no rules");
    assert_true(vn_ime::IsBuiltInNativeBypassProcess(L"taskmgr.exe"), "Task Manager is a built-in native bypass process");
    assert_true(vn_ime::IsBuiltInNativeBypassProcess(L"C:\\Windows\\System32\\Taskmgr.EXE"), "Task Manager path is normalized for built-in bypass");
    assert_true(!vn_ime::IsBuiltInNativeBypassProcess(L"notepad.exe"), "Notepad is not a built-in native bypass process");
    assert_true(!vn_ime::IsBuiltInNativeBypassProcess(L"explorer.exe"), "Explorer is not a built-in native bypass process");
    assert_true(!vn_ime::IsBuiltInNativeBypassProcess(L"winword.exe"), "Word is not a built-in native bypass process");
    assert_true(vn_ime::ShouldTreatShellSurfaceAsNative(false, true), "Shell file list without Edit focus stays native");
    assert_true(!vn_ime::ShouldTreatShellSurfaceAsNative(true, true), "Shell inline rename Edit is not native-bypassed");
    assert_true(!vn_ime::ShouldTreatShellSurfaceAsNative(false, false), "Non-shell text input is not native-bypassed");
    assert_true(vn_ime::ShouldUseNotepadPlusPlusDirectInline(L"notepad++.exe", L"Edit"),
                "Notepad++ Find/Replace Edit fields use direct inline replacement");
    assert_true(vn_ime::ShouldUseNotepadPlusPlusDirectInline(L"C:\\Tools\\Notepad++.EXE", L"Scintilla"),
                "Notepad++ main Scintilla editor uses direct inline replacement");
    assert_true(!vn_ime::ShouldUseNotepadPlusPlusDirectInline(L"notepad.exe", L"Edit"),
                "Plain Notepad Edit fields keep existing TSF behavior");
    assert_true(!vn_ime::ShouldUseNotepadPlusPlusDirectInline(L"notepad++.exe", L"ComboBox"),
                "Other Notepad++ controls keep existing TSF behavior");
    assert_true(vn_ime::ShouldCommitNotepadPlusPlusDirectInlineBoundary(L"notepad++.exe", L"Scintilla", L' '),
                "Notepad++ Scintilla direct inline commits native space boundary");
    assert_true(vn_ime::ShouldCommitNotepadPlusPlusDirectInlineBoundary(L"notepad++.exe", L"Edit", L' '),
                "Notepad++ Find/Replace direct inline commits native space boundary");
    assert_true(!vn_ime::ShouldCommitNotepadPlusPlusDirectInlineBoundary(L"notepad++.exe", L"Scintilla", L'a'),
                "Notepad++ direct inline letters are not commit boundaries");
    // Notepad before Windows 11 drew a composition over the text after the
    // caret; its Edit is written into directly. Windows 11's RichEdit is not.
    assert_true(vn_ime::ShouldUseClassicNotepadDirectInline(L"notepad.exe", L"Edit") &&
                    vn_ime::ShouldUseClassicNotepadDirectInline(L"C:\\Windows\\System32\\NOTEPAD.EXE", L"edit"),
                "Classic Notepad's Edit is written into directly");
    assert_true(!vn_ime::ShouldUseClassicNotepadDirectInline(L"notepad.exe", L"RichEditD2DPT") &&
                    !vn_ime::ShouldUseClassicNotepadDirectInline(L"notepad++.exe", L"Edit") &&
                    !vn_ime::ShouldUseClassicNotepadDirectInline(L"notepad.exe", L"ComboBox"),
                "Only classic Notepad's Edit: not Windows 11's Notepad, not Notepad++");
    assert_true(!vn_ime::ShouldCommitNotepadPlusPlusDirectInlineBoundary(L"notepad.exe", L"Edit", L' '),
                "Plain Notepad space keeps existing behavior");
    assert_true(vn_ime::CanContinueScintillaDirectInline(true, 10, 6, 16, 16),
                "Scintilla direct inline continues from fixed anchor after multibyte replacement");
    assert_true(!vn_ime::CanContinueScintillaDirectInline(true, 10, 6, 9, 9),
                "Scintilla direct inline resets if caret moves before fixed anchor");
    assert_true(!vn_ime::CanContinueScintillaDirectInline(true, 10, 6, 12, 13),
                "Scintilla direct inline resets on non-empty selection");
    // Past the word is not the end of it: Ctrl+End, or Ctrl+Backspace and a
    // letter, rewrote whatever lay where the word had been.
    assert_true(!vn_ime::CanContinueScintillaDirectInline(true, 10, 6, 40, 40),
                "Scintilla direct inline resets if the caret moved past the word");
    assert_true(!vn_ime::CanContinueScintillaDirectInline(true, 10, 6, 13, 13),
                "Scintilla direct inline resets if the caret moved into the word");
    assert_true(!vn_ime::CanContinueScintillaDirectInline(false, 10, 6, 16, 16),
                "Scintilla direct inline needs a word");
    assert_true(vn_ime::CanContinueWin32EditDirectInline(4, 9, 9, 9),
                "Edit direct inline continues at the caret its last write left");
    assert_true(!vn_ime::CanContinueWin32EditDirectInline(4, 9, 20, 20),
                "Edit direct inline resets if the caret moved past the word (Ctrl+End)");
    assert_true(!vn_ime::CanContinueWin32EditDirectInline(4, 9, 6, 6),
                "Edit direct inline resets if the caret moved back (Ctrl+Left)");
    assert_true(!vn_ime::CanContinueWin32EditDirectInline(4, 9, 5, 9),
                "Edit direct inline resets on a selection");
    assert_true(!vn_ime::CanContinueWin32EditDirectInline(4, vn_ime::kNoDirectInlineCaret, 9, 9),
                "Edit direct inline needs the caret of its own last write");
    assert_true(!vn_ime::CanContinueWin32EditDirectInline(0, 9, 9, 9),
                "Edit direct inline needs a word");
    // Esc goes on to an editor or remote shell named in a console's title,
    // matched as whole words: "vi" inside a word sent Esc to PowerShell.
    assert_true(vn_ime::ConsoleTitleNamesEscapeProgram(L"vim notes.txt"), "console title: vim");
    assert_true(vn_ime::ConsoleTitleNamesEscapeProgram(L"vi"), "console title: vi alone");
    assert_true(vn_ime::ConsoleTitleNamesEscapeProgram(L"NVIM"), "console title: nvim, any case");
    assert_true(vn_ime::ConsoleTitleNamesEscapeProgram(L"C:\\Windows\\System32\\OpenSSH\\ssh.exe"),
                "console title: ssh.exe by path");
    assert_true(vn_ime::ConsoleTitleNamesEscapeProgram(L"tmux new -s work"), "console title: tmux");
    assert_true(vn_ime::ConsoleTitleNamesEscapeProgram(L"bash.exe"), "console title: bash.exe");
    assert_true(!vn_ime::ConsoleTitleNamesEscapeProgram(
                    L"C:\\Users\\me\\OneDrive\\Documents\\antigravity\\project"),
                "console title: antigravity is no vi");
    assert_true(!vn_ime::ConsoleTitleNamesEscapeProgram(L"Developer PowerShell for Visual Studio"),
                "console title: Visual is no vi");
    assert_true(!vn_ime::ConsoleTitleNamesEscapeProgram(L"review - service status"),
                "console title: review and service are no vi");
    assert_true(!vn_ime::ConsoleTitleNamesEscapeProgram(L"Administrator: Windows PowerShell"),
                "console title: plain PowerShell");
    assert_true(!vn_ime::ConsoleTitleNamesEscapeProgram(L""), "console title: empty");
    assert_true(!vn_ime::ConsoleTitleNamesEscapeProgram(L"supercalifragilisticvim"),
                "console title: a long word ending in vim is not vim");

    assert_eq(vn_ime::NormalizeProcessName(L"notepad++.exe"), L"notepad++.exe", "Blocklist normalize: bare name");
    assert_eq(vn_ime::NormalizeProcessName(L" C:\\Path\\Notepad++.EXE "), L"notepad++.exe", "Blocklist normalize: path trim lower");
    assert_eq(vn_ime::NormalizeProcessName(L"\"C:\\Tools\\WindowsTerminal.exe\""), L"windowsterminal.exe", "Blocklist normalize: quoted path");

    std::vector<std::wstring> apps = vn_ime::ParseProcessListText(
        L"WindowsTerminal.exe\r\n"
        L" C:\\Path\\Notepad++.EXE \r\n"
        L"Code.exe\n"
        L"notepad++.exe\r\n"
    );

    assert_true(apps.size() == 3, "Blocklist parser deduplicates normalized names");
    assert_eq(vn_ime::ProcessListToText(apps), L"windowsterminal.exe\r\nnotepad++.exe\r\ncode.exe", "Blocklist text roundtrip");

    std::vector<std::wstring> direct_apps = vn_ime::ParseDirectAppsListText(
        L"notepad.exe\r\n"
        L"explorer.exe:commit\r\n"
        L"notepad.exe:commit\r\n"
        L"anotherapp.exe:invalid\r\n"
    );
    assert_true(direct_apps.size() == 3, "Direct apps parser deduplicates by normalized process name");
    assert_eq(vn_ime::ProcessListToText(direct_apps), L"notepad.exe:inline\r\nexplorer.exe:commit\r\nanotherapp.exe:inline", "Direct apps formatting");

}

// The one place these tests touch a real registry key. Removing the values app
// input profiles replaced means enumerating them, and enumerating while
// deleting is the classic way to miss half of them: RegEnumValueW walks by
// index, so taking one out moves the next one up past the cursor. A pure test
// cannot catch that; this one seeds several and checks every one is gone.
// The tray marks. A user's designer said the V read as dark and the E as thin,
// and both halves of that turned out to be measurable: the shipped pair sat at
// 2.50:1 and 2.29:1 against the default dark taskbar, under the 3:1 floor for a
// user interface graphic, and the E was set two thirds the width of the V.
// These check the numbers, because the fault is exactly the kind an eye signs
// off on.
// The release check reads a version off somebody else's server and then puts
// it in a URL and in text shown to the user, so the parsing, the comparison and
// the "is this safe to pass on" test are all here rather than only in the tray
// app where they cannot be exercised.
void test_release_update_check() {
    std::cout << "\nRunning test_release_update_check..." << std::endl;
    using vn_ime::BuildReleasePageUrl;
    using vn_ime::ExtractJsonStringField;
    using vn_ime::IsNewerRelease;
    using vn_ime::IsSafeReleaseTag;
    using vn_ime::ParseReleaseVersion;
    using vn_ime::ReleaseVersion;
    using vn_ime::ShouldAnnounceRelease;
    using vn_ime::ShouldAttemptUpdateCheck;

    assert_true(
        ParseReleaseVersion(L"0.1.16") == ReleaseVersion{0, 1, 16} &&
        ParseReleaseVersion(L"v0.1.16") == ReleaseVersion{0, 1, 16} &&
        ParseReleaseVersion(L"V0.1.16") == ReleaseVersion{0, 1, 16} &&
        ParseReleaseVersion(L"0.2") == ReleaseVersion{0, 2, 0} &&
        ParseReleaseVersion(L"3") == ReleaseVersion{3, 0, 0},
        "A release tag parses with or without its v and with missing parts");

    assert_true(
        ParseReleaseVersion(L"0.1.16-dev") == ReleaseVersion{0, 1, 16} &&
        ParseReleaseVersion(L"0.1.16+build7") == ReleaseVersion{0, 1, 16} &&
        ParseReleaseVersion(L"1.0-rc.1.2") == ReleaseVersion{1, 0, 0},
        "A prerelease or build suffix is not part of the number");

    assert_true(
        !ParseReleaseVersion(L"").has_value() &&
        !ParseReleaseVersion(L"v").has_value() &&
        !ParseReleaseVersion(L"0..1").has_value() &&
        !ParseReleaseVersion(L"0.1.").has_value() &&
        !ParseReleaseVersion(L"0.1.2.3").has_value() &&
        !ParseReleaseVersion(L"-dev").has_value() &&
        !ParseReleaseVersion(L"latest").has_value() &&
        !ParseReleaseVersion(L"0.1.1e6").has_value() &&
        !ParseReleaseVersion(L"1234567890.0.0").has_value(),
        "Anything that is not a version is refused rather than guessed at");

    assert_true(
        IsNewerRelease(L"0.1.15", L"0.1.16") &&
        IsNewerRelease(L"0.1.15", L"0.2.0") &&
        IsNewerRelease(L"0.9.9", L"1.0.0") &&
        !IsNewerRelease(L"0.1.15", L"0.1.15") &&
        !IsNewerRelease(L"0.1.16", L"0.1.15") &&
        !IsNewerRelease(L"1.0.0", L"0.9.9"),
        "Newer means newer component by component, not string order");

    assert_true(
        !IsNewerRelease(L"0.1.15", L"0.1.15-dev") &&
        !IsNewerRelease(L"0.1.15-dev", L"0.1.15-dev") &&
        IsNewerRelease(L"0.1.15-dev", L"0.1.16"),
        "A -dev build of a number is not newer than that number");

    assert_true(
        !IsNewerRelease(L"", L"0.1.16") &&
        !IsNewerRelease(L"0.1.15", L"") &&
        !IsNewerRelease(L"dev", L"0.1.16") &&
        !IsNewerRelease(L"0.1.15", L"nightly"),
        "An unreadable version on either side offers nothing");

    assert_true(
        IsSafeReleaseTag(L"0.1.16") && IsSafeReleaseTag(L"v0.1.16") &&
        IsSafeReleaseTag(L"0.1.16-dev") && IsSafeReleaseTag(L"rel_1") &&
        !IsSafeReleaseTag(L"") &&
        !IsSafeReleaseTag(L"0.1.16 ") &&
        !IsSafeReleaseTag(L"../../evil") &&
        !IsSafeReleaseTag(L"0.1.16/extra") &&
        !IsSafeReleaseTag(L"0.1.16?x=1") &&
        !IsSafeReleaseTag(L"0.1.16#frag") &&
        !IsSafeReleaseTag(L"a b") &&
        !IsSafeReleaseTag(L"tag\nname") &&
        !IsSafeReleaseTag(std::wstring(65, L'1')),
        "A tag that could change what a URL means is refused");

    assert_true(
        BuildReleasePageUrl(L"0.1.16") ==
            L"https://github.com/hoanglinh221191/vietnamese-tsf-ime/releases/"
            L"tag/0.1.16" &&
        BuildReleasePageUrl(L"../../evil") ==
            L"https://github.com/hoanglinh221191/vietnamese-tsf-ime/releases/"
            L"latest",
        "The release page is built from the repository, never from free text");

    assert_true(
        vn_ime::FormatReleaseVersionForDisplay(L"v0.1.16") == L"0.1.16" &&
        vn_ime::FormatReleaseVersionForDisplay(L"V0.1.16") == L"0.1.16" &&
        vn_ime::FormatReleaseVersionForDisplay(L"0.1.16") == L"0.1.16" &&
        vn_ime::FormatReleaseVersionForDisplay(L"vnext") == L"vnext" &&
        vn_ime::FormatReleaseVersionForDisplay(L"v") == L"v",
        "The v of a tag is dropped for display but only in front of a number");

    const std::wstring release_json =
        L"{\"url\":\"https://api.github.com/x\",\"html_url\":\"https://"
        L"github.com/o/r/releases/tag/0.1.16\",\"id\":42,\"author\":"
        L"{\"login\":\"someone\"},\"tag_name\" : \"0.1.16\",\"name\":\"0.1.16"
        L"\",\"draft\":false}";
    assert_true(
        ExtractJsonStringField(release_json, L"tag_name") == L"0.1.16" &&
        ExtractJsonStringField(release_json, L"name") == L"0.1.16" &&
        ExtractJsonStringField(release_json, L"login") == L"someone" &&
        !ExtractJsonStringField(release_json, L"draft").has_value() &&
        !ExtractJsonStringField(release_json, L"id").has_value() &&
        !ExtractJsonStringField(release_json, L"missing").has_value(),
        "One string field is read out of the answer and non-strings are not");

    assert_true(
        !ExtractJsonStringField(L"{\"tag_name\":\"0.1\\u002e16\"}",
                                L"tag_name")
             .has_value() &&
        !ExtractJsonStringField(L"{\"tag_name\":", L"tag_name").has_value() &&
        !ExtractJsonStringField(L"{\"tag_name\":\"unterminated",
                                L"tag_name")
             .has_value() &&
        !ExtractJsonStringField(L"{\"tag_name\"}", L"tag_name").has_value(),
        "A truncated or escaped answer yields nothing instead of a guess");

    constexpr unsigned long long interval = vn_ime::kUpdateCheckIntervalTicks;
    assert_true(
        interval == 2ULL * 24ULL * 60ULL * 60ULL * 10'000'000ULL,
        "The interval between checks is two days");
    assert_true(
        ShouldAttemptUpdateCheck(true, 0, 1000, interval) &&
        ShouldAttemptUpdateCheck(true, 1000, 1000 + interval, interval) &&
        !ShouldAttemptUpdateCheck(true, 1000, 1000 + interval - 1, interval) &&
        !ShouldAttemptUpdateCheck(false, 0, 1000, interval) &&
        !ShouldAttemptUpdateCheck(false, 1000, 1000 + interval, interval),
        "A check waits out the interval and never runs when switched off");
    assert_true(
        ShouldAttemptUpdateCheck(true, 5000, 1000, interval),
        "A clock that went backwards means due, not a wait of years");

    assert_true(
        ShouldAnnounceRelease(L"0.1.15", L"0.1.16", L"") &&
        ShouldAnnounceRelease(L"0.1.15", L"0.1.16", L"0.1.15") &&
        !ShouldAnnounceRelease(L"0.1.15", L"0.1.16", L"0.1.16") &&
        ShouldAnnounceRelease(L"0.1.15", L"0.1.17", L"0.1.16") &&
        !ShouldAnnounceRelease(L"0.1.15", L"0.1.15", L"") &&
        !ShouldAnnounceRelease(L"0.1.16", L"0.1.15", L"") &&
        !ShouldAnnounceRelease(L"0.1.15", L"../../evil", L""),
        "A version is offered once, and a later one is still offered after it");
}

// Switching the global typing method leaves every application that already has
// a rule on the old one - that is what a per-app rule is for, and it is also
// how a machine ends up with a file manager still on VNI, where every digit is
// a tone key and a filename full of numbers comes out covered in marks. This is
// the way back.
void test_reset_app_methods_to_global() {
    std::cout << "\nRunning test_reset_app_methods_to_global..." << std::endl;
    using vn_ime::AppInputProfile;
    using vn_ime::AppInputProfileOrigin;
    using vn_ime::ResetAppInputMethodsToGlobal;
    using vn_ime::core::InputMethod;

    {
        std::vector<AppInputProfile> profiles = {
            {L"anydesk.exe", true, InputMethod::VNI,
             AppInputProfileOrigin::Manual},
            {L"explorer.exe", false, InputMethod::VNI,
             AppInputProfileOrigin::Manual},
            {L"opera.exe", true, InputMethod::SimpleTelex,
             AppInputProfileOrigin::Automatic},
            {L"winword.exe", true, InputMethod::Telex,
             AppInputProfileOrigin::Manual},
        };
        const size_t changed =
            ResetAppInputMethodsToGlobal(profiles, InputMethod::Telex);
        assert_true(changed == 3,
                    "only the rules that were on another method are counted");
        for (const auto& profile : profiles) {
            assert_true(profile.preferred_method == InputMethod::Telex,
                        "every rule ends on the global method");
        }
        assert_true(profiles[0].enabled && !profiles[1].enabled &&
                        profiles[2].enabled && profiles[3].enabled,
                    "an app that was switched off stays switched off");
        assert_true(profiles[2].origin == AppInputProfileOrigin::Automatic &&
                        profiles[0].origin == AppInputProfileOrigin::Manual,
                    "where a rule came from is not what this changes");
        assert_true(profiles[0].process_name == L"anydesk.exe" &&
                        profiles[3].process_name == L"winword.exe",
                    "the list keeps its order and its names");
    }

    // A rule that is off keeps its method rewritten rather than skipped: the
    // method is invisible while it is off, and skipping it would bring the old
    // one back the moment it was switched on again.
    {
        std::vector<AppInputProfile> profiles = {
            {L"explorer.exe", false, InputMethod::VNI,
             AppInputProfileOrigin::Manual},
        };
        assert_true(
            ResetAppInputMethodsToGlobal(profiles, InputMethod::Telex) == 1 &&
                profiles[0].preferred_method == InputMethod::Telex,
            "a switched-off rule is moved too, so switching it on is not a trap");
    }

    {
        std::vector<AppInputProfile> profiles = {
            {L"a.exe", true, InputMethod::Telex, AppInputProfileOrigin::Manual},
            {L"b.exe", false, InputMethod::Telex,
             AppInputProfileOrigin::Automatic},
        };
        assert_true(
            ResetAppInputMethodsToGlobal(profiles, InputMethod::Telex) == 0,
            "nothing to do reports nothing to do");
    }

    {
        std::vector<AppInputProfile> empty;
        assert_true(ResetAppInputMethodsToGlobal(empty, InputMethod::VNI) == 0 &&
                        empty.empty(),
                    "an empty list is left empty");
    }

    {
        std::vector<AppInputProfile> profiles = {
            {L"a.exe", true, InputMethod::Telex, AppInputProfileOrigin::Manual},
        };
        assert_true(
            ResetAppInputMethodsToGlobal(profiles, InputMethod::VNI) == 1 &&
                profiles[0].preferred_method == InputMethod::VNI,
            "the reset goes towards VNI just as readily as away from it");
    }
}

// Scintilla answers in bytes of UTF-8 and the reconversion rules answer in
// UTF-16 characters. For English the two numbers are the same and any mistake
// here would never show; for Vietnamese they are never the same, because every
// letter carrying a mark is two or three bytes. An offset converted wrongly
// puts the edit inside a letter.
void test_scintilla_utf8_offsets() {
    std::cout << "\nRunning test_scintilla_utf8_offsets..." << std::endl;
    using vn_ime::scintilla::DecodeUtf8;
    using vn_ime::scintilla::EncodeUtf8;
    using vn_ime::scintilla::Utf16LengthOfPrefix;
    using vn_ime::scintilla::Utf8ByteLengthOfPrefix;

    // Two words that are the same length in bytes and different lengths in
    // characters, which is the whole reason this conversion exists.
    const std::wstring phuong = L"phương";
    const std::wstring duoc = L"được";
    const auto phuong_bytes = EncodeUtf8(phuong);
    const auto duoc_bytes = EncodeUtf8(duoc);
    assert_true(phuong_bytes.has_value() && phuong_bytes->size() == 8 &&
                    phuong.size() == 6,
                "phuong is 6 characters and 8 bytes");
    assert_true(duoc_bytes.has_value() && duoc_bytes->size() == 8 &&
                    duoc.size() == 4,
                "duoc is 4 characters and 8 bytes - same bytes, fewer letters");

    assert_true(DecodeUtf8(*phuong_bytes) == phuong &&
                    DecodeUtf8(*duoc_bytes) == duoc,
                "both words survive the round trip unchanged");

    // Character index -> byte offset, one letter at a time through "được":
    // d-stroke 2, u-horn 2, o-horn-below 3, c 1.
    assert_true(Utf8ByteLengthOfPrefix(duoc, 0) == 0u &&
                    Utf8ByteLengthOfPrefix(duoc, 1) == 2u &&
                    Utf8ByteLengthOfPrefix(duoc, 2) == 4u &&
                    Utf8ByteLengthOfPrefix(duoc, 3) == 7u &&
                    Utf8ByteLengthOfPrefix(duoc, 4) == 8u,
                "each character advances the byte offset by its own width");
    assert_true(!Utf8ByteLengthOfPrefix(duoc, 5).has_value(),
                "asking past the end of the text is refused");
    // A character outside the BMP is two UTF-16 units and four bytes; a count
    // that falls between its two halves names no position at all.
    const std::wstring with_emoji = L"a\U0001F600b";
    assert_true(Utf8ByteLengthOfPrefix(with_emoji, 1) == 1u &&
                    !Utf8ByteLengthOfPrefix(with_emoji, 2).has_value() &&
                    Utf8ByteLengthOfPrefix(with_emoji, 3) == 5u &&
                    Utf8ByteLengthOfPrefix(with_emoji, 4) == 6u,
                "half of a surrogate pair yields nothing; the whole pair is 4 bytes");
    const auto emoji_bytes = EncodeUtf8(with_emoji);
    assert_true(emoji_bytes.has_value() &&
                    Utf16LengthOfPrefix(*emoji_bytes, 5) == 3u &&
                    !Utf16LengthOfPrefix(*emoji_bytes, 3).has_value(),
                "and four bytes come back as two units, never a part of them");

    // And back the other way.
    assert_true(Utf16LengthOfPrefix(*duoc_bytes, 0) == 0u &&
                    Utf16LengthOfPrefix(*duoc_bytes, 2) == 1u &&
                    Utf16LengthOfPrefix(*duoc_bytes, 4) == 2u &&
                    Utf16LengthOfPrefix(*duoc_bytes, 7) == 3u &&
                    Utf16LengthOfPrefix(*duoc_bytes, 8) == 4u,
                "byte offsets on a character boundary convert back exactly");

    // A byte offset inside a letter is refused rather than rounded. This is the
    // property the caller leans on: a window that cannot be read exactly is one
    // whose offsets cannot be trusted, so nothing gets edited.
    assert_true(!Utf16LengthOfPrefix(*duoc_bytes, 1).has_value() &&
                    !Utf16LengthOfPrefix(*duoc_bytes, 3).has_value() &&
                    !Utf16LengthOfPrefix(*duoc_bytes, 5).has_value() &&
                    !Utf16LengthOfPrefix(*duoc_bytes, 6).has_value(),
                "a byte offset inside a letter yields nothing, never a guess");
    assert_true(!Utf16LengthOfPrefix(*duoc_bytes, 9).has_value(),
                "a byte offset past the end is refused");

    // Bytes that are not UTF-8 at all.
    assert_true(!DecodeUtf8(std::string("\xC4")).has_value() &&
                    !DecodeUtf8(std::string("\xFF\xFE")).has_value() &&
                    !DecodeUtf8(std::string("\x80")).has_value(),
                "invalid UTF-8 is refused rather than replaced");

    // Empty is a real answer, not a failure: an empty window is ordinary.
    assert_true(DecodeUtf8(std::string()) == std::wstring() &&
                    EncodeUtf8(std::wstring()) == std::string() &&
                    Utf8ByteLengthOfPrefix(L"", 0) == 0u &&
                    Utf16LengthOfPrefix(std::string(), 0) == 0u,
                "empty text converts to empty text");

    // ASCII is where a byte-counting mistake would hide, so check it stays
    // one-to-one.
    const std::wstring ascii = L"file2024.txt";
    const auto ascii_bytes = EncodeUtf8(ascii);
    assert_true(ascii_bytes.has_value() &&
                    ascii_bytes->size() == ascii.size() &&
                    Utf8ByteLengthOfPrefix(ascii, 4) == 4u &&
                    Utf16LengthOfPrefix(*ascii_bytes, 4) == 4u,
                "ASCII stays one byte per character in both directions");

    // Mixed text, which is what a real Notepad++ line looks like.
    const std::wstring mixed = L"ten file: bao cao quý 4.docx";
    const auto mixed_bytes = EncodeUtf8(mixed);
    assert_true(mixed_bytes.has_value(), "a mixed line encodes");
    bool mixed_agrees = true;
    for (size_t i = 0; i <= mixed.size(); ++i) {
        const auto at_bytes = Utf8ByteLengthOfPrefix(mixed, i);
        if (!at_bytes.has_value() ||
            Utf16LengthOfPrefix(*mixed_bytes, *at_bytes) != i) {
            mixed_agrees = false;
            break;
        }
    }
    assert_true(mixed_agrees,
                "every character boundary of a mixed line converts both ways");
}

void test_tray_glyphs() {
    std::cout << "\nRunning test_tray_glyphs..." << std::endl;
    using vn_ime::tray::Glyph;
    using vn_ime::tray::ContrastRatio;
    using vn_ime::tray::GlyphInk;

    struct Background {
        const wchar_t* name;
        vn_ime::tray::Rgb colour;
        bool light;
    };
    const Background backgrounds[] = {
        {L"dark taskbar", vn_ime::tray::kDarkTaskbar, false},
        {L"dark taskbar tinted by the wallpaper",
         vn_ime::tray::kDarkTaskbarTinted, false},
        {L"light taskbar", vn_ime::tray::kLightTaskbar, true},
        {L"light taskbar tinted by the wallpaper",
         vn_ime::tray::kLightTaskbarTinted, true},
    };

    // 4.5:1 rather than the 3:1 a graphic has to clear. These are letters, they
    // are 16 pixels tall, and the shipped pair proves that scraping a floor is
    // what "hard to read" looks like from the other side.
    for (const auto& background : backgrounds) {
        for (const auto glyph : {Glyph::Vietnamese, Glyph::English}) {
            const double ratio =
                ContrastRatio(GlyphInk(glyph, background.light), background.colour);
            assert_true(ratio >= 4.5,
                        "Tray ink clears 4.5:1 on every taskbar it can sit on");
        }
    }

    // And a ceiling, which is not a thing accessibility asks for but this does.
    // Red carries little of the luminance a contrast ratio is made of, so buying
    // a high ratio with a red means lightening it toward white: the first
    // version of this pair aimed at 7.7:1, came out at 78% lightness, and read
    // as salmon rather than red. The hue is what tells the two modes apart at a
    // glance, so overshooting costs more than it buys.
    for (const auto& background : {vn_ime::tray::kDarkTaskbar,
                                   vn_ime::tray::kLightTaskbar}) {
        const bool light = background == vn_ime::tray::kLightTaskbar;
        for (const auto glyph : {Glyph::Vietnamese, Glyph::English}) {
            const double ratio = ContrastRatio(GlyphInk(glyph, light), background);
            assert_true(ratio <= 7.0,
                        "Tray ink stops short of washing its own hue out");
        }
    }

    // And the two carry the same amount of it. A pair where one letter clears
    // the bar and the other scrapes it is how one of them ends up looking
    // washed out beside the other.
    for (const auto& background : backgrounds) {
        const double vietnamese = ContrastRatio(
            GlyphInk(Glyph::Vietnamese, background.light), background.colour);
        const double english = ContrastRatio(
            GlyphInk(Glyph::English, background.light), background.colour);
        const double difference = vietnamese > english ? vietnamese - english
                                                       : english - vietnamese;
        assert_true(difference <= 1.0,
                    "The two tray marks carry contrast within 1.0 of each other");
    }

    // The ink has to change with the theme, or one of the two taskbars gets the
    // pair meant for the other.
    assert_true(!(GlyphInk(Glyph::Vietnamese, true) ==
                  GlyphInk(Glyph::Vietnamese, false)) &&
                    !(GlyphInk(Glyph::English, true) ==
                      GlyphInk(Glyph::English, false)),
                "Each mark has its own ink for a light and a dark taskbar");

    const int sizes[] = {16, 20, 24, 28, 32, 40, 48, 64};
    for (const int size : sizes) {
        const auto vietnamese =
            vn_ime::tray::RenderGlyphCoverage(Glyph::Vietnamese, size);
        const auto english =
            vn_ime::tray::RenderGlyphCoverage(Glyph::English, size);
        assert_true(vietnamese.size() ==
                        static_cast<size_t>(size) * static_cast<size_t>(size) &&
                        english.size() == vietnamese.size(),
                    "A rendered mark fills exactly the icon it was asked for");

        const auto bounds = [size](const std::vector<unsigned char>& coverage) {
            int min_x = size;
            int max_x = -1;
            int min_y = size;
            int max_y = -1;
            for (int y = 0; y < size; ++y) {
                for (int x = 0; x < size; ++x) {
                    if (coverage[static_cast<size_t>(y) *
                                     static_cast<size_t>(size) +
                                 static_cast<size_t>(x)] <= 16) {
                        continue;
                    }
                    min_x = (std::min)(min_x, x);
                    max_x = (std::max)(max_x, x);
                    min_y = (std::min)(min_y, y);
                    max_y = (std::max)(max_y, y);
                }
            }
            return std::array<int, 4>{min_x, min_y, max_x, max_y};
        };

        const auto v_bounds = bounds(vietnamese);
        const auto e_bounds = bounds(english);
        assert_true(v_bounds[2] >= 0 && e_bounds[2] >= 0,
                    "Both marks actually draw something at every tray size");
        assert_true(v_bounds[0] >= 0 && v_bounds[1] >= 0 &&
                        v_bounds[2] < size && v_bounds[3] < size &&
                        e_bounds[0] >= 0 && e_bounds[1] >= 0 &&
                        e_bounds[2] < size && e_bounds[3] < size,
                    "Neither mark is clipped by the edge of the icon");

        // Same cap height, so the pair sits on one line as the mode switches.
        const int v_height = v_bounds[3] - v_bounds[1] + 1;
        const int e_height = e_bounds[3] - e_bounds[1] + 1;
        assert_true(v_height == e_height,
                    "Both marks stand the same height");

        // The E is narrower than the V, the way the two letters are drawn, but
        // nowhere near the two thirds that made it look thin.
        const int v_width = v_bounds[2] - v_bounds[0] + 1;
        const int e_width = e_bounds[2] - e_bounds[0] + 1;
        assert_true(e_width < v_width,
                    "The E is set narrower than the V, as a letter should be");
        assert_true(e_width * 100 >= v_width * 80,
                    "The E is at least four fifths of the V's width");

        // Nothing is so light it vanishes or so heavy it fills the square.
        const auto ink = [](const std::vector<unsigned char>& coverage) {
            double total = 0.0;
            for (const unsigned char value : coverage) {
                total += value / 255.0;
            }
            return total;
        };
        const double area = static_cast<double>(size) * size;
        assert_true(ink(vietnamese) / area > 0.12 &&
                        ink(vietnamese) / area < 0.45,
                    "The V covers a readable share of its icon");
        assert_true(ink(english) / area > 0.12 && ink(english) / area < 0.45,
                    "The E covers a readable share of its icon");
    }

    // Whole-pixel strokes, because a 2.4 pixel line at 16 pixels lands across
    // three columns and reads as a blur.
    assert_true(vn_ime::tray::StrokeWidthForSize(16) == 2 &&
                    vn_ime::tray::StrokeWidthForSize(8) == 2,
                "Strokes are whole pixels and never thinner than two");
    assert_true(vn_ime::tray::StrokeWidthForSize(32) >
                    vn_ime::tray::StrokeWidthForSize(16),
                "Strokes grow with the icon rather than staying hairline");
    assert_true(vn_ime::tray::SnapCentreline(4.4, 2) == 4.0 &&
                    vn_ime::tray::SnapCentreline(4.4, 3) == 4.5,
                "A centreline snaps so a whole-pixel stroke covers whole pixels");

    assert_true(vn_ime::tray::RenderGlyphCoverage(Glyph::Vietnamese, 0).empty(),
                "A zero-sized icon renders nothing rather than reading past its buffer");
}

// What happens when a build meets a value it was not written for.
//
// The app rule list is one registry value with a schema line at the top. A
// build that does not recognise that line loads no rules at all - and used to
// then write its own empty list over the top, which turned "cannot read this"
// into "this is gone". Both halves are covered here: the format can grow
// without changing the line, and a value that still cannot be read is moved
// aside rather than overwritten.
void test_app_profile_forward_compatibility() {
    std::cout << "\nRunning test_app_profile_forward_compatibility..." << std::endl;
    using vn_ime::AppInputProfileOrigin;

    const std::wstring schema(vn_ime::APP_INPUT_PROFILES_SCHEMA_V1);

    // A record from a later version, carrying a field this build knows nothing
    // about. The four fields it does know must survive.
    const auto with_extra_field = vn_ime::ParseAppInputProfiles({
        schema,
        L"chrome.exe\t1\t2\t0\tsomething-from-later",
    });
    assert_true(with_extra_field.schema_valid &&
                    with_extra_field.invalid_records == 0 &&
                    with_extra_field.profiles.size() == 1,
                "A record with a field from a later version still reads");
    assert_true(with_extra_field.profiles[0].process_name == L"chrome.exe" &&
                    with_extra_field.profiles[0].enabled &&
                    with_extra_field.profiles[0].origin ==
                        AppInputProfileOrigin::Manual,
                "The fields this build knows are read past the one it does not");

    const auto with_several_extra = vn_ime::ParseAppInputProfiles({
        schema,
        L"code.exe\t0\t0\t1\tfifth\tsixth\t",
    });
    assert_true(with_several_extra.invalid_records == 0 &&
                    with_several_extra.profiles.size() == 1 &&
                    !with_several_extra.profiles[0].enabled,
                "Any number of trailing fields is ignored, not counted as damage");

    // Tolerating extra fields must not become tolerating missing ones.
    const auto short_record = vn_ime::ParseAppInputProfiles({
        schema,
        L"chrome.exe\t1\t2",
    });
    assert_true(short_record.schema_valid && short_record.invalid_records == 1 &&
                    short_record.profiles.empty(),
                "A record missing a field it needs is still rejected");

    // Nor tolerating a field that is present and wrong.
    const auto bad_origin = vn_ime::ParseAppInputProfiles({
        schema,
        L"chrome.exe\t1\t2\tzz\textra",
    });
    assert_true(bad_origin.invalid_records == 1 && bad_origin.profiles.empty(),
                "An unreadable value in a known field is still rejected");

    // A schema line from a later version reads as unrecognised, which is the
    // case the preserve below exists for.
    const auto later_schema = vn_ime::ParseAppInputProfiles({
        L"neokey.app-input-profiles\t2",
        L"chrome.exe\t1\t2\t0",
    });
    assert_true(!later_schema.schema_valid && later_schema.profiles.empty(),
                "A schema line from a later version is not guessed at");

    // And the preserve itself, against a real key.
    const wchar_t* scratch_root = L"Software\\NeokeyCoreTests";
    const wchar_t* scratch_path = L"Software\\NeokeyCoreTests\\ForwardCompat";
    RegDeleteTreeW(HKEY_CURRENT_USER, scratch_root);
    HKEY key = nullptr;
    const LONG created = RegCreateKeyExW(
        HKEY_CURRENT_USER, scratch_path, 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_READ | KEY_WRITE, nullptr, &key, nullptr);
    assert_true(created == ERROR_SUCCESS,
                "Scratch registry key opens for the preserve test");
    if (created != ERROR_SUCCESS) {
        return;
    }

    const auto write_records = [&](const wchar_t* name,
                                   const std::vector<std::wstring>& records) {
        std::wstring blob;
        for (const auto& record : records) {
            blob += record;
            blob.push_back(L'\0');
        }
        blob.push_back(L'\0');
        RegSetValueExW(
            key, name, 0, REG_MULTI_SZ,
            reinterpret_cast<const BYTE*>(blob.data()),
            static_cast<DWORD>(blob.size() * sizeof(wchar_t)));
    };
    const auto read_records = [&](const wchar_t* name) {
        return vn_ime::ReadBoundedRawMultiStringValue(key, name);
    };

    // Unreadable: moved aside, and the original is still there for the caller
    // to replace.
    write_records(vn_ime::REG_VAL_APP_INPUT_PROFILES,
                  {L"neokey.app-input-profiles\t2", L"chrome.exe\t1\t2\t0"});
    vn_ime::PreserveUnreadableAppInputProfiles(key);
    const auto preserved = read_records(vn_ime::REG_VAL_APP_INPUT_PROFILES_UNREADABLE);
    assert_true(preserved.has_value() && preserved->size() == 2 &&
                    (*preserved)[0] == L"neokey.app-input-profiles\t2",
                "A value this build cannot read is kept before it is replaced");

    // A second pass must not overwrite what was kept.
    write_records(vn_ime::REG_VAL_APP_INPUT_PROFILES,
                  {L"neokey.app-input-profiles\t3", L"other.exe\t0\t0\t1"});
    vn_ime::PreserveUnreadableAppInputProfiles(key);
    const auto still_preserved =
        read_records(vn_ime::REG_VAL_APP_INPUT_PROFILES_UNREADABLE);
    assert_true(still_preserved.has_value() &&
                    (*still_preserved)[0] == L"neokey.app-input-profiles\t2",
                "The first value kept is the one that survives, not the last");

    // Readable: nothing is kept, because nothing is being lost.
    RegDeleteValueW(key, vn_ime::REG_VAL_APP_INPUT_PROFILES_UNREADABLE);
    write_records(vn_ime::REG_VAL_APP_INPUT_PROFILES,
                  {std::wstring(vn_ime::APP_INPUT_PROFILES_SCHEMA_V1),
                   L"chrome.exe\t1\t2\t0"});
    vn_ime::PreserveUnreadableAppInputProfiles(key);
    assert_true(RegQueryValueExW(
                    key, vn_ime::REG_VAL_APP_INPUT_PROFILES_UNREADABLE, nullptr,
                    nullptr, nullptr, nullptr) != ERROR_SUCCESS,
                "A readable value is replaced without being hoarded");

    // And the ordinary write goes through the preserve, so no caller can skip it.
    RegDeleteValueW(key, vn_ime::REG_VAL_APP_INPUT_PROFILES_UNREADABLE);
    write_records(vn_ime::REG_VAL_APP_INPUT_PROFILES,
                  {L"neokey.app-input-profiles\t9", L"kept.exe\t1\t2\t0"});
    const bool written = vn_ime::WriteAppInputProfilesToRegistry(
        key, {{L"new.exe", true, InputMethod::VNI, AppInputProfileOrigin::Manual}});
    const auto after_write = read_records(vn_ime::REG_VAL_APP_INPUT_PROFILES);
    const auto rescued = read_records(vn_ime::REG_VAL_APP_INPUT_PROFILES_UNREADABLE);
    assert_true(written && after_write.has_value() &&
                    (*after_write)[0] == vn_ime::APP_INPUT_PROFILES_SCHEMA_V1,
                "Writing the list still replaces the value");
    assert_true(rescued.has_value() &&
                    (*rescued)[1] == L"kept.exe\t1\t2\t0",
                "Writing the list cannot destroy a value it could not read");

    RegCloseKey(key);
    RegDeleteTreeW(HKEY_CURRENT_USER, scratch_root);
}

void test_legacy_app_profile_value_removal() {
    std::cout << "\nRunning test_legacy_app_profile_value_removal..." << std::endl;

    const wchar_t* scratch_root = L"Software\\NeokeyCoreTests";
    const wchar_t* scratch_path = L"Software\\NeokeyCoreTests\\LegacyValues";
    RegDeleteTreeW(HKEY_CURRENT_USER, scratch_root);

    HKEY key = nullptr;
    const LONG created = RegCreateKeyExW(
        HKEY_CURRENT_USER, scratch_path, 0, nullptr, REG_OPTION_NON_VOLATILE,
        KEY_READ | KEY_WRITE, nullptr, &key, nullptr);
    assert_true(created == ERROR_SUCCESS, "Scratch registry key opens for the legacy removal test");
    if (created != ERROR_SUCCESS) {
        return;
    }

    const auto write_dword = [&](const wchar_t* name, DWORD value) {
        RegSetValueExW(
            key, name, 0, REG_DWORD,
            reinterpret_cast<const BYTE*>(&value), sizeof(value));
    };
    const auto has_value = [&](const wchar_t* name) {
        return RegQueryValueExW(key, name, nullptr, nullptr, nullptr, nullptr) ==
            ERROR_SUCCESS;
    };

    // Interleaved on purpose: the values that must survive sit between the ones
    // that must go, so a walk that loses its place is visible either way.
    write_dword(L"AppTypingMode_a.exe", 0);
    write_dword(L"InputMethod", 2);
    write_dword(L"AppTypingMode_b.exe", 1);
    write_dword(L"AppTypingMode_c.exe", 0);
    write_dword(L"HotkeyMode", 1);
    write_dword(L"AppTypingMode_d.exe", 1);
    write_dword(L"AppTypingMode_e.exe", 0);
    write_dword(L"EnableAppBlocklist", 1);
    write_dword(L"EnableAutoExclude", 1);
    write_dword(L"AppTypingMode", 3);
    const wchar_t blocked[] = L"code.exe\0\0";
    RegSetValueExW(
        key, L"BlockedApps", 0, REG_MULTI_SZ,
        reinterpret_cast<const BYTE*>(blocked), sizeof(blocked));
    RegSetValueExW(
        key, L"AutoBlockedApps", 0, REG_MULTI_SZ,
        reinterpret_cast<const BYTE*>(blocked), sizeof(blocked));

    vn_ime::RemoveLegacyAppProfileValues(key);

    assert_true(!has_value(L"AppTypingMode_a.exe") &&
                    !has_value(L"AppTypingMode_b.exe") &&
                    !has_value(L"AppTypingMode_c.exe") &&
                    !has_value(L"AppTypingMode_d.exe") &&
                    !has_value(L"AppTypingMode_e.exe"),
                "Every per-app typing mode value is removed, not every other one");
    assert_true(!has_value(L"BlockedApps") && !has_value(L"AutoBlockedApps") &&
                    !has_value(L"EnableAppBlocklist") &&
                    !has_value(L"EnableAutoExclude"),
                "The lists and switches app input profiles replaced are removed");
    assert_true(has_value(L"InputMethod") && has_value(L"HotkeyMode"),
                "Settings that are not per-app rules are left alone");
    // The prefix has to be a prefix, not a match: a value named exactly
    // AppTypingMode is somebody else's, and taking it would be a guess.
    assert_true(has_value(L"AppTypingMode"),
                "A value that only shares the prefix's own name is not removed");

    RegCloseKey(key);
    RegDeleteTreeW(HKEY_CURRENT_USER, scratch_root);
    assert_true(
        RegOpenKeyExW(HKEY_CURRENT_USER, scratch_path, 0, KEY_READ, &key) !=
            ERROR_SUCCESS,
        "The scratch key used by this test is cleaned up");
}

void test_app_input_profile_helpers() {
    std::cout << "\nRunning test_app_input_profile_helpers..." << std::endl;
    using vn_ime::AppInputMode;
    using vn_ime::AppInputProfile;
    using vn_ime::AppInputProfileOrigin;

    std::vector<AppInputProfile> profiles;
    assert_true(vn_ime::UpsertAppInputMode(
                    profiles, L"C:\\Apps\\Telex.EXE",
                    AppInputMode::Telex, InputMethod::VNI),
                "Per-app mode inserts Telex");
    assert_true(vn_ime::UpsertAppInputMode(
                    profiles, L"simple.exe",
                    AppInputMode::SimpleTelex, InputMethod::VNI),
                "Per-app mode inserts Simple Telex");
    assert_true(vn_ime::UpsertAppInputMode(
                    profiles, L"vni.exe",
                    AppInputMode::VNI, InputMethod::Telex),
                "Per-app mode inserts VNI");
    assert_true(vn_ime::UpsertAppInputMode(
                    profiles, L"off.exe",
                    AppInputMode::Off, InputMethod::SimpleTelex),
                "Per-app mode inserts Off with a retained fallback method");

    assert_true(profiles.size() == 4, "All four flat per-app modes are represented");
    assert_true(profiles[0].origin == AppInputProfileOrigin::Manual &&
                    profiles[3].origin == AppInputProfileOrigin::Manual,
                "Configuration APIs create Manual profiles by default");
    assert_true(vn_ime::AppInputModeForProfile(profiles[0]) == AppInputMode::Telex,
                "Telex profile flattens to Telex mode");
    assert_true(vn_ime::AppInputModeForProfile(profiles[1]) == AppInputMode::SimpleTelex,
                "Simple Telex profile flattens to Simple Telex mode");
    assert_true(vn_ime::AppInputModeForProfile(profiles[2]) == AppInputMode::VNI,
                "VNI profile flattens to VNI mode");
    assert_true(vn_ime::AppInputModeForProfile(profiles[3]) == AppInputMode::Off &&
                    profiles[3].preferred_method == InputMethod::SimpleTelex,
                "Off profile retains its preferred method");

    const auto inherited = vn_ime::ResolveAppInputProfile(
        profiles, L"missing.exe", InputMethod::SimpleTelex);
    assert_true(!inherited.has_explicit_profile && inherited.enabled &&
                    inherited.input_method == InputMethod::SimpleTelex,
                "Missing profile inherits the global input method");
    const auto inherited_disabled = vn_ime::ResolveAppInputProfile(
        profiles, L"missing.exe", false, InputMethod::Telex);
    assert_true(!inherited_disabled.has_explicit_profile &&
                    !inherited_disabled.enabled &&
                    inherited_disabled.input_method == InputMethod::Telex,
                "Missing profile inherits disabled global English state");
    const auto explicit_overrides_disabled_global =
        vn_ime::ResolveAppInputProfile(
            profiles, L"telex.exe", false, InputMethod::VNI);
    assert_true(explicit_overrides_disabled_global.has_explicit_profile &&
                    explicit_overrides_disabled_global.enabled &&
                    explicit_overrides_disabled_global.input_method ==
                        InputMethod::Telex,
                "Explicit profile overrides global enabled state and method");

    std::vector<AppInputProfile> retained_method = {
        {L"Editor.EXE", true, InputMethod::VNI},
    };
    assert_true(vn_ime::UpsertAppInputMode(
                    retained_method, L"editor.exe",
                    AppInputMode::Off, InputMethod::Telex),
                "VNI profile can be switched Off");
    assert_true(!retained_method[0].enabled &&
                    retained_method[0].preferred_method == InputMethod::VNI,
                "Switching Off does not erase preferred VNI");
    assert_true(vn_ime::ToggleAppInputProfileEnabled(
                    retained_method, L"EDITOR.EXE", InputMethod::Telex),
                "Disabled profile can be toggled back on");
    assert_true(retained_method[0].enabled &&
                    retained_method[0].preferred_method == InputMethod::VNI,
                "VNI -> Off -> enabled returns to VNI");

    std::vector<AppInputProfile> automatic_profile;
    assert_true(vn_ime::UpsertAppInputMode(
                    automatic_profile, L"auto.exe", AppInputMode::Off,
                    InputMethod::VNI, AppInputProfileOrigin::Automatic),
                "Runtime caller can create an Automatic Off profile");
    assert_true(!automatic_profile[0].enabled &&
                    automatic_profile[0].origin ==
                        AppInputProfileOrigin::Automatic,
                "Automatic Off is distinct from Manual Off");
    assert_true(vn_ime::UpsertAppInputMode(
                    automatic_profile, L"auto.exe", AppInputMode::VNI,
                    InputMethod::Telex),
                "Origin-neutral update can change an Automatic profile");
    assert_true(automatic_profile[0].enabled &&
                    automatic_profile[0].origin ==
                        AppInputProfileOrigin::Automatic,
                "Origin-neutral update preserves existing ownership");
    assert_true(vn_ime::SetAppInputProfileEnabled(
                    automatic_profile, L"auto.exe", false,
                    InputMethod::Telex, AppInputProfileOrigin::Manual),
                "Explicit Manual caller can claim an existing rule");
    assert_true(!automatic_profile[0].enabled &&
                    automatic_profile[0].origin ==
                        AppInputProfileOrigin::Manual,
                "Explicit origin changes ownership without losing method");

    const std::vector<AppInputProfile> deduplicated =
        vn_ime::NormalizeAppInputProfiles({
            {L"C:\\Old\\Code.EXE", true, InputMethod::Telex},
            {L"other.exe", true, InputMethod::SimpleTelex},
            {L" code.exe ", false, InputMethod::VNI},
        });
    assert_true(deduplicated.size() == 2 &&
                    deduplicated[1].process_name == L"code.exe" &&
                    !deduplicated[1].enabled &&
                    deduplicated[1].preferred_method == InputMethod::VNI,
                "Normalization deduplicates with the last explicit rule winning");

    const auto resolved_code = vn_ime::ResolveAppInputProfile(
        deduplicated, L"C:\\Tools\\CODE.exe", InputMethod::SimpleTelex);
    assert_true(resolved_code.has_explicit_profile && !resolved_code.enabled &&
                    resolved_code.input_method == InputMethod::VNI,
                "Lookup normalizes path and case");

    const auto direct_duplicate_lookup = vn_ime::LookupAppInputProfile(
        {
            {L"C:\\Old\\Editor.EXE", true, InputMethod::Telex},
            {L" editor.exe ", false, InputMethod::VNI},
        },
        L"EDITOR.EXE");
    assert_true(direct_duplicate_lookup.has_value() &&
                    direct_duplicate_lookup->process_name == L"editor.exe" &&
                    !direct_duplicate_lookup->enabled &&
                    direct_duplicate_lookup->preferred_method == InputMethod::VNI,
                "Direct lookup normalizes records and uses the last explicit rule");

    std::vector<AppInputProfile> removable = deduplicated;
    assert_true(vn_ime::RemoveAppInputProfile(removable, L"OTHER.EXE") &&
                    removable.size() == 1,
                "Remove profile uses normalized process name");
    assert_true(!vn_ime::RemoveAppInputProfile(removable, L"missing.exe"),
                "Removing an inherited app is a no-op");

    assert_true(vn_ime::IsConfigurableAppProcessName(
                    L"C:\\Tools\\Editor.EXE") &&
                    !vn_ime::IsConfigurableAppProcessName(L"") &&
                    !vn_ime::IsConfigurableAppProcessName(L"notes.txt") &&
                    !vn_ime::IsConfigurableAppProcessName(
                        L"C:\\Windows\\explorer.exe") &&
                    !vn_ime::IsConfigurableAppProcessName(
                        L"NEOKEY_CONFIG.EXE") &&
                    !vn_ime::IsConfigurableAppProcessName(
                        L"searchhost.exe") &&
                    !vn_ime::IsConfigurableAppProcessName(
                        L"StartMenuExperienceHost.exe"),
                "Per-app UI accepts apps and rejects protected system processes");

    std::vector<AppInputProfile> manual_row = {
        {L"row.exe", true, InputMethod::VNI,
         AppInputProfileOrigin::Automatic},
    };
    assert_true(vn_ime::UpsertManualAppInputMode(
                    manual_row, L"ROW.EXE", AppInputMode::Off,
                    InputMethod::Telex),
                "Per-app UI can set an existing row to Manual Off");
    const auto manual_off_row = vn_ime::LookupAppInputProfile(
        manual_row, L"row.exe");
    assert_true(manual_off_row.has_value() &&
                    !manual_off_row->enabled &&
                    manual_off_row->preferred_method == InputMethod::VNI &&
                    manual_off_row->origin == AppInputProfileOrigin::Manual,
                "Manual Off keeps the row preferred method and claims ownership");
    assert_true(vn_ime::RemoveAppInputProfile(manual_row, L"row.exe"),
                "Removing a per-app row succeeds");
    const auto removed_row = vn_ime::ResolveAppInputProfile(
        manual_row, L"row.exe", true, InputMethod::SimpleTelex);
    assert_true(!removed_row.has_explicit_profile && removed_row.enabled &&
                    removed_row.input_method == InputMethod::SimpleTelex,
                "Removing a row restores global inheritance instead of Off");

    const std::vector<AppInputProfile> roundtrip_source = {
        {L"Code.EXE", false, InputMethod::VNI,
         AppInputProfileOrigin::Automatic},
        {L"notepad.exe", true, InputMethod::SimpleTelex,
         AppInputProfileOrigin::Manual},
        {L"chrome.exe", true, InputMethod::Telex,
         AppInputProfileOrigin::Automatic},
    };
    const vn_ime::AppInputProfilesSerializeResult serialized =
        vn_ime::SerializeAppInputProfiles(roundtrip_source);
    const vn_ime::AppInputProfilesParseResult roundtrip =
        vn_ime::ParseAppInputProfiles(serialized.records);
    assert_true(serialized.success && roundtrip.schema_valid &&
                    !roundtrip.limit_exceeded &&
                    roundtrip.invalid_records == 0 &&
                    roundtrip.profiles ==
                        vn_ime::NormalizeAppInputProfiles(roundtrip_source),
                "Versioned REG_MULTI_SZ records round-trip all profile fields");

    std::vector<AppInputProfile> maximum_profiles;
    maximum_profiles.reserve(vn_ime::MAX_APP_INPUT_PROFILE_RULES);
    for (size_t i = 0; i < vn_ime::MAX_APP_INPUT_PROFILE_RULES; ++i) {
        const std::wstring suffix = std::to_wstring(i) + L".exe";
        std::wstring process_name(
            vn_ime::MAX_APP_INPUT_PROFILE_PROCESS_NAME_CHARS -
                suffix.length(),
            L'a');
        process_name += suffix;
        maximum_profiles.push_back({
            std::move(process_name), (i % 2) == 0, InputMethod::VNI,
            (i % 2) == 0
                ? AppInputProfileOrigin::Manual
                : AppInputProfileOrigin::Automatic});
    }
    const auto maximum_serialized =
        vn_ime::SerializeAppInputProfiles(maximum_profiles);
    const auto maximum_roundtrip = vn_ime::ParseAppInputProfiles(
        maximum_serialized.records);
    assert_true(maximum_serialized.success &&
                    maximum_serialized.records.size() ==
                        vn_ime::MAX_APP_INPUT_PROFILE_RULES + 1 &&
                    maximum_serialized.serialized_chars ==
                        vn_ime::MAX_APP_INPUT_PROFILES_SERIALIZED_CHARS &&
                    maximum_roundtrip.schema_valid &&
                    !maximum_roundtrip.limit_exceeded &&
                    maximum_roundtrip.profiles == maximum_profiles,
                "Maximum profile set round-trips without a partial prefix");
    assert_true(vn_ime::RawMultiStringCharCount(
                    maximum_serialized.records) ==
                    maximum_serialized.serialized_chars,
                "Serialized size includes the final REG_MULTI_SZ NUL");

    std::vector<AppInputProfile> too_many_profiles = maximum_profiles;
    too_many_profiles.push_back(
        {L"overflow.exe", true, InputMethod::Telex,
         AppInputProfileOrigin::Manual});
    const auto rejected_serialization =
        vn_ime::SerializeAppInputProfiles(too_many_profiles);
    assert_true(!rejected_serialization.success &&
                    rejected_serialization.records.empty(),
                "Serializer rejects overflow instead of writing a prefix");

    const vn_ime::AppInputProfilesParseResult malformed =
        vn_ime::ParseAppInputProfiles({
            std::wstring(vn_ime::APP_INPUT_PROFILES_SCHEMA_V1),
            L"valid.exe\t1\t0\t0",
            L"missing-fields",
            L"bad-enabled.exe\t2\t1\t0",
            L"bad-method.exe\t1\t9\t0",
            L"bad-origin.exe\t1\t0\t9",
            L"tab\tinside.exe\t1\t0\t0",
            L"VALID.EXE\t0\t2\t1",
        });
    assert_true(malformed.schema_valid && malformed.invalid_records == 5 &&
                    malformed.duplicate_records == 1 &&
                    malformed.profiles.size() == 1 &&
                    !malformed.profiles[0].enabled &&
                    malformed.profiles[0].preferred_method == InputMethod::VNI &&
                    malformed.profiles[0].origin ==
                        AppInputProfileOrigin::Automatic,
                "Parser rejects malformed origin and applies last valid duplicate");

    const auto wrong_schema = vn_ime::ParseAppInputProfiles({
        L"neokey.app-input-profiles\t99", L"code.exe\t1\t0\t0"});
    assert_true(!wrong_schema.schema_valid && wrong_schema.profiles.empty(),
                "Unknown persistence schema fails closed");

    std::vector<std::wstring> too_many_records(
        vn_ime::MAX_APP_INPUT_PROFILE_RULES + 2,
        L"app.exe\t1\t0\t0");
    too_many_records[0] = std::wstring(vn_ime::APP_INPUT_PROFILES_SCHEMA_V1);
    const auto oversized_count = vn_ime::ParseAppInputProfiles(too_many_records);
    assert_true(oversized_count.schema_valid && oversized_count.limit_exceeded &&
                    oversized_count.profiles.empty(),
                "Parser rejects profile counts above the bounded limit");

    std::wstring oversized_record(
        vn_ime::MAX_APP_INPUT_PROFILE_RECORD_CHARS + 1, L'a');
    const auto oversized_length = vn_ime::ParseAppInputProfiles({
        std::wstring(vn_ime::APP_INPUT_PROFILES_SCHEMA_V1), oversized_record});
    assert_true(oversized_length.schema_valid && oversized_length.limit_exceeded &&
                    oversized_length.profiles.empty(),
                "Parser rejects oversized profile records");

    const std::vector<AppInputProfile> migrated =
        vn_ime::MigrateAppInputProfiles(
            {{L"Chrome.EXE", true, InputMethod::Telex,
              AppInputProfileOrigin::Manual}},
            {L"chrome.exe", L"WindowsTerminal.EXE", L"manual.exe",
             L"auto.exe"},
            {L"windowsterminal.exe", L"auto.exe"},
            {
                {L"chrome.exe", 1},
                {L"windowsterminal.exe", 0},
                {L"code.exe", 1},
                {L"notepad.exe", 0},
                {L"invalid.exe", 7},
            },
            InputMethod::VNI);
    const auto chrome = vn_ime::LookupAppInputProfile(migrated, L"chrome.exe");
    const auto terminal = vn_ime::LookupAppInputProfile(
        migrated, L"windowsterminal.exe");
    const auto code = vn_ime::LookupAppInputProfile(migrated, L"code.exe");
    const auto notepad = vn_ime::LookupAppInputProfile(migrated, L"notepad.exe");
    const auto manual_block = vn_ime::LookupAppInputProfile(
        migrated, L"manual.exe");
    const auto automatic_block = vn_ime::LookupAppInputProfile(
        migrated, L"auto.exe");
    assert_true(chrome.has_value() && chrome->enabled &&
                    chrome->preferred_method == InputMethod::Telex &&
                    chrome->origin == AppInputProfileOrigin::Manual,
                "New profile wins over legacy state and keeps its origin");
    assert_true(terminal.has_value() && terminal->enabled &&
                    terminal->preferred_method == InputMethod::VNI &&
                    terminal->origin == AppInputProfileOrigin::Automatic,
                "Explicit legacy AppTypingMode overrides migrated BlockedApps state");
    assert_true(code.has_value() && !code->enabled &&
                    code->preferred_method == InputMethod::VNI &&
                    code->origin == AppInputProfileOrigin::Automatic &&
                    notepad.has_value() && notepad->enabled &&
                    notepad->preferred_method == InputMethod::VNI &&
                    notepad->origin == AppInputProfileOrigin::Automatic,
                "Legacy AppTypingMode migrates as Automatic with the global method");
    assert_true(manual_block.has_value() && !manual_block->enabled &&
                    manual_block->origin == AppInputProfileOrigin::Manual &&
                    automatic_block.has_value() &&
                    !automatic_block->enabled &&
                    automatic_block->origin ==
                        AppInputProfileOrigin::Automatic,
                "Legacy block ownership migrates from AutoBlockedApps");
    assert_true(!vn_ime::LookupAppInputProfile(migrated, L"invalid.exe").has_value(),
                "Invalid legacy typing mode is rejected");
    // Migration is the only thing that reads the values app input profiles
    // replaced, and what it produces is the whole answer - there is no second
    // list to check it against any more, so this pins the list itself.
    std::wstring migrated_summary;
    for (const auto& profile : migrated) {
        if (!migrated_summary.empty()) {
            migrated_summary += L",";
        }
        migrated_summary += profile.process_name;
        migrated_summary += profile.enabled ? L"=on" : L"=off";
    }
    assert_eq(migrated_summary,
              L"chrome.exe=on,windowsterminal.exe=on,manual.exe=off,"
              L"auto.exe=off,code.exe=off,notepad.exe=on",
              "Migration folds every legacy value into one ordered list");

    const auto authoritative_empty = vn_ime::ResolveLoadedAppInputProfiles(
        true, {}, {L"blocked.exe"}, {L"blocked.exe"},
        {{L"legacy.exe", 1}}, InputMethod::VNI);
    assert_true(authoritative_empty.empty(),
                "Authoritative schema-only profile source ignores all legacy entries");

    const auto authoritative_after_remove =
        vn_ime::ResolveLoadedAppInputProfiles(
            true,
            {{L"kept.exe", true, InputMethod::SimpleTelex,
              AppInputProfileOrigin::Manual}},
            {L"removed.exe"}, {L"removed.exe"},
            {{L"removed.exe", 1}}, InputMethod::VNI);
    assert_true(authoritative_after_remove.size() == 1 &&
                    vn_ime::LookupAppInputProfile(
                        authoritative_after_remove, L"kept.exe").has_value() &&
                    !vn_ime::LookupAppInputProfile(
                         authoritative_after_remove, L"removed.exe").has_value(),
                "Authoritative source does not resurrect a removed legacy app");

    const auto absent_source_migrates =
        vn_ime::ResolveLoadedAppInputProfiles(
            false, {}, {L"blocked.exe"}, {L"blocked.exe"},
            {{L"legacy.exe", 1}}, InputMethod::Telex);
    const auto migrated_blocked = vn_ime::LookupAppInputProfile(
        absent_source_migrates, L"blocked.exe");
    const auto migrated_typing = vn_ime::LookupAppInputProfile(
        absent_source_migrates, L"legacy.exe");
    assert_true(migrated_blocked.has_value() &&
                    !migrated_blocked->enabled &&
                    migrated_blocked->origin ==
                        AppInputProfileOrigin::Automatic &&
                    migrated_typing.has_value() &&
                    !migrated_typing->enabled &&
                    migrated_typing->origin ==
                        AppInputProfileOrigin::Automatic,
                "Absent profile source still performs bounded legacy migration");

    const auto invalid_source_migrates =
        vn_ime::ResolveLoadedAppInputProfiles(
            false,
            {{L"untrusted.exe", true, InputMethod::VNI,
              AppInputProfileOrigin::Manual}},
            {L"legacy-only.exe"}, {}, {}, InputMethod::Telex);
    assert_true(!vn_ime::LookupAppInputProfile(
                     invalid_source_migrates, L"untrusted.exe").has_value() &&
                    vn_ime::LookupAppInputProfile(
                        invalid_source_migrates,
                        L"legacy-only.exe").has_value(),
                "Invalid profile source is discarded before legacy migration");

    const auto disabled_profile_is_authoritative =
        vn_ime::PrepareAppInputProfilesForSave(
            {{L"editor.exe", false, InputMethod::VNI,
              AppInputProfileOrigin::Automatic}});
    const auto prepared_disabled = disabled_profile_is_authoritative.has_value()
        ? vn_ime::LookupAppInputProfile(
              *disabled_profile_is_authoritative, L"editor.exe")
        : std::nullopt;
    assert_true(prepared_disabled.has_value() &&
                    !prepared_disabled->enabled &&
                    prepared_disabled->preferred_method == InputMethod::VNI &&
                    prepared_disabled->origin ==
                        AppInputProfileOrigin::Automatic,
                "A disabled profile saves with its method and origin intact");

    const auto enabled_profile_is_authoritative =
        vn_ime::PrepareAppInputProfilesForSave(
            {{L"editor.exe", true, InputMethod::SimpleTelex,
              AppInputProfileOrigin::Manual}});
    const auto prepared_enabled = enabled_profile_is_authoritative.has_value()
        ? vn_ime::LookupAppInputProfile(
              *enabled_profile_is_authoritative, L"editor.exe")
        : std::nullopt;
    assert_true(prepared_enabled.has_value() && prepared_enabled->enabled &&
                    prepared_enabled->preferred_method ==
                        InputMethod::SimpleTelex &&
                    prepared_enabled->origin == AppInputProfileOrigin::Manual,
                "An enabled profile saves as enabled");

    // Saving used to rebuild an empty list out of the older values, so deleting
    // every app rule in the config app could not stick. Nothing is left to
    // rebuild it from.
    const auto cleared_prepared = vn_ime::PrepareAppInputProfilesForSave({});
    assert_true(cleared_prepared.has_value() && cleared_prepared->empty(),
                "Removing every app rule saves as no rules at all");

    assert_true(!vn_ime::ResolveEnableAppInputProfiles(0, 1, 1),
                "New profile enable setting has highest precedence");
    assert_true(!vn_ime::ResolveEnableAppInputProfiles(std::nullopt, 0, 1),
                "EnableAppBlocklist is the first legacy setting fallback");
    assert_true(vn_ime::ResolveEnableAppInputProfiles(
                    std::nullopt, std::nullopt, 1),
                "EnableAutoExclude is the older legacy setting fallback");
    assert_true(vn_ime::ResolveEnableAppInputProfiles(
                    std::nullopt, std::nullopt, std::nullopt),
                "Missing enable settings retain the enabled default");
    assert_true(!vn_ime::ResolveAppInputProfileSetting(0, 1, true) &&
                    vn_ime::ResolveAppInputProfileSetting(1, 0, false),
                "New per-app setting wins over its legacy fallback");
    assert_true(!vn_ime::ResolveAppInputProfileSetting(99, 0, true) &&
                    vn_ime::ResolveAppInputProfileSetting(
                        std::nullopt, 99, true),
                "Invalid per-app setting values fall back safely");
}

void test_per_app_runtime_and_tray_policy() {
    std::cout << "\nRunning test_per_app_runtime_and_tray_policy..." << std::endl;
    using vn_ime::AppInputMode;
    using vn_ime::AppInputProfileOrigin;
    using vn_ime::AppInputUpdateTarget;
    using vn_ime::TrayClickAction;
    using vn_ime::TrayClickEvent;

    const std::vector<vn_ime::AppInputProfile> effective_profiles = {
        {L"manual.exe", false, InputMethod::VNI,
         AppInputProfileOrigin::Manual},
        {L"automatic.exe", true, InputMethod::SimpleTelex,
         AppInputProfileOrigin::Automatic},
    };
    const auto manual_effective = vn_ime::ResolveEffectiveAppInputProfile(
        true, effective_profiles, L"manual.exe", true,
        InputMethod::Telex);
    const auto automatic_effective = vn_ime::ResolveEffectiveAppInputProfile(
        true, effective_profiles, L"automatic.exe", false,
        InputMethod::VNI);
    const auto profiles_disabled = vn_ime::ResolveEffectiveAppInputProfile(
        false, effective_profiles, L"manual.exe", false,
        InputMethod::Telex);
    const auto inherited_global_english =
        vn_ime::ResolveEffectiveAppInputProfile(
            true, effective_profiles, L"missing.exe", false,
            InputMethod::Telex);
    assert_true(!manual_effective.enabled &&
                    manual_effective.input_method == InputMethod::VNI &&
                    automatic_effective.enabled &&
                    automatic_effective.input_method ==
                        InputMethod::SimpleTelex &&
                    !profiles_disabled.has_explicit_profile &&
                    !profiles_disabled.enabled &&
                    profiles_disabled.input_method == InputMethod::Telex,
                "Runtime resolution honors profiles and global fallback state");
    assert_true(vn_ime::IsExplicitAppInputProfileDisabled(
                    true, manual_effective) &&
                    !vn_ime::IsExplicitAppInputProfileDisabled(
                        true, inherited_global_english) &&
                    !vn_ime::IsExplicitAppInputProfileDisabled(
                        false, manual_effective) &&
                    !vn_ime::IsExplicitAppInputProfileDisabled(
                        true, automatic_effective),
                "Cached blocked state only represents enabled explicit Off profiles");

    vn_ime::IMEConfig automatic_modes;
    automatic_modes.input_method = InputMethod::VNI;
    assert_true(vn_ime::ApplyAutomaticAppInputMode(
                    automatic_modes, L"editor.exe", AppInputMode::Telex),
                "Automatic profile accepts Telex");
    assert_true(vn_ime::ApplyAutomaticAppInputMode(
                    automatic_modes, L"editor.exe",
                    AppInputMode::SimpleTelex),
                "Automatic profile accepts Simple Telex");
    assert_true(vn_ime::ApplyAutomaticAppInputMode(
                    automatic_modes, L"editor.exe", AppInputMode::VNI),
                "Automatic profile accepts VNI");
    assert_true(vn_ime::ApplyAutomaticAppInputMode(
                    automatic_modes, L"editor.exe", AppInputMode::Off),
                "Automatic profile accepts Off");
    const auto automatic_off = vn_ime::LookupAppInputProfile(
        automatic_modes.app_input_profiles, L"editor.exe");
    assert_true(automatic_off.has_value() && !automatic_off->enabled &&
                    automatic_off->preferred_method == InputMethod::VNI &&
                    automatic_off->origin ==
                        AppInputProfileOrigin::Automatic,
                "Automatic Off preserves the method it was using");

    vn_ime::IMEConfig activation_config = automatic_modes;
    assert_true(vn_ime::RestoreAutomaticAppInputProfileOnActivate(
                    activation_config, L"editor.exe"),
                "Activation restores an Automatic Off profile");
    const auto restored_automatic = vn_ime::LookupAppInputProfile(
        activation_config.app_input_profiles, L"editor.exe");
    assert_true(restored_automatic.has_value() &&
                    restored_automatic->enabled &&
                    restored_automatic->preferred_method == InputMethod::VNI,
                "Automatic activation restore keeps the method");
    assert_true(!vn_ime::RestoreAutomaticAppInputProfileOnActivate(
                    activation_config, L"new.exe") &&
                    !vn_ime::LookupAppInputProfile(
                         activation_config.app_input_profiles,
                         L"new.exe").has_value(),
                "Activation never creates a profile for a newly opened app");

    vn_ime::IMEConfig manual_activation;
    manual_activation.app_input_profiles = {
        {L"manual.exe", false, InputMethod::SimpleTelex,
         AppInputProfileOrigin::Manual},
    };
    assert_true(!vn_ime::RestoreAutomaticAppInputProfileOnActivate(
                    manual_activation, L"manual.exe"),
                "Activation leaves Manual Off unchanged");
    const auto manual_after_activation = vn_ime::LookupAppInputProfile(
        manual_activation.app_input_profiles, L"manual.exe");
    assert_true(manual_after_activation.has_value() &&
                    !manual_after_activation->enabled &&
                    manual_after_activation->origin ==
                        AppInputProfileOrigin::Manual,
                "Manual Off survives activation");

    assert_true(vn_ime::ShouldLearnAutomaticOffOnDeactivate(
                    true, true, true, true, true, true) &&
                    !vn_ime::ShouldLearnAutomaticOffOnDeactivate(
                        true, true, false, true, true, true) &&
                    !vn_ime::ShouldLearnAutomaticOffOnDeactivate(
                        true, true, true, true, false, true) &&
                    !vn_ime::ShouldLearnAutomaticOffOnDeactivate(
                        true, true, true, true, true, false),
                "Deactivate learning requires activation and exact foreground guards");

    vn_ime::IMEConfig manual_off_learning;
    manual_off_learning.app_input_profiles = {
        {L"manual-off.exe", false, InputMethod::VNI,
         AppInputProfileOrigin::Manual},
    };
    const auto manual_off_before = manual_off_learning.app_input_profiles;
    assert_true(!vn_ime::LearnAutomaticOffOnDeactivate(
                    manual_off_learning, L"manual-off.exe"),
                "Deactivate does not claim an existing Manual Off profile");
    const auto manual_off_after = vn_ime::LookupAppInputProfile(
        manual_off_learning.app_input_profiles, L"manual-off.exe");
    assert_true(manual_off_after.has_value() &&
                    !manual_off_after->enabled &&
                    manual_off_after->preferred_method == InputMethod::VNI &&
                    manual_off_after->origin == AppInputProfileOrigin::Manual &&
                    manual_off_learning.app_input_profiles ==
                        manual_off_before,
                "Manual Off ownership and method stay exactly as they were");

    vn_ime::IMEConfig manual_on_learning;
    manual_on_learning.app_input_profiles = {
        {L"manual-on.exe", true, InputMethod::SimpleTelex,
         AppInputProfileOrigin::Manual},
    };
    assert_true(vn_ime::LearnAutomaticOffOnDeactivate(
                    manual_on_learning, L"manual-on.exe"),
                "Explicit switch-away learns Automatic Off from Manual On");
    const auto manual_on_after = vn_ime::LookupAppInputProfile(
        manual_on_learning.app_input_profiles, L"manual-on.exe");
    assert_true(manual_on_after.has_value() && !manual_on_after->enabled &&
                    manual_on_after->preferred_method ==
                        InputMethod::SimpleTelex &&
                    manual_on_after->origin ==
                        AppInputProfileOrigin::Automatic,
                "Learned Manual On profile keeps its preferred method");

    vn_ime::IMEConfig automatic_on_learning;
    automatic_on_learning.app_input_profiles = {
        {L"automatic-on.exe", true, InputMethod::Telex,
         AppInputProfileOrigin::Automatic},
    };
    assert_true(vn_ime::LearnAutomaticOffOnDeactivate(
                    automatic_on_learning, L"automatic-on.exe"),
                "Deactivate learns Off for an existing Automatic On profile");
    const auto automatic_on_after = vn_ime::LookupAppInputProfile(
        automatic_on_learning.app_input_profiles, L"automatic-on.exe");
    assert_true(automatic_on_after.has_value() &&
                    !automatic_on_after->enabled &&
                    automatic_on_after->preferred_method == InputMethod::Telex &&
                    automatic_on_after->origin ==
                        AppInputProfileOrigin::Automatic,
                "Automatic On becomes Automatic Off without losing method");

    vn_ime::IMEConfig new_profile_learning;
    new_profile_learning.input_method = InputMethod::VNI;
    assert_true(vn_ime::LearnAutomaticOffOnDeactivate(
                    new_profile_learning, L"new-auto.exe"),
                "Deactivate creates Automatic Off when no profile exists");
    const auto new_profile_after = vn_ime::LookupAppInputProfile(
        new_profile_learning.app_input_profiles, L"new-auto.exe");
    assert_true(new_profile_after.has_value() &&
                    !new_profile_after->enabled &&
                    new_profile_after->preferred_method == InputMethod::VNI &&
                    new_profile_after->origin ==
                        AppInputProfileOrigin::Automatic,
                "New Automatic Off uses the global preferred method");

    vn_ime::IMEConfig per_app_selection;
    per_app_selection.input_method = InputMethod::VNI;
    per_app_selection.typing_mode = 1;
    const auto selected_for_app = vn_ime::ApplyUserSelectedInputMode(
        per_app_selection, L"code.exe", AppInputMode::Telex);
    const auto selected_profile = vn_ime::LookupAppInputProfile(
        per_app_selection.app_input_profiles, L"code.exe");
    assert_true(selected_for_app.changed &&
                    selected_for_app.target ==
                        AppInputUpdateTarget::AutomaticProfile &&
                    selected_profile.has_value() && selected_profile->enabled &&
                    selected_profile->preferred_method == InputMethod::Telex &&
                    selected_profile->origin ==
                        AppInputProfileOrigin::Manual &&
                    per_app_selection.input_method == InputMethod::VNI &&
                    per_app_selection.typing_mode == 1,
                "Tray method selection targets current app when auto remember is on");

    const auto toggled_app_off = vn_ime::ToggleUserInputMode(
        per_app_selection, L"code.exe");
    const auto app_after_off = vn_ime::LookupAppInputProfile(
        per_app_selection.app_input_profiles, L"code.exe");
    const auto toggled_app_on = vn_ime::ToggleUserInputMode(
        per_app_selection, L"code.exe");
    const auto app_after_on = vn_ime::LookupAppInputProfile(
        per_app_selection.app_input_profiles, L"code.exe");
    assert_true(toggled_app_off.changed && toggled_app_on.changed &&
                    toggled_app_off.target ==
                        AppInputUpdateTarget::ExistingProfile &&
                    toggled_app_on.target ==
                        AppInputUpdateTarget::ExistingProfile &&
                    app_after_off.has_value() && !app_after_off->enabled &&
                    app_after_off->preferred_method == InputMethod::Telex &&
                    app_after_on.has_value() && app_after_on->enabled &&
                    app_after_on->preferred_method == InputMethod::Telex &&
                    per_app_selection.input_method == InputMethod::VNI &&
                    per_app_selection.typing_mode == 1,
                "Per-app hotkey Off and On preserves the preferred method");

    vn_ime::IMEConfig manual_profile_auto_off;
    manual_profile_auto_off.enable_auto_app_input_profiles = false;
    manual_profile_auto_off.input_method = InputMethod::Telex;
    manual_profile_auto_off.typing_mode = 0;
    manual_profile_auto_off.app_input_profiles = {
        {L"manual-toggle.exe", false, InputMethod::VNI,
         AppInputProfileOrigin::Manual},
    };
    const auto manual_toggle_on = vn_ime::ToggleUserInputMode(
        manual_profile_auto_off, L"manual-toggle.exe");
    const auto manual_enabled = vn_ime::LookupAppInputProfile(
        manual_profile_auto_off.app_input_profiles, L"manual-toggle.exe");
    assert_true(manual_toggle_on.changed &&
                    manual_toggle_on.target ==
                        AppInputUpdateTarget::ExistingProfile &&
                    manual_enabled.has_value() && manual_enabled->enabled &&
                    manual_enabled->preferred_method == InputMethod::VNI &&
                    manual_enabled->origin == AppInputProfileOrigin::Manual &&
                    manual_profile_auto_off.input_method == InputMethod::Telex &&
                    manual_profile_auto_off.typing_mode == 0,
                "Manual Off toggles On locally when auto remember is disabled");
    const auto manual_select_method = vn_ime::ApplyUserSelectedInputMode(
        manual_profile_auto_off, L"manual-toggle.exe",
        AppInputMode::SimpleTelex);
    const auto manual_method_after = vn_ime::LookupAppInputProfile(
        manual_profile_auto_off.app_input_profiles, L"manual-toggle.exe");
    assert_true(manual_select_method.changed &&
                    manual_select_method.target ==
                        AppInputUpdateTarget::ExistingProfile &&
                    manual_method_after.has_value() &&
                    manual_method_after->enabled &&
                    manual_method_after->preferred_method ==
                        InputMethod::SimpleTelex &&
                    manual_method_after->origin ==
                        AppInputProfileOrigin::Manual &&
                    manual_profile_auto_off.input_method == InputMethod::Telex &&
                    manual_profile_auto_off.typing_mode == 0,
                "Method selection updates an existing rule without global drift");

    // The on/off hotkey and the tray menu are people asking, so what they leave
    // behind is a hand-made rule that lasts. Recorded as Automatic, it was
    // cleared again by the next Activate and switching an app off with the
    // hotkey never stuck.
    {
        vn_ime::IMEConfig hotkey;
        hotkey.enable_app_input_profiles = true;
        hotkey.enable_auto_app_input_profiles = true;
        hotkey.input_method = InputMethod::VNI;
        hotkey.typing_mode = 0;
        const auto toggled = vn_ime::ToggleUserInputMode(
            hotkey, L"photoshop.exe");
        const auto rule = vn_ime::LookupAppInputProfile(
            hotkey.app_input_profiles, L"photoshop.exe");
        assert_true(toggled.changed &&
                        toggled.target ==
                            AppInputUpdateTarget::AutomaticProfile &&
                        rule.has_value() && !rule->enabled &&
                        rule->origin == AppInputProfileOrigin::Manual,
                    "The on/off hotkey leaves a rule the user owns");
        assert_true(!vn_ime::RestoreAutomaticAppInputProfileOnActivate(
                        hotkey, L"photoshop.exe"),
                    "Activate does not undo what the hotkey asked for");
        const auto survived = vn_ime::LookupAppInputProfile(
            hotkey.app_input_profiles, L"photoshop.exe");
        assert_true(survived.has_value() && !survived->enabled,
                    "The hotkey rule survives the next activation");
        // And it is in the list the settings dialog reads - the only list
        // there is - so it is visible and editable there.
        const auto hotkey_rule = vn_ime::LookupAppInputProfile(
            hotkey.app_input_profiles, L"photoshop.exe");
        assert_true(hotkey_rule.has_value(),
                    "The hotkey rule lands in the list the settings window reads");
    }

    // Where an app was last seen, kept in its own registry value. The profile
    // record format rejects a fifth field outright and throws the whole list
    // away on an unknown schema line, so widening it would erase every rule for
    // anyone on an older build; this rides alongside instead.
    {
        std::vector<vn_ime::AppProfilePath> paths;
        assert_true(vn_ime::UpsertAppProfilePath(
                        paths, L"photoshop.exe",
                        L"D:\\Portable\\PS\\photoshop.exe"),
                    "A location is recorded for an app");
        assert_true(!vn_ime::UpsertAppProfilePath(
                        paths, L"photoshop.exe",
                        L"D:\\Portable\\PS\\photoshop.exe"),
                    "Recording the same location again changes nothing");
        assert_true(vn_ime::UpsertAppProfilePath(
                        paths, L"photoshop.exe", L"E:\\Apps\\photoshop.exe"),
                    "A moved app updates its location");
        assert_true(paths.size() == 1 &&
                        vn_ime::LookupAppProfilePath(paths, L"PHOTOSHOP.EXE")
                                .value_or(L"") == L"E:\\Apps\\photoshop.exe",
                    "One location per app, matched without regard to case");
        assert_true(!vn_ime::LookupAppProfilePath(paths, L"zalo.exe")
                         .has_value(),
                    "An app with no recorded location simply has none");
        // A tab would split the record in two on the way to the registry.
        assert_true(!vn_ime::UpsertAppProfilePath(
                        paths, L"zalo.exe", L"C:\\a\tb\\zalo.exe"),
                    "A location containing a tab is refused");

        // Round trip through the stored form.
        const auto records = vn_ime::SerializeAppProfilePaths(paths);
        assert_true(!records.empty() &&
                        records.front() ==
                            vn_ime::APP_PROFILE_PATHS_SCHEMA_V1,
                    "The stored form carries its own schema line");
        assert_true(vn_ime::ParseAppProfilePaths(records) == paths,
                    "Locations survive a round trip");
        // Anything that is not ours is read as nothing, never as garbage.
        assert_true(vn_ime::ParseAppProfilePaths(
                        {L"something.else\t1", L"a.exe\tC:\\a.exe"}).empty(),
                    "A foreign schema line yields no locations");

        // Hints for apps with no rule are dropped when the profiles are saved.
        std::vector<vn_ime::AppInputProfile> profiles = {
            {L"photoshop.exe", false, InputMethod::VNI,
             AppInputProfileOrigin::Manual}};
        std::vector<vn_ime::AppProfilePath> mixed = {
            {L"photoshop.exe", L"E:\\Apps\\photoshop.exe"},
            {L"deleted.exe", L"E:\\Apps\\deleted.exe"}};
        assert_true(vn_ime::PruneAppProfilePathsToProfiles(mixed, profiles) &&
                        mixed.size() == 1 &&
                        mixed.front().process_name == L"photoshop.exe",
                    "A location outlives no rule");
    }

    // Nothing evicts a rule, so the list has a ceiling; callers must be able to
    // tell a full list from "nothing to change", which is the same plain false.
    {
        vn_ime::IMEConfig full;
        full.enable_app_input_profiles = true;
        full.enable_auto_app_input_profiles = true;
        full.input_method = InputMethod::VNI;
        for (size_t i = 0; i < vn_ime::MAX_APP_INPUT_PROFILE_RULES; ++i) {
            wchar_t name[64];
            swprintf(name, 64, L"filler%04zu.exe", i);
            full.app_input_profiles.push_back(
                {name, false, InputMethod::VNI,
                 AppInputProfileOrigin::Automatic});
        }
        assert_true(vn_ime::IsAppInputProfileListFull(
                        full.app_input_profiles, L"newcomer.exe"),
                    "A list at the ceiling reports itself full for a new app");
        assert_true(!vn_ime::IsAppInputProfileListFull(
                        full.app_input_profiles, L"filler0000.exe"),
                    "An app already in the list is never blocked by the ceiling");
        assert_true(!vn_ime::LearnAutomaticOffOnDeactivate(
                        full, L"newcomer.exe"),
                    "A full list records nothing new");
        assert_true(vn_ime::MAX_APP_INPUT_PROFILE_RULES == 4096,
                    "The ceiling is 4096 apps");
    }

    // A rule the user made by hand keeps its owner even while auto remember is
    // on. Stamping it Automatic handed it to the automatic machinery, and the
    // next Activate read the Off rule as a leftover and switched the app back
    // on for good - a hand-set "Photoshop = English" that worked at first and
    // then stopped, permanently, because the flip was saved.
    {
        vn_ime::IMEConfig manual_with_auto_remember;
        manual_with_auto_remember.enable_auto_app_input_profiles = true;
        manual_with_auto_remember.input_method = InputMethod::VNI;
        manual_with_auto_remember.app_input_profiles = {
            {L"photoshop.exe", false, InputMethod::VNI,
             AppInputProfileOrigin::Manual},
        };

        const auto reselect = vn_ime::ApplyUserSelectedInputMode(
            manual_with_auto_remember, L"photoshop.exe", AppInputMode::Off);
        const auto after = vn_ime::LookupAppInputProfile(
            manual_with_auto_remember.app_input_profiles, L"photoshop.exe");
        assert_true(reselect.target == AppInputUpdateTarget::ExistingProfile &&
                        after.has_value() && !after->enabled &&
                        after->origin == AppInputProfileOrigin::Manual,
                    "A manual rule keeps its owner when auto remember is on");

        // Because it is still Manual, Activate must not treat it as a leftover.
        assert_true(!vn_ime::RestoreAutomaticAppInputProfileOnActivate(
                        manual_with_auto_remember, L"photoshop.exe"),
                    "Activate leaves a manual Off rule switched off");
        const auto survived = vn_ime::LookupAppInputProfile(
            manual_with_auto_remember.app_input_profiles, L"photoshop.exe");
        assert_true(survived.has_value() && !survived->enabled,
                    "Photoshop stays off across an activation");

        // A rule Neokey invented itself still behaves as before.
        vn_ime::IMEConfig learned;
        learned.enable_auto_app_input_profiles = true;
        learned.input_method = InputMethod::VNI;
        learned.app_input_profiles = {
            {L"someapp.exe", false, InputMethod::VNI,
             AppInputProfileOrigin::Automatic},
        };
        assert_true(vn_ime::RestoreAutomaticAppInputProfileOnActivate(
                        learned, L"someapp.exe"),
                    "Activate still clears an automatic leftover");
    }

    vn_ime::IMEConfig global_selection;
    global_selection.enable_auto_app_input_profiles = false;
    global_selection.input_method = InputMethod::VNI;
    global_selection.typing_mode = 1;
    const auto selected_globally = vn_ime::ApplyUserSelectedInputMode(
        global_selection, L"code.exe", AppInputMode::SimpleTelex);
    assert_true(selected_globally.changed &&
                    selected_globally.target == AppInputUpdateTarget::Global &&
                    global_selection.app_input_profiles.empty() &&
                    global_selection.typing_mode == 0 &&
                    global_selection.input_method == InputMethod::SimpleTelex,
                "Auto remember disabled falls back to global method selection");
    const auto toggled_globally = vn_ime::ToggleUserInputMode(
        global_selection, L"code.exe");
    assert_true(toggled_globally.changed &&
                    toggled_globally.target == AppInputUpdateTarget::Global &&
                    global_selection.typing_mode == 1,
                "Hotkey falls back to global typing mode when auto remember is off");

    vn_ime::IMEConfig profiles_disabled_selection;
    profiles_disabled_selection.enable_app_input_profiles = false;
    profiles_disabled_selection.input_method = InputMethod::Telex;
    const auto profiles_disabled_update = vn_ime::ApplyUserSelectedInputMode(
        profiles_disabled_selection, L"code.exe", AppInputMode::VNI);
    assert_true(profiles_disabled_update.changed &&
                    profiles_disabled_update.target ==
                        AppInputUpdateTarget::Global &&
                    profiles_disabled_selection.app_input_profiles.empty() &&
                    profiles_disabled_selection.input_method == InputMethod::VNI,
                "Disabled per-app profiles always target the global mode");

    struct MethodToggleCase {
        InputMethod method;
        const char* name;
    };
    const std::vector<MethodToggleCase> method_toggle_cases = {
        {InputMethod::Telex, "Telex"},
        {InputMethod::SimpleTelex, "Simple Telex"},
        {InputMethod::VNI, "VNI"},
    };
    for (const auto& test_case : method_toggle_cases) {
        vn_ime::IMEConfig global_toggle;
        global_toggle.enable_app_input_profiles = false;
        global_toggle.enable_auto_app_input_profiles = true;
        global_toggle.typing_mode = 0;
        global_toggle.input_method = test_case.method;
        const auto off = vn_ime::ToggleUserInputMode(
            global_toggle, L"editor.exe");
        const auto on = vn_ime::ToggleUserInputMode(
            global_toggle, L"editor.exe");
        assert_true(
            off.changed && on.changed &&
                off.target == AppInputUpdateTarget::Global &&
                on.target == AppInputUpdateTarget::Global &&
                global_toggle.typing_mode == 0 &&
                global_toggle.input_method == test_case.method,
            std::string("Global hotkey Off/On preserves ") +
                test_case.name);

        vn_ime::IMEConfig automatic_toggle;
        automatic_toggle.enable_app_input_profiles = true;
        automatic_toggle.enable_auto_app_input_profiles = true;
        automatic_toggle.typing_mode = 1;
        automatic_toggle.input_method = InputMethod::VNI;
        automatic_toggle.app_input_profiles = {
            {L"editor.exe", true, test_case.method,
             AppInputProfileOrigin::Automatic},
        };
        const DWORD global_typing_mode_before =
            automatic_toggle.typing_mode;
        const InputMethod global_method_before =
            automatic_toggle.input_method;
        const auto app_off = vn_ime::ToggleUserInputMode(
            automatic_toggle, L"editor.exe");
        const auto profile_off = vn_ime::LookupAppInputProfile(
            automatic_toggle.app_input_profiles, L"editor.exe");
        const auto app_on = vn_ime::ToggleUserInputMode(
            automatic_toggle, L"editor.exe");
        const auto profile_on = vn_ime::LookupAppInputProfile(
            automatic_toggle.app_input_profiles, L"editor.exe");
        assert_true(
            app_off.changed && app_on.changed &&
                app_off.target == AppInputUpdateTarget::ExistingProfile &&
                app_on.target == AppInputUpdateTarget::ExistingProfile &&
                profile_off.has_value() && !profile_off->enabled &&
                profile_off->preferred_method == test_case.method &&
                profile_off->origin == AppInputProfileOrigin::Manual &&
                profile_on.has_value() && profile_on->enabled &&
                profile_on->preferred_method == test_case.method &&
                profile_on->origin == AppInputProfileOrigin::Manual &&
                automatic_toggle.typing_mode == global_typing_mode_before &&
                automatic_toggle.input_method == global_method_before,
            std::string("Explicit per-app hotkey Off/On owns the rule and preserves ") +
                test_case.name + " without global drift");
    }

    vn_ime::IMEConfig invalid_process_toggle;
    invalid_process_toggle.enable_app_input_profiles = true;
    invalid_process_toggle.enable_auto_app_input_profiles = true;
    invalid_process_toggle.typing_mode = 0;
    invalid_process_toggle.input_method = InputMethod::SimpleTelex;
    const auto invalid_process_result = vn_ime::ToggleUserInputMode(
        invalid_process_toggle, L"");
    assert_true(invalid_process_result.changed &&
                    invalid_process_result.target ==
                        AppInputUpdateTarget::Global &&
                    invalid_process_toggle.typing_mode == 1 &&
                    invalid_process_toggle.input_method ==
                        InputMethod::SimpleTelex,
                "Invalid process hotkey falls back globally without cycling method");

    vn_ime::IMEConfig disabled_profiles_toggle;
    disabled_profiles_toggle.enable_app_input_profiles = false;
    disabled_profiles_toggle.enable_auto_app_input_profiles = true;
    disabled_profiles_toggle.typing_mode = 0;
    disabled_profiles_toggle.input_method = InputMethod::VNI;
    disabled_profiles_toggle.app_input_profiles = {
        {L"editor.exe", false, InputMethod::Telex,
         AppInputProfileOrigin::Manual},
    };
    const auto disabled_profiles_result = vn_ime::ToggleUserInputMode(
        disabled_profiles_toggle, L"editor.exe");
    assert_true(disabled_profiles_result.changed &&
                    disabled_profiles_result.target ==
                        AppInputUpdateTarget::Global &&
                    disabled_profiles_toggle.typing_mode == 1 &&
                    disabled_profiles_toggle.input_method == InputMethod::VNI,
                "Disabled profile feature makes hotkey use global state");

    vn_ime::TrayClickState tray_click;
    assert_true(tray_click.Advance(TrayClickEvent::LeftButtonDown) ==
                    TrayClickAction::ArmSingleClickTimer &&
                    tray_click.single_click_pending,
                "Tray single down arms one delayed toggle");
    assert_true(tray_click.Advance(TrayClickEvent::ForegroundTimer) ==
                    TrayClickAction::None &&
                    tray_click.single_click_pending,
                "Foreground timer does not consume pending tray click");
    assert_true(tray_click.Advance(TrayClickEvent::SingleClickTimer) ==
                    TrayClickAction::ToggleInputMode &&
                    !tray_click.single_click_pending &&
                    tray_click.Advance(TrayClickEvent::SingleClickTimer) ==
                        TrayClickAction::None,
                "Tray single-click timer toggles exactly once");
    assert_true(tray_click.Advance(TrayClickEvent::LeftButtonDown) ==
                    TrayClickAction::ArmSingleClickTimer &&
                    tray_click.Advance(TrayClickEvent::LeftButtonDoubleClick) ==
                        TrayClickAction::CancelSingleClickTimerAndOpenConfig &&
                    !tray_click.single_click_pending &&
                    tray_click.Advance(TrayClickEvent::SingleClickTimer) ==
                        TrayClickAction::None,
                "Tray double click opens config and cancels the toggle");

    vn_ime::TrayClickState timer_failure_click;
    assert_true(timer_failure_click.Advance(TrayClickEvent::LeftButtonDown) ==
                    TrayClickAction::ArmSingleClickTimer &&
                    timer_failure_click.Advance(
                        TrayClickEvent::SingleClickTimerArmFailed) ==
                        TrayClickAction::ToggleInputMode &&
                    !timer_failure_click.single_click_pending &&
                    timer_failure_click.Advance(
                        TrayClickEvent::SingleClickTimerArmFailed) ==
                        TrayClickAction::None,
                "Tray timer failure falls back to exactly one immediate toggle");
}

void test_global_hotkey_state() {
    std::cout << "\nRunning test_global_hotkey_state..." << std::endl;

    using vn_ime::GlobalHotkeyState;

    // Alt+Z out of the box: it is the only one of the two the tray app can
    // claim system-wide, so it is the only one that works outside a text box.
    assert_true(vn_ime::IMEConfig{}.hotkey_mode ==
                    static_cast<DWORD>(vn_ime::HotkeyMode::AltZ),
                "Alt+Z is the default on/off hotkey");

    GlobalHotkeyState idle;
    const auto ctrl_shift_plan = idle.Evaluate(false, 1000);
    assert_true(!ctrl_shift_plan.register_now &&
                    !ctrl_shift_plan.unregister_now && !idle.registered(),
                "Ctrl+Shift mode never claims a system-wide hotkey");

    GlobalHotkeyState happy;
    assert_true(happy.Evaluate(true, 1000).register_now,
                "Alt+Z mode asks for the system-wide hotkey");
    assert_true(!happy.OnRegisterResult(true, 1000) && happy.registered(),
                "A successful claim reports no conflict");
    assert_true(!happy.Evaluate(true, 60000).register_now,
                "A hotkey already held is not claimed again");

    GlobalHotkeyState taken;
    assert_true(taken.Evaluate(true, 1000).register_now &&
                    taken.OnRegisterResult(false, 1000) &&
                    !taken.registered(),
                "A hotkey another app holds is reported once");
    assert_true(!taken.Evaluate(true, 1000 + GlobalHotkeyState::kRetryIntervalMs - 1)
                     .register_now,
                "A failed claim is not retried immediately");
    const unsigned retry_tick = 1000 + GlobalHotkeyState::kRetryIntervalMs;
    assert_true(taken.Evaluate(true, retry_tick).register_now,
                "A failed claim is retried once the interval passes");
    assert_true(!taken.OnRegisterResult(false, retry_tick),
                "A hotkey still held is not reported a second time");
    const unsigned freed_tick = retry_tick + GlobalHotkeyState::kRetryIntervalMs;
    assert_true(taken.Evaluate(true, freed_tick).register_now &&
                    !taken.OnRegisterResult(true, freed_tick) &&
                    taken.registered(),
                "The hotkey is picked up once the other app releases it");

    GlobalHotkeyState switched;
    switched.Evaluate(true, 1000);
    switched.OnRegisterResult(true, 1000);
    const auto release = switched.Evaluate(false, 2000);
    assert_true(release.unregister_now && !release.register_now &&
                    !switched.registered(),
                "Switching to Ctrl+Shift gives the hotkey back");
    assert_true(switched.Evaluate(true, 2001).register_now,
                "Switching back to Alt+Z claims it again without waiting");
    assert_true(switched.OnRegisterResult(false, 2001),
                "A conflict after switching modes is reported again");

    GlobalHotkeyState wrapping;
    const unsigned near_wrap = 0xFFFFFFFFu - 100;
    assert_true(wrapping.Evaluate(true, near_wrap).register_now,
                "First claim happens whatever the tick value");
    wrapping.OnRegisterResult(false, near_wrap);
    assert_true(!wrapping.Evaluate(true, near_wrap + 10).register_now,
                "Retry throttling holds right before the tick counter wraps");
    assert_true(wrapping.Evaluate(true, near_wrap + GlobalHotkeyState::kRetryIntervalMs)
                    .register_now,
                "Retry still fires once the tick counter has wrapped");
}

void test_hotkey_toggle_state() {
    std::cout << "\nRunning test_hotkey_toggle_state..." << std::endl;
    using vn_ime::HotkeyKey;
    using vn_ime::HotkeyMode;
    using vn_ime::HotkeyModifiers;
    using vn_ime::HotkeyToggleState;

    // Ctrl+Shift shares its two keys with most shortcuts on the keyboard, so
    // the chord only counts when nothing else happened between press and
    // release. Driven here through the sequences a person actually types.
    {
        struct Event {
            HotkeyKey key;
            bool down;
            bool control;
            bool shift;
            bool pointer;
        };
        auto toggles = [](const std::vector<Event>& events) {
            HotkeyToggleState state;
            int count = 0;
            for (const Event& e : events) {
                HotkeyModifiers m{};
                m.control_down = e.control;
                m.shift_down = e.shift;
                m.pointer_pressed = e.pointer;
                if (state.DispatchEvent(
                        HotkeyMode::CtrlShift, e.key, e.down, false, m)) {
                    ++count;
                }
            }
            return count;
        };
        const HotkeyKey C = HotkeyKey::Control;
        const HotkeyKey S = HotkeyKey::Shift;
        const HotkeyKey X = HotkeyKey::Other;

        assert_true(toggles({{C,1,1,0,0},{X,1,1,0,0},{X,0,1,0,0},{C,0,0,0,0}}) == 0,
                    "Ctrl+C never toggles");
        assert_true(toggles({{S,1,0,1,0},{X,1,0,1,0},{X,0,0,1,0},{S,0,0,0,0}}) == 0,
                    "Shift and a letter never toggles");
        assert_true(toggles({{C,1,1,0,0},{S,1,1,1,0},{X,1,1,1,0},{X,0,1,1,0},
                             {S,0,1,0,0},{C,0,0,0,0}}) == 0,
                    "Ctrl+Shift+V never toggles");
        assert_true(toggles({{C,1,1,0,0},{S,1,1,1,0},{S,0,1,0,0},{C,0,0,0,0}}) == 1,
                    "Ctrl+Shift alone toggles once, Shift released first");
        assert_true(toggles({{C,1,1,0,0},{S,1,1,1,0},{C,0,0,1,0},{S,0,0,0,0}}) == 1,
                    "Ctrl+Shift alone toggles once, Control released first");

        // Windows takes Ctrl+Shift+Esc for itself and no key-up is delivered.
        // The flags used to stay set and wedge the hotkey for good.
        assert_true(toggles({{C,1,1,0,0},{S,1,1,1,0},{X,1,1,1,0},
                             {C,1,1,0,0},{S,1,1,1,0},{S,0,1,0,0},{C,0,0,0,0}}) == 1,
                    "The hotkey still works after Ctrl+Shift+Esc ate the chord");

        // The key sinks never see the mouse, so a click inside the chord has to
        // be reported separately or Ctrl+Shift+click toggles by accident.
        assert_true(toggles({{C,1,1,0,0},{S,1,1,1,0},{S,0,1,0,1},{C,0,0,0,0}}) == 0,
                    "Ctrl+Shift with a mouse click never toggles");
    }

    HotkeyToggleState alt_z;
    const HotkeyModifiers alt_only{true, false, false};
    assert_true(alt_z.ShouldClaimTestEvent(
                    HotkeyMode::AltZ, HotkeyKey::Z, true, alt_only) &&
                    !alt_z.control_down && !alt_z.shift_down &&
                    !alt_z.unrelated_key_pressed,
                "Alt+Z TestKeyDown claims without mutating hotkey state");
    int alt_z_toggle_count = 0;
    alt_z_toggle_count += alt_z.DispatchEvent(
        HotkeyMode::AltZ, HotkeyKey::Z, true, false, alt_only);
    alt_z_toggle_count += alt_z.DispatchEvent(
        HotkeyMode::AltZ, HotkeyKey::Z, true, true, alt_only);
    assert_true(alt_z_toggle_count == 1,
                "Alt+Z dispatch toggles once and ignores autorepeat");
    assert_true(!alt_z.ShouldClaimTestEvent(
                    HotkeyMode::AltZ, HotkeyKey::Z, true,
                    HotkeyModifiers{true, true, false}) &&
                    !alt_z.DispatchEvent(
                        HotkeyMode::AltZ, HotkeyKey::Z, true, false,
                        HotkeyModifiers{true, false, true}),
                "Alt+Z rejects extra Ctrl or Shift modifiers");

    const auto run_ctrl_shift = [](HotkeyKey first_release) {
        HotkeyToggleState state;
        const HotkeyKey second_release =
            first_release == HotkeyKey::Control
            ? HotkeyKey::Shift
            : HotkeyKey::Control;
        const bool test_ctrl = state.ShouldClaimTestEvent(
            HotkeyMode::CtrlShift, HotkeyKey::Control, true);
        const bool pristine_after_test = !state.control_down &&
            !state.shift_down && !state.unrelated_key_pressed;
        (void)state.DispatchEvent(
            HotkeyMode::CtrlShift, HotkeyKey::Control, true, false);
        const bool test_shift = state.ShouldClaimTestEvent(
            HotkeyMode::CtrlShift, HotkeyKey::Shift, true);
        (void)state.DispatchEvent(
            HotkeyMode::CtrlShift, HotkeyKey::Shift, true, false);
        const bool test_release = state.ShouldClaimTestEvent(
            HotkeyMode::CtrlShift, first_release, false);
        const bool state_unchanged_by_test = state.control_down &&
            state.shift_down && !state.unrelated_key_pressed;
        const bool first_toggle = state.DispatchEvent(
            HotkeyMode::CtrlShift, first_release, false, false);
        const bool duplicate_toggle = state.DispatchEvent(
            HotkeyMode::CtrlShift, first_release, false, false);
        const bool second_toggle = state.DispatchEvent(
            HotkeyMode::CtrlShift, second_release, false, false);
        return test_ctrl && test_shift && test_release &&
               pristine_after_test && state_unchanged_by_test &&
               first_toggle && !duplicate_toggle && !second_toggle &&
               !state.control_down && !state.shift_down;
    };
    assert_true(run_ctrl_shift(HotkeyKey::Control),
                "Ctrl+Shift toggles once when Control is released first");
    assert_true(run_ctrl_shift(HotkeyKey::Shift),
                "Ctrl+Shift toggles once when Shift is released first");

    HotkeyToggleState canceled_chord;
    (void)canceled_chord.DispatchEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Control, true, false);
    (void)canceled_chord.DispatchEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Shift, true, false);
    const bool unrelated_claimed = canceled_chord.ShouldClaimTestEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Other, true);
    canceled_chord.ObservePassThroughEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Other, true);
    const bool canceled_first = canceled_chord.DispatchEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Shift, false, false);
    const bool canceled_second = canceled_chord.DispatchEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Control, false, false);
    assert_true(!unrelated_claimed && !canceled_first && !canceled_second,
                "An unrelated key passes through and cancels the Ctrl+Shift chord");

    HotkeyToggleState native_shortcut;
    assert_true(native_shortcut.ShouldClaimTestEvent(
                    HotkeyMode::CtrlShift, HotkeyKey::Control, true),
                "Ctrl+Shift tracker observes the Control modifier");
    (void)native_shortcut.DispatchEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Control, true, false);
    const bool paste_claimed = native_shortcut.ShouldClaimTestEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Other, true,
        HotkeyModifiers{false, true, false});
    native_shortcut.ObservePassThroughEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Other, true);
    const bool paste_release_toggled = native_shortcut.DispatchEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Control, false, false);
    assert_true(!paste_claimed && !paste_release_toggled &&
                    !native_shortcut.control_down &&
                    !native_shortcut.unrelated_key_pressed,
                "Ctrl+V passes through without toggling the input mode");

    HotkeyToggleState native_undo;
    (void)native_undo.DispatchEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Control, true, false);
    const bool undo_claimed = native_undo.ShouldClaimTestEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Z, true,
        HotkeyModifiers{false, true, false});
    native_undo.ObservePassThroughEvent(
        HotkeyMode::CtrlShift, HotkeyKey::Z, true);
    assert_true(!undo_claimed &&
                    !native_undo.DispatchEvent(
                        HotkeyMode::CtrlShift, HotkeyKey::Control,
                        false, false),
                "Ctrl+Z passes through without colliding with Alt+Z support");
}

void test_correction_level_config_mapping() {
    std::cout << "\nRunning test_correction_level_config_mapping..." << std::endl;
    vn_ime::IMEConfig config;
    assert_true(config.auto_correct_level == vn_ime::CorrectionLevel::Normal, "Default level is Normal");
    assert_true(config.enable_auto_correct, "Default enable_auto_correct is true");
    assert_true(vn_ime::NormalizeCorrectionLevelValue(0) == vn_ime::CorrectionLevel::Off, "Config level 0 maps to Off");
    assert_true(vn_ime::NormalizeCorrectionLevelValue(1) == vn_ime::CorrectionLevel::Normal, "Config level 1 maps to Normal");
    assert_true(vn_ime::NormalizeCorrectionLevelValue(2) == vn_ime::CorrectionLevel::Advanced, "Config level 2 maps to Advanced");
    assert_true(vn_ime::NormalizeCorrectionLevelValue(3) == vn_ime::CorrectionLevel::Experimental, "Config level 3 maps to Experimental");
    assert_true(vn_ime::NormalizeCorrectionLevelValue(99) == vn_ime::CorrectionLevel::Normal, "Invalid config level falls back to Normal");
    assert_true(vn_ime::CorrectionLevelToConfigIndex(vn_ime::CorrectionLevel::Advanced) == 2, "Advanced combo index is valid");
    assert_true(vn_ime::CorrectionLevelToConfigIndex(static_cast<vn_ime::CorrectionLevel>(99)) == 1, "Invalid combo index falls back to Normal");

    assert_true(config.english_protection_level == EnglishProtectionLevel::Balanced,
                "Default English protection level is Balanced");
    assert_true(vn_ime::NormalizeEnglishProtectionLevelValue(0) == EnglishProtectionLevel::Off,
                "English protection level 0 maps to Off");
    assert_true(vn_ime::NormalizeEnglishProtectionLevelValue(1) == EnglishProtectionLevel::Balanced,
                "English protection level 1 maps to Balanced");
    assert_true(vn_ime::NormalizeEnglishProtectionLevelValue(2) == EnglishProtectionLevel::EnglishFirst,
                "English protection level 2 maps to English First");
    assert_true(vn_ime::NormalizeEnglishProtectionLevelValue(99) == EnglishProtectionLevel::Balanced,
                "Invalid English protection level falls back to Balanced");
    assert_true(vn_ime::ResolveEnglishProtectionLevel(std::nullopt, std::nullopt) == EnglishProtectionLevel::Balanced,
                "Missing English protection values migrate to Balanced");
    assert_true(vn_ime::ResolveEnglishProtectionLevel(std::nullopt, 0) == EnglishProtectionLevel::Off,
                "Legacy disabled English protection migrates to Off");
    assert_true(vn_ime::ResolveEnglishProtectionLevel(std::nullopt, 1) == EnglishProtectionLevel::Balanced,
                "Legacy enabled English protection migrates to Balanced");
    assert_true(vn_ime::ResolveEnglishProtectionLevel(2, 0) == EnglishProtectionLevel::EnglishFirst,
                "New English protection level wins over legacy bool");
    assert_true(vn_ime::EnglishProtectionLevelToConfigIndex(EnglishProtectionLevel::EnglishFirst) == 2,
                "English First round-trips through combo index");
    assert_true(vn_ime::EnglishProtectionLevelToConfigIndex(static_cast<EnglishProtectionLevel>(99)) == 1,
                "Invalid English protection combo index falls back to Balanced");

    assert_true(config.enable_smart_undo,
                "Smart Undo defaults to enabled");
    assert_true(vn_ime::ResolveSmartUndoEnabled(std::nullopt),
                "Missing Smart Undo registry value preserves enabled default");
    assert_true(!vn_ime::ResolveSmartUndoEnabled(0),
                "Smart Undo registry zero disables the feature");
    assert_true(vn_ime::ResolveSmartUndoEnabled(1),
                "Smart Undo registry one enables the feature");
    assert_true(vn_ime::ResolveSmartUndoEnabled(99),
                "Smart Undo normalizes nonzero registry values to enabled");
    assert_true(vn_ime::SmartUndoEnabledToRegistryValue(false) == 0 &&
                    vn_ime::SmartUndoEnabledToRegistryValue(true) == 1,
                "Smart Undo save helper emits canonical DWORD booleans");

    assert_true(config.enable_smart_context_protection,
                "Smart context protection defaults to enabled");
    assert_true(vn_ime::ResolveSmartContextProtectionEnabled(std::nullopt),
                "Missing smart context registry value preserves enabled default");
    assert_true(!vn_ime::ResolveSmartContextProtectionEnabled(0),
                "Smart context registry zero disables the feature");
    assert_true(vn_ime::ResolveSmartContextProtectionEnabled(1) &&
                    vn_ime::ResolveSmartContextProtectionEnabled(99),
                "Smart context registry values normalize to canonical bool");
    assert_true(
        vn_ime::SmartContextProtectionEnabledToRegistryValue(false) == 0 &&
            vn_ime::SmartContextProtectionEnabledToRegistryValue(true) == 1,
        "Smart context save helper emits canonical DWORD booleans");
    assert_true(
        !config.enable_auto_word_segmentation &&
            !vn_ime::ResolveAutoWordSegmentationEnabled(std::nullopt) &&
            !vn_ime::ResolveAutoWordSegmentationEnabled(0) &&
            vn_ime::ResolveAutoWordSegmentationEnabled(1) &&
            vn_ime::ResolveAutoWordSegmentationEnabled(99),
        "Auto word segmentation defaults Off and normalizes registry values");
    assert_true(
        vn_ime::AutoWordSegmentationEnabledToRegistryValue(false) == 0 &&
            vn_ime::AutoWordSegmentationEnabledToRegistryValue(true) == 1,
        "Auto word segmentation save helper emits canonical DWORD booleans");
    assert_true(
        vn_ime::IsAutoWordSegmentationAvailable(
            CorrectionLevel::Experimental) &&
            !vn_ime::IsAutoWordSegmentationAvailable(
                CorrectionLevel::Advanced) &&
            !vn_ime::NormalizeAutoWordSegmentationEnabled(
                true, CorrectionLevel::Normal) &&
            vn_ime::NormalizeAutoWordSegmentationEnabled(
                true, CorrectionLevel::Experimental) &&
            !vn_ime::NormalizeAutoWordSegmentationEnabled(
                false, CorrectionLevel::Experimental),
        "Auto word segmentation is available only at Experimental level");
    // The splitter arrives with the settings that decide when it may not: the
    // correction level, which the rule above already requires, and English
    // protection, because a token that is an English word is not a Vietnamese
    // pair. Raised out of Off, never lowered from a wider choice.
    assert_true(
        vn_ime::EnglishProtectionLevelForAutoWordSegmentation(
            EnglishProtectionLevel::Off) == EnglishProtectionLevel::Balanced,
        "Turning on the splitter raises English protection out of Off");
    assert_true(
        vn_ime::EnglishProtectionLevelForAutoWordSegmentation(
            EnglishProtectionLevel::Balanced) ==
                EnglishProtectionLevel::Balanced &&
            vn_ime::EnglishProtectionLevelForAutoWordSegmentation(
                EnglishProtectionLevel::EnglishFirst) ==
                EnglishProtectionLevel::EnglishFirst,
        "A protection level the user already chose is left alone");

    // The numeric keypad carries VNI tones only when it has been asked to.
    //
    // A keypad digit and a number-row digit are the same character by the time
    // anything downstream sees them, so the virtual key is the only place the
    // two can be told apart - and refusing one there is not swallowing it, it
    // is declining to treat it as a composition key so that it reaches the
    // application as the figure printed on it.
    assert_true(
        vn_ime::IsNumericKeypadDigit(VK_NUMPAD0) &&
            vn_ime::IsNumericKeypadDigit(VK_NUMPAD7) &&
            vn_ime::IsNumericKeypadDigit(VK_NUMPAD9),
        "every keypad digit is recognised as one");
    assert_true(
        !vn_ime::IsNumericKeypadDigit(static_cast<UINT>('7')) &&
            !vn_ime::IsNumericKeypadDigit(static_cast<UINT>('0')),
        "a digit above the letters is not a keypad digit");
    // Num Lock off turns the keypad into arrows and Home/End, which were never
    // digits and never reached the input method.
    assert_true(
        !vn_ime::IsNumericKeypadDigit(VK_HOME) &&
            !vn_ime::IsNumericKeypadDigit(VK_LEFT) &&
            !vn_ime::IsNumericKeypadDigit(VK_DECIMAL) &&
            !vn_ime::IsNumericKeypadDigit(VK_ADD),
        "the rest of the keypad is not a digit either");
    {
        vn_ime::IMEConfig config;
        assert_true(!config.enable_vni_numpad,
                    "the keypad types figures until somebody asks otherwise");
        assert_true(
            !config.disable_windows_layout_hotkey,
            "Windows' keyboard-switch shortcut is left alone until asked");
    }

    // Turning off Windows' keyboard-switch shortcut has to be undoable, which
    // means remembering what was there - including that a value was not there,
    // since putting an empty one back is not the same as leaving it off. The
    // record is "name=value" per value that existed, because REG_MULTI_SZ
    // cannot store an empty string to mean the absent case.
    {
        const std::vector<std::wstring> saved = {
            L"Hotkey=1", L"Language Hotkey=2"};
        const auto hotkey =
            vn_ime::FindSavedKeyboardToggle(saved, L"Hotkey");
        const auto language =
            vn_ime::FindSavedKeyboardToggle(saved, L"Language Hotkey");
        const auto layout =
            vn_ime::FindSavedKeyboardToggle(saved, L"Layout Hotkey");
        assert_true(hotkey.has_value() && *hotkey == L"1",
                    "a saved shortcut comes back as it was written");
        assert_true(language.has_value() && *language == L"2",
                    "each value is found by its own name");
        assert_true(!layout.has_value(),
                    "a value that was never there stays absent, not empty");
    }
    {
        // A value may legitimately be empty, and a name may repeat the
        // separator; neither may be read as a different value.
        const std::vector<std::wstring> saved = {L"Hotkey=", L"Layout Hotkey=3"};
        const auto hotkey = vn_ime::FindSavedKeyboardToggle(saved, L"Hotkey");
        assert_true(hotkey.has_value() && hotkey->empty(),
                    "an empty saved value is still a value that was present");
        assert_true(!vn_ime::FindSavedKeyboardToggle(saved, L"Hot").has_value(),
                    "a name is matched whole, not as a prefix");
        const auto layout =
            vn_ime::FindSavedKeyboardToggle(saved, L"Layout Hotkey");
        assert_true(layout.has_value() && *layout == L"3",
                    "the name is not confused with the one it ends with");
    }
    assert_true(
        std::size(vn_ime::kKeyboardToggleValues) == 3 &&
            std::wstring(vn_ime::kKeyboardToggleNone) == L"3",
        "all three shortcut values are turned off together");

    // Free typing arrives with the level that lets it repair the syllable being
    // written. Raised out of anything lower, never lowered from a wider choice -
    // and the level is the off switch, so Normal has to leave the repair alone.
    assert_true(
        vn_ime::CorrectionLevelForFreeTyping(CorrectionLevel::Off) ==
                CorrectionLevel::Advanced &&
            vn_ime::CorrectionLevelForFreeTyping(CorrectionLevel::Normal) ==
                CorrectionLevel::Advanced,
        "Turning on free typing raises correction to Advanced");
    assert_true(
        vn_ime::CorrectionLevelForFreeTyping(CorrectionLevel::Advanced) ==
                CorrectionLevel::Advanced &&
            vn_ime::CorrectionLevelForFreeTyping(
                CorrectionLevel::Experimental) ==
                CorrectionLevel::Experimental,
        "A correction level the user already chose is left alone");

    // And switched off, free typing puts back the level it raised. Raised and
    // kept, Normal came back Advanced for good after free typing had been on
    // once - from the tray menu with nothing on screen to say so.
    {
        vn_ime::IMEConfig config;
        config.auto_correct_level = CorrectionLevel::Normal;
        vn_ime::ApplyFreeTypingChoice(config, true);
        assert_true(config.enable_free_typing &&
                        config.auto_correct_level == CorrectionLevel::Advanced &&
                        config.correction_level_before_free_typing ==
                            CorrectionLevel::Normal,
                    "Free typing on raises Normal to Advanced and keeps Normal");
        vn_ime::ApplyFreeTypingChoice(config, false);
        assert_true(!config.enable_free_typing &&
                        config.auto_correct_level == CorrectionLevel::Normal &&
                        !config.correction_level_before_free_typing,
                    "Free typing off puts Normal back");

        config.auto_correct_level = CorrectionLevel::Off;
        config.enable_auto_correct = false;
        vn_ime::ApplyFreeTypingChoice(config, true);
        vn_ime::ApplyFreeTypingChoice(config, false);
        assert_true(config.auto_correct_level == CorrectionLevel::Off &&
                        !config.enable_auto_correct,
                    "Off comes back as Off, correction and all");

        config.auto_correct_level = CorrectionLevel::Experimental;
        vn_ime::ApplyFreeTypingChoice(config, true);
        assert_true(config.auto_correct_level == CorrectionLevel::Experimental &&
                        !config.correction_level_before_free_typing,
                    "A level free typing did not raise has nothing to put back");
        vn_ime::ApplyFreeTypingChoice(config, false);
        assert_true(config.auto_correct_level == CorrectionLevel::Experimental,
                    "and stays as it was");

        // Chosen by hand while free typing is on: the choice stays.
        config.auto_correct_level = CorrectionLevel::Normal;
        vn_ime::ApplyFreeTypingChoice(config, true);
        vn_ime::NoteCorrectionLevelChosen(config, CorrectionLevel::Advanced);
        vn_ime::ApplyFreeTypingChoice(config, false);
        assert_true(config.auto_correct_level == CorrectionLevel::Advanced,
                    "Advanced chosen by hand stays when free typing goes off");
        config.auto_correct_level = CorrectionLevel::Normal;
        vn_ime::ApplyFreeTypingChoice(config, true);
        config.auto_correct_level = CorrectionLevel::Experimental;
        vn_ime::ApplyFreeTypingChoice(config, false);
        assert_true(config.auto_correct_level == CorrectionLevel::Experimental,
                    "A level moved on from the raised one is not taken back");

        // Asked twice, nothing moves twice.
        config.auto_correct_level = CorrectionLevel::Normal;
        vn_ime::ApplyFreeTypingChoice(config, true);
        vn_ime::ApplyFreeTypingChoice(config, true);
        assert_true(config.correction_level_before_free_typing ==
                        CorrectionLevel::Normal,
                    "Switching free typing on again keeps the level to put back");
        vn_ime::ApplyFreeTypingChoice(config, false);
        vn_ime::ApplyFreeTypingChoice(config, false);
        assert_true(config.auto_correct_level == CorrectionLevel::Normal,
                    "and switching it off again changes nothing more");
    }
    assert_true(
        !vn_ime::core::free_typing::TailRepairAvailable(CorrectionLevel::Off) &&
            !vn_ime::core::free_typing::TailRepairAvailable(CorrectionLevel::Normal) &&
            vn_ime::core::free_typing::TailRepairAvailable(CorrectionLevel::Advanced) &&
            vn_ime::core::free_typing::TailRepairAvailable(
                CorrectionLevel::Experimental),
        "The tail repair exists at Advanced and above, and nowhere below");

    // A request the text service sends the tray, because it must not write the
    // settings itself - see tray_ipc.hpp. It carries a name and an event and
    // nothing else, so the tray decides what either means against the settings
    // it can read and the service cannot.
    {
        namespace ipc = vn_ime::tray_ipc;
        // Resolve against the tray's settings, even if a packaged host still
        // sees an older private rule. Exercise both directions and all methods.
        for (const auto method : {InputMethod::Telex, InputMethod::SimpleTelex, InputMethod::VNI}) {
            for (const bool enabled : {false, true}) {
                for (const bool explicit_rule : {false, true}) {
                    const vn_ime::ResolvedAppInputProfile original{explicit_rule, enabled, method};
                    const auto decoded = ipc::DecodeInputProfile(ipc::EncodeInputProfile(original));
                    assert_true(decoded && decoded->enabled == enabled &&
                        decoded->has_explicit_profile == explicit_rule && decoded->input_method == method,
                        "tray mode reply preserves Off, method and explicit-rule status");
                }
            }
        }
        assert_true(!ipc::DecodeInputProfile(0) && !ipc::DecodeInputProfile(1) &&
            !ipc::DecodeInputProfile(0x4E4B010Cu) && !ipc::DecodeInputProfile(0x4E4B0110u),
            "missing, old-tray and malformed replies cannot switch the mode");
        ipc::ConfigRequest request;
        assert_true(ipc::BuildConfigRequest(ipc::RequestKind::QueryInputMode,
            L"chatgpt.exe", L"", request), "packaged hosts can request authoritative tray state");
        assert_true(
            ipc::BuildConfigRequest(ipc::RequestKind::ToggleMode,
                                    L"windowsterminal.exe",
                                    L"C:\\Windows\\System32\\wt.exe", request) &&
                request.version == ipc::kProtocolVersion &&
                request.kind ==
                    static_cast<uint32_t>(ipc::RequestKind::ToggleMode) &&
                std::wstring(request.process_name) == L"windowsterminal.exe",
            "a request carries the application it is about");
        assert_true(
            !ipc::BuildConfigRequest(ipc::RequestKind::ToggleMode, L"",
                                     L"C:\\somewhere", request),
            "a request with no application named is refused");
        assert_true(
            !ipc::BuildConfigRequest(static_cast<ipc::RequestKind>(99),
                                     L"notepad.exe", L"", request),
            "a request of an unknown kind is refused");
        // Truncating a path gives a different path, not a shorter one, so a
        // request that will not fit is refused rather than trimmed.
        assert_true(
            ipc::BuildConfigRequest(ipc::RequestKind::LearnAutomaticOff,
                                    L"notepad.exe",
                                    std::wstring(ipc::kMaxProcessPathChars + 1,
                                                 L'x'),
                                    request) == false,
            "a path too long to carry is refused rather than cut down");
        assert_true(
            ipc::BuildConfigRequest(ipc::RequestKind::RestoreAutomatic,
                                    L"notepad.exe", L"", request) &&
                request.process_path[0] == L'\0',
            "a request with no path is still a request");
    }

    // The tray tooltip carries the version, because it is the first thing a
    // bug report needs and the only thing about a running copy that cannot be
    // seen without opening something.
    assert_eq(vn_ime::BuildTrayTooltip(L"0.1.16"), L"Neokey 0.1.16",
              "The tooltip shows the version beside the name");
    assert_eq(vn_ime::BuildTrayTooltip(L"v0.1.16"), L"Neokey 0.1.16",
              "A tag's leading v belongs to the tag, not to the tooltip");
    // Anything that is not a version is left off rather than shown. A build
    // from source has no VERSION file beside it and says plain "Neokey".
    assert_eq(vn_ime::BuildTrayTooltip(L""), L"Neokey",
              "No version reads as the bare name");
    assert_eq(vn_ime::BuildTrayTooltip(L"0.1.16 <script>"), L"Neokey",
              "A VERSION file that is not a version is not shown");
    assert_eq(vn_ime::BuildTrayTooltip(std::wstring(200, L'9')), L"Neokey",
              "An overlong version cannot overrun the tooltip");
}

void test_smart_context_protection() {
    std::cout << "\nRunning test_smart_context_protection..." << std::endl;

    // The policy is deliberately narrower than "letters plus digits".
    assert_true(ClassifySmartContextToken(L"toan@") ==
                    SmartContextKind::Email,
                "Email marker starts protected context");
    assert_true(ClassifySmartContextToken(L"www.") ==
                    SmartContextKind::Url &&
                    ClassifySmartContextToken(L"https:") ==
                    SmartContextKind::Url,
                "Explicit www/http prefixes start URL context");
    assert_true(ClassifySmartContextToken(L"user_name") ==
                    SmartContextKind::Code,
                "Underscore identifier is code context");
    assert_true(ClassifySmartContextToken(L"CamelCase") ==
                    SmartContextKind::Code &&
                    ClassifySmartContextToken(L"camelCase") ==
                    SmartContextKind::Code,
                "Internal lower-to-upper transition is CamelCase code");
    assert_true(ClassifySmartContextToken(L"Hello") ==
                    SmartContextKind::None,
                "Leading TitleCase alone is not code");
    assert_true(ClassifySmartContextToken(L"base64") ==
                    SmartContextKind::Code &&
                    ClassifySmartContextToken(L"sha256") ==
                    SmartContextKind::Code &&
                    ClassifySmartContextToken(L"utf8") ==
                    SmartContextKind::Code &&
                    ClassifySmartContextToken(L"windows11") ==
                    SmartContextKind::Code,
                "Known code families with digits are protected");
    assert_true(ClassifySmartContextToken(L"abc123") ==
                    SmartContextKind::None &&
                    ClassifySmartContextToken(L"a1") ==
                    SmartContextKind::None &&
                    ClassifySmartContextToken(L"e6") ==
                    SmartContextKind::None &&
                    ClassifySmartContextToken(L"tuyen61") ==
                    SmartContextKind::None,
                "Arbitrary alphanumeric and canonical VNI sequences are not code");

    assert_true(ShouldContinueSmartContextToken(L"toan", L'@') &&
                    ShouldContinueSmartContextToken(L"www", L'.') &&
                    ShouldContinueSmartContextToken(L"https", L':') &&
                    ShouldContinueSmartContextToken(L"https:", L'/') &&
                    ShouldContinueSmartContextToken(L"user", L'_') &&
                    ShouldContinueSmartContextToken(L"base", L'6'),
                "Explicit markers and known code family cross composition boundaries");
    assert_true(!ShouldContinueSmartContextToken(L"xin", L'.') &&
                    !ShouldContinueSmartContextToken(L"abc", L'1') &&
                    !ShouldContinueSmartContextToken(L"word", L',') &&
                    !ShouldContinueSmartContextToken(L"word", L' ') &&
                    !ShouldContinueSmartContextToken(L"word", L'\n'),
                "Ordinary punctuation, boundaries, and broad alphanumeric stay native");

    std::wstring active_url = L"https:";
    for (const wchar_t ch : std::wstring_view(L"//a.b/p?q=x&n=1")) {
        assert_true(ShouldContinueSmartContextToken(active_url, ch),
                    "Active URL accepts bounded path and query character");
        active_url.push_back(ch);
    }
    assert_true(ClassifySmartContextToken(active_url) ==
                    SmartContextKind::Url,
                "URL path and query remain in URL context");

    std::wstring active_email = L"toan@gmail";
    for (const wchar_t ch : std::wstring_view(L".com")) {
        assert_true(ShouldContinueSmartContextToken(active_email, ch),
                    "Active email accepts domain dot and suffix");
        active_email.push_back(ch);
    }
    assert_true(ClassifySmartContextToken(active_email) ==
                    SmartContextKind::Email,
                "Email domain dot remains in email context");
    assert_true(!ShouldContinueSmartContextToken(active_url, L')') &&
                    !ShouldContinueSmartContextToken(active_url, L' ') &&
                    !ShouldContinueSmartContextToken(active_url, L'\n') &&
                    !ShouldContinueSmartContextToken(active_email, L')') &&
                    !ShouldContinueSmartContextToken(active_email, L' ') &&
                    !ShouldContinueSmartContextToken(active_email, L'\n'),
                "Invalid smart-context characters return to native boundary handling");

    constexpr InputMethod methods[] = {
        InputMethod::Telex,
        InputMethod::SimpleTelex,
        InputMethod::VNI,
    };
    constexpr std::wstring_view protected_tokens[] = {
        L"toan@gmail.com",
        L"www.example.com",
        L"https://example.com/path",
        L"user_name",
        L"CamelCase",
        L"base64",
        L"sha256",
        L"utf8",
        L"windows11",
    };

    for (const InputMethod method : methods) {
        for (const std::wstring_view token : protected_tokens) {
            Engine engine(method);
            engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
            engine.SetSmartContextProtection(true);
            type_string(engine, token);
            assert_eq(
                engine.GetDisplayString(), std::wstring(token),
                "Smart context preserves raw across input method");
            engine.SecureClear();
        }
    }

    Engine late_email(InputMethod::Telex);
    late_email.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    type_string(late_email, L"max");
    assert_eq(late_email.GetDisplayString(), L"m\u00E3",
              "Before email marker normal Telex conversion remains active");
    late_email.ProcessKey(L'@');
    assert_eq(late_email.GetDisplayString(), L"max@",
              "Late email marker restores the entire raw token");
    assert_eq(late_email.GetRawString(), L"max@",
              "Late email marker preserves exact raw keys");
    assert_true(late_email.BackspaceDisplayChar(),
                "BackspaceDisplayChar removes late email marker");
    assert_eq(late_email.GetRawString(), L"max",
              "BackspaceDisplayChar reconstructs raw before email marker");
    // What was typed as an address is still being typed as one: taking off
    // the @ leaves the keys, not the word they would otherwise make.
    assert_eq(late_email.GetDisplayString(), L"max",
              "BackspaceDisplayChar keeps the keys once the marker is gone");
    assert_true(late_email.ShouldContinueSmartContext(L'@'),
                "Removed email marker can be routed again");
    late_email.ProcessKey(L'@');
    assert_eq(late_email.GetDisplayString(), L"max@",
              "Retyping email marker restores raw again");

    Engine late_identifier(InputMethod::Telex);
    late_identifier.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    type_string(late_identifier, L"maxV");
    assert_eq(late_identifier.GetDisplayString(), L"maxV",
              "Late CamelCase transition restores the entire raw token");

    Engine disabled(InputMethod::Telex);
    disabled.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    disabled.SetSmartContextProtection(false);
    type_string(disabled, L"max");
    assert_eq(disabled.GetDisplayString(), L"m\u00E3",
              "Disabled smart context keeps observable legacy Telex output");
    assert_true(!disabled.ShouldContinueSmartContext(L'@') &&
                    !disabled.ShouldContinueSmartContext(L'_') &&
                    !disabled.ShouldContinueSmartContext(L'.') &&
                    !disabled.ShouldContinueSmartContext(L':'),
                "Disabled option never routes smart context markers");
    disabled.Clear();
    type_string(disabled, L"as");
    assert_eq(disabled.GetDisplayString(), L"\u00E1",
              "Disabled smart context keeps later Telex behavior unchanged");

    Engine disabled_vni(InputMethod::VNI);
    disabled_vni.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    disabled_vni.SetSmartContextProtection(false);
    type_string(disabled_vni, L"windows11");
    assert_eq(disabled_vni.GetDisplayString(), L"windows1",
              "Disabled smart context restores legacy VNI code-digit behavior");
    disabled_vni.Clear();
    type_string(disabled_vni, L"base");
    assert_true(!disabled_vni.ShouldContinueSmartContext(L'6'),
                "Disabled smart context does not route known code-family digits");

    const auto verify_display_backspace = [](
        InputMethod method,
        std::wstring_view token,
        std::string_view label) {
        Engine engine(method);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
        engine.SetSmartContextProtection(true);
        type_string(engine, token);
        assert_eq(engine.GetRawString(), std::wstring(token),
                  std::string(label) + " starts with exact raw token");
        assert_eq(engine.GetDisplayString(), std::wstring(token),
                  std::string(label) + " starts with exact literal display");
        assert_true(engine.BackspaceDisplayChar(),
                    std::string(label) + " display backspace succeeds");
        const std::wstring expected_after(token.substr(0, token.length() - 1));
        assert_eq(engine.GetRawString(), expected_after,
                  std::string(label) + " display backspace preserves raw prefix");
        assert_eq(engine.GetDisplayString(), expected_after,
                  std::string(label) + " display backspace preserves literal prefix");
        engine.ProcessKey(token.back());
        assert_eq(engine.GetRawString(), std::wstring(token),
                  std::string(label) + " retype restores exact raw token");
        assert_eq(engine.GetDisplayString(), std::wstring(token),
                  std::string(label) + " retype restores exact literal display");
        engine.SecureClear();
    };
    verify_display_backspace(
        InputMethod::Telex, L"toan@gmail.com", "Email");
    verify_display_backspace(
        InputMethod::SimpleTelex, L"https://a.b/p?q=x&n=1", "URL");
    verify_display_backspace(
        InputMethod::VNI, L"base64", "Known code family");
    verify_display_backspace(
        InputMethod::Telex, L"user_name", "Underscore identifier");

    struct VietnameseControl {
        std::wstring_view keys;
        std::wstring_view expected;
    };
    constexpr VietnameseControl vni_controls[] = {
        {L"a1", L"\u00E1"},
        {L"e6", L"\u00EA"},
        {L"o6", L"\u00F4"},
        {L"u7", L"\u01B0"},
        {L"a8", L"\u0103"},
        {L"tuyen61", L"tuy\u1EBFn"},
    };
    for (const VietnameseControl& control : vni_controls) {
        Engine engine(InputMethod::VNI);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
        engine.SetSmartContextProtection(true);
        type_string(engine, control.keys);
        assert_eq(engine.GetDisplayString(), std::wstring(control.expected),
                  "Smart context keeps canonical VNI conversion");
    }

    Engine telex(InputMethod::Telex);
    telex.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    type_string(telex, L"tes");
    assert_eq(telex.GetDisplayString(), L"t\u00E9",
              "Smart context keeps canonical Telex tone conversion");
    telex.Clear();
    type_string(telex, L"tee");
    assert_eq(telex.GetDisplayString(), L"t\u00EA",
              "Smart context keeps canonical Telex shape conversion");

    Engine boundary(InputMethod::Telex);
    boundary.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    type_string(boundary, L"toan@gmail.com");
    assert_eq(boundary.GetDisplayString(), L"toan@gmail.com",
              "Protected context remains literal until a native boundary");
    boundary.Clear();
    type_string(boundary, L"as");
    assert_eq(boundary.GetDisplayString(), L"\u00E1",
              "Boundary reset does not leak protection into the next word");

    Engine clear_reset(InputMethod::Telex);
    clear_reset.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
    type_string(clear_reset, L"https://a.b/p?q=x&n=1");
    clear_reset.Clear();
    assert_true(clear_reset.GetRawString().empty() &&
                    clear_reset.GetDisplayString().empty(),
                "Clear removes all smart-context state");
    type_string(clear_reset, L"tes");
    assert_eq(clear_reset.GetDisplayString(), L"t\u00E9",
              "Clear is followed by normal Telex conversion");

    Engine secure_clear_reset(InputMethod::VNI);
    secure_clear_reset.SetEnglishProtectionLevel(
        EnglishProtectionLevel::Off);
    type_string(secure_clear_reset, L"toan@gmail.com");
    secure_clear_reset.SecureClear();
    assert_true(secure_clear_reset.GetRawString().empty() &&
                    secure_clear_reset.GetDisplayString().empty(),
                "SecureClear removes all smart-context state");
    type_string(secure_clear_reset, L"tuyen61");
    assert_eq(secure_clear_reset.GetDisplayString(), L"tuy\u1EBFn",
              "SecureClear is followed by normal VNI conversion");

    const std::wstring oversized(
        kMaxRawKeysPerComposition + 1, L'a');
    assert_true(ClassifySmartContextToken(oversized) ==
                    SmartContextKind::None,
                "Smart context rejects oversized tokens");
    const std::wstring at_limit(kMaxRawKeysPerComposition, L'a');
    assert_true(!ShouldContinueSmartContextToken(at_limit, L'@'),
                "Smart context continuation is bounded at composition limit");

    constexpr size_t iterations = 50000;
    size_t classified = 0;
    const auto start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < iterations; ++i) {
        classified += ClassifySmartContextToken(L"https://example.com/path") ==
            SmartContextKind::Url;
    }
    const double average_us = std::chrono::duration<double, std::micro>(
        std::chrono::steady_clock::now() - start).count() /
        static_cast<double>(iterations);
    std::cout << "  Smart context classifier average: "
              << average_us << " us/call" << std::endl;
    assert_true(classified == iterations,
                "Smart context latency loop executes every decision");
    assert_true(average_us < 20.0,
                "Smart context classifier stays under broad latency guard");
}

void test_shorthand_config_helpers() {
    std::cout << "\nRunning test_shorthand_config_helpers..." << std::endl;

    vn_ime::ShorthandParseResult parsed = vn_ime::ParseShorthandRules(
        L"# shared shorthand table\r\n"
        L"vn = Việt Nam\r\n"
        L"; another comment\r\n"
        L" KO = không \r\n"
        L"bad line\r\n"
        L"empty=\r\n"
        L"vn=VN override\r\n"
    );

    assert_true(parsed.rules.size() == 2, "Shorthand parser keeps valid unique rules");
    assert_true(parsed.invalid_lines == 2, "Shorthand parser counts invalid lines");
    assert_true(parsed.duplicate_lines == 1, "Shorthand parser counts duplicate keys");
    assert_eq(parsed.rules[0].key, L"vn", "Shorthand parser normalizes key");
    assert_eq(parsed.rules[0].value, L"VN override", "Shorthand parser last duplicate wins");
    assert_eq(parsed.rules[1].key, L"ko", "Shorthand parser lowercases ASCII keys");
    assert_eq(parsed.rules[1].value, L"không", "Shorthand parser trims value");

    // A Vietnamese capital in a key is lowered as the typed word is when it is
    // looked up; lowering A-Z alone left "Đc=được" unreachable.
    {
        const vn_ime::ShorthandParseResult vietnamese =
            vn_ime::ParseShorthandRules(L"Đc=được\nỞĐ=ở đâu\n");
        assert_true(vietnamese.rules.size() == 2,
                    "Shorthand keys with Vietnamese capitals are kept");
        assert_eq(vietnamese.rules[0].key, L"đc",
                  "Shorthand parser lowers Đ in a key");
        assert_eq(vietnamese.rules[1].key, L"ởđ",
                  "Shorthand parser lowers toned Vietnamese capitals in a key");
        bool same_as_lookup = true;
        for (unsigned c = 1; c <= 0xFFFF && same_as_lookup; ++c) {
            const wchar_t ch = static_cast<wchar_t>(c);
            same_as_lookup =
                vn_ime::LowerShorthandKeyChar(ch) ==
                vn_ime::core::rules::ToLower(ch);
        }
        assert_true(same_as_lookup,
                    "A rule key is lowered exactly as a looked-up word is");
    }
    assert_true(
        parsed.limit_exceeded_lines == 0,
        "Ordinary shorthand rules do not trip resource limits");

    const std::wstring overlong_key(
        vn_ime::MAX_SHORTHAND_KEY_CHARS + 1, L'k');
    const vn_ime::ShorthandParseResult overlong =
        vn_ime::ParseShorthandRules(overlong_key + L"=value\n");
    assert_true(
        overlong.rules.empty() && overlong.invalid_lines == 1 &&
            overlong.limit_exceeded_lines == 1,
        "Shorthand parser rejects overlong keys without retaining them");

    std::wstring bounded_rules;
    bounded_rules.reserve(vn_ime::MAX_SHORTHAND_RULES * 12);
    for (size_t index = 0;
         index < vn_ime::MAX_SHORTHAND_RULES + 1; ++index) {
        bounded_rules += L"k" + std::to_wstring(index) + L"=v\n";
    }
    const auto parse_start = std::chrono::steady_clock::now();
    const vn_ime::ShorthandParseResult bounded =
        vn_ime::ParseShorthandRules(bounded_rules);
    const auto parse_elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - parse_start);
    assert_true(
        bounded.rules.size() == vn_ime::MAX_SHORTHAND_RULES &&
            bounded.invalid_lines == 1 &&
            bounded.limit_exceeded_lines == 1,
        "Shorthand parser caps the number of retained rules");
    assert_true(
        parse_elapsed.count() < 2000,
        "Bounded shorthand table parses without quadratic slowdown");

    assert_eq(
        vn_ime::BuildUserShorthandFilePath(L"C:\\Users\\Test\\AppData\\Local"),
        L"C:\\Users\\Test\\AppData\\Local\\Neokey\\neokey_shorthand.txt",
        "Shorthand path uses per-user LocalAppData");
    assert_eq(
        vn_ime::BuildUserShorthandFilePath(L"C:\\Users\\Test\\AppData\\Local\\"),
        L"C:\\Users\\Test\\AppData\\Local\\Neokey\\neokey_shorthand.txt",
        "Shorthand path handles a trailing separator");
    assert_eq(
        vn_ime::BuildUserShorthandFilePath(L""),
        L"",
        "Shorthand path rejects a missing LocalAppData root");
}

void test_dynamic_shorthand_templates() {
    std::cout << "\nRunning test_dynamic_shorthand_templates..."
              << std::endl;

    const auto formatted_date =
        vn_ime::FormatShorthandDate(30, 8, 2026);
    assert_true(
        formatted_date && *formatted_date == L"30/08/2026",
        "Dynamic shorthand formats local date as DD/MM/YYYY");
    assert_true(
        !vn_ime::FormatShorthandDate(0, 8, 2026) &&
            !vn_ime::FormatShorthandDate(30, 13, 2026),
        "Dynamic shorthand date formatter fails closed on invalid fields");
    const auto formatted_time = vn_ime::FormatShorthandTime(7, 5);
    assert_true(
        formatted_time && *formatted_time == L"07:05" &&
            !vn_ime::FormatShorthandTime(24, 0) &&
            !vn_ime::FormatShorthandTime(23, 60),
        "Dynamic shorthand formats bounded local time as HH:mm");
    const auto weekday = vn_ime::FormatShorthandWeekday(0);
    assert_true(
        weekday && *weekday == L"Ch\u1EE7 nh\u1EADt" &&
            !vn_ime::FormatShorthandWeekday(7),
        "Dynamic shorthand maps Windows weekday values to Vietnamese");

    const auto tag_spans = vn_ime::FindShorthandTemplateTagSpans(
        L"dday={{DATE}} upper={{CLIPBOARD|UPPER}} broken={{OPEN");
    assert_true(
        tag_spans.size() == 2 && tag_spans[0].start == 5 &&
            tag_spans[0].length == 8 && tag_spans[1].start == 20 &&
            tag_spans[1].length == 19,
        "Shorthand editor finds complete dynamic tags without coloring partial tags");
    const auto bounded_tag_spans =
        vn_ime::FindShorthandTemplateTagSpans(
            L"{{THIS_TAG_IS_TOO_LONG}}{{DATE}}", 12);
    assert_true(
        bounded_tag_spans.size() == 1 && bounded_tag_spans[0].start == 24,
        "Shorthand editor bounds pathological tag spans and continues scanning");

    const std::wstring date =
        formatted_date.value_or(L"30/08/2026");
    const std::wstring clipboard =
        L"Nguy\u1EC5n V\u0103n A\r\nD\u00F2ng 2";
    vn_ime::DynamicShorthandValues values;
    values.date = std::wstring_view(date);
    const std::wstring time = formatted_time.value_or(L"07:05");
    values.time = std::wstring_view(time);
    values.weekday = weekday.value_or(L"Ch\u1EE7 nh\u1EADt");
    const std::wstring uuid = L"12345678-1234-4abc-8def-1234567890ab";
    values.uuid = std::wstring_view(uuid);
    values.clipboard = std::wstring_view(clipboard);

    const auto static_result =
        vn_ime::ResolveDynamicShorthandTemplate(
            L"Vi\u1EC7t Nam", {}, vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        static_result && *static_result == L"Vi\u1EC7t Nam",
        "Static shorthand remains backward compatible");

    const auto date_result =
        vn_ime::ResolveDynamicShorthandTemplate(
            L"H\u00F4m nay l\u00E0 ng\u00E0y {{DD/MM/YYYY}}", values,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        date_result &&
            *date_result == L"H\u00F4m nay l\u00E0 ng\u00E0y 30/08/2026",
        "Dynamic shorthand resolves the date tag");

    const auto utility_result =
        vn_ime::ResolveDynamicShorthandTemplate(
            L"{{DATE}} {{TIME}} {{WEEKDAY}} {{UUID}}{{NEWLINE}}A{{TAB}}B",
            values, vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        utility_result && *utility_result ==
            L"30/08/2026 07:05 Ch\u1EE7 nh\u1EADt "
            L"12345678-1234-4abc-8def-1234567890ab\r\nA\tB",
        "Dynamic shorthand resolves date, time, weekday, UUID, newline, and tab");

    const auto cursor_result =
        vn_ime::ResolveDynamicShorthandTemplateWithSelection(
            L"tr\u01B0\u1EDBc {{CURSOR}} sau", values,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        cursor_result && cursor_result->text == L"tr\u01B0\u1EDBc  sau" &&
            cursor_result->selection_start == 6 &&
            cursor_result->selection_end == 6,
        "CURSOR is removed and carries an exact relative caret");
    assert_true(
        !vn_ime::ResolveDynamicShorthandTemplateWithSelection(
            L"{{CURSOR}}a{{CURSOR}}", values,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS),
        "Multiple CURSOR markers fail closed instead of choosing ambiguously");

    assert_eq(
        vn_ime::TrimShorthandText(
            L"\u00A0\t N\u1ED9i dung \r\n\u3000"),
        L"N\u1ED9i dung",
        "Clipboard trim removes bounded Unicode edge whitespace");
    const std::wstring selected_text = L"\u0111o\u1EA1n \u0111ang ch\u1ECDn";
    const std::wstring clipboard_trimmed = L"MiXeD@example.com";
    const std::wstring clipboard_upper = L"MIXED@EXAMPLE.COM";
    const std::wstring clipboard_lower = L"mixed@example.com";
    vn_ime::DynamicShorthandValues transform_values;
    transform_values.selection = std::wstring_view(selected_text);
    transform_values.clipboard = std::wstring_view(clipboard_trimmed);
    transform_values.clipboard_trim = std::wstring_view(clipboard_trimmed);
    transform_values.clipboard_upper = std::wstring_view(clipboard_upper);
    transform_values.clipboard_lower = std::wstring_view(clipboard_lower);
    const auto transform_result =
        vn_ime::ResolveDynamicShorthandTemplateWithSelection(
            L"[{{SELECTION}}] {{CLIPBOARD|TRIM}} | "
            L"{{CLIPBOARD|UPPER}} | {{CLIPBOARD|LOWER}}{{CURSOR}}",
            transform_values, vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    const std::wstring expected_transform =
        L"[\u0111o\u1EA1n \u0111ang ch\u1ECDn] MiXeD@example.com | "
        L"MIXED@EXAMPLE.COM | mixed@example.com";
    assert_true(
        transform_result && transform_result->text == expected_transform &&
            transform_result->selection_start == expected_transform.length() &&
            transform_result->selection_end == expected_transform.length(),
        "Selection and bounded clipboard transforms compose with CURSOR");
    assert_true(
        !vn_ime::ResolveDynamicShorthandTemplateWithSelection(
            L"{{SELECTION}}", {}, vn_ime::MAX_SHORTHAND_VALUE_CHARS),
        "Missing captured selection fails closed without partial output");
    assert_true(
        vn_ime::PlanShorthandSelectionCapture(true, false) ==
            vn_ime::ShorthandSelectionCapturePlan::Capture,
        "Selection shorthand captures before its first physical key");
    assert_true(
        vn_ime::PlanShorthandSelectionCapture(true, true) ==
            vn_ime::ShorthandSelectionCapturePlan::Preserve,
        "Repeated key testing preserves an already captured selection");
    assert_true(
        vn_ime::PlanShorthandSelectionCapture(false, true) ==
            vn_ime::ShorthandSelectionCapturePlan::Clear,
        "A different shortcut prefix clears stale captured selection");

    const auto clipboard_result =
        vn_ime::ResolveDynamicShorthandTemplate(
            L"K\u00EDnh g\u1EEDi {{CLIPBOARD}},\r\nng\u00E0y {{DD/MM/YYYY}}",
            values, vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        clipboard_result &&
            *clipboard_result ==
                L"K\u00EDnh g\u1EEDi Nguy\u1EC5n V\u0103n A\r\nD\u00F2ng 2,\r\n"
                L"ng\u00E0y 30/08/2026",
        "Dynamic shorthand preserves Unicode and multiline clipboard text");

    const auto repeated_result =
        vn_ime::ResolveDynamicShorthandTemplate(
            L"{{DD/MM/YYYY}} | {{DD/MM/YYYY}} | {{CLIPBOARD}}",
            values, vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        repeated_result &&
            *repeated_result ==
                L"30/08/2026 | 30/08/2026 | Nguy\u1EC5n V\u0103n A\r\nD\u00F2ng 2",
        "Dynamic shorthand resolves repeated known tags in one pass");

    const auto unknown_result =
        vn_ime::ResolveDynamicShorthandTemplate(
            L"Gi\u1EEF nguy\u00EAn {{UNKNOWN}}", values,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        unknown_result && *unknown_result == L"Gi\u1EEF nguy\u00EAn {{UNKNOWN}}",
        "Unknown shorthand tags remain literal");

    vn_ime::DynamicShorthandValues missing_clipboard;
    missing_clipboard.date = std::wstring_view(date);
    assert_true(
        !vn_ime::ResolveDynamicShorthandTemplate(
            L"{{CLIPBOARD}}", missing_clipboard,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS),
        "Missing clipboard data fails closed without partial expansion");

    vn_ime::DynamicShorthandValues missing_date;
    missing_date.clipboard = std::wstring_view(clipboard);
    assert_true(
        !vn_ime::ResolveDynamicShorthandTemplate(
            L"{{DD/MM/YYYY}}", missing_date,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS),
        "Missing date data fails closed without partial expansion");
    assert_true(
        !vn_ime::ResolveDynamicShorthandTemplate(
            L"{{CLIPBOARD}} / {{DD/MM/YYYY}}", missing_date,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS),
        "A later missing provider rejects the whole dynamic expansion");

    const std::wstring mixed_case_clipboard = L"MiXeD@example.com";
    vn_ime::DynamicShorthandValues casing_values;
    casing_values.clipboard = std::wstring_view(mixed_case_clipboard);
    const auto casing_result =
        vn_ime::ResolveDynamicShorthandTemplate(
            L"EMAIL: {{CLIPBOARD}}", casing_values,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        casing_result &&
            *casing_result == L"EMAIL: MiXeD@example.com",
        "Template casing does not alter clipboard casing");

    const std::wstring short_clipboard = L"0123456789ABCDEF";
    vn_ime::DynamicShorthandValues bounded_values;
    bounded_values.clipboard = std::wstring_view(short_clipboard);
    const std::wstring exact_template(
        vn_ime::MAX_SHORTHAND_VALUE_CHARS - short_clipboard.length(),
        L'a');
    const auto exact_limit =
        vn_ime::ResolveDynamicShorthandTemplate(
            exact_template + std::wstring(vn_ime::SHORTHAND_CLIPBOARD_TAG),
            bounded_values, vn_ime::MAX_SHORTHAND_VALUE_CHARS);
    assert_true(
        exact_limit &&
            exact_limit->length() == vn_ime::MAX_SHORTHAND_VALUE_CHARS,
        "Dynamic shorthand accepts output exactly at the size limit");

    const std::wstring over_template(
        vn_ime::MAX_SHORTHAND_VALUE_CHARS - short_clipboard.length() + 1,
        L'a');
    assert_true(
        !vn_ime::ResolveDynamicShorthandTemplate(
            over_template + std::wstring(vn_ime::SHORTHAND_CLIPBOARD_TAG),
            bounded_values, vn_ime::MAX_SHORTHAND_VALUE_CHARS),
        "Dynamic shorthand rejects output above the size limit");

    const std::wstring large_clipboard(
        vn_ime::MAX_SHORTHAND_VALUE_CHARS / 2 + 1, L'x');
    vn_ime::DynamicShorthandValues repeated_values;
    repeated_values.clipboard = std::wstring_view(large_clipboard);
    assert_true(
        !vn_ime::ResolveDynamicShorthandTemplate(
            L"{{CLIPBOARD}}{{CLIPBOARD}}", repeated_values,
            vn_ime::MAX_SHORTHAND_VALUE_CHARS),
        "Repeated clipboard tags cannot bypass the output limit");

    const vn_ime::ShorthandParseResult parsed =
        vn_ime::ParseShorthandRules(
            L"dday=H\u00F4m nay l\u00E0 ng\u00E0y {{DD/MM/YYYY}}\n"
            L"xchao=K\u00EDnh g\u1EEDi {{CLIPBOARD}},\n"
            L"wrap=[{{SELECTION}}]{{CURSOR}}\n"
            L"clip={{CLIPBOARD|TRIM}}\n");
    assert_true(
        parsed.rules.size() == 4 && parsed.invalid_lines == 0,
        "Shorthand parser accepts dynamic tags without a format change");
}

void test_shorthand_reload_policy() {
    std::cout << "\nRunning test_shorthand_reload_policy..." << std::endl;

    const vn_ime::ShorthandFileVersion missing{};
    const vn_ime::ShorthandFileVersion first{
        true, 100, 0};
    const vn_ime::ShorthandFileVersion same{
        true, 100, 0};
    const vn_ime::ShorthandFileVersion changed_time{
        true, 101, 0};
    const vn_ime::ShorthandFileVersion first_rule{
        true, 102, 24};

    assert_true(
        vn_ime::ShouldReloadShorthandFile(std::nullopt, missing),
        "Shorthand reload initializes a missing-file version");
    assert_true(
        !vn_ime::ShouldReloadShorthandFile(first, same),
        "Unchanged shorthand file avoids redundant reload");
    assert_true(
        vn_ime::ShouldReloadShorthandFile(first, changed_time),
        "Shorthand last-write change requests reload");
    assert_true(
        vn_ime::ShouldReloadShorthandFile(first, first_rule),
        "Adding the first shorthand rule requests reload");
    assert_true(
        vn_ime::ShouldReloadShorthandFile(first_rule, missing),
        "Deleting the shorthand file requests a clearing reload");
    assert_true(
        !vn_ime::ShouldReloadShorthandFile(first, std::nullopt),
        "Unavailable file metadata fails closed to the loaded table");

    wchar_t module_path[MAX_PATH] = {};
    const DWORD module_length = GetModuleFileNameW(
        nullptr, module_path, static_cast<DWORD>(std::size(module_path)));
    const auto module_version = module_length > 0
        ? vn_ime::ReadShorthandFileVersion(module_path)
        : std::nullopt;
    assert_true(
        module_version && module_version->exists &&
            module_version->size > 0,
        "Shorthand file version reads real Windows file metadata");
    const auto missing_version = module_length > 0
        ? vn_ime::ReadShorthandFileVersion(
              std::wstring(module_path) + L".missing")
        : std::nullopt;
    assert_true(
        missing_version && !missing_version->exists,
        "Shorthand file version distinguishes a missing file");
    assert_true(
        !vn_ime::ReadShorthandFileVersion(L""),
        "Shorthand file version rejects an empty path");
}

void test_engine_secure_clear() {
    std::cout << "\nRunning test_engine_secure_clear..." << std::endl;

    Engine engine(InputMethod::Telex);
    type_string(engine, L"vietes");
    assert_true(!engine.GetRawString().empty(), "Engine has raw buffer before secure clear");
    engine.SecureClear();
    assert_eq(engine.GetRawString(), L"", "SecureClear empties raw buffer");
    assert_eq(engine.GetDisplayString(), L"", "SecureClear empties display buffer");

    type_string(engine, L"hoangf");
    engine.Clear();
    assert_eq(engine.GetRawString(), L"", "Clear also empties raw buffer");
    assert_eq(engine.GetDisplayString(), L"", "Clear also empties display buffer");
}

void test_word_direct_inline_casing_sync() {
    std::cout << "\nRunning test_word_direct_inline_casing_sync..." << std::endl;

    Engine vni(InputMethod::VNI);
    type_string(vni, L"su");
    assert_true(vni.UpdateCasingFromHost(L"Su"),
                "Word list title-case rewrite is accepted for VNI");
    type_string(vni, L"73");
    assert_eq(vni.GetDisplayString(), L"S\u1EED",
              "VNI keeps raw state after Word capitalizes list-item text");

    vni.Clear();
    type_string(vni, L"lam");
    assert_true(vni.UpdateCasingFromHost(L"Lam"),
                "Word list title-case rewrite is accepted before a VNI tone key");
    vni.ProcessKey(L'2');
    assert_eq(vni.GetDisplayString(), L"L\u00E0m",
              "VNI lam2 remains convertible after Word capitalization");

    Engine telex(InputMethod::Telex);
    type_string(telex, L"su");
    assert_true(telex.UpdateCasingFromHost(L"Su"),
                "Word list title-case rewrite is accepted for Telex");
    type_string(telex, L"wr");
    assert_eq(telex.GetDisplayString(), L"S\u1EED",
              "Telex keeps raw state after Word capitalizes list-item text");

    telex.Clear();
    type_string(telex, L"lam");
    assert_true(telex.UpdateCasingFromHost(L"Lam"),
                "Word list title-case rewrite is accepted before a Telex tone key");
    telex.ProcessKey(L'f');
    assert_eq(telex.GetDisplayString(), L"L\u00E0m",
              "Telex lamf remains convertible after Word capitalization");

    Engine mismatch(InputMethod::VNI);
    type_string(mismatch, L"su");
    assert_true(!mismatch.UpdateCasingFromHost(L"Xa"),
                "Direct inline casing sync rejects a real host text change");
    assert_eq(mismatch.GetRawString(), L"su",
              "Rejected host text change leaves raw state untouched");

    Engine unsupported_casing(InputMethod::VNI);
    type_string(unsupported_casing, L"su");
    assert_true(!unsupported_casing.UpdateCasingFromHost(L"SU"),
                "Direct inline casing sync rejects non-title-case rewrites");
    assert_eq(unsupported_casing.GetRawString(), L"su",
              "Rejected non-title-case rewrite is transactional");
}

void test_word_direct_inline_edit_session_recovery() {
    std::cout << "\nRunning test_word_direct_inline_edit_session_recovery..."
              << std::endl;

    assert_true(
        vn_ime::DecideWordEditSessionDispatch(
            true, true, false, true) ==
            vn_ime::WordEditSessionDispatch::RetryAsync,
        "Word retries asynchronously when a synchronous edit is unavailable");
    assert_true(
        vn_ime::DecideWordEditSessionDispatch(
            false, true, false, true) ==
                vn_ime::WordEditSessionDispatch::Failed &&
            vn_ime::DecideWordEditSessionDispatch(
                true, false, false, true) ==
                vn_ime::WordEditSessionDispatch::Failed &&
            vn_ime::DecideWordEditSessionDispatch(
                true, true, true, false) ==
                vn_ime::WordEditSessionDispatch::Completed,
        "Async fallback stays scoped to Word TS_E_SYNCHRONOUS failures");
    assert_true(
        vn_ime::IsAcceptedWordAsyncEditSession(true, true) &&
            !vn_ime::IsAcceptedWordAsyncEditSession(false, true) &&
            !vn_ime::IsAcceptedWordAsyncEditSession(true, false),
        "Word consumes a key only after the async request is accepted");

    assert_true(
        vn_ime::ShouldConsumeDirectInlineMutation(true, false) &&
            vn_ime::ShouldConsumeDirectInlineMutation(false, true) &&
            !vn_ime::ShouldConsumeDirectInlineMutation(false, false),
        "A completed text mutation stays consumed even if caret placement fails");

    using vn_ime::WordReconversionContinuation;
    assert_true(
        vn_ime::DecideWordReconversionContinuation(
            true, false, false, true) ==
                WordReconversionContinuation::ProcessChar &&
            vn_ime::DecideWordReconversionContinuation(
                true, false, true, false) ==
                WordReconversionContinuation::Backspace &&
            vn_ime::DecideWordReconversionContinuation(
                false, false, false, true) ==
                WordReconversionContinuation::None &&
            vn_ime::DecideWordReconversionContinuation(
                true, true, false, true) ==
                WordReconversionContinuation::None,
        "Only an active Word typed-reconversion continues text and Backspace keys");

    Engine first_word_vni(InputMethod::VNI);
    type_string(first_word_vni, L"ki");
    assert_true(first_word_vni.UpdateCasingFromHost(L"Ki"),
                "Word first-word title casing is accepted before VNI continuation");
    type_string(first_word_vni, L"e63m");
    assert_eq(first_word_vni.GetDisplayString(), L"Ki\u1EC3m",
              "Word first-word VNI reconversion continues through the tone key");

    Engine first_word_telex(InputMethod::Telex);
    type_string(first_word_telex, L"ki");
    assert_true(first_word_telex.UpdateCasingFromHost(L"Ki"),
                "Word first-word title casing is accepted before Telex continuation");
    type_string(first_word_telex, L"eerm");
    assert_eq(first_word_telex.GetDisplayString(), L"Ki\u1EC3m",
              "Word first-word Telex reconversion continues through the tone key");

    struct WordVniCase {
        std::wstring_view raw;
        std::wstring_view expected;
    };
    for (const WordVniCase& test_case : {
             WordVniCase{L"my4", L"m\u1EF9"},
             WordVniCase{L"linh1", L"l\u00EDnh"},
             WordVniCase{L"kie63m", L"ki\u1EC3m"},
             WordVniCase{L"bo56", L"b\u1ED9"},
             WordVniCase{L"go4", L"g\u00F5"},
         }) {
        Engine engine(InputMethod::VNI);
        type_string(engine, test_case.raw);
        assert_eq(engine.GetDisplayString(), std::wstring(test_case.expected),
                  "VNI Word direct-inline sequence remains convertible");
    }

    struct WordTelexCase {
        std::wstring_view raw;
        std::wstring_view expected;
    };
    for (const WordTelexCase& test_case : {
             WordTelexCase{L"myx", L"m\u1EF9"},
             WordTelexCase{L"linhs", L"l\u00EDnh"},
             WordTelexCase{L"kieemr", L"ki\u1EC3m"},
             WordTelexCase{L"booj", L"b\u1ED9"},
             WordTelexCase{L"gox", L"g\u00F5"},
         }) {
        Engine engine(InputMethod::Telex);
        type_string(engine, test_case.raw);
        assert_eq(engine.GetDisplayString(), std::wstring(test_case.expected),
                  "Telex Word direct-inline sequence remains convertible");
    }
}

void test_composition_length_guard() {
    std::cout << "\nRunning test_composition_length_guard..." << std::endl;

    Engine engine(InputMethod::Telex);
    std::wstring long_raw(kMaxRawKeysPerComposition + 1, L'a');
    type_string(engine, long_raw);
    assert_true(engine.GetRawString().length() == long_raw.length(),
                "Overflow composition keeps the full raw buffer");
    assert_eq(engine.GetDisplayString(), long_raw,
              "Overflow composition displays raw literal text");

    engine.Clear();
    type_string(engine, L"vietes");
    assert_eq(engine.GetDisplayString(), L"vi\u1EBFt",
              "Clear resets overflow bypass state");
}

void test_composition_overflow_backspace_recovery() {
    std::cout << "\nRunning test_composition_overflow_backspace_recovery..." << std::endl;

    Engine engine(InputMethod::Telex);
    std::wstring long_raw(kMaxRawKeysPerComposition + 1, L'b');
    type_string(engine, long_raw);
    assert_eq(engine.GetDisplayString(), long_raw,
              "Overflow composition starts in raw literal bypass");

    assert_true(engine.Backspace(), "Backspace succeeds in overflow composition");
    assert_true(engine.GetRawString().length() == kMaxRawKeysPerComposition,
                "Backspace recovers to the maximum raw length");
    assert_true(engine.BackspaceDisplayChar(), "Display backspace succeeds after recovery");
    assert_true(engine.GetRawString().length() == kMaxRawKeysPerComposition - 1,
                "Display backspace uses raw removal after overflow recovery");

    engine.Clear();
    type_string(engine, L"hoangf");
    assert_eq(engine.GetDisplayString(), L"ho\u00E0ng",
              "Engine parses normally after overflow recovery and clear");
}

void test_reconversion_length_guard() {
    std::cout << "\nRunning test_reconversion_length_guard..." << std::endl;

    std::wstring long_token(kMaxRawKeysPerComposition + 1, L'a');
    assert_true(!BuildReconversionEdit(long_token, long_token.length(), long_token.length(), L's', InputMethod::Telex).has_value(),
                "Long reconversion token is rejected");

    auto hoang = BuildReconversionEdit(L"hoang", 5, 5, L'f', InputMethod::Telex);
    assert_true(hoang.has_value(), "Short reconversion token remains enabled");
    if (hoang) {
        assert_eq(hoang->replacement, L"ho\u00E0ng", "Short reconversion hoang + f");
    }

    std::wstring telex_viet = L"v\u00EDt";
    size_t telex_viet_caret = 2;
    auto insert_e = BuildReconversionEdit(telex_viet, telex_viet_caret, telex_viet_caret, L'e', InputMethod::Telex);
    assert_true(insert_e.has_value(), "Short Telex vit + e remains enabled");
    if (insert_e) {
        telex_viet.replace(insert_e->start, insert_e->end - insert_e->start, insert_e->replacement);
        telex_viet_caret = insert_e->start + insert_e->selection_start;
    }
    auto apply_e = BuildReconversionEdit(telex_viet, telex_viet_caret, telex_viet_caret, L'e', InputMethod::Telex);
    assert_true(apply_e.has_value(), "Short Telex viet + e remains enabled");
    if (apply_e) {
        telex_viet.replace(apply_e->start, apply_e->end - apply_e->start, apply_e->replacement);
    }
    assert_eq(telex_viet, L"vi\u1EBFt", "Short Telex vit + e + e still works");

    auto doan = BuildReconversionEdit(L"\u0111\u00F2n", 2, 2, L'a', InputMethod::Telex);
    assert_true(doan.has_value(), "Short Telex don + a remains enabled");
    if (doan) {
        assert_eq(doan->replacement, L"\u0111o\u00E0n", "Short Telex don + a still works");
    }
}

void test_stress_and_latency() {
    std::cout << "\nRunning test_stress_and_latency (Phase 11)..." << std::endl;
    Engine engine(InputMethod::Telex);
    
    // A long text segment representing typical complex Vietnamese typing
    std::wstring text = L"dduowngf cachs mangj giair phongso danj toocj thanhf cong ddem lai j ddoocj laapj tuw do hanhj phucs cho ddongf baoof caar nuocws";
    
    // We will type this text 1000 times to stress-test the engine (total 100,000+ keystrokes)
    constexpr int iterations = 1000;
    size_t total_keystrokes = text.length() * iterations;
    
    LARGE_INTEGER frequency;
    LARGE_INTEGER start;
    LARGE_INTEGER end;
    
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    
    for (int i = 0; i < iterations; ++i) {
        for (wchar_t c : text) {
            if (c == L' ') {
                engine.Clear(); // Simulate committing at space
            } else {
                engine.ProcessKey(c);
            }
        }
    }
    
    QueryPerformanceCounter(&end);
    
    double elapsed_ms = static_cast<double>(end.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart;
    double avg_us_per_key = (elapsed_ms * 1000.0) / total_keystrokes;
    
    std::cout << "  [INFO] Total Keystrokes: " << total_keystrokes << std::endl;
    std::cout << "  [INFO] Total Time: " << elapsed_ms << " ms" << std::endl;
    std::cout << "  [INFO] Avg Latency per Keystroke: " << avg_us_per_key << " microseconds" << std::endl;
    
    // Verify that average latency is less than 1.0 ms (1000 microseconds)
    assert_true(avg_us_per_key < 1000.0, "Average latency per key is under 1.0 ms");
}

void test_reconversion_span_latency() {
    std::cout << "\nRunning test_reconversion_span_latency..." << std::endl;
    constexpr int iterations = 100000;
    volatile size_t observed = 0;
    LARGE_INTEGER frequency;
    LARGE_INTEGER start;
    LARGE_INTEGER end;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    for (int i = 0; i < iterations; ++i) {
        auto span = rules::ResolveReconversionSpan(L"mot duong dang viet", 7, 7);
        if (span) observed += span->end - span->start;
    }
    QueryPerformanceCounter(&end);
    const double elapsed_us = static_cast<double>(end.QuadPart - start.QuadPart) * 1000000.0 / frequency.QuadPart;
    const double average_us = elapsed_us / iterations;
    std::cout << "  [INFO] Average reconversion span resolve: " << average_us << " microseconds" << std::endl;
    assert_true(observed != 0 && average_us < 1000.0, "Reconversion span resolution is under 1.0 ms");
}

void test_long_token_guard_latency() {
    std::cout << "\nRunning test_long_token_guard_latency..." << std::endl;

    constexpr int iterations = 1000;
    const std::wstring long_raw(kMaxRawKeysPerComposition + 64, L'a');
    const auto start = std::chrono::steady_clock::now();
    size_t total_keys = 0;
    for (int i = 0; i < iterations; ++i) {
        Engine engine(InputMethod::Telex);
        type_string(engine, long_raw);
        total_keys += long_raw.length();
    }
    const auto end = std::chrono::steady_clock::now();
    const auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    const double average_us = static_cast<double>(elapsed_ns) / 1000.0 / static_cast<double>(total_keys);

    std::cout << "  [INFO] Average long-token guarded key latency: " << average_us << " microseconds" << std::endl;
    assert_true(average_us < 1000.0, "Long-token guarded key latency is under 1.0 ms");
}

void test_long_reconversion_candidate_latency() {
    std::cout << "\nRunning test_long_reconversion_candidate_latency..." << std::endl;

    constexpr int iterations = 100000;
    const std::wstring long_token(kMaxRawKeysPerComposition + 1, L'a');
    size_t rejected = 0;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < iterations; ++i) {
        if (!BuildReconversionEdit(long_token, long_token.length(), long_token.length(), L's', InputMethod::Telex)) {
            ++rejected;
        }
    }
    const auto end = std::chrono::steady_clock::now();
    const auto elapsed_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
    const double average_us = static_cast<double>(elapsed_ns) / 1000.0 / iterations;

    std::cout << "  [INFO] Average long reconversion rejection latency: " << average_us << " microseconds" << std::endl;
    assert_true(rejected == iterations && average_us < 1000.0,
                "Long reconversion candidate rejection is under 1.0 ms");
}

void test_esc_restore_capture_predicate() {
    std::cout << "\nRunning test_esc_restore_capture_predicate..." << std::endl;
    // Captures raw != display
    assert_true(vn_ime::ShouldCaptureCommitUndo(L"vies", L"viết"), "Should capture raw != display");
    // Rejects empty raw/display
    assert_true(!vn_ime::ShouldCaptureCommitUndo(L"", L"viết"), "Reject empty raw");
    assert_true(!vn_ime::ShouldCaptureCommitUndo(L"vies", L""), "Reject empty display");
    // Captures raw == display for Backspace undo-commit (e.g. 'xai')
    assert_true(vn_ime::ShouldCaptureCommitUndo(L"github", L"github"), "Capture raw == display");
    // Rejects raw overflow (> 128)
    std::wstring long_raw(129, L'a');
    assert_true(!vn_ime::ShouldCaptureCommitUndo(long_raw, L"viết"), "Reject raw overflow");
    std::wstring long_display(
        vn_ime::kMaxCommitUndoDisplayChars + 1, L'a');
    assert_true(!vn_ime::ShouldCaptureCommitUndo(L"abbr", long_display),
                "Reject oversized shorthand display capture");
}

void test_commit_undo_backspace_restore_gate_and_boundary_spans() {
    std::cout << "\nRunning test_commit_undo_backspace_restore_gate_and_boundary_spans..." << std::endl;

    vn_ime::CommitUndoEntry transformed;
    transformed.raw_keys = L"vies";
    transformed.display_text = L"vi\u1EBFt";
    transformed.committed_tick = 1000;

    assert_true(vn_ime::ShouldRouteCommitUndoBackspace(
                    transformed, 11000, false, true, true, true),
                "Backspace restore gate accepts transformed entry within 10 seconds");
    assert_true(!vn_ime::ShouldRouteCommitUndoBackspace(
                    transformed, 11001, false, true, true, true),
                "Backspace restore gate rejects expired entry");
    assert_true(!vn_ime::ShouldRouteCommitUndoBackspace(
                    transformed, 999, false, true, true, true),
                "Backspace restore gate rejects clock before commit");
    assert_true(!vn_ime::ShouldRouteCommitUndoBackspace(
                    transformed, 11000, true, true, true, true),
                "Backspace restore gate rejects active composition");
    assert_true(!vn_ime::ShouldRouteCommitUndoBackspace(
                    transformed, 11000, false, false, true, true),
                "Backspace restore gate rejects modifier");
    assert_true(!vn_ime::ShouldRouteCommitUndoBackspace(
                    transformed, 11000, false, true, false, true),
                "Backspace restore gate rejects focus mismatch");
    assert_true(!vn_ime::ShouldRouteCommitUndoBackspace(
                    transformed, 11000, false, true, true, false),
                "Backspace restore gate rejects unsupported host");

    vn_ime::CommitUndoEntry unchanged;
    unchanged.raw_keys = L"github";
    unchanged.display_text = L"github";
    unchanged.committed_tick = 1000;
    assert_true(vn_ime::ShouldRouteCommitUndoBackspace(
                    unchanged, 11000, false, true, true, true),
                "Backspace restore gate accepts raw equal to display");

    vn_ime::CommitUndoEntry telegram_entry = transformed;
    telegram_entry.is_tsf = true;
    assert_true(vn_ime::ShouldRouteCommitUndoBackspace(
                    telegram_entry, 11000, false, true, false, true,
                    vn_ime::CommitUndoFocusMode::TelegramTsfContext, true),
                "Telegram TSF restore accepts HWND mismatch with same context");
    assert_true(!vn_ime::ShouldRouteCommitUndoBackspace(
                    telegram_entry, 11000, false, true, false, true,
                    vn_ime::CommitUndoFocusMode::ExactWindow, true),
                "Generic TSF restore rejects HWND mismatch");
    assert_true(!vn_ime::ShouldRouteCommitUndoBackspace(
                    unchanged, 11000, false, true, false, true,
                    vn_ime::CommitUndoFocusMode::ExactWindow, false),
                "Direct restore rejects HWND mismatch");

    telegram_entry.committed_with_ascii_space = true;
    assert_true(
        vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11000, false, true, true, true, true, true),
        "Telegram committed-Space entry routes to native boundary resume");
    telegram_entry.committed_with_ascii_space = false;
    assert_true(
        !vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11000, false, true, true, true, true, true),
        "Telegram non-Space commit does not route native boundary resume");
    telegram_entry.committed_with_ascii_space = true;
    assert_true(
        !vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11000, false, true, false, true, true, true),
        "Non-Telegram host does not route native boundary resume");
    assert_true(
        !vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11001, false, true, true, true, true, true),
        "Telegram native boundary route rejects timeout");
    assert_true(
        !vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11000, false, true, true, false, true, true),
        "Telegram native boundary route rejects context or focus mismatch");
    assert_true(
        !vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11000, false, true, true, true, false, true),
        "Telegram native boundary route rejects unsafe focus context");
    assert_true(
        !vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11000, false, true, true, true, true, false),
        "Telegram native boundary route requires stored committed word range");

    telegram_entry.original_text = L"viet";
    telegram_entry.transform_kind = vn_ime::CommitUndoEntry::TransformKind::SpellerCorrection;
    assert_true(
        vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11000, false, true, true, true, true, true),
        "Telegram routes native boundary resume for speller correction entry");

    telegram_entry.transform_kind = vn_ime::CommitUndoEntry::TransformKind::ShorthandExpansion;
    assert_true(
        !vn_ime::ShouldRouteTelegramNativeBoundaryBackspace(
            telegram_entry, 11000, false, true, true, true, true, true),
        "Telegram rejects native boundary resume for shorthand expansion entry");
    telegram_entry.original_text.clear();
    telegram_entry.transform_kind = vn_ime::CommitUndoEntry::TransformKind::None;
    assert_true(
        vn_ime::IsTelegramNativeTransactionMarker(
            vn_ime::kTelegramNativeTransactionMarker),
        "Tagged Telegram native transaction marker is recognized");
    assert_true(
        !vn_ime::IsTelegramNativeTransactionMarker(
            static_cast<ULONG_PTR>(0xDEADC0DEu)),
        "Generic synthetic marker is not a Telegram transaction marker");

    assert_true(
        vn_ime::IsTelegramRawReplayMarker(
            vn_ime::kTelegramRawReplayMarker),
        "Telegram raw replay marker is recognized");
    const auto lower_replay = vn_ime::BuildTelegramRawReplayPlan(
        L"te1", false, kMaxRawKeysPerComposition);
    assert_true(
        lower_replay && lower_replay->size() == 3 &&
            (*lower_replay)[0].virtual_key == 'T' &&
            !(*lower_replay)[0].shift_down &&
            (*lower_replay)[1].virtual_key == 'E' &&
            !(*lower_replay)[1].shift_down &&
            (*lower_replay)[2].virtual_key == '1' &&
            !(*lower_replay)[2].shift_down,
        "Telegram replay maps lowercase VNI raw keys without Shift");
    assert_true(
        lower_replay &&
            vn_ime::IsTelegramRawReplayVirtualKey('T', *lower_replay) &&
            vn_ime::IsTelegramRawReplayVirtualKey('1', *lower_replay) &&
            !vn_ime::IsTelegramRawReplayVirtualKey(
                VK_SHIFT, *lower_replay) &&
            !vn_ime::IsTelegramRawReplayVirtualKey('Q', *lower_replay),
        "Telegram replay recognizes only expected marker-lost keys");
    // On AZERTY the digit is Shift+&: the replay types it the way the person
    // did, and leaves the letters as they were.
    const auto azerty_replay = vn_ime::BuildTelegramRawReplayPlan(
        L"te1", false, kMaxRawKeysPerComposition, true);
    assert_true(
        azerty_replay && azerty_replay->size() == 3 &&
            !(*azerty_replay)[0].shift_down &&
            !(*azerty_replay)[1].shift_down &&
            (*azerty_replay)[2].virtual_key == '1' &&
            (*azerty_replay)[2].shift_down &&
            vn_ime::IsTelegramRawReplayVirtualKey(VK_SHIFT, *azerty_replay),
        "Telegram replay sends a digit with Shift where the keyboard needs it");
    const auto caps_lower_replay = vn_ime::BuildTelegramRawReplayPlan(
        L"hoa", true, kMaxRawKeysPerComposition);
    assert_true(
        caps_lower_replay && caps_lower_replay->size() == 3 &&
            (*caps_lower_replay)[0].shift_down &&
            (*caps_lower_replay)[1].shift_down &&
            (*caps_lower_replay)[2].shift_down,
        "Telegram replay inverts Caps Lock for lowercase raw keys");
    const auto upper_replay = vn_ime::BuildTelegramRawReplayPlan(
        L"Te", false, kMaxRawKeysPerComposition);
    assert_true(
        upper_replay && (*upper_replay)[0].shift_down &&
            !(*upper_replay)[1].shift_down,
        "Telegram replay preserves mixed-case raw keys");
    assert_true(
        upper_replay &&
            vn_ime::IsTelegramRawReplayVirtualKey(
                VK_LSHIFT, *upper_replay) &&
            vn_ime::IsTelegramRawReplayVirtualKey(
                VK_RSHIFT, *upper_replay),
        "Telegram replay recognizes marker-lost Shift variants");
    const auto caps_upper_replay = vn_ime::BuildTelegramRawReplayPlan(
        L"T", true, kMaxRawKeysPerComposition);
    assert_true(
        caps_upper_replay && !(*caps_upper_replay)[0].shift_down,
        "Telegram replay uses Caps Lock directly for uppercase raw keys");
    assert_true(
        !vn_ime::BuildTelegramRawReplayPlan(
            L"te-", false, kMaxRawKeysPerComposition),
        "Telegram replay rejects unsupported punctuation");
    assert_true(
        !vn_ime::BuildTelegramRawReplayPlan(
            L"tê", false, kMaxRawKeysPerComposition),
        "Telegram replay rejects non-ASCII display text");
    assert_true(
        !vn_ime::BuildTelegramRawReplayPlan(
            std::wstring(kMaxRawKeysPerComposition + 1, L'a'), false,
            kMaxRawKeysPerComposition),
        "Telegram replay rejects overlong raw input");

    assert_true(
        vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
            VK_SPACE, false, false, false),
        "A second Space invalidates Telegram commit undo");
    assert_true(
        vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
            VK_LEFT, false, false, false),
        "Navigation invalidates Telegram commit undo");
    assert_true(
        vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
            'A', false, false, false),
        "Intervening text invalidates Telegram commit undo");
    assert_true(
        !vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
            VK_BACK, false, false, false),
        "Immediate Backspace preserves Telegram commit undo");
    assert_true(
        !vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
            VK_ESCAPE, false, false, false),
        "Esc preserves raw restore eligibility");
    assert_true(
        !vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
            VK_SHIFT, true, false, false),
        "Modifier-only input preserves Telegram commit undo");
    assert_true(
        !vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
            VK_SPACE, false, true, false),
        "Pending Telegram boundary transaction owns its synthetic keys");
    assert_true(
        !vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
            'T', false, false, true),
        "Trusted Telegram raw replay does not invalidate its own state");

    const vn_ime::TelegramRawReplayKey plain_key{
        .virtual_key = 'T', .shift_down = false};
    assert_true(
        !vn_ime::DecideTelegramRawReplaySend(plain_key, 0).complete &&
            vn_ime::DecideTelegramRawReplaySend(plain_key, 1)
                .cleanup_key_up &&
            vn_ime::DecideTelegramRawReplaySend(plain_key, 2).complete,
        "Telegram plain replay key has bounded partial-send cleanup");
    const vn_ime::TelegramRawReplayKey shifted_key{
        .virtual_key = 'T', .shift_down = true};
    const auto shifted_one =
        vn_ime::DecideTelegramRawReplaySend(shifted_key, 1);
    const auto shifted_two =
        vn_ime::DecideTelegramRawReplaySend(shifted_key, 2);
    const auto shifted_three =
        vn_ime::DecideTelegramRawReplaySend(shifted_key, 3);
    assert_true(
        shifted_one.cleanup_shift_up && !shifted_one.cleanup_key_up &&
            shifted_two.cleanup_shift_up && shifted_two.cleanup_key_up &&
            shifted_three.cleanup_shift_up &&
            !shifted_three.cleanup_key_up &&
            vn_ime::DecideTelegramRawReplaySend(shifted_key, 4).complete,
        "Telegram shifted replay key releases every partial modifier state");

    vn_ime::TelegramRawReplayState raw_replay_state;
    assert_true(
        raw_replay_state.Begin(2, 5000, kMaxRawKeysPerComposition) &&
            raw_replay_state.MarkDispatching(5001) &&
            raw_replay_state.Complete() &&
            !raw_replay_state.IsPending(),
        "Telegram raw replay completes one bounded timer lifecycle");
    assert_true(
        raw_replay_state.Begin(2, 6000, kMaxRawKeysPerComposition) &&
            !raw_replay_state.MarkDispatching(
                6000 + vn_ime::kTelegramRawReplayWindowMs + 1) &&
            raw_replay_state.Cancel(),
        "Telegram raw replay rejects an expired timer");
    assert_true(
        !raw_replay_state.Begin(
            kMaxRawKeysPerComposition + 1, 7000,
            kMaxRawKeysPerComposition),
        "Telegram raw replay state rejects overlong plans");

    vn_ime::TelegramSyntheticSelectionSuppressionState suppression_state;
    suppression_state.Begin(2000);
    for (WPARAM virtual_key :
         {static_cast<WPARAM>(VK_BACK),
          static_cast<WPARAM>(VK_CONTROL),
          static_cast<WPARAM>(VK_LCONTROL),
          static_cast<WPARAM>(VK_RCONTROL),
          static_cast<WPARAM>(VK_SHIFT),
          static_cast<WPARAM>(VK_LSHIFT),
          static_cast<WPARAM>(VK_RSHIFT),
          static_cast<WPARAM>(VK_LEFT)}) {
        assert_true(
            suppression_state.ShouldPassThrough(
                vn_ime::TelegramBoundaryResumePhase::TimerScheduled,
                2099, virtual_key),
            "Expected Telegram selection key survives a lost marker");
    }
    assert_true(
        !suppression_state.ShouldPassThrough(
            vn_ime::TelegramBoundaryResumePhase::TimerScheduled,
            2099, static_cast<WPARAM>('1')),
        "Arbitrary real key is never hidden by Telegram suppression");
    assert_true(
        suppression_state.ShouldPassThrough(
            vn_ime::TelegramBoundaryResumePhase::ResumeRequested,
            2099, VK_LEFT),
        "Late Telegram selection key survives after resume is requested");
    assert_true(
        !suppression_state.ShouldPassThrough(
            vn_ime::TelegramBoundaryResumePhase::SelectionVerified,
            2099, VK_LEFT),
        "Telegram suppression stops when selection verification begins");
    assert_true(
        !suppression_state.ShouldPassThrough(
            vn_ime::TelegramBoundaryResumePhase::TimerScheduled,
            2101, VK_LEFT),
        "Telegram lost-marker suppression expires at its deadline");
    suppression_state.Clear();
    assert_true(
        !suppression_state.ShouldPassThrough(
            vn_ime::TelegramBoundaryResumePhase::TimerScheduled,
            2000, VK_BACK),
        "Cleared Telegram suppression is idempotently inactive");

    for (UINT sent_count = 0; sent_count <= 8; ++sent_count) {
        const auto decision =
            vn_ime::DecideTelegramNativeSelectionSend(sent_count);
        assert_true(
            decision.consume_physical_backspace == (sent_count >= 1) &&
                decision.selection_complete == (sent_count == 8) &&
                decision.cleanup_required ==
                    (sent_count >= 1 && sent_count < 8) &&
                decision.partial_selection_may_be_active ==
                    (sent_count >= 5 && sent_count < 8),
            "Telegram partial native send count has a safe disposition");
    }

    vn_ime::TelegramBoundaryResumeState boundary_state;
    assert_true(!boundary_state.IsPending(), "Telegram boundary resume starts idle");
    assert_true(boundary_state.Begin(1200),
                "Telegram boundary timer schedules from idle");
    assert_true(
        boundary_state.IsPending() &&
            boundary_state.phase ==
                vn_ime::TelegramBoundaryResumePhase::TimerScheduled,
        "Physical Backspace begins scheduled Telegram boundary state");
    assert_true(!boundary_state.Begin(1201),
                "Telegram boundary timer cannot schedule twice");
    assert_true(boundary_state.MarkResumeRequested(),
                "Timer callback advances pending resume request");
    assert_true(!boundary_state.MarkResumeRequested(),
                "Telegram resume request is issued only once");
    assert_true(boundary_state.MarkSelectionVerified(),
                "Exact live selection advances Telegram transaction");
    assert_true(boundary_state.MarkTextDeleted(),
                "Verified Telegram selection can enter replacement phase");
    assert_true(boundary_state.MarkCompositionStarted(),
                "Telegram replacement starts composition once");
    assert_true(boundary_state.Complete(),
                "Successful Telegram transaction returns to idle");
    assert_true(!boundary_state.IsPending(),
                "Completed Telegram transaction is no longer pending");
    assert_true(boundary_state.Begin(1300),
                "Telegram boundary state can begin after completion");
    assert_true(boundary_state.Cancel(),
                "Pending Telegram resume can be canceled");
    assert_true(!boundary_state.IsPending() && boundary_state.started_tick == 0,
                "Pending Telegram boundary state resets to idle");
    assert_true(!boundary_state.Cancel(),
                "Canceling idle Telegram resume is idempotent");

    vn_ime::TelegramBoundaryResumeState retry_state;
    assert_true(retry_state.Begin(3000),
                "Telegram selection retry starts from idle");
    for (unsigned attempt = 1;
         attempt <= vn_ime::kTelegramSelectionMaxProbeAttempts;
         ++attempt) {
        assert_true(retry_state.MarkResumeRequested(),
                    "Telegram selection probe request stays within its cap");
        assert_true(retry_state.selection_probe_attempts == attempt,
                    "Telegram selection probe count advances exactly once");
        if (attempt < vn_ime::kTelegramSelectionMaxProbeAttempts) {
            assert_true(
                retry_state.MarkSelectionRetryScheduled(
                    3000 + attempt * 10),
                "Empty Telegram selection reschedules within its deadline");
            assert_true(
                !retry_state.MarkSelectionRetryScheduled(
                    3000 + attempt * 10),
                "Telegram selection retry scheduling is idempotent");
        }
    }
    assert_true(
        !retry_state.MarkSelectionRetryScheduled(3060),
        "Telegram selection retry stops at the probe cap");
    assert_true(retry_state.Cancel() &&
                    retry_state.selection_probe_attempts == 0,
                "Cancel resets Telegram selection retry accounting");

    vn_ime::TelegramBoundaryResumeState expired_retry_state;
    assert_true(
        expired_retry_state.Begin(4000) &&
            expired_retry_state.MarkResumeRequested() &&
            !expired_retry_state.MarkSelectionRetryScheduled(
                4000 + vn_ime::kTelegramSelectionRetryWindowMs + 1),
        "Telegram selection retry rejects probes after its deadline");

    assert_true(
        vn_ime::IsVerifiedTelegramNativeSelection(
            L"te", L"te", true, kMaxRawKeysPerComposition),
        "Telegram native selection verifies te exactly");
    assert_true(
        vn_ime::IsVerifiedTelegramNativeSelection(
            L"hoa", L"hoa", true, kMaxRawKeysPerComposition),
        "Telegram native selection verifies generic hoa exactly");
    assert_true(
        !vn_ime::IsVerifiedTelegramNativeSelection(
            L",hoa", L"hoa", true, kMaxRawKeysPerComposition),
        "Telegram native selection rejects punctuation outside the token");
    assert_true(
        !vn_ime::IsVerifiedTelegramNativeSelection(
            L"hoa", L"hoas", true, kMaxRawKeysPerComposition),
        "Telegram native selection rejects changed display text");
    assert_true(
        !vn_ime::IsVerifiedTelegramNativeSelection(
            L"te", L"te", false, kMaxRawKeysPerComposition),
        "Telegram native selection requires a non-empty host selection");

    assert_true(
        vn_ime::DecideTelegramVerifiedTransactionRecovery(
            true, true, true, true, true, true) ==
            vn_ime::TelegramVerifiedTransactionRecovery::KeepComposition,
        "Complete Telegram verified transaction keeps one composition");
    assert_true(
        vn_ime::DecideTelegramVerifiedTransactionRecovery(
            false, false, false, false, false, false) ==
            vn_ime::TelegramVerifiedTransactionRecovery::CollapseSelectionToEnd,
        "Mismatched Telegram selection is collapsed without deletion");
    assert_true(
        vn_ime::DecideTelegramVerifiedTransactionRecovery(
            true, false, false, false, false, false) ==
            vn_ime::TelegramVerifiedTransactionRecovery::CollapseSelectionToEnd,
        "Telegram pre-delete failure collapses the verified native selection");
    assert_true(
        vn_ime::DecideTelegramVerifiedTransactionRecovery(
            true, true, false, false, false, false) ==
            vn_ime::TelegramVerifiedTransactionRecovery::ReplaceTransactionRangeWithDisplay,
        "Telegram start failure restores the deleted display by replacement");
    assert_true(
        vn_ime::DecideTelegramVerifiedTransactionRecovery(
            true, true, true, true, true, false) ==
        vn_ime::TelegramVerifiedTransactionRecovery::ReplaceTransactionRangeWithDisplay,
        "Telegram caret failure replaces the tracked range instead of duplicating text");

    vn_ime::TelegramBoundaryResumeState invalid_transition_state;
    assert_true(
        invalid_transition_state.Begin(1400) &&
            invalid_transition_state.MarkResumeRequested() &&
            !invalid_transition_state.MarkTextDeleted(),
        "Telegram state rejects deletion transition before selection verification");
    assert_true(
        vn_ime::DecideTelegramVerifiedTransactionRecovery(
            true, true, false, false, false, false) ==
            vn_ime::TelegramVerifiedTransactionRecovery::ReplaceTransactionRangeWithDisplay,
        "Actual Telegram deletion rolls back even when state transition fails");

    {
        const auto span = vn_ime::FindVerifiedTokenAtLookbehindEnd(
            L"te", L"te", false, kMaxRawKeysPerComposition);
        assert_true(span && span->start == 0 && span->end == 2,
                    "Telegram lookbehind selects te at context start");
    }
    {
        const auto span = vn_ime::FindVerifiedTokenAtLookbehindEnd(
            L"prefix hoa", L"hoa", false,
            kMaxRawKeysPerComposition);
        assert_true(span && span->start == 7 && span->end == 10,
                    "Telegram lookbehind selects generic hoa token");
    }
    {
        const auto span = vn_ime::FindVerifiedTokenAtLookbehindEnd(
            L"abc,hoa", L"hoa", false,
            kMaxRawKeysPerComposition);
        assert_true(span && span->start == 4 && span->end == 7,
                    "Telegram lookbehind stops at punctuation");
    }
    assert_true(
        !vn_ime::FindVerifiedTokenAtLookbehindEnd(
            L"abc hoa ", L"hoa", false,
            kMaxRawKeysPerComposition),
        "Telegram lookbehind rejects caret after whitespace");
    {
        const std::wstring max_token(
            kMaxRawKeysPerComposition, L'a');
        assert_true(
            vn_ime::FindVerifiedTokenAtLookbehindEnd(
                max_token, max_token, false,
                kMaxRawKeysPerComposition).has_value(),
            "Telegram lookbehind accepts max-length token at context start");
        assert_true(
            !vn_ime::FindVerifiedTokenAtLookbehindEnd(
                max_token, max_token, true,
                kMaxRawKeysPerComposition),
            "Telegram lookbehind rejects left-truncated max-length token");

        const std::wstring bounded_token = L"," + max_token;
        const auto bounded_span = vn_ime::FindVerifiedTokenAtLookbehindEnd(
            bounded_token, max_token, true,
            kMaxRawKeysPerComposition);
        assert_true(
            bounded_span && bounded_span->start == 1 &&
                bounded_span->end == bounded_token.length(),
            "Telegram lookbehind accepts boundary sentinel plus max-length token");

        const std::wstring spaced_token = L" " + max_token;
        const auto spaced_span = vn_ime::FindVerifiedTokenAtLookbehindEnd(
            spaced_token, max_token, true,
            kMaxRawKeysPerComposition);
        assert_true(
            spaced_span && spaced_span->start == 1 &&
                spaced_span->end == spaced_token.length(),
            "Telegram lookbehind accepts whitespace sentinel plus max-length token");

        const std::wstring overlong_token(
            kMaxRawKeysPerComposition + 1, L'a');
        assert_true(
            !vn_ime::FindVerifiedTokenAtLookbehindEnd(
                overlong_token, max_token, false,
                kMaxRawKeysPerComposition),
            "Telegram lookbehind rejects overlong token without a boundary");
    }
    assert_true(
        !vn_ime::FindVerifiedTokenAtLookbehindEnd(
            L"hoa", L"hoà", false,
            kMaxRawKeysPerComposition),
        "Telegram lookbehind rejects mismatched committed display");

    assert_true(
        vn_ime::DecideTelegramBoundaryResumeDisposition(
            true, true, true, true, true) ==
            vn_ime::TelegramBoundaryResumeDisposition::ResumeComposition,
        "Verified Telegram native boundary resumes composition");
    assert_true(
        vn_ime::DecideTelegramBoundaryResumeDisposition(
            true, true, false, true, true) ==
            vn_ime::TelegramBoundaryResumeDisposition::PreserveNativeResult,
        "Failed Telegram resume preserves native Backspace result");

    assert_true(
        vn_ime::CanUseStoredTsfRangeFallback(true, true, true, true, true),
        "Telegram stored-range fallback accepts fully verified word, boundary, and caret");
    assert_true(
        !vn_ime::CanUseStoredTsfRangeFallback(false, true, true, true, true),
        "Stored-range fallback remains Telegram-only");
    assert_true(
        !vn_ime::CanUseStoredTsfRangeFallback(true, false, true, true, true),
        "Stored-range fallback is not used when selection verification remains readable");
    assert_true(
        !vn_ime::CanUseStoredTsfRangeFallback(true, true, false, true, true),
        "Stored-range fallback rejects changed committed word text");
    assert_true(
        !vn_ime::CanUseStoredTsfRangeFallback(true, true, true, false, true),
        "Stored-range fallback rejects a non-Space boundary");
    assert_true(
        !vn_ime::CanUseStoredTsfRangeFallback(true, true, true, true, false),
        "Stored-range fallback rejects a caret away from the boundary end");

    assert_true(
        vn_ime::DecideCommitUndoResumeDisposition(true, true, true, true) ==
            vn_ime::CommitUndoResumeDisposition::ResumeComposition,
        "Telegram restore resumes only after composition/update/active/caret success");
    assert_true(
        vn_ime::DecideCommitUndoResumeDisposition(true, false, true, true) ==
            vn_ime::CommitUndoResumeDisposition::Rollback,
        "Telegram restore rolls back after update failure");
    assert_true(
        vn_ime::DecideCommitUndoResumeDisposition(false, true, true, true) ==
            vn_ime::CommitUndoResumeDisposition::Rollback,
        "Telegram restore rolls back when composition start failed");
    assert_true(
        vn_ime::DecideCommitUndoResumeDisposition(true, true, false, true) ==
            vn_ime::CommitUndoResumeDisposition::Rollback,
        "Telegram restore rolls back when active composition is absent");
    assert_true(
        vn_ime::DecideCommitUndoResumeDisposition(true, true, true, false) ==
            vn_ime::CommitUndoResumeDisposition::Rollback,
        "Telegram restore rolls back when direct SetSelection fails");
    assert_true(
        vn_ime::ShouldCaptureCommitUndo(L"te", L"te"),
        "Telegram raw-equal VNI word is eligible for restore capture");
    {
        Engine engine(InputMethod::VNI);
        type_string(engine, L"te");
        assert_eq(engine.GetDisplayString(), L"te",
                  "VNI Telegram resume starts from raw-equal te");
        engine.ProcessKey(L'1');
        assert_eq(engine.GetDisplayString(), L"té",
                  "VNI Telegram resumed te + 1 -> té");
    }
    assert_true(
        vn_ime::IsCommitUndoDocumentCleanupSuccessful(true, true, true),
        "Document cleanup succeeds after text clear, composition end, and active reset");
    assert_true(
        !vn_ime::IsCommitUndoDocumentCleanupSuccessful(true, true, false),
        "Document cleanup fails when active composition remains");
    assert_true(
        !vn_ime::IsCommitUndoDocumentCleanupSuccessful(true, false, true),
        "Document cleanup fails when composition end fails");
    assert_true(
        vn_ime::DecideCommitUndoRollbackDisposition(true, true, true, true, true) ==
            vn_ime::CommitUndoRollbackDisposition::PassThrough,
        "Verified Telegram post-Space rollback passes Backspace through to host");
    assert_true(
        vn_ime::DecideCommitUndoRollbackDisposition(true, true, true, false, true) ==
            vn_ime::CommitUndoRollbackDisposition::ConsumeBackspace,
        "Verified Telegram rollback without a boundary consumes Backspace");
    assert_true(
        vn_ime::DecideCommitUndoRollbackDisposition(true, true, true, false, false) ==
            vn_ime::CommitUndoRollbackDisposition::PassThrough,
        "Verified Telegram Esc rollback passes through without a boundary");
    assert_true(
        vn_ime::DecideCommitUndoRollbackDisposition(false, true, true, true, true) ==
            vn_ime::CommitUndoRollbackDisposition::ConsumeBackspace,
        "Unverified rollback text consumes Backspace fail-closed");
    assert_true(
        vn_ime::DecideCommitUndoRollbackDisposition(true, false, true, true, true) ==
            vn_ime::CommitUndoRollbackDisposition::ConsumeBackspace,
        "Unverified rollback selection consumes Backspace fail-closed");
    assert_true(
        vn_ime::DecideCommitUndoRollbackDisposition(true, true, false, true, true) ==
            vn_ime::CommitUndoRollbackDisposition::ConsumeBackspace,
        "Incomplete composition cleanup consumes Backspace fail-closed");
    assert_true(
        vn_ime::CanConsumeCommitUndoBackspace(true, false, true, false, false),
        "Resumed Telegram composition may consume Backspace");
    assert_true(
        vn_ime::CanConsumeCommitUndoBackspace(false, true, true, true, false),
        "Verified Telegram boundary removal may consume Backspace");
    assert_true(
        vn_ime::CanConsumeCommitUndoBackspace(false, true, true, false, true),
        "Verified Telegram native replay may consume Backspace");
    assert_true(
        !vn_ime::CanConsumeCommitUndoBackspace(false, true, true, false, false),
        "Telegram trailing-space failure cannot consume without handling boundary");
    assert_true(
        vn_ime::CanConsumeCommitUndoBackspace(false, true, false, false, false),
        "Verified no-boundary rollback still protects final character");

    {
        const std::wstring text = L"abc vi\u1EBFt ";
        auto span = vn_ime::FindVerifiedTextBeforeCaretWithOptionalTrailingSpace(
            text, text.length(), L"vi\u1EBFt");
        assert_true(span.has_value() && span->has_trailing_space,
                    "Wide span recognizes display plus trailing Space");
        assert_true(span && span->start == 4 && span->end == text.length(),
                    "Wide trailing Space span uses UTF-16 offsets");
    }
    {
        const std::wstring text = L"abc github ";
        auto span = vn_ime::FindVerifiedTextBeforeCaretWithOptionalTrailingSpace(
            text, text.length(), L"github");
        assert_true(span.has_value() && span->has_trailing_space,
                    "Wide span recognizes unchanged English word plus trailing Space");
        assert_true(span && span->start == 4 && span->end == text.length(),
                    "Wide English trailing Space span bounds");
    }
    {
        const std::wstring text = L"abc vi\u1EC7n ";
        auto span = vn_ime::FindVerifiedTextBeforeCaretWithOptionalTrailingSpace(
            text, text.length(), L"vi\u1EBFt");
        assert_true(!span.has_value(), "Wide span rejects changed text before caret");
    }
    {
        const std::wstring text = L"abc vi\u1EBFt ";
        auto span = vn_ime::FindVerifiedTextBeforeCaretWithOptionalTrailingSpace(
            text, 7, L"vi\u1EBFt");
        assert_true(!span.has_value(), "Wide span rejects a caret at the wrong offset");
    }
    {
        const std::string text = to_utf8(L"abc vi\u1EBFt ");
        const std::string display = to_utf8(L"vi\u1EBFt");
        auto span = vn_ime::FindVerifiedBytesBeforeCaretWithOptionalTrailingSpace(
            text, text.length(), display);
        const size_t expected_start = text.length() - display.length() - 1;
        assert_true(span.has_value() && span->has_trailing_space,
                    "UTF-8 span recognizes Vietnamese display plus trailing Space");
        assert_true(span && span->start == expected_start && span->end == text.length(),
                    "UTF-8 trailing Space span uses byte offsets");
    }
    {
        const std::string text = "abc github ";
        auto span = vn_ime::FindVerifiedBytesBeforeCaretWithOptionalTrailingSpace(
            text, text.length(), "github");
        assert_true(span.has_value() && span->has_trailing_space,
                    "UTF-8 span recognizes raw-equal-display English word plus trailing Space");
        assert_true(span && span->start == 4 && span->end == text.length(),
                    "UTF-8 raw-equal-display trailing Space span bounds");
    }
    {
        const std::wstring text = L"abc vi\u1EBFt";
        auto span = vn_ime::FindVerifiedTextBeforeCaretWithOptionalTrailingSpace(
            text, text.length(), L"vi\u1EBFt");
        assert_true(span.has_value() && !span->has_trailing_space,
                    "Wide optional span accepts exact display without trailing Space");
    }
    {
        const std::string text = "abc github";
        auto span = vn_ime::FindVerifiedBytesBeforeCaretWithOptionalTrailingSpace(
            text, text.length(), "github");
        assert_true(span.has_value() && !span->has_trailing_space,
                    "UTF-8 optional span accepts raw-equal-display without trailing Space");
    }
    {
        const std::string text = to_utf8(L"abc vi\u1EC7n ");
        const std::string display = to_utf8(L"vi\u1EBFt");
        auto span = vn_ime::FindVerifiedBytesBeforeCaretWithOptionalTrailingSpace(
            text, text.length(), display);
        assert_true(!span.has_value(), "UTF-8 span rejects changed text before caret");
    }
}

void test_secure_clear_commit_undo_entry() {
    std::cout << "\nRunning test_secure_clear_commit_undo_entry..." << std::endl;

    vn_ime::CommitUndoEntry entry;
    entry.raw_keys = L"vies";
    entry.display_text = L"viết";
    entry.method = InputMethod::VNI;
    entry.transform_kind =
        vn_ime::CommitUndoEntry::TransformKind::SpellerCorrection;
    entry.selection_generation = 42;
    entry.committed_tick = 1234;
    entry.hwnd = reinterpret_cast<HWND>(0x1234);
    entry.expected_caret_offset = 7;
    entry.is_tsf = true;
    entry.committed_with_ascii_space = true;

    vn_ime::SecureClearCommitUndoEntry(entry);

    assert_true(entry.raw_keys.empty(), "Commit undo raw keys cleared");
    assert_true(entry.display_text.empty(), "Commit undo display text cleared");
    assert_true(entry.method == InputMethod::Telex, "Commit undo method reset");
    assert_true(entry.transform_kind ==
                    vn_ime::CommitUndoEntry::TransformKind::None,
                "Commit undo transform kind reset");
    assert_true(entry.selection_generation == 0, "Commit undo selection generation reset");
    assert_true(entry.committed_tick == 0, "Commit undo tick reset");
    assert_true(entry.hwnd == nullptr, "Commit undo hwnd reset");
    assert_true(entry.expected_caret_offset == 0, "Commit undo caret offset reset");
    assert_true(!entry.is_tsf, "Commit undo TSF flag reset");
    assert_true(!entry.committed_with_ascii_space,
                "Commit undo committed-Space metadata reset");
}

void test_commit_transform_caret_policy() {
    std::cout << "\nRunning test_commit_transform_caret_policy..." << std::endl;

    assert_true(
        vn_ime::ShouldMoveCommitCaretToCompositionEnd(
            vn_ime::CommitCaretPolicy::MoveToCompositionEnd),
        "Keyboard commit keeps explicit move-to-end caret policy");
    assert_true(
        !vn_ime::ShouldMoveCommitCaretToCompositionEnd(
            vn_ime::CommitCaretPolicy::PreserveHostSelection),
        "Mouse or selection commit keeps explicit preserve policy");
    assert_true(
        !vn_ime::NeedsAutoCapitalizeRewrite(L'C', L'C'),
        "Already-uppercase first character does not rewrite composition text");
    assert_true(
        vn_ime::NeedsAutoCapitalizeRewrite(L'c', L'C'),
        "Lowercase first character still requests auto-cap rewrite");
}

void test_auto_capitalize_typed_context() {
    std::cout << "\nRunning test_auto_capitalize_typed_context..." << std::endl;

    using vn_ime::auto_capitalize::HostProbe;
    using vn_ime::auto_capitalize::TypedContext;
    using vn_ime::auto_capitalize::TypedContextTracker;

    // The whole point: a host that answers nothing must not silence the
    // feature, and a host that answers "no" must not be overruled.
    assert_true(
        vn_ime::auto_capitalize::ShouldAutoCapitalize(
            HostProbe::SentenceStart, false, false),
        "Host text ending a sentence capitalizes on its own");
    assert_true(
        vn_ime::auto_capitalize::ShouldAutoCapitalize(
            HostProbe::Unknown, false, true),
        "Silent host lets the typed-key fallback capitalize");
    // An IMM32-bridge host can hand back the tail of the previous composition
    // instead of failing the read, and that stale text reads as mid-sentence.
    // It must not veto the one source that watched the boundary being typed.
    assert_true(
        vn_ime::auto_capitalize::ShouldAutoCapitalize(
            HostProbe::NotSentenceStart, false, true),
        "Stale host text does not veto the typed-key fallback");
    assert_true(
        !vn_ime::auto_capitalize::ShouldAutoCapitalize(
            HostProbe::NotSentenceStart, false, false),
        "Mid-sentence host text with no other evidence leaves the key alone");
    assert_true(
        !vn_ime::auto_capitalize::ShouldAutoCapitalize(
            HostProbe::Unknown, false, false),
        "Silent host with no typed evidence leaves the key alone");
    assert_true(
        vn_ime::auto_capitalize::ShouldAutoCapitalize(
            HostProbe::Unknown, true, false),
        "Focused-control fallback still answers for Scintilla hosts");

    auto type = [](TypedContextTracker& tracker, std::wstring_view text) {
        for (wchar_t ch : text) {
            tracker.ObserveCharacter(ch);
        }
    };
    // The tracker is fed on key-down and asked about that same key later in the
    // edit session, so the last character typed is the one being decided.
    auto capitalizes_last_key = [&type](std::wstring_view typed) {
        TypedContextTracker tracker;
        type(tracker, typed);
        return tracker.StartsSentence();
    };

    TypedContextTracker fresh;
    assert_true(!fresh.StartsSentence(),
                "A fresh tracker knows nothing and stays silent");

    TypedContextTracker sentence;
    type(sentence, L"xin chao. ");
    assert_true(sentence.state() == TypedContext::SentenceStart,
                "Period plus space is a sentence start");
    sentence.ObserveCharacter(L'a');
    assert_true(sentence.StartsSentence(),
                "The key after the space is the one that gets capitalized");
    assert_true(sentence.state() == TypedContext::NotSentenceStart,
                "A letter clears the sentence-start state");
    sentence.ObserveCharacter(L'n');
    assert_true(!sentence.StartsSentence(),
                "The next key after the capitalized one is ordinary text");

    assert_true(capitalizes_last_key(L"roi!  a"),
                "Repeated spaces after sentence punctuation still start one");
    assert_true(capitalizes_last_key(L"the nao? a"),
                "A question mark ends a sentence");
    assert_true(!capitalizes_last_key(L"1.5"),
                "A period with no space after it is not a sentence boundary");
    assert_true(!capitalizes_last_key(L"vay, a"),
                "A comma does not end a sentence");
    // Enter reaches the tracker as a caret jump, not as this character: in
    // Telegram it sends the message. The branch is what a newline inside the
    // text the host does hand back means, and is kept consistent with it.
    assert_true(capitalizes_last_key(L"xong.\na"),
                "A newline counts as the whitespace after sentence punctuation");

    // The regression that made the whole fallback useless in Telegram: the
    // letter after ". " was fed twice, once per key sink, and the second
    // observation had already moved past the sentence start by the time the
    // edit session asked.
    vn_ime::KeySinkDeduplicator sinks;
    TypedContextTracker both_sinks;
    type(both_sinks, L"chao. ");
    for (bool from_test_sink : {true, false}) {
        if (sinks.ShouldObserve(0x41, from_test_sink)) {
            both_sinks.ObserveCharacter(L'a');
        }
    }
    assert_true(both_sinks.StartsSentence(),
                "A key seen by both sinks is counted once and stays a start");

    vn_ime::KeySinkDeduplicator repeat_sinks;
    assert_true(repeat_sinks.ShouldObserve(0xBE, true),
                "The test sink always observes");
    assert_true(!repeat_sinks.ShouldObserve(0xBE, false),
                "The key sink skips the keystroke the test sink already fed");
    assert_true(repeat_sinks.ShouldObserve(0xBE, false),
                "A genuine repeat of the same key is observed again");
    assert_true(repeat_sinks.ShouldObserve(0x41, false),
                "A host that skips the test sink still feeds every key");

    TypedContextTracker jumped;
    type(jumped, L"xong. ");
    jumped.ObserveCaretJump();
    jumped.ObserveCharacter(L'a');
    assert_true(!jumped.StartsSentence(),
                "A click or arrow key drops the tracked sentence boundary");

    TypedContextTracker leading_space;
    type(leading_space, L"  ");
    assert_true(leading_space.state() == TypedContext::Unknown,
                "Whitespace alone never invents a sentence boundary");
    leading_space.ObserveCharacter(L'a');
    assert_true(!leading_space.StartsSentence(),
                "The first word typed after a caret jump is left alone");
}

void test_direct_apps_list_round_trip() {
    std::cout << "\nRunning test_direct_apps_list_round_trip..." << std::endl;

    // The settings window offers "app.exe:sendkey" and the IME understands it,
    // but the list normalizer knew only inline and commit and quietly rewrote
    // everything else - so the mode could be typed in and never took effect.
    const auto normalized = vn_ime::NormalizeDirectAppsList(
        {L"Photoshop.exe:sendkey", L"tool.exe:commit", L"plain.exe",
         L"other.exe:nonsense"});

    assert_true(normalized.size() == 4, "Every listed process survives");
    assert_true(normalized[0] == L"photoshop.exe:sendkey",
                "sendkey survives being written back out");
    assert_true(normalized[1] == L"tool.exe:commit", "commit survives");
    assert_true(normalized[2] == L"plain.exe:inline",
                "A bare process name means inline");
    assert_true(normalized[3] == L"other.exe:inline",
                "An unknown mode still falls back to inline");

    // What the settings window saves has to mean the same thing when the IME
    // parses it back.
    for (const auto& line : normalized) {
        const vn_ime::DirectAppEntry parsed = vn_ime::ParseDirectAppEntry(line);
        assert_true(
            line == parsed.process_name + L":" +
                    vn_ime::DirectAppModeName(parsed.mode),
            "A normalized line parses back to itself");
    }

    const auto deduped = vn_ime::NormalizeDirectAppsList(
        {L"app.exe:sendkey", L"APP.EXE:commit"});
    assert_true(deduped.size() == 1 && deduped[0] == L"app.exe:sendkey",
                "The first rule for a process wins, case-insensitively");
}

void test_excel_cell_start_accounting() {
    std::cout << "\nRunning test_excel_cell_start_accounting..." << std::endl;

    // Excel never reports what a cell holds, so '=' opening a formula rests
    // entirely on this count. Displayed characters, not keystrokes: five VNI
    // keys make three characters, and three Backspaces are what erase them.
    auto type_key = [](size_t committed, size_t composing, bool composition_key) {
        return AdvanceExcelCellChars(committed, composing, false, true, composition_key);
    };
    auto backspace = [](size_t committed, size_t composing) {
        return AdvanceExcelCellChars(committed, composing, true, false, false);
    };

    assert_true(IsExcelCaretAtCellStart(0, 0),
                "An untouched cell has the caret at its start");
    assert_true(!IsExcelCaretAtCellStart(0, 1),
                "A word still being composed keeps the caret off the start");
    assert_true(!IsExcelCaretAtCellStart(3, 0),
                "Committed cell text keeps the caret off the start");

    assert_true(type_key(0, 0, true) == 0,
                "A composition key is counted by the word, not by the cell");
    assert_true(type_key(0, 3, false) == 4,
                "A non-composition key commits the word and adds itself");
    assert_true(backspace(0, 3) == 0,
                "Backspace is taken by the live word first");
    assert_true(backspace(2, 0) == 1,
                "Backspace eats committed cell text once no word is live");
    assert_true(backspace(0, 0) == 0,
                "Backspace on an empty cell cannot count below zero");

    // The reported regression: type a word, erase it, and '=' has to open a
    // formula again. "Do65c" is five keys, "Độc" is three characters, and the
    // count has to come back to zero after exactly three Backspaces.
    size_t cell = 0;
    size_t composing = 0;
    for (bool composition_key : {true, true, true, true, true}) {
        cell = type_key(cell, composing, composition_key);
    }
    composing = 3;  // the engine now displays "Độc"
    cell = type_key(cell, composing, false);  // Space commits it
    composing = 0;
    assert_true(cell == 4, "A committed word plus its space is four characters");
    assert_true(!IsExcelCaretAtCellStart(cell, composing),
                "The cell is not at its start while that text is there");
    for (int i = 0; i < 4; ++i) {
        cell = backspace(cell, composing);
    }
    assert_true(IsExcelCaretAtCellStart(cell, composing),
                "Erasing the cell puts the caret back at the start for '='");
}

void test_excel_host_types_first_char() {
    std::cout << "\nRunning test_excel_host_types_first_char..." << std::endl;

    // Composing the first character of a cell means Excel moves it into the
    // in-cell editor on its own schedule, and a correction sent afterwards
    // lands either side of that move at random - the doubled first letter.
    // Excel is given that one keystroke instead.
    auto hand_over = [](bool composition_key, bool has_composition,
                        bool in_formula, bool has_prefix, bool editor_open,
                        size_t cell_chars) {
        return ShouldExcelHostTypeFirstChar(composition_key, has_composition,
                                            in_formula, has_prefix, editor_open,
                                            cell_chars);
    };

    assert_true(hand_over(true, false, false, false, false, 0),
                "The first composition key of an untouched cell goes to Excel");
    assert_true(!hand_over(false, false, false, false, false, 0),
                "A key that cannot start a word is not worth handing over");
    assert_true(!hand_over(true, true, false, false, false, 0),
                "A live composition already owns the cell editor");
    assert_true(!hand_over(true, false, true, false, false, 0),
                "Inside a formula the composition is already established");
    assert_true(!hand_over(true, false, false, false, false, 3),
                "Text in the cell means the editor is already open");

    // Exactly one character is ever handed over: the second key takes the word
    // back rather than giving Excel another character to hold.
    assert_true(!hand_over(true, false, false, true, false, 0),
                "Only the first character of a cell is handed to the host");

    // Emptying a cell in place leaves the editor open and the count at zero.
    // There is no document switch left to survive, so the hand-over - and the
    // AutoComplete suggestion it invites - is not worth its risk.
    assert_true(!hand_over(true, false, false, false, true, 0),
                "An open cell editor keeps the first character in-house");

    // Office's font box suggests a font as it is typed into, from text it
    // holds itself. Keys spelled as typed go to it; the first one that changes
    // the word takes it back. "tim" gave "Ttim" when a lone Backspace took the
    // suggestion instead of the "t".
    using vn_ime::core::CompletingBoxKey;
    using vn_ime::core::DecideCompletingBoxKey;
    assert_true(DecideCompletingBoxKey(true, false, 0, 64, true) ==
                    CompletingBoxKey::HostTypes,
                "The first letter of a word goes to the box so it can suggest");
    assert_true(DecideCompletingBoxKey(true, false, 2, 64, true) ==
                    CompletingBoxKey::HostTypes,
                "So does every letter after it while the word is spelled by its keys");
    assert_true(DecideCompletingBoxKey(true, false, 2, 64, false) ==
                    CompletingBoxKey::TakeOver,
                "A mark or tone takes the word back from the box");
    assert_true(DecideCompletingBoxKey(true, false, 0, 64, false) ==
                    CompletingBoxKey::Ordinary,
                "A word that changes on its first key has nothing to take back");
    assert_true(DecideCompletingBoxKey(true, false, 64, 64, true) ==
                    CompletingBoxKey::Ordinary,
                "A word past the limit is left to the host as typed");
    assert_true(DecideCompletingBoxKey(false, false, 2, 64, true) ==
                    CompletingBoxKey::Ordinary &&
                    DecideCompletingBoxKey(true, true, 0, 64, true) ==
                    CompletingBoxKey::Ordinary,
                "Neither a key that cannot be in a word nor an open composition is handed over");
}

void test_dialog_vertical_fit_policy() {
    std::cout << "\nRunning test_dialog_vertical_fit_policy..." << std::endl;

    assert_true(
        vn_ime::ShouldKeepDialogTemplateChildVisible(false, true),
        "Visible template child remains visible before parent is shown");
    assert_true(
        !vn_ime::ShouldKeepDialogTemplateChildVisible(false, false),
        "Explicitly hidden template child remains hidden");
    assert_true(
        vn_ime::ShouldKeepDialogTemplateChildVisible(true, false),
        "Footer remains visible regardless of parent visibility state");

    const auto full = vn_ime::ComputeDialogVerticalFit(900, 840, 900);
    assert_true(!full.needs_scroll && full.footer_top == 840 &&
                    full.max_scroll == 0,
                "Full-height dialog keeps footer and needs no scroll");

    const auto dpi_125 = vn_ime::ComputeDialogVerticalFit(1125, 1050, 900);
    assert_true(dpi_125.needs_scroll && dpi_125.footer_top == 825 &&
                    dpi_125.max_scroll == 225,
                "125 percent constrained work area pins footer and scrolls content");

    const auto dpi_150 = vn_ime::ComputeDialogVerticalFit(1350, 1260, 900);
    assert_true(dpi_150.needs_scroll && dpi_150.footer_top == 810 &&
                    dpi_150.max_scroll == 450,
                "150 percent constrained work area pins footer and scrolls content");
}

void test_smart_undo_metadata_gate_and_transaction() {
    std::cout << "\nRunning test_smart_undo_metadata_gate_and_transaction..." << std::endl;

    auto make_entry = [](vn_ime::CommitUndoEntry::TransformKind kind) {
        vn_ime::CommitUndoEntry entry;
        entry.raw_keys = L"vies";
        entry.display_text = L"vi\u1EBFt";
        entry.transform_kind = kind;
        entry.committed_tick = 1000;
        entry.committed_with_ascii_space = true;
        return entry;
    };

    auto corrected = make_entry(
        vn_ime::CommitUndoEntry::TransformKind::SpellerCorrection);
    const auto routes = [&](const vn_ime::CommitUndoEntry& entry,
                            bool enabled = true,
                            ULONGLONG now = 11000,
                            bool active = false,
                            bool no_modifier = true,
                            bool focus = true,
                            bool context = true,
                            bool selection = true,
                            bool secure = false,
                            bool host = true) {
        return vn_ime::ShouldRouteSmartUndoBackspace(
            entry, enabled, now, active, no_modifier, focus, context,
            selection, secure, host);
    };

    assert_true(routes(corrected),
                "Actual correction plus Space routes Smart Undo");
    assert_true(!routes(corrected, false),
                "Disabled option gates only Smart Undo route");
    assert_true(vn_ime::ShouldRouteCommitUndoBackspace(
                    corrected, 11000, false, true, true, true),
                "Disabled Smart Undo policy does not alter existing resume gate");
    assert_true(!routes(corrected, true, 11001),
                "Smart Undo rejects timeout");
    assert_true(!routes(corrected, true, 11000, true),
                "Smart Undo rejects active composition");
    assert_true(!routes(corrected, true, 11000, false, false),
                "Smart Undo rejects a modifier chord");
    assert_true(!routes(corrected, true, 11000, false, true, false),
                "Smart Undo rejects focus mismatch");
    assert_true(!routes(corrected, true, 11000, false, true, true, false),
                "Smart Undo rejects context mismatch");
    assert_true(!routes(corrected, true, 11000, false, true, true, true, false),
                "Smart Undo rejects non-empty or moved selection");
    assert_true(!routes(corrected, true, 11000, false, true, true, true, true, true),
                "Smart Undo rejects secure input");
    assert_true(!routes(corrected, true, 11000, false, true, true, true, false, false),
                "Smart Undo rejects unsupported host");
    assert_true(vn_ime::ShouldInvalidateCommitUndoOnTestKeyDown(
                    L'A', false, false, false),
                "Intervening real key invalidates commit undo");

    auto unchanged = make_entry(
        vn_ime::CommitUndoEntry::TransformKind::None);
    assert_true(!routes(unchanged),
                "Normal conversion and reconversion metadata do not route Smart Undo");
    unchanged.transform_kind =
        vn_ime::CommitUndoEntry::TransformKind::SpellerCorrection;
    unchanged.raw_keys = unchanged.display_text;
    assert_true(!routes(unchanged),
                "Raw-equal-display entry does not route Smart Undo");
    corrected.committed_with_ascii_space = false;
    assert_true(!routes(corrected),
                "Non-Space commit fails closed for Smart Undo");
    corrected.committed_with_ascii_space = true;

    auto shorthand = make_entry(
        vn_ime::CommitUndoEntry::TransformKind::ShorthandExpansion);
    shorthand.raw_keys = L"vn";
    shorthand.display_text = L"Vi\u1EC7t Nam";
    assert_true(routes(shorthand),
                "Shorthand expansion plus Space routes Smart Undo");
    std::wstring shorthand_text = L"abc Vi\u1EC7t Nam ";
    const auto shorthand_span =
        vn_ime::FindVerifiedSmartUndoTextBeforeCaret(
            shorthand_text, shorthand_text.length(), shorthand);
    if (shorthand_span) {
        shorthand_text.replace(
            shorthand_span->start,
            shorthand_span->end - shorthand_span->start,
            shorthand.raw_keys);
    }
    assert_eq(shorthand_text, L"abc vn",
              "Smart Undo restores shorthand shortcut and removes Space");

    auto segmented = make_entry(
        vn_ime::CommitUndoEntry::TransformKind::WordSegmentation);
    segmented.raw_keys = L"tuttat1";
    segmented.display_text = L"t\u00FAt t\u00E1t";
    assert_true(routes(segmented),
                "Word segmentation plus Space routes Smart Undo");
    std::wstring segmented_text = L"abc t\u00FAt t\u00E1t ";
    const auto segmented_span =
        vn_ime::FindVerifiedSmartUndoTextBeforeCaret(
            segmented_text, segmented_text.length(), segmented);
    assert_true(
        segmented_span.has_value() &&
            segmented_span->has_trailing_space,
        "Smart Undo verifies multiword UTF-16 display plus Space");
    if (segmented_span) {
        segmented_text.replace(
            segmented_span->start,
            segmented_span->end - segmented_span->start,
            segmented.raw_keys);
    }
    assert_eq(segmented_text, L"abc tuttat1",
              "Smart Undo restores segmented VNI raw and removes Space");

    segmented.raw_keys = L"tuttats";
    const std::string segmented_display_utf8 =
        to_utf8(segmented.display_text);
    const std::string segmented_bytes =
        to_utf8(L"abc t\u00FAt t\u00E1t ");
    const auto segmented_byte_span =
        vn_ime::FindVerifiedSmartUndoBytesBeforeCaret(
            segmented_bytes, segmented_bytes.length(),
            segmented_display_utf8, segmented);
    assert_true(
        segmented_byte_span.has_value() &&
            segmented_byte_span->has_trailing_space &&
            segmented_byte_span->end == segmented_bytes.length(),
        "Scintilla UTF-8 Smart Undo span covers segmented text and Space");

    std::wstring text = L"abc vi\u1EBFt ";
    const auto span = vn_ime::FindVerifiedSmartUndoTextBeforeCaret(
        text, text.length(), corrected);
    assert_true(span.has_value() && span->has_trailing_space,
                "Smart Undo verifies corrected Unicode text and trailing Space");
    if (span) {
        text.replace(span->start, span->end - span->start,
                     corrected.raw_keys);
    }
    assert_eq(text, L"abc vies",
              "Smart Undo transaction restores literal raw and removes Space");

    const std::string display_utf8 = to_utf8(corrected.display_text);
    const std::string bytes = to_utf8(L"abc vi\u1EBFt ");
    const auto byte_span = vn_ime::FindVerifiedSmartUndoBytesBeforeCaret(
        bytes, bytes.length(), display_utf8, corrected);
    assert_true(byte_span.has_value() && byte_span->has_trailing_space,
                "Smart Undo verifies Scintilla UTF-8 span");

    vn_ime::SecureClearCommitUndoEntry(corrected);
    assert_true(!routes(corrected),
                "Consumed Smart Undo entry cannot route a second Backspace");

    for (const CorrectionLevel level : {
             CorrectionLevel::Normal,
             CorrectionLevel::Advanced,
             CorrectionLevel::Experimental}) {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(level);
        type_string(engine, level == CorrectionLevel::Normal
                                ? L"vies"
                                : L"dduowgnf");
        const EngineDisplayResult result = engine.GetDisplayResult();
        assert_true(result.HasSpellerCorrection() &&
                        result.correction_high_confidence,
                    "Enabled correction level reports Smart Undo metadata");
    }

    Engine correction_off(InputMethod::Telex);
    correction_off.SetCorrectionLevel(CorrectionLevel::Off);
    type_string(correction_off, L"vies");
    assert_true(!correction_off.GetDisplayResult().HasSpellerCorrection(),
                "Correction Off does not report Smart Undo metadata");

    Engine telex_conversion(InputMethod::Telex);
    type_string(telex_conversion, L"tees");
    assert_true(!telex_conversion.GetDisplayResult().HasSpellerCorrection(),
                "Normal Telex tone conversion is not a Smart Undo correction");

    Engine capitalization_only(InputMethod::Telex);
    type_string(capitalization_only, L"tees");
    assert_true(capitalization_only.UpdateCasingFromHost(L"T\u1EBF") &&
                    !capitalization_only.GetDisplayResult().HasSpellerCorrection(),
                "Host capitalization alone is not a Smart Undo correction");

    Engine vni_conversion(InputMethod::VNI);
    type_string(vni_conversion, L"te1");
    assert_true(!vni_conversion.GetDisplayResult().HasSpellerCorrection(),
                "Normal VNI tone conversion is not a Smart Undo correction");
}

void test_direct_inline_restore_span_verification() {
    std::cout << "\nRunning test_direct_inline_restore_span_verification..." << std::endl;

    {
        auto span = vn_ime::FindVerifiedTextBeforeCaret(L"abc viết", 8, L"viết");
        assert_true(span.has_value(), "Direct restore verifies matching wide text");
        assert_true(span && span->start == 4 && span->end == 8, "Direct restore wide span bounds");
    }
    {
        auto span = vn_ime::FindVerifiedTextBeforeCaret(L"abc viện", 8, L"viết");
        assert_true(!span.has_value(), "Direct restore rejects changed wide text");
    }
    {
        auto span = vn_ime::FindVerifiedTextBeforeCaret(L"abc viết", 3, L"viết");
        assert_true(!span.has_value(), "Direct restore rejects caret before display");
    }
    {
        const std::string text = to_utf8(L"abc viết");
        const std::string display = to_utf8(L"viết");
        auto span = vn_ime::FindVerifiedBytesBeforeCaret(text, text.length(), display);
        assert_true(span.has_value(), "Direct restore verifies matching UTF-8 text");
        assert_true(span && span->start == text.length() - display.length() && span->end == text.length(),
                    "Direct restore UTF-8 span bounds");
    }
    {
        const std::string text = to_utf8(L"abc viện");
        const std::string display = to_utf8(L"viết");
        auto span = vn_ime::FindVerifiedBytesBeforeCaret(text, text.length(), display);
        assert_true(!span.has_value(), "Direct restore rejects changed UTF-8 text");
    }
    {
        const std::wstring text = L"prefix tuttat1";
        const auto span = vn_ime::FindVerifiedTextBeforeCaret(
            text, text.length(), L"tuttat1");
        assert_true(
            span && span->start == 7 && span->end == text.length(),
            "Direct segmentation rewrite verifies exact UTF-16 host span");
        assert_true(
            !vn_ime::FindVerifiedTextBeforeCaret(
                L"prefix tuttat2", 14, L"tuttat1"),
            "Direct segmentation rewrite rejects UTF-16 host mismatch");
        assert_true(
            !vn_ime::FindVerifiedTextBeforeCaret(
                text, 5, L"tuttat1"),
            "Direct segmentation rewrite rejects insufficient UTF-16 caret");
    }
    {
        const std::string text = to_utf8(L"prefix tút tát");
        const std::string display = to_utf8(L"tút tát");
        const auto span = vn_ime::FindVerifiedBytesBeforeCaret(
            text, text.length(), display);
        assert_true(
            span && span->start == text.length() - display.length() &&
                span->end == text.length(),
            "Direct segmentation rewrite verifies exact UTF-8 byte span");
        assert_true(
            !vn_ime::FindVerifiedBytesBeforeCaret(
                text, display.length() - 1, display),
            "Direct segmentation rewrite rejects insufficient UTF-8 caret");
    }
}

void test_engine_correction_level_runtime() {
    std::cout << "\nRunning test_engine_correction_level_runtime..." << std::endl;

    {
        Engine engine(InputMethod::Telex);
        type_string(engine, L"tuaaf");
        assert_true(engine.GetDisplayString() != L"tuần", "Default Normal does not apply Advanced missing-final correction");
        assert_true(engine.GetCorrectionLevel() == CorrectionLevel::Normal, "Engine default correction level is Normal");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Advanced);
        type_string(engine, L"tuaaf");
        assert_eq(engine.GetDisplayString(), L"tuần", "Advanced runtime corrects tuaaf -> tuần");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Advanced);
        type_string(engine, L"dduowgnf");
        assert_eq(engine.GetDisplayString(), L"đường", "Advanced runtime corrects dduowgnf -> đường");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Experimental);
        type_string(engine, L"thuyeet");
        assert_eq(engine.GetDisplayString(), L"thuyết", "Experimental keeps the Advanced correction for thuyeet");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Off);
        type_string(engine, L"vies");
        assert_eq(engine.GetDisplayString(), L"víe", "Off disables Normal correction");
        assert_true(!engine.GetAutoCorrect(), "Off disables auto-correct compatibility getter");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetAutoCorrect(false);
        assert_true(engine.GetCorrectionLevel() == CorrectionLevel::Off, "SetAutoCorrect(false) maps to Off");
        engine.SetAutoCorrect(true);
        assert_true(engine.GetCorrectionLevel() == CorrectionLevel::Normal, "SetAutoCorrect(true) restores Normal from Off");
    }
}

void test_vietnamese_syllable_validity() {
    std::cout << "\nRunning test_vietnamese_syllable_validity..." << std::endl;

    using vn_ime::core::rules::SyllableValidity;
    using vn_ime::core::rules::ValidateVietnameseSyllable;

    // Test ValidPrefix (consonants only)
    assert_true(ValidateVietnameseSyllable(L"h") == SyllableValidity::ValidPrefix, "h is a valid prefix");
    assert_true(ValidateVietnameseSyllable(L"th") == SyllableValidity::ValidPrefix, "th is a valid prefix");
    assert_true(ValidateVietnameseSyllable(L"tr") == SyllableValidity::ValidPrefix, "tr is a valid prefix");
    assert_true(ValidateVietnameseSyllable(L"ngh") == SyllableValidity::ValidPrefix, "ngh is a valid prefix");

    // Test ValidPrefix (in-progress vowels)
    assert_true(ValidateVietnameseSyllable(L"viet") == SyllableValidity::ValidPrefix, "viet lacks tone for stop consonant");
    assert_true(ValidateVietnameseSyllable(L"duoc") == SyllableValidity::ValidPrefix, "duoc lacks tone for stop consonant");
    assert_true(ValidateVietnameseSyllable(L"tuye") == SyllableValidity::ValidPrefix, "tuye is in-progress vowel");
    assert_true(ValidateVietnameseSyllable(L"uo") == SyllableValidity::ValidPrefix, "uo is in-progress vowel");

    // Test Valid
    assert_true(ValidateVietnameseSyllable(L"viết") == SyllableValidity::Valid, "viết is a complete syllable");
    assert_true(ValidateVietnameseSyllable(L"được") == SyllableValidity::Valid, "được is a complete syllable");
    assert_true(ValidateVietnameseSyllable(L"anh") == SyllableValidity::Valid, "anh is a complete syllable");
    assert_true(ValidateVietnameseSyllable(L"hoàng") == SyllableValidity::Valid, "hoàng is a complete syllable");
    assert_true(ValidateVietnameseSyllable(L"a") == SyllableValidity::Valid, "a is a complete syllable");

    // Test dictionary presence for newly added dialect & loan words
    assert_true(speller::IsInDictionary(L"nợn"), "nợn is in dictionary");
    assert_true(speller::IsInDictionary(L"hửm"), "hửm is in dictionary");
    assert_true(speller::IsInDictionary(L"trùi"), "trùi is in dictionary");
    assert_true(speller::IsInDictionary(L"zin"), "zin is in dictionary");
    assert_true(speller::IsInDictionary(L"díp"), "díp is in dictionary");
    assert_true(speller::IsInDictionary(L"moay"), "moay is in dictionary");
    assert_true(speller::IsInDictionary(L"píp"), "píp is in dictionary");
    assert_true(speller::IsInDictionary(L"uầy"), "uầy is in dictionary");

    // Test Invalid
    assert_true(ValidateVietnameseSyllable(L"ănh") == SyllableValidity::Invalid, "ănh is invalid phonotactically");
    assert_true(ValidateVietnameseSyllable(L"github") == SyllableValidity::Invalid, "github is not Vietnamese");
    assert_true(ValidateVietnameseSyllable(L"qtr") == SyllableValidity::Invalid, "qtr is not Vietnamese");
    assert_true(ValidateVietnameseSyllable(L"") == SyllableValidity::Invalid, "empty is invalid");
}

void test_speller_ex_candidates() {
    std::cout << "\nRunning test_speller_ex_candidates..." << std::endl;

    using namespace vn_ime::core::speller;

    {
        vn_ime::core::Engine engine(InputMethod::Telex);
        engine.ProcessKey(L'c');
        engine.ProcessKey(L'o');
        engine.ProcessKey(L'd');
        engine.ProcessKey(L'e');
        CorrectionResult resN = CorrectWordEx(engine.GetDisplayString(), L"code", CorrectionLevel::Normal, InputMethod::Telex);
        CorrectionResult resA = CorrectWordEx(engine.GetDisplayString(), L"code", CorrectionLevel::Advanced, InputMethod::Telex);
        CorrectionResult resE = CorrectWordEx(engine.GetDisplayString(), L"code", CorrectionLevel::Experimental, InputMethod::Telex);
        assert_true(!resN.changed && resN.word == L"code", "code unchanged under Normal");
        assert_true(!resE.changed && resE.word == L"code", "code unchanged under Experimental");
    }

    // Free typing: joined names. Telex's late modifier placement searches back
    // through the word, which in a run with no spaces lets the next syllable's
    // letter rewrite an earlier one.
    {
        auto typed = [](const wchar_t* raw, InputMethod method, bool free_typing,
                        CorrectionLevel level = CorrectionLevel::Experimental) {
            Engine engine;
            engine.SetInputMethod(method);
            engine.SetCorrectionLevel(level);
            engine.SetFreeTyping(free_typing);
            engine.Clear();
            for (const wchar_t* p = raw; *p; ++p) {
                engine.ProcessKey(*p);
            }
            return engine.GetDisplayString();
        };

        // The case the mode exists for. "đaminh" is two syllables, so it is
        // never a valid Vietnamese word and the bilingual fallback hands back
        // the raw keys instead.
        assert_true(typed(L"ddaminh", InputMethod::Telex, false) == L"ddaminh",
                    "Telex ddaminh falls back to raw keys without free typing");
        assert_true(typed(L"ddaminh", InputMethod::Telex, true) == L"đaminh",
                    "Telex ddaminh gives đaminh in free typing");
        assert_true(typed(L"DDaminh", InputMethod::Telex, true) == L"Đaminh",
                    "Telex DDaminh keeps its capital in free typing");
        assert_true(typed(L"d9aminh", InputMethod::VNI, true) == L"đaminh",
                    "VNI d9aminh gives đaminh in free typing");

        // The reach-back that free typing gives up. Without spaces the second
        // "a" used to rewrite the first into "â".
        assert_true(typed(L"thanhtam", InputMethod::Telex, true) == L"thanhtam",
                    "Telex thanhtam is left alone in free typing");
        assert_true(typed(L"nguyenvanan", InputMethod::Telex, true) == L"nguyenvanan",
                    "Telex nguyenvanan is left alone in free typing");

        // A tone belongs to the syllable being typed, not to the run. Handed
        // the whole of "đaminh", ApplyTone answers for the first vowel it can
        // justify and marks the "a"; handed the last syllable it marks the "i".
        assert_true(typed(L"ddaminhf", InputMethod::Telex, true) == L"đamình",
                    "Telex ddaminhf puts the tone on the last syllable");
        assert_true(typed(L"d9aminh2", InputMethod::VNI, true) == L"đamình",
                    "VNI d9aminh2 puts the tone on the last syllable");
        assert_true(typed(L"nguyenvanas", InputMethod::Telex, true) == L"nguyenvaná",
                    "Telex nguyenvanas marks the last syllable and leaves the rest");
        // Longer than the bound the corrector stops at, and it has to keep
        // working: free typing reaches the last syllable through its own path,
        // not through the syllable repair rules, and a full name run passes
        // that bound easily.
        // A plain o, not an o with a horn: the uo repair belongs to a syllable
        // standing on its own ("huongs" is "hướng"), and a run typed together
        // is not one - "hhuongs" at seven keys behaves the same way, well under
        // any bound. The mark still lands, which is what free typing promises.
        assert_true(typed(L"nguyenthithanhhuongs", InputMethod::Telex, true) ==
                        L"nguyenthithanhhuóng",
                    "a name run past the corrector's bound still takes its mark");
        assert_true(typed(L"nguyenvananguyenvanas", InputMethod::Telex, true) ==
                        L"nguyenvananguyenvaná",
                    "and so does one twice that long");

        // The syllable a mark belongs to is the one being written when its key
        // was pressed, not the last one in the finished word. Reading it at the
        // end put the tone of "hoangflinh" on "linh".
        assert_true(typed(L"hoangflinh", InputMethod::Telex, true) == L"hoànglinh",
                    "Telex hoangflinh marks hoang, which is where the key was");
        assert_true(typed(L"hoang2linh", InputMethod::VNI, true) == L"hoànglinh",
                    "VNI hoang2linh marks hoang too");

        // And two syllables carry two marks. One word-level tone could not hold
        // them: nga was set and then huyen overwrote it, so "nguyeexnhoangf"
        // came back as "nguyenhoang" with only the last mark on it.
        assert_true(typed(L"nguyeexnhoangf", InputMethod::Telex, true) == L"nguyễnhoàng",
                    "Telex nguyeexnhoangf keeps both marks");
        assert_true(typed(L"nguye64nhoang2", InputMethod::VNI, true) == L"nguyễnhoàng",
                    "VNI nguye64nhoang2 keeps both marks");
        assert_true(typed(L"hoangflinhf", InputMethod::Telex, true) == L"hoànglình",
                    "Telex hoangflinhf marks each syllable it was asked to");

        // A tone key is a letter when the syllable it lands in has no vowel for
        // it yet. The "r" of "tra" was being read as a repeat of the "r" that
        // marked "kiem", and swallowed: "kieemrtra" came back "kiểmta".
        assert_true(typed(L"kieemrtra", InputMethod::Telex, true) == L"kiểmtra",
                    "Telex kieemrtra types the r of tra rather than eating it");
        assert_true(typed(L"kieemrtratinhnawnsg", InputMethod::Telex, true) ==
                        L"kiểmtratinhnắng",
                    "Telex kieemrtratinhnawnsg keeps every letter and every mark");

        // The syllable still being written, when a key slipped onto a
        // neighbour. The split cuts AT the slip - "goijlag" comes apart as
        // "goij | la | g" - so the syllable the typist meant is the debris at
        // the end, and correcting the pieces one at a time reaches none of it.
        // Gathered back together it is "lag", which is "là" mistyped.
        assert_true(typed(L"goijlag", InputMethod::Telex, true) == L"gọilà",
                    "Telex goijlag repairs the syllable being typed");
        assert_true(typed(L"goijlag", InputMethod::Telex, true,
                          CorrectionLevel::Normal) == L"gọilag",
                    "and leaves it alone below Advanced, which is the off switch");

        // What keeps that from being reckless: the settled syllable and the
        // repair have to be a pair the corpus recorded. "cuae" on its own is
        // "của" and the corrector says so, but nothing records "chúng của", so
        // the guess is refused and what was typed stands.
        assert_true(typed(L"chungscuae", InputMethod::Telex, true) ==
                        L"chúngcuae",
                    "a repair with no pair behind it is refused");

        // And a clean run is not a repair opportunity. Nothing at the end of
        // these is broken, so the rule never looks at them.
        assert_true(typed(L"nguyenvanan", InputMethod::Telex, true) ==
                        typed(L"nguyenvanan", InputMethod::Telex, true,
                              CorrectionLevel::Normal),
                    "a clean name run reads the same with the repair available");
        assert_true(typed(L"kieemrtra", InputMethod::Telex, true) ==
                        typed(L"kieemrtra", InputMethod::Telex, true,
                              CorrectionLevel::Normal),
                    "and so does a clean two-syllable run");

        // Backspace over joined text rebuilt the keys from everything on
        // screen, which turned every marked letter back into keystrokes and
        // re-split the lot. One press left the raw keys showing and every mark
        // gone. Only the syllable being edited may be rebuilt.
        {
            auto after_backspaces = [](const wchar_t* raw, InputMethod method,
                                       int presses) {
                Engine engine;
                engine.SetInputMethod(method);
                engine.SetCorrectionLevel(CorrectionLevel::Experimental);
                engine.SetFreeTyping(true);
                engine.Clear();
                for (const wchar_t* p = raw; *p; ++p) {
                    engine.ProcessKey(*p);
                }
                for (int i = 0; i < presses; ++i) {
                    engine.BackspaceDisplayChar();
                }
                return engine.GetDisplayString();
            };

            assert_eq(after_backspaces(L"kieemrtranawngs", InputMethod::Telex, 1),
                      L"kiểmtranắn",
                      "one Backspace takes one character and leaves the marks");
            assert_eq(after_backspaces(L"kieemrtranawngs", InputMethod::Telex, 3),
                      L"kiểmtran",
                      "and keeps doing so, without touching earlier syllables");
            assert_eq(after_backspaces(L"kie63mtrana8ng1", InputMethod::VNI, 1),
                      L"kiểmtranắn",
                      "VNI too - the keys of the last syllable are its own");
        }

        // The window is for tones only. A modifier is also an ordinary letter,
        // so an "a" after "nguyenvan" is either a late mark for "van" or the
        // start of "an", and widening the modifier search took the first
        // reading and produced "nguyenvân". It still reaches exactly one letter
        // back, which is all "thanhtaam" needs.
        assert_true(typed(L"thanhtaam", InputMethod::Telex, true) == L"thanhtâm",
                    "Telex thanhtaam modifies the letter before the key");

        // "w" searches from the front of the word for something to put a horn
        // on, so on joined text it reached back into a finished syllable: the
        // "o" of "hoang" was rewritten along with the "u" being typed. It is
        // never the first letter of a syllable - it is not a Vietnamese letter
        // at all - so confining it to the last one is safe.
        assert_true(typed(L"hoangduw", InputMethod::Telex, true) == L"hoangdư",
                    "Telex hoangduw puts the horn in the last syllable only");
        assert_true(typed(L"vietnamhuwowng", InputMethod::Telex, true) == L"vietnamhương",
                    "Telex vietnamhuwowng leaves the earlier syllables alone");

        // Neither of those may leak into the ordinary mode, where a joined run
        // is not a Vietnamese word and the raw keys come back instead.
        assert_true(typed(L"ddaminhf", InputMethod::Telex, false) == L"ddaminhf",
                    "Telex ddaminhf still falls back to raw keys without free typing");

        // Ordinary Vietnamese must be untouched by the mode, including the
        // late modifier placement of "tana".
        for (bool free_typing : {false, true}) {
            assert_true(typed(L"taan", InputMethod::Telex, free_typing) == L"tân",
                        "Telex taan gives tân either way");
            if (!free_typing) {
                assert_true(typed(L"tana", InputMethod::Telex, false) == L"tân",
                            "Telex tana places the mark late in the ordinary mode");
            }
            assert_true(typed(L"tieengs", InputMethod::Telex, free_typing) == L"tiếng",
                        "Telex tieengs gives tiếng either way");
            assert_true(typed(L"dduwowcj", InputMethod::Telex, free_typing) == L"được",
                        "Telex dduwowcj gives được either way");
            assert_true(typed(L"nguye6n4", InputMethod::VNI, free_typing) == L"nguyễn",
                        "VNI nguye6n4 gives nguyễn either way");
            assert_true(typed(L"hoang2", InputMethod::VNI, free_typing) == L"hoàng",
                        "VNI hoang2 gives hoàng either way");
        }
    }

    // Underscore as a word separator. Smart context keeps "user_name" raw so a
    // variable name is not turned into Vietnamese; the same rule glues
    // "nguye6n4_hoang2_linh" into one token. The option picks which reading.
    {
        auto swallows_underscore = [](const wchar_t* raw, bool underscore_separates) {
            Engine engine;
            engine.SetInputMethod(InputMethod::VNI);
            engine.SetSmartContextProtection(true);
            engine.SetUnderscoreAsSeparator(underscore_separates);
            engine.Clear();
            for (const wchar_t* p = raw; *p; ++p) {
                engine.ProcessKey(*p);
            }
            return engine.ShouldContinueSmartContext(L'_');
        };

        for (const wchar_t* raw : {L"hoang2", L"nguye6n4", L"linh", L"abc"}) {
            assert_true(swallows_underscore(raw, false),
                        "underscore continues the token by default");
            assert_true(!swallows_underscore(raw, true),
                        "underscore ends the token when it separates words");
        }

        // Only the underscore rule is dropped. Email and URL tokens stay
        // protected, or turning this on would rewrite an address.
        assert_true(ClassifySmartContextToken(L"user_name", false) ==
                        SmartContextKind::Code,
                    "user_name is code by default");
        assert_true(ClassifySmartContextToken(L"user_name", true) ==
                        SmartContextKind::None,
                    "user_name is not code once underscores separate words");
        assert_true(ClassifySmartContextToken(L"a@b.com", true) ==
                        SmartContextKind::Email,
                    "an email is still protected");
        assert_true(ClassifySmartContextToken(L"camelCase", true) ==
                        SmartContextKind::Code,
                    "camelCase is still protected");
    }

    // Tab is eaten to commit the composition, so it has to be replayed or the
    // keystroke is lost - in an Excel cell the first Tab after typing went
    // nowhere, because that surface is neither a single-line Edit nor a scope
    // that asks for replay.
    {
        assert_true(vn_ime::ShouldReplayNativeKeyAfterCommit(true, false, false, false, false),
                    "Tab replays even where nothing else asks for it");
        assert_true(vn_ime::ShouldReplayNativeKeyAfterCommit(true, false, true, false, false),
                    "Tab still replays in a single-line edit");

        // Enter keeps its conditions: it submits, sends, runs a cell.
        assert_true(!vn_ime::ShouldReplayNativeKeyAfterCommit(false, false, false, false, false),
                    "Enter alone does not replay");
        assert_true(vn_ime::ShouldReplayNativeKeyAfterCommit(false, true, false, false, false),
                    "Enter replays in an app known to need it");
        assert_true(vn_ime::ShouldReplayNativeKeyAfterCommit(false, false, true, false, false),
                    "Enter replays in a single-line edit");
        assert_true(vn_ime::ShouldReplayNativeKeyAfterCommit(false, false, false, true, false),
                    "Enter replays when the context is a single-line edit");
        assert_true(vn_ime::ShouldReplayNativeKeyAfterCommit(false, false, false, false, true),
                    "Enter replays when the scope asks for it");
    }

    // The suggestion list under a file-name box refreshes on WM_CHAR alone, so
    // text put in through TSF leaves it answering the keystroke before last.
    // These are the boxes worth sending a refresh to; a bare Edit is every text
    // box in Windows and is not one of them.
    {
        assert_true(vn_ime::IsShellSuggestionSurfaceClass(L"Edit", L"#32770"),
                    "An Edit in a dialog is a Save As file-name box");
        assert_true(vn_ime::IsShellSuggestionSurfaceClass(L"Edit", L"CabinetWClass"),
                    "An Edit in an Explorer frame is the address or rename box");
        assert_true(vn_ime::IsShellSuggestionSurfaceClass(L"Edit", L"ExploreWClass"),
                    "The older Explorer frame counts too");
        assert_true(vn_ime::IsShellSuggestionSurfaceClass(L"edit", L"cabinetwclass"),
                    "Window class names are matched without regard to case");
        assert_true(!vn_ime::IsShellSuggestionSurfaceClass(L"Edit", L"Notepad"),
                    "An Edit in an ordinary window has no list to refresh");
        assert_true(!vn_ime::IsShellSuggestionSurfaceClass(L"RichEdit20W", L"#32770"),
                    "Only a plain Edit is known to ignore the refresh character");
        assert_true(!vn_ime::IsShellSuggestionSurfaceClass(L"", L"#32770"),
                    "No focus class, no refresh");
        assert_true(!vn_ime::IsShellSuggestionSurfaceClass(L"Editor", L"#32770"),
                    "A class that merely starts with Edit is a different control");
    }

    // A drop-down list answers a letter by jumping to the entry that starts
    // with it. Eating that key left "Save as type" stuck on its current entry.
    {
        assert_true(vn_ime::IsTypeToSelectControlClass(L"ComboBox"),
                    "A drop-down list is a type-to-select control");
        assert_true(vn_ime::IsTypeToSelectControlClass(L"combobox"),
                    "Matched without regard to case");
        assert_true(!vn_ime::IsTypeToSelectControlClass(L"Edit"),
                    "The text field of an editable combo still types Vietnamese");
        assert_true(!vn_ime::IsTypeToSelectControlClass(L"ComboBoxEx32"),
                    "The container is not the control that takes the focus");
        assert_true(!vn_ime::IsTypeToSelectControlClass(L""),
                    "No class, no jump");
    }

    // Ending a word in a page costs two answers - eaten, so the composition is
    // finished first, then not eaten, so the page receives the key. Firefox acts
    // on the first and drops the key, so the space that ended the word went
    // missing and had to be typed again. Only Firefox: every other browser
    // honours the second answer, and putting the space back there would type two.
    {
        assert_true(vn_ime::IsFirefoxProcessName(L"firefox.exe"),
                    "Firefox is the host that does not give the key back");
        assert_true(vn_ime::IsFirefoxProcessName(L"FIREFOX.EXE"),
                    "matched without regard to case");
        assert_true(vn_ime::IsFirefoxProcessName(
                        L"C:\\Program Files\\Mozilla Firefox\\firefox.exe"),
                    "and from a full path");
        assert_true(!vn_ime::IsFirefoxProcessName(L"chrome.exe"),
                    "Chrome takes the key back and must not get a second space");
        assert_true(!vn_ime::IsFirefoxProcessName(L"firefox_helper.exe"),
                    "a program that merely contains the name is not it");
        assert_true(!vn_ime::IsFirefoxProcessName(L""),
                    "no process name, no special case");
    }

    // An update replaces the settings program's file while the running copy
    // carries on from memory. The two builds then disagree about what a setting
    // means, so a setting changed from the tray writes one thing and the newly
    // installed service reads another - which looks exactly like the setting
    // not saving, and cost a day to find.
    {
        const vn_ime::BinaryStamp started{130000000000000000ull, 453632ull};
        const vn_ime::BinaryStamp same = started;
        const vn_ime::BinaryStamp replaced{130000000000009999ull, 455168ull};
        const vn_ime::BinaryStamp unreadable{};

        assert_true(!vn_ime::ShouldRestartForUpdatedBuild(started, same, false),
                    "an unchanged file is not an update");
        assert_true(vn_ime::ShouldRestartForUpdatedBuild(started, replaced, false),
                    "a replaced file hands over to the build that was installed");
        assert_true(!vn_ime::ShouldRestartForUpdatedBuild(started, replaced, true),
                    "never while the settings window is open - edits would be lost");
        assert_true(!vn_ime::ShouldRestartForUpdatedBuild(started, unreadable, false),
                    "a file that cannot be read says nothing either way");
        const vn_ime::BinaryStamp same_size{130000000000009999ull, 453632ull};
        assert_true(vn_ime::ShouldRestartForUpdatedBuild(started, same_size, false),
                    "a rebuild of the same size still counts");
    }

    // Another Vietnamese input method running alongside is what most "Neokey is
    // broken" reports turn out to be, so the names are matched as the process
    // list spells them.
    {
        assert_true(vn_ime::CompetingVietnameseImeName(L"UniKeyNT.exe") == L"UniKey",
                    "UniKey is recognised under its NT executable name");
        assert_true(vn_ime::CompetingVietnameseImeName(L"unikey.exe") == L"UniKey",
                    "And under its plain one, in any case");
        assert_true(vn_ime::CompetingVietnameseImeName(L"EVKey64.exe") == L"EVKey",
                    "EVKey's 64-bit build reports the same name");
        assert_true(vn_ime::CompetingVietnameseImeName(L"EVKey32.exe") == L"EVKey",
                    "and so does its 32-bit build, the other file EVKey ships");
        assert_true(vn_ime::CompetingVietnameseImeName(L"VNKey.exe") == L"VNKey",
                    "VNKey is on the list");
        assert_true(vn_ime::CompetingVietnameseImeName(L"VKey.exe") == L"VKey" &&
                        vn_ime::CompetingVietnameseImeName(L"VKeyClassic.exe") == L"VKey",
                    "VKey is on the list, in both its editions");
        assert_true(vn_ime::CompetingVietnameseImeName(L"Gau.exe") == L"Gau",
                    "Gau is on the list");
        assert_true(vn_ime::CompetingVietnameseImeName(L"funput.exe") == L"Funput" &&
                        vn_ime::CompetingVietnameseImeName(L"Funput-1.2026.85.exe") == L"Funput",
                    "Funput is on the list, its portable build under any version");
        assert_true(vn_ime::CompetingVietnameseImeName(L"funput").empty() &&
                        vn_ime::CompetingVietnameseImeName(L"funputter.dll").empty(),
                    "but only as an executable");
        assert_true(vn_ime::CompetingVietnameseImeName(L"OpenKey.exe") == L"OpenKey",
                    "OpenKey is on the list");
        assert_true(vn_ime::CompetingVietnameseImeName(L"neokey_config.exe").empty(),
                    "Neokey does not warn about itself");
        assert_true(vn_ime::CompetingVietnameseImeName(L"excel.exe").empty(),
                    "An ordinary program is not an input method");
        assert_true(vn_ime::CompetingVietnameseImeName(L"unikey").empty(),
                    "The process list spells names with their extension");
    }

    // Missing Modifier needs evidence of a slip, and a typed tone is that
    // evidence. Without one the word is exactly what was asked for.
    {
        for (const wchar_t* bare_word : {L"phuong", L"duong", L"huong", L"truong"}) {
            CorrectionResult bare = CorrectWordEx(
                bare_word, bare_word, CorrectionLevel::Normal, InputMethod::Telex);
            assert_true(!bare.changed && bare.word == bare_word,
                        "Normal leaves an undiacriticked uo word alone");
        }
        // The same rule still repairs a word whose tone says it was meant.
        CorrectionResult uo_slip = CorrectWordEx(
            L"đuọc", L"dduocj", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(uo_slip.changed && uo_slip.word == L"được",
                    "Normal still repairs đuọc, which carries a tone");
        // A tone was typed, so the mark is merely on the wrong vowel.
        CorrectionResult slipped = CorrectWordEx(
            L"kiẻm", L"kieerm", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(slipped.changed && slipped.word == L"kiểm",
                    "Normal still repairs kiẻm, which carries a tone");
        // Advanced keeps guessing; that is what the level is for.
        CorrectionResult guessed = CorrectWordEx(
            L"phuong", L"phuong", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(guessed.word == L"phương",
                    "Advanced still offers phương");
    }

    // "nguyen" is the romanised surname, not a mistyped "nguyên". The Missing
    // Modifier rule used to rewrite it at every level, Normal included.
    {
        for (CorrectionLevel level : {CorrectionLevel::Normal,
                                      CorrectionLevel::Advanced,
                                      CorrectionLevel::Experimental}) {
            for (InputMethod method : {InputMethod::Telex, InputMethod::VNI}) {
                CorrectionResult res =
                    CorrectWordEx(L"nguyen", L"nguyen", level, method);
                assert_true(!res.changed, "nguyen is left as typed");
                assert_true(res.word == L"nguyen", "nguyen stays nguyen");
            }
        }
    }

    // The exception is keyed on the raw keys, so pressing the modifier still
    // gets the Vietnamese word.
    {
        Engine engine;
        engine.SetInputMethod(InputMethod::Telex);
        engine.Clear();
        for (wchar_t c : std::wstring(L"nguyeen")) {
            engine.ProcessKey(c);
        }
        assert_true(engine.GetDisplayString() == L"nguyên",
                    "Telex nguyeen still produces nguyên");
        CorrectionResult res = CorrectWordEx(
            engine.GetDisplayString(), L"nguyeen", CorrectionLevel::Normal,
            InputMethod::Telex);
        assert_true(res.word == L"nguyên", "nguyeen is not blocked by the exception");
    }

    // Casing is not a way around the exception either.
    {
        CorrectionResult res =
            CorrectWordEx(L"Nguyen", L"Nguyen", CorrectionLevel::Experimental,
                          InputMethod::Telex);
        assert_true(!res.changed, "Nguyen is left as typed");
    }

    // L"vies" -> L"viết" (MissingFinalT)
    {
        CorrectionResult res = CorrectWordEx(L"vies", L"vies", CorrectionLevel::Normal);
        assert_true(res.changed, "vies changed is true");
        assert_true(res.word == L"viết", "vies corrected word is viết");
        assert_true(res.kind == CorrectionKind::MissingFinalT, "vies kind is MissingFinalT");
        assert_true(res.score == 900, "vies score is 900");
    }

    // L"đuọc" -> L"được" (UoVowelSubstitution)
    {
        CorrectionResult res = CorrectWordEx(L"đuọc", L"dduocj", CorrectionLevel::Normal);
        assert_true(res.changed, "dduocj changed is true");
        assert_true(res.word == L"được", "dduocj corrected word is được");
        assert_true(res.kind == CorrectionKind::UoVowelSubstitution, "dduocj kind is UoVowelSubstitution");
        assert_true(res.score == 900, "dduocj score is 900");
    }

    // Telex: L"tuyetn" -> L"tuyền" (AdjacentKeySwap)
    {
        CorrectionResult res = CorrectWordEx(L"tuyetn", L"tuyetn", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(res.changed, "Telex tuyetn changed is true");
        assert_true(res.word == L"tuyền", "Telex tuyetn corrected word is tuyền");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "Telex tuyetn kind is AdjacentKeySwap");
        assert_true(res.score == 900, "Telex tuyetn score is 900");
    }

    // Telex: explicit whitelist maps known ...tn typos through nearby tone key f.
    {
        CorrectionResult res = CorrectWordEx(L"vietn", L"vietn", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(res.changed, "Telex vietn changed is true");
        assert_true(res.word == L"vi\u1EC1n", "Telex vietn corrected word is vi\u1EC1n");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "Telex vietn kind is AdjacentKeySwap");
        assert_true(res.score == 900, "Telex vietn score is 900");
    }
    {
        CorrectionResult res = CorrectWordEx(L"thietn", L"thietn", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(res.changed, "Telex thietn changed is true");
        assert_true(res.word == L"thi\u1EC1n", "Telex thietn corrected word is thi\u1EC1n");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "Telex thietn kind is AdjacentKeySwap");
        assert_true(res.score == 900, "Telex thietn score is 900");
    }
    {
        CorrectionResult res = CorrectWordEx(L"kietn", L"kietn", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(!res.changed, "Telex kietn changed is false");
        assert_true(res.word == L"kietn", "Telex kietn word stays raw");
    }

    // VNI had the same whitelist. None of these has a digit, so no letter of
    // them is read as one, and the Telex whitelist has no VNI counterpart.
    // Nor do Telex's "vies" and "thuyes", whose s is a letter in VNI.
    for (const wchar_t* keys : {L"tuyetn", L"vietn", L"thietn", L"vies", L"thuyes"}) {
        CorrectionResult res = CorrectWordEx(keys, keys, CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(!res.changed, "VNI leaves a word with no digit as typed");
    }
    {
        CorrectionResult res = CorrectWordEx(L"kietn", L"kietn", CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(!res.changed, "VNI kietn, with no digit, is left as typed");
    }
    // A word that has a digit still has its letters read: the t of "d9etp" is
    // the 5 above it.
    {
        CorrectionResult res = CorrectWordEx(L"đetp", L"d9etp", CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(res.changed && res.word == L"đẹp" &&
                        res.kind == CorrectionKind::AdjacentKeySwap,
                    "VNI d9etp is đẹp");
    }

    // A slip Telex cannot make: one mark key struck instead of the mark key
    // beside it on the number row.
    //
    // Telex spends a single "w" on the horn and the breve alike, so a finger
    // that wants either one reaches the same place. VNI spends 6 for the
    // circumflex, 7 for the horn and 8 for the breve, side by side, and nothing
    // reached a slip between them: the neighbour table mapped a LETTER to the
    // digit above it, for a hand that fell a row, and gave a digit no
    // neighbours at all. Reported as "hoa75c" for "hoặc".
    {
        CorrectionResult res = CorrectWordEx(
            L"hoa75c", L"hoa75c", CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(res.changed && res.word == L"hoặc",
                    "VNI hoa75c is the 8 struck as the 7 beside it: hoặc");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap,
                    "VNI hoa75c kind is AdjacentKeySwap");
    }
    {
        CorrectionResult res = CorrectWordEx(
            L"na7ng5", L"na7ng5", CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(res.changed && res.word == L"nặng",
                    "VNI na7ng5 is repaired with the tone struck last");
    }
    {
        CorrectionResult res = CorrectWordEx(
            L"tư", L"tu8", CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(!res.changed || res.word == L"tư",
                    "VNI tu8 reaches tư, which is three keys and allowed");
    }

    // And where it must decline. "ca7n" is one key from both "cân" and "căn",
    // because the 7 sits between the 6 and the 8, so the keyboard says nothing
    // about which was meant and neither does the dictionary.
    {
        CorrectionResult res = CorrectWordEx(
            L"ca7n", L"ca7n", CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(!res.changed,
                    "VNI ca7n sits between cân and căn, so it is left alone");
    }
    // A slip that spells a real word is not a slip anyone can see. "ta6m" is
    // "tăm" mistyped, and it is also "tâm" typed correctly.
    {
        CorrectionResult res = CorrectWordEx(
            L"tâm", L"ta6m", CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(!res.changed, "VNI ta6m is tâm, and stays tâm");
    }
    // The only tokens these entries can reach are ones holding a digit on
    // purpose, since an entry from a digit needs a digit to fire on. They are
    // left alone, and no English word has a digit in it to begin with.
    {
        CorrectionResult res = CorrectWordEx(
            L"win7", L"win7", CorrectionLevel::Experimental, InputMethod::VNI);
        assert_true(!res.changed, "VNI win7 keeps the 7 it meant");
        CorrectionResult sha = CorrectWordEx(
            L"sha256", L"sha256", CorrectionLevel::Experimental,
            InputMethod::VNI);
        assert_true(!sha.changed, "VNI sha256 keeps its digits");
    }

    // A Telex tone key mistyped in the MIDDLE of a word.
    //
    // Reported as "dduowkc": the j of dduowcj struck as the k beside it. A Telex
    // tone key may be pressed anywhere after the vowel, so the slip is not
    // always on the last key - and the sweep used to look only at the last key
    // on Telex, so this was repaired on VNI and not here.
    {
        CorrectionResult res = CorrectWordEx(
            L"đưowkc", L"dduowkc", CorrectionLevel::Advanced,
            InputMethod::Telex);
        assert_true(res.changed && res.word == L"được",
                    "Telex dduowkc is read as a mistyped tone key: được");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap,
                    "Telex dduowkc kind is AdjacentKeySwap");
    }
    // Normal reaches it too, since default settings are Normal and at Advanced
    // this repaired 39% of Telex slips and 55% of VNI ones for nobody.
    {
        CorrectionResult res = CorrectWordEx(
            L"đưowkc", L"dduowkc", CorrectionLevel::Normal,
            InputMethod::Telex);
        assert_true(res.changed && res.word == L"được",
                    "Normal reaches the mid-word tone key as well");
    }
    // Off still means off.
    {
        CorrectionResult res = CorrectWordEx(
            L"đưowkc", L"dduowkc", CorrectionLevel::Off, InputMethod::Telex);
        assert_true(!res.changed, "Off repairs nothing at all");
    }

    // A two-key token is not a mistyped syllable.
    //
    // Reported from use: "ls" came out "lư". The s sits beside w, "lư" is a
    // real word, and the bilingual lexicon cannot object because "ls" is not
    // English - no more than cd, rm, git or npm are. Those three survive only
    // because no neighbour of their keys spells a syllable; "ls", "ps" and
    // "ci" are where that luck runs out. The rule buys nothing here either:
    // over the dictionary it repairs no two-key slip at all on Telex and one
    // on VNI, while rewriting 42 of the 676 two-letter tokens on Telex.
    {
        for (CorrectionLevel level : {CorrectionLevel::Normal,
                                      CorrectionLevel::Advanced,
                                      CorrectionLevel::Experimental}) {
            for (const wchar_t* token : {L"ls", L"ps", L"ci", L"bs", L"ns"}) {
                CorrectionResult res = CorrectWordEx(
                    token, token, level, InputMethod::Telex);
                assert_true(!res.changed,
                            "A two-key token is left alone at every level");
            }
        }
    }
    // Three keys is the floor, not four. The older narrow rules refused under
    // four, but they were written before the general rule existed, and at four
    // this gives up "bih" -> "bị", the j slipped onto the h beside it.
    {
        CorrectionResult res = CorrectWordEx(
            L"bih", L"bih", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(res.changed && res.word == L"bị",
                    "Three keys still reach the sweep: bih is bị");
    }

    // The same sweep, once more at the delimiter.
    //
    // While the word is alive the rule has to treat a valid prefix as unfinished
    // and stand down: "biec" is on its way to "biếc". At Space it is not on its
    // way anywhere, so the stricter reading applies and the slip is repaired.
    // Measured end to end through DecideCommitTransform: Telex 38.5% -> 43.6%
    // of slips, VNI 55.4% -> 61.5%, with nothing correctly typed changed.
    {
        const auto at_commit = [](std::wstring_view raw, std::wstring_view display,
                                  InputMethod method, wchar_t delimiter = L' ',
                                  bool secure = false) {
            CommitTransformRequest request;
            request.raw_token = raw;
            request.display_token = display;
            request.method = method;
            request.correction_level = CorrectionLevel::Normal;
            request.delimiter = delimiter;
            request.secure_input = secure;
            return DecideCommitTransform(request);
        };

        // VNI: the t of "d9ait" struck for the 5 beside it.
        const auto vni = at_commit(L"d9ait", L"đait", InputMethod::VNI);
        assert_eq(vni.text, L"đại", "VNI d9ait is repaired at the delimiter");
        assert_true(vni.transform_kind ==
                        vn_ime::CommitUndoEntry::TransformKind::SpellerCorrection,
                    "A commit-time repair is recorded as a speller correction");
        // "bait" was the example here, and it is an English word with no
        // digit in it: VNI no longer reads its t as one, and it stays.
        assert_eq(at_commit(L"bait", L"bait", InputMethod::VNI).text, L"bait",
                  "VNI bait, with no digit, commits as typed");

        // Telex had "biecez" here: its z struck for the s beside it. A z with
        // no tone to take off was swallowed then, so the word read as the
        // prefix "biêc" and only the delimiter could repair it. It is a z now,
        // typed as itself, and a word holding one is not guessed at - the
        // same reading would have made "voz" into võ.
        const auto telex_z = at_commit(L"biecez", L"biecez", InputMethod::Telex);
        assert_eq(telex_z.text, L"biecez",
                  "A kept z is the user's letter, not a slip at the delimiter");

        // A correctly typed word is not a slip, at the delimiter or anywhere.
        const auto correct = at_commit(L"dduongf", L"đường",
                                       InputMethod::Telex);
        assert_eq(correct.text, L"đường",
                  "A correctly typed word survives the delimiter untouched");

        // The two-key floor holds here too - this runs the same sweep.
        const auto short_token = at_commit(L"ls", L"ls", InputMethod::Telex);
        assert_eq(short_token.text, L"ls", "ls is still ls at the delimiter");

        // No delimiter means the word is not finished, so the strict reading
        // must not be used. This is the whole safety property: applied per
        // keystroke it rewrites "bie" to "bỉ" under the cursor.
        const auto mid_word = at_commit(L"bait", L"bait",
                                        InputMethod::VNI, L'\0');
        assert_eq(mid_word.text, L"bait",
                  "Without a delimiter the commit reading is not applied");

        // Nor in a password field.
        const auto secure = at_commit(L"bait", L"bait",
                                      InputMethod::VNI, L' ', true);
        assert_eq(secure.text, L"bait",
                  "Secure input is never corrected at the delimiter");
    }

    // A bounced key wins for the same reason, and it is stronger evidence than
    // either: one key struck twice, where doubling means nothing in the method,
    // is a keyboard fault with a signature nothing else produces. "ttoi" read
    // as a bounce is "toi"; read as a mistyped tone key it is "troi", a real
    // word and a different one. Raising the correction level used to change
    // which of the two came out.
    {
        for (CorrectionLevel level : {CorrectionLevel::Normal,
                                      CorrectionLevel::Advanced,
                                      CorrectionLevel::Experimental}) {
            CorrectionResult res = CorrectWordEx(
                L"ttoi", L"ttoi", level, InputMethod::Telex);
            assert_true(res.changed && res.word == L"toi",
                        "ttoi is a bounced key at every level that repairs it");
            assert_true(res.kind == CorrectionKind::KeyBounce,
                        "ttoi is repaired as a bounce, not as a mistyped tone");
        }
    }

    // A swap explains the token without throwing a key away, so it wins. Both
    // readings are real words - đường and đườn - and the one that keeps every
    // key the user struck is the one that was meant.
    {
        CorrectionResult res = CorrectWordEx(
            L"đườgn", L"dduowgnf", CorrectionLevel::Advanced,
            InputMethod::Telex);
        assert_true(res.word == L"đường",
                    "a transposition still beats a thrown-away tone key");
    }

    // The sweep is quadratic in the token and reruns on every keystroke, so it
    // stops looking at tokens longer than any word it could repair. Measured
    // before the bound: 20.8ms of extra work per key at the 128-key limit.
    {
        const std::wstring long_raw(
            vn_ime::core::speller::kMaxAdjacentKeySweepKeys + 1, L'q');
        CorrectionResult res = CorrectWordEx(
            long_raw, long_raw, CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(!res.changed,
                    "a token past the sweep bound is left alone");
        const std::wstring at_bound(
            vn_ime::core::speller::kMaxAdjacentKeySweepKeys, L'q');
        CorrectionResult inside = CorrectWordEx(
            at_bound, at_bound, CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(!inside.changed,
                    "a token at the bound is still examined and still declined");
    }

    // The same bound at the top of the corrector, which is what took a 128-key
    // Telex token from 70ms of correction work per token down to 0.7ms. Telex
    // was where it showed because its tone and shape modifiers are ordinary
    // letters, so a long run of letters keeps looking like a syllable carrying
    // a tone; the same run on VNI has no digits and leaves at the first gate.
    {
        const std::wstring raw(kMaxAdjacentKeySweepKeys + 1, L'a');
        std::wstring with_tone = raw;
        with_tone.push_back(L's');
        CorrectionResult res = CorrectWordEx(
            with_tone, with_tone, CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(!res.changed,
                    "a token longer than a syllable is not repaired as one");
    }

    // hòa is not a misspelling of hoà. It used to be relocated to the
    // dictionary's placement, which is why one setting showed hoà and khỏe
    // side by side; the placement is now a display choice - see
    // test_tone_placement_style - and either spelling is the dictionary word.
    {
        CorrectionResult res = CorrectWordEx(L"hòa", L"hoaf", CorrectionLevel::Normal);
        assert_true(!res.changed, "old-style hòa is a word, not a correction");
        assert_true(res.word == L"hòa", "old-style hòa is kept as written");
        assert_true(speller::IsInDictionary(L"hòa") &&
                        speller::IsInDictionary(L"hoà") &&
                        speller::IsInDictionary(L"thủy") &&
                        speller::IsInDictionary(L"khỏe"),
                    "the dictionary answers for both tone styles");
    }

    // L"github" -> None
    {
        CorrectionResult res = CorrectWordEx(L"github", L"github", CorrectionLevel::Normal);
        assert_true(!res.changed, "github changed is false");
        assert_true(res.kind == CorrectionKind::None, "github kind is None");
        assert_true(res.score == 0, "github score is 0");
    }

    // Calling with CorrectionLevel::Off -> changed = false
    {
        CorrectionResult res = CorrectWordEx(L"vies", L"vies", CorrectionLevel::Off);
        assert_true(!res.changed, "vies with Off changed is false");
        assert_true(res.kind == CorrectionKind::None, "vies with Off kind is None");
        assert_true(res.score == 0, "vies with Off score is 0");
    }

    // Telex Off preserves raw word
    {
        CorrectionResult res = CorrectWordEx(L"tuyetn", L"tuyetn", CorrectionLevel::Off, InputMethod::Telex);
        assert_true(!res.changed, "Telex tuyetn with Off changed is false");
        assert_true(res.word == L"tuyetn", "Telex tuyetn with Off word stays tuyetn");
    }

    // VNI Off preserves raw word
    {
        CorrectionResult res = CorrectWordEx(L"tuyetn", L"tuyetn", CorrectionLevel::Off, InputMethod::VNI);
        assert_true(!res.changed, "VNI tuyetn with Off changed is false");
        assert_true(res.word == L"tuyetn", "VNI tuyetn with Off word stays tuyetn");
    }

    // Missing Modifier: kiẻm -> kiểm
    {
        CorrectionResult res = CorrectWordEx(L"kiẻm", L"kiemr", CorrectionLevel::Normal);
        assert_true(res.changed, "kiẻm changed is true");
        assert_true(res.word == L"kiểm", "kiẻm corrected word is kiểm");
        assert_true(res.kind == CorrectionKind::MissingModifier, "kiẻm kind is MissingModifier");
        assert_true(res.score == 900, "kiẻm score is 900");
    }

    // Missing Modifier: kiém -> kiếm
    {
        CorrectionResult res = CorrectWordEx(L"kiém", L"kiems", CorrectionLevel::Normal);
        assert_true(res.changed, "kiém changed is true");
        assert_true(res.word == L"kiếm", "kiém corrected word is kiếm");
        assert_true(res.kind == CorrectionKind::MissingModifier, "kiém kind is MissingModifier");
        assert_true(res.score == 900, "kiém score is 900");
    }

    // Missing Modifier: kiẹm -> kiệm
    {
        CorrectionResult res = CorrectWordEx(L"kiẹm", L"kiemj", CorrectionLevel::Normal);
        assert_true(res.changed, "kiẹm changed is true");
        assert_true(res.word == L"kiệm", "kiẹm corrected word is kiệm");
        assert_true(res.kind == CorrectionKind::MissingModifier, "kiẹm kind is MissingModifier");
        assert_true(res.score == 900, "kiẹm score is 900");
    }

    // Modifier/Tone Before Vowel: VNI v6ay5 -> vậy (VNI outputs v6ạy)
    {
        CorrectionResult res = CorrectWordEx(L"v6ạy", L"v6ay5", CorrectionLevel::Normal, InputMethod::VNI);
        assert_true(res.changed, "v6ạy changed is true");
        assert_true(res.word == L"vậy", "v6ạy corrected word is vậy");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "v6ạy kind is AdjacentKeySwap");
        assert_true(res.score == 900, "v6ạy score is 900");
    }

    // Modifier/Tone Before Vowel: Telex vwatj -> vặt (Telex outputs vwạt)
    {
        CorrectionResult res = CorrectWordEx(L"vwạt", L"vwatj", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(res.changed, "vwatj changed is true");
        assert_true(res.word == L"vặt", "vwatj corrected word is vặt");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "vwatj kind is AdjacentKeySwap");
        assert_true(res.score == 900, "vwatj score is 900");
    }
}

void test_advanced_correction_candidates() {
    std::cout << "\nRunning test_advanced_correction_candidates..." << std::endl;

    using namespace vn_ime::core::speller;

    // Missing Consonant: raw "tuaaf" -> L"tuần".
    //
    // The raw keys have to be the ones that actually produce the word. This
    // case used to pass L"tuaf", which the Engine turns into "tùa", never
    // "tuầ" - so the assertion held while the live path did nothing. Drive the
    // Engine and hand CorrectWordEx the surface it produced.
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Advanced);
        type_string(engine, L"tuaaf");
        CorrectionResult res = CorrectWordEx(
            engine.GetPreCorrectionDisplayString(), L"tuaaf",
            CorrectionLevel::Advanced);
        assert_true(res.changed, "tuaaf changed is true");
        assert_true(res.word == L"tuần", "tuaaf corrected word is tuần");
        assert_true(res.kind == CorrectionKind::MissingFinalT, "tuaaf kind is MissingFinalT");
        assert_true(res.score == 900, "tuaaf score is 900");
        assert_eq(engine.GetDisplayString(), L"tuần", "Engine types tuaaf as tuần");
    }

    // Missing Consonant: level gating
    {
        CorrectionResult res = CorrectWordEx(L"tuầ", L"tuaaf", CorrectionLevel::Normal);
        assert_true(!res.changed, "tuaaf with Normal changed is false");
    }

    // Adjacent Final Key Swap: L"đườgn" -> L"đường"
    {
        CorrectionResult res = CorrectWordEx(L"đườgn", L"dduowgnf", CorrectionLevel::Advanced);
        assert_true(res.changed, "đườgn changed is true");
        assert_true(res.word == L"đường", "đườgn corrected word is đường");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "đườgn kind is AdjacentKeySwap");
        assert_true(res.score == 900, "đườgn score is 900");
    }

    // Adjacent Final Key Swap: level gating
    {
        CorrectionResult res = CorrectWordEx(L"đườgn", L"dduowgnf", CorrectionLevel::Normal);
        assert_true(!res.changed, "đườgn with Normal changed is false");
    }

    // Missing Tone: raw "thuyeet" -> L"thuyết". Same correction as above: the
    // raw that reaches this word is "thuyeet", not "thuyet".
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Advanced);
        type_string(engine, L"thuyeet");
        CorrectionResult res = CorrectWordEx(
            engine.GetPreCorrectionDisplayString(), L"thuyeet",
            CorrectionLevel::Advanced);
        assert_true(res.changed, "thuyeet changed is true");
        assert_true(res.word == L"thuyết", "thuyeet corrected word is thuyết");
        assert_true(res.kind == CorrectionKind::MissingTone, "thuyeet kind is MissingTone");
        assert_true(res.score == 900, "thuyeet score is 900");
        assert_eq(engine.GetDisplayString(), L"thuyết", "Engine types thuyeet as thuyết");
    }

    // Missing Tone: level gating
    {
        CorrectionResult res = CorrectWordEx(L"thuyêt", L"thuyeet", CorrectionLevel::Normal);
        assert_true(!res.changed, "thuyeet with Normal changed is false");
    }

    // Missing Tone: L"luât" -> L"luật"
    {
        CorrectionResult res = CorrectWordEx(L"luât", L"luaat", CorrectionLevel::Advanced);
        assert_true(res.changed, "luaat changed is true");
        assert_true(res.word == L"luật", "luaat corrected word is luật");
        assert_true(res.kind == CorrectionKind::MissingTone, "luaat kind is MissingTone");
        assert_true(res.score == 900, "luaat score is 900");
    }

    // Telex: L"vaw" -> L"vá" (Advanced adjacent correction)
    {
        CorrectionResult res = CorrectWordEx(L"vaw", L"vaw", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(res.changed, "Telex vaw changed is true under Advanced");
        assert_true(res.word == L"vá", "Telex vaw corrected word is vá");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "Telex vaw kind is AdjacentKeySwap");
    }
    // Telex: L"vae" -> L"vả" (Advanced adjacent correction)
    {
        CorrectionResult res = CorrectWordEx(L"vae", L"vae", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(res.changed, "Telex vae changed is true under Advanced");
        assert_true(res.word == L"vả", "Telex vae corrected word is vả");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "Telex vae kind is AdjacentKeySwap");
    }

    // VNI: L"bo6r" -> L"bộ" (Advanced adjacent correction).
    //
    // This case used to be spelled "ver" -> "vẽ", and then "lor" -> "lọ".
    // "ver" is an English word the bilingual lexicon knows, and "lor" has no
    // digit in it, which VNI no longer reads a mark into. "bo6r" exercises the
    // same rule - a finger on 'r' instead of the '5' above it - in a word that
    // was typed with a mark.
    {
        CorrectionResult res = CorrectWordEx(L"bôr", L"bo6r", CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(res.changed, "VNI bo6r changed is true under Advanced");
        assert_true(res.word == L"bộ", "VNI bo6r corrected word is bộ");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "VNI bo6r kind is AdjacentKeySwap");
    }
    {
        CorrectionResult res = CorrectWordEx(L"lor", L"lor", CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(!res.changed, "VNI lor, with no digit, is left as typed");
    }

    // ... and the English word it replaced is now left alone.
    {
        CorrectionResult res = CorrectWordEx(L"ver", L"ver", CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(!res.changed, "VNI ver is protected as an English word");
        assert_true(res.word == L"ver", "VNI ver stays ver");
    }

    // The adjacent-key rule must not fire on a word that already reads as
    // Vietnamese. Every VNI tone digit sits over an ordinary letter, so
    // treating the 'e' of an "oe" rime as a mistyped '3' rewrote "nhoe" to
    // "nhỏ" - and "nhòe" reached the page as "nhò", a letter short. The whole
    // oe family went the same way: lòe, tòe, hòe, khòe, chòe, thòe, tròe.
    {
        auto typed = [](std::wstring_view keys) {
            Engine engine(InputMethod::VNI);
            engine.SetCorrectionLevel(CorrectionLevel::Experimental);
            for (wchar_t c : keys) {
                engine.ProcessKey(c);
            }
            return engine.GetDisplayString();
        };
        assert_eq(typed(L"nhoe"), L"nhoe", "'nhoe' keeps its e");
        // In the default new-style placement. These three used to disagree
        // with one another - nho\u00e8 but kh\u00f2e and t\u00f2e - which is the mixture
        // the placement option was added to end.
        assert_eq(typed(L"nhoe2"), L"nho\u00e8", "'nhoe2' keeps its e");
        assert_eq(typed(L"khoe2"), L"kho\u00e8", "'khoe2' keeps its e");
        assert_eq(typed(L"toe2"), L"to\u00e8", "'toe2' keeps its e");
        assert_eq(typed(L"thoe"), L"thoe", "'thoe' keeps its e");
        assert_eq(typed(L"troe"), L"troe", "'troe' keeps its e");
        // The same defect at the end of a word. A syllable closing on p/t/c
        // carries no tone yet while it is still being typed, so it is only a
        // valid PREFIX - and reading its final consonant as a mistyped tone
        // digit ate it: "hat" showed as "hạ", "chet" as "chê", "dat" as "dạ".
        assert_eq(typed(L"hat"), L"hat", "'hat' keeps its t while unfinished");
        assert_eq(typed(L"dat"), L"dat", "'dat' keeps its t while unfinished");
        assert_eq(typed(L"chet"), L"chet", "'chet' keeps its t while unfinished");
        assert_eq(typed(L"hoc"), L"hoc", "'hoc' keeps its c while unfinished");
        assert_eq(typed(L"hop"), L"hop", "'hop' keeps its p while unfinished");
        assert_eq(typed(L"cut"), L"cut", "'cut' keeps its t while unfinished");
        // ... and the finished words still come out right.
        assert_eq(typed(L"hat1"), L"h\u00e1t", "'hat1' is hát");
        assert_eq(typed(L"dat5"), L"d\u1ea1t", "'dat5' is dạt");
        assert_eq(typed(L"chet61"), L"ch\u1ebft", "'chet61' is chết");
        assert_eq(typed(L"hoc5"), L"h\u1ecdc", "'hoc5' is học");
        assert_eq(typed(L"mot65"), L"m\u1ed9t", "'mot65' is một");
        // The rule still does its job where the word is not Vietnamese as
        // typed - that is the case it was written for.
        CorrectionResult still = CorrectWordEx(
            L"b\u00f4r", L"bo6r", CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(still.changed && still.word == L"b\u1ed9",
                    "A genuine mistyped tone digit is still corrected");
    }

    // VNI: L"d9erp" -> L"đẹp" (Advanced adjacent correction in the middle).
    // These were "vern" and "vetn" -> "vẹn", which have no digit in them.
    {
        CorrectionResult res = CorrectWordEx(L"đerp", L"d9erp", CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(res.changed, "VNI d9erp changed is true under Advanced");
        assert_true(res.word == L"đẹp", "VNI d9erp corrected word is đẹp");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "VNI d9erp kind is AdjacentKeySwap");
    }

    // VNI: L"d9etp" -> L"đẹp" (Advanced adjacent correction in the middle)
    {
        CorrectionResult res = CorrectWordEx(L"đetp", L"d9etp", CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(res.changed, "VNI d9etp changed is true under Advanced");
        assert_true(res.word == L"đẹp", "VNI d9etp corrected word is đẹp");
        assert_true(res.kind == CorrectionKind::AdjacentKeySwap, "VNI d9etp kind is AdjacentKeySwap");
    }
    for (const wchar_t* keys : {L"vern", L"vetn"}) {
        CorrectionResult res = CorrectWordEx(keys, keys, CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(!res.changed, "VNI vern and vetn, with no digit, are left as typed");
    }
}

void test_advanced_negative_cases() {
    std::cout << "\nRunning test_advanced_negative_cases..." << std::endl;

    using namespace vn_ime::core::speller;

    // Ambiguous missing consonant (multiple dictionary matches): L"tíê" with raw "tief"
    // tie + n = tiến, tie + p = tiếp, tie + t = tiết, tie + m = tiếm, etc.
    {
        CorrectionResult res = CorrectWordEx(L"tíê", L"tief", CorrectionLevel::Advanced);
        assert_true(!res.changed, "tíê has multiple candidates, changed is false");
    }

    // Valid word like L"hoãng" remains unchanged under Advanced
    {
        CorrectionResult res = CorrectWordEx(L"hoãng", L"hoangx", CorrectionLevel::Advanced);
        assert_true(!res.changed, "hoãng is valid, changed is false");
    }

    // Non-Vietnamese word like L"github" remains unchanged under Advanced
    {
        CorrectionResult res = CorrectWordEx(L"github", L"github", CorrectionLevel::Advanced);
        assert_true(!res.changed, "github remains unchanged under Advanced");
    }

    // L"ve6q" is ve61 (vế) or ve62 (về) - q sits between 1 and 2, so the
    // keyboard says nothing. This used to end there, and the cost of that was
    // leaving one of the commonest words in the language unrepairable because
    // a rarer one exists. The choice is not close, so it is made.
    {
        CorrectionResult res = CorrectWordEx(L"vêq", L"ve6q", CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(res.changed && res.word == L"về",
                    "VNI ve6q resolves to the word that is not seriously rivalled");
    }
    // But "vaq" has no digit in it, so no letter of it is read as one: the
    // user's choice, since the same reading made hạ of "hat" and CỎ of "CEO".
    {
        CorrectionResult res = CorrectWordEx(L"vaq", L"vaq", CorrectionLevel::Advanced, InputMethod::VNI);
        assert_true(!res.changed, "VNI vaq, with no digit, is left as typed");
    }

    // The reported case, and the shape of the whole rule: e sits between w and
    // r, so "cuae" is one keystroke from both "của" and "cưa".
    {
        CorrectionResult res = CorrectWordEx(
            L"cuae", L"cuae", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(res.changed && res.word == L"của",
                    "Telex cuae resolves to của rather than cưa");
    }

    // What keeps that from becoming a licence to guess. These are the pairs the
    // threshold was measured against: the first three have to separate and the
    // last three must not, and eight tiers sits in the gap between them.
    {
        using vn_ime::core::speller::kFrequencyTieBreakTiers;
        using vn_ime::core::speller::SyllableFrequencyTier;
        const auto gap = [](const wchar_t* common, const wchar_t* rare) {
            return static_cast<int>(SyllableFrequencyTier(common)) -
                   static_cast<int>(SyllableFrequencyTier(rare));
        };
        assert_true(gap(L"được", L"đợc") >= kFrequencyTieBreakTiers &&
                        gap(L"đường", L"đườn") >= kFrequencyTieBreakTiers &&
                        gap(L"của", L"cưa") >= kFrequencyTieBreakTiers,
                    "the pairs that must separate are far enough apart");
        assert_true(gap(L"làm", L"lam") < kFrequencyTieBreakTiers &&
                        gap(L"hướng", L"hương") < kFrequencyTieBreakTiers &&
                        gap(L"tôi", L"trời") < kFrequencyTieBreakTiers,
                    "two words that are both common stay a refusal");
        assert_true(SyllableFrequencyTier(L"khongphaiamtiet") == 0 &&
                        SyllableFrequencyTier(L"") == 0,
                    "a word that is not a syllable has no tier to offer");
    }
    // Both placements of the mark on "khoe" are the word, not a slip. The
    // new-style literal here used to have a stray e after the hooked one -
    // five letters - so it never matched anything, and the engine checks
    // below could only pass with the old style.
    {
        // 1. New style, khoẻ: the hook on the e.
        std::wstring new_khoe = L"khoẻ";
        CorrectionResult res = CorrectWordEx(new_khoe, L"khoer", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(!res.changed, "New-style khoe with the hook on e remains unchanged");
    }
    {
        // 2. Old style, khỏe: the hook on the o.
        std::wstring old_khoe = L"khỏe";
        CorrectionResult res = CorrectWordEx(old_khoe, L"khoer", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(!res.changed, "Old-style khoe with the hook on o remains unchanged");
    }
    {
        // 3. New style, khoé.
        std::wstring new_khoe = L"khoé";
        CorrectionResult res = CorrectWordEx(new_khoe, L"khoes", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(!res.changed, "New-style khoe with the acute on e remains unchanged");
    }
    {
        // 4. Old style, khóe.
        std::wstring old_khoe = L"khóe";
        CorrectionResult res = CorrectWordEx(old_khoe, L"khoes", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(!res.changed, "Old-style khoe with the acute on o remains unchanged");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Advanced);
        type_string(engine, L"khoer");
        assert_eq(engine.GetDisplayString(), L"khoẻ",
                  "Engine typed khoer does not get corrected to kho with a hook");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Advanced);
        type_string(engine, L"khore");
        assert_eq(engine.GetDisplayString(), L"khoẻ",
                  "Engine typed khore does not get corrected to kho with a hook");
    }
}

void test_reconversion_caret_at_word_end() {
    std::cout << "\nRunning test_reconversion_caret_at_word_end..." << std::endl;

    // A key typed at the end of a committed word, after Space and Backspace,
    // leaves the caret at the end of what the word became. a, e, o, d and w
    // are Telex mark keys but also letters, and "b" and a left the caret
    // after the b: b, Space, Backspace, "anh" gave banh with the caret after
    // the b, and t with "anh" gave "than", the h landing after the t.
    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const std::wstring_view start : {
                 std::wstring_view(L"b"), std::wstring_view(L"d"),
                 std::wstring_view(L"t"), std::wstring_view(L"c")}) {
            std::wstring text(start);
            size_t caret = text.length();
            for (const wchar_t key : std::wstring_view(L"anh")) {
                const auto edit = BuildReconversionEdit(
                    text, caret, caret, key, method);
                if (!edit) {
                    text.insert(caret, 1, key);
                    ++caret;
                    continue;
                }
                text.replace(edit->start, edit->end - edit->start,
                             edit->replacement);
                caret = edit->start + edit->selection_start;
            }
            assert_eq(text, std::wstring(start) + L"anh",
                      "Reconverting a word letter by letter builds it in order");
            assert_true(caret == text.length(),
                        "Reconverting leaves the caret at the end of the word");
        }
        // A mark key that changes a letter rather than adding one ends there
        // too.
        for (const auto& [word, key, expected] : {
                 std::tuple{std::wstring_view(L"ba"), L'a', std::wstring_view(L"bâ")},
                 std::tuple{std::wstring_view(L"ba"), L's', std::wstring_view(L"bá")},
                 std::tuple{std::wstring_view(L"to"), L'o', std::wstring_view(L"tô")}}) {
            const auto edit = BuildReconversionEdit(
                word, word.length(), word.length(), key, method);
            assert_true(edit && edit->replacement == expected &&
                            edit->selection_start == expected.length() &&
                            edit->selection_end == expected.length(),
                        "A mark key at the end leaves the caret at the end");
        }
    }
}

void test_reconversion_caret_inside_word() {
    std::cout << "\nRunning test_reconversion_caret_inside_word..." << std::endl;

    // What a word on screen reads after one key typed at "|". A key no edit
    // comes back for is typed by the host, at the caret.
    const auto typed = [](std::wstring text, wchar_t key, InputMethod method) {
        size_t caret = text.find(L'|');
        text.erase(caret, 1);
        if (const auto edit = BuildReconversionEdit(text, caret, caret, key, method)) {
            text.replace(edit->start, edit->end - edit->start, edit->replacement);
            caret = edit->start + edit->selection_start;
        } else {
            text.insert(caret++, 1, key);
        }
        return text.insert(caret, 1, L'|');
    };
    struct Case { const wchar_t* text; wchar_t key; const wchar_t* expected; };
    const Case letters[] = {
        {L"b|an", L'h', L"bh|an"}, {L"s|a", L'p', L"sp|a"},
        {L"b|a", L'n', L"bn|a"}, {L"ch|\u1EA3n", L'g', L"chg|\u1EA3n"},
        {L"kh|\u1EE9", L't', L"kht|\u1EE9"}, {L"t|an", L'h', L"th|an"},
        {L"v|\u1EC7t", L'i', L"vi|\u1EC7t"}, {L"b|i\u1EBFn", L'g', L"bg|i\u1EBFn"}};
    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex,
                                     InputMethod::VNI}) {
        for (const Case& c : letters) {
            assert_eq(typed(c.text, c.key, method), c.expected,
                      "A letter typed inside a word goes in at the caret");
        }
    }
    // a, e and o are letters in Telex as often as they are marks.
    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const Case& c : {Case{L"tr|o", L'a', L"tra|o"},
                              Case{L"m|\u1EE7", L'a', L"m\u1EA3|u"},
                              Case{L"b|\u1ECD", L'e', L"b\u1EB9|o"},
                              Case{L"v|i", L'o', L"vo|i"}, Case{L"b|\u1EBB", L'o', L"bo|\u1EBB"},
                              // The r of tra is not to become a hook.
                              Case{L"t|ra", L'o', L"to|ra"},
                              Case{L"t|r\u1EDBi", L'u', L"tu|r\u1EDBi"}}) {
            assert_eq(typed(c.text, c.key, method), c.expected,
                      "A Telex a, e or o typed inside a word is a letter at the caret");
        }
        for (const Case& c : {Case{L"t|an", L'a', L"t|\u00E2n"},
                              Case{L"m|ai", L's', L"m|\u00E1i"},
                              Case{L"tro|ng", L'o', L"tr\u00F4|ng"},
                              Case{L"d|i", L'd', L"\u0111|i"},
                              Case{L"hu|\u01A1", L'w', L"h\u01B0\u01A1|"}}) {
            const std::wstring after = typed(c.text, c.key, method);
            std::wstring bare = after, expected = c.expected;
            std::erase(bare, L'|');
            std::erase(expected, L'|');
            assert_eq(bare, expected, "A mark key inside a word still marks it");
        }
    }

    // The same over the dictionary: a key inside a word marks letters that are
    // there, or puts its own letter at the caret, and never anything else.
    const auto bare_letters = [](std::wstring text) {
        for (wchar_t& c : text) {
            rules::VowelData vowel;
            if (rules::GetVowelData(c, vowel)) c = vowel.base;
            else if (c == L'\u0111') c = L'd';
        }
        return text;
    };
    size_t tried = 0, wrong = 0;
    for (size_t i = 0; i < speller::DICTIONARY_SIZE; i += 7) {
        const std::wstring word(speller::DICTIONARY[i]);
        const std::wstring bare = bare_letters(word);
        for (size_t caret = 1; caret < word.length(); ++caret) {
            for (wchar_t key = L'a'; key <= L'z'; ++key) {
                for (const InputMethod method : {InputMethod::Telex, InputMethod::VNI}) {
                    const auto edit = BuildReconversionEdit(word, caret, caret, key, method);
                    ++tried;
                    if (!edit) continue;
                    std::wstring after = word;
                    after.replace(edit->start, edit->end - edit->start, edit->replacement);
                    after = bare_letters(after);
                    std::wstring inserted = bare;
                    // w at the caret of a Telex word is the letter \u01B0.
                    inserted.insert(caret, 1, key == L'w' ? L'u' : key);
                    if (after == bare) continue;
                    if (after != inserted || edit->selection_start != caret + 1) ++wrong;
                }
            }
        }
    }
    assert_true(tried > 50000 && wrong == 0,
                "Inside a dictionary word a letter never lands anywhere but at the caret");
}

void test_reach_back_and_closed_diphthongs() {
    std::cout << "\nRunning test_reach_back_and_closed_diphthongs..." << std::endl;

    const auto typed = [](InputMethod method, CorrectionLevel level,
                          std::wstring_view keys) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        for (const wchar_t key : keys) {
            if (key == L'<') {
                engine.BackspaceDisplayChar();
            } else {
                engine.ProcessKey(key);
            }
        }
        return engine.GetDisplayString();
    };
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Normal,
             CorrectionLevel::Experimental}) {
        // The o that ends oeo is a letter, not a circumflex for the first o:
        // ngoằn ngoèo came out "ngồ". Reaching back across a vowel still
        // works where the vowels make a group - tuôi from "tuoio".
        assert_eq(typed(InputMethod::Telex, level, L"ngoeof"), L"ngoèo",
                  "Telex ngoeof is ngoeo with a grave");
        assert_eq(typed(InputMethod::Telex, level, L"khoeof"), L"khoèo",
                  "Telex khoeof is khoeo with a grave");
        assert_eq(typed(InputMethod::Telex, level, L"tuoio"), L"tuôi",
                  "Telex tuoio still reaches back for the circumflex");
        assert_eq(typed(InputMethod::Telex, level, L"neues"), L"nếu",
                  "Telex neues reaches back across u for the circumflex");
        // iê, uô and ươ keep the mark on their second vowel with the final
        // consonant gone, so Backspace does not make it jump.
        assert_eq(typed(InputMethod::Telex, level, L"vieetj<"), L"việ",
                  "Telex backspace leaves the dot under the e of viet");
        assert_eq(typed(InputMethod::Telex, level, L"vieetj<c"), L"việc",
                  "Telex backspace then c is viec with a dot");
        assert_eq(typed(InputMethod::Telex, level, L"dduowcj<"), L"đượ",
                  "Telex backspace leaves the dot under the o of duoc");
        assert_eq(typed(InputMethod::Telex, level, L"muoons<"), L"muố",
                  "Telex backspace leaves the acute on the o of muon");
    }
    // UniKey's Telex brackets: [ is ơ, ] is ư, typed after an onset.
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Normal}) {
        assert_eq(typed(InputMethod::Telex, level, L"t["), L"tơ",
                  "Telex t[ is to with a horn");
        assert_eq(typed(InputMethod::Telex, level, L"nh]ngx"), L"những",
                  "Telex nh]ngx is nhung with a horn and tilde");
        assert_eq(typed(InputMethod::Telex, level, L"tr][ngf"), L"trường",
                  "Telex tr][ngf is truong with both horns");
        assert_eq(typed(InputMethod::Telex, level, L"T{"), L"TƠ",
                  "Telex { is the capital o-horn");
        // Simple Telex leaves brackets alone.
        assert_eq(typed(InputMethod::SimpleTelex, level, L"t["), L"t[",
                  "Simple Telex t[ stays as typed");
    }
    // The text service hands a bracket over only where it can be ơ or ư.
    {
        const auto accepts = [](InputMethod method, std::wstring_view keys) {
            Engine engine(method);
            for (const wchar_t key : keys) {
                engine.ProcessKey(key);
            }
            return engine.AcceptsTelexBracket();
        };
        assert_true(accepts(InputMethod::Telex, L"t") &&
                        accepts(InputMethod::Telex, L"nh") &&
                        accepts(InputMethod::Telex, L"tr]") &&
                        accepts(InputMethod::Telex, L"tw"),
                    "a bracket after an onset, or onset and u-horn, is a letter");
        assert_true(!accepts(InputMethod::Telex, L"") &&
                        !accepts(InputMethod::Telex, L"a") &&
                        !accepts(InputMethod::Telex, L"arr") &&
                        !accepts(InputMethod::Telex, L"list") &&
                        !accepts(InputMethod::Telex, L"tr][") &&
                        !accepts(InputMethod::SimpleTelex, L"t") &&
                        !accepts(InputMethod::VNI, L"t"),
                    "a bracket anywhere else is a bracket");
    }

    // Quick Telex, off by default: a doubled consonant starting a word is its
    // two-letter onset. A third press gives the two letters back.
    {
        const auto quick = [](InputMethod method, CorrectionLevel level,
                              bool enabled, std::wstring_view keys) {
            Engine engine(method);
            engine.SetCorrectionLevel(level);
            engine.SetQuickTelex(enabled);
            for (const wchar_t key : keys) {
                engine.ProcessKey(key);
            }
            return engine.GetDisplayString();
        };
        struct Case {
            std::wstring_view keys;
            std::wstring_view expanded;
        };
        const Case cases[] = {
            {L"ttooi", L"thôi"},   {L"nnuwowif", L"người"}, {L"ccos", L"chó"},
            {L"kkoong", L"không"}, {L"ppair", L"phải"},     {L"ggof", L"giò"},
            {L"qqa", L"qua"},      {L"TTooi", L"Thôi"},     {L"TTOOI", L"THÔI"},
            {L"ttoi", L"thoi"},
        };
        for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
            for (const CorrectionLevel level : {
                     CorrectionLevel::Off, CorrectionLevel::Normal}) {
                for (const Case& c : cases) {
                    assert_eq(quick(method, level, true, c.keys),
                              std::wstring(c.expanded),
                              "Quick Telex expands a doubled onset");
                }
                assert_eq(quick(method, level, true, L"ttt"), L"tt",
                          "Quick Telex third press gives the letters back");
                assert_eq(quick(method, level, true, L"tieengs"), L"tiếng",
                          "Quick Telex leaves a single onset alone");
            }
        }
        assert_eq(quick(InputMethod::Telex, CorrectionLevel::Off, false, L"ttooi"),
                  L"ttôi", "Quick Telex is off unless asked for");
        assert_eq(quick(InputMethod::VNI, CorrectionLevel::Off, true, L"ttoi"),
                  L"ttoi", "Quick Telex is a Telex rule");
        assert_true(!vn_ime::IMEConfig{}.enable_quick_telex,
                    "Quick Telex is off by default");
    }

    // Alt+Backspace gives a word back as its keys; on by default.
    assert_true(vn_ime::IMEConfig{}.enable_english_restore_hotkey,
                "Alt+Backspace English restore is on by default");
    // A game in MuMu applies the text of a rewrite before its Backspace unless
    // the text waits; the wait can be tuned from the registry, within bounds.
    assert_true(vn_ime::IMEConfig{}.emulator_backspace_gap_ms == 60,
                "An emulator rewrite's text waits 60 ms behind its Backspaces");
    assert_true(vn_ime::ClampEmulatorBackspaceGapMs(0) == 0,
                "A gap of 0 sends an emulator rewrite in one go");
    assert_true(vn_ime::ClampEmulatorBackspaceGapMs(150) == 150,
                "A gap inside the bounds is kept as set");
    assert_true(vn_ime::ClampEmulatorBackspaceGapMs(60000) ==
                    vn_ime::kMaxEmulatorBackspaceGapMs,
                "A mistyped gap cannot stall typing for a minute");
    assert_true(vn_ime::IMEConfig{}.emulator_text_gap_ms == 25,
                "A change between Vietnamese letters and keys waits 25 ms in an emulator");
    // IntelliJ kept every letter at 30 ms and typed slower at 60.
    assert_true(vn_ime::IMEConfig{}.jetbrains_backspace_gap_ms == 30,
                "A JetBrains rewrite's text waits 30 ms behind its Backspaces");
    assert_true(vn_ime::IMEConfig{}.emulator_backspace_gap_ms !=
                    vn_ime::IMEConfig{}.jetbrains_backspace_gap_ms,
                "The JetBrains wait is its own, not MuMu's");
    // What it sends while Alt is still held: a masking key, then Alt let go,
    // so the host opens no menu and nothing sent after arrives as a shortcut.
    {
        INPUT inputs[3]{};
        const size_t left = vn_ime::fake_backspace::BuildAltReleaseInputs(
            false, inputs, 3);
        assert_true(left == 3 &&
                        inputs[0].ki.wVk == vn_ime::fake_backspace::kMenuMaskVirtualKey &&
                        (inputs[0].ki.dwFlags & KEYEVENTF_KEYUP) == 0 &&
                        inputs[1].ki.wVk == vn_ime::fake_backspace::kMenuMaskVirtualKey &&
                        (inputs[1].ki.dwFlags & KEYEVENTF_KEYUP) != 0 &&
                        inputs[2].ki.wVk == VK_LMENU &&
                        (inputs[2].ki.dwFlags & KEYEVENTF_KEYUP) != 0 &&
                        (inputs[2].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) == 0 &&
                        inputs[0].ki.dwExtraInfo == 0xDEADC0DEu &&
                        inputs[2].ki.dwExtraInfo == 0xDEADC0DEu,
                    "Alt release: mask key down and up, then the left Alt up, all marked");
        const size_t right = vn_ime::fake_backspace::BuildAltReleaseInputs(
            true, inputs, 3);
        assert_true(right == 3 && inputs[2].ki.wVk == VK_RMENU &&
                        (inputs[2].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0,
                    "Alt release lets go of the right Alt as an extended key");
        assert_true(vn_ime::fake_backspace::BuildAltReleaseInputs(
                        false, inputs, 2) == 0,
                    "Alt release refuses a buffer it does not fit");
    }

    // êu and uyu are vowel groups; ôe is not.
    assert_true(rules::IsValidVietnamese(L"nêu", true) &&
                    rules::IsValidVietnamese(L"kêu") &&
                    rules::IsValidVietnamese(L"khuỷu"),
                "eu with a circumflex and uyu are Vietnamese rhymes");
    assert_true(!rules::HasPlausibleVowelCluster(L"ngôe") &&
                    rules::HasPlausibleVowelCluster(L"tuôi") &&
                    rules::HasPlausibleVowelCluster(L"pây") &&
                    rules::HasPlausibleVowelCluster(L"quý"),
                "HasPlausibleVowelCluster asks only about the vowels");
}

void test_tone_placement_style() {
    std::cout << "\nRunning test_tone_placement_style..." << std::endl;

    // Where the mark goes on oa, oe and uy with nothing after them. New style
    // is the default and what the dictionary is written in; old style is the
    // same words shown the other way. Before the option, one setting mixed the
    // two: hòa at Off but hoà at Normal, khỏe beside loè, thuỷ beside hòa.
    struct Case {
        std::wstring_view keys;
        std::wstring_view new_style;
        std::wstring_view old_style;
    };
    const Case cases[] = {
        {L"hoaf", L"hoà", L"hòa"},     {L"hoas", L"hoá", L"hóa"},
        {L"hoaj", L"hoạ", L"họa"},     {L"xoaf", L"xoà", L"xòa"},
        {L"khoer", L"khoẻ", L"khỏe"},  {L"khoef", L"khoè", L"khòe"},
        {L"loef", L"loè", L"lòe"},     {L"thuyr", L"thuỷ", L"thủy"},
        {L"thuys", L"thuý", L"thúy"},  {L"tuyr", L"tuỷ", L"tủy"},
        {L"HOAF", L"HOÀ", L"HÒA"},     {L"Thuyr", L"Thuỷ", L"Thủy"},
        // One spelling whatever the style: a final consonant, a qu or gi
        // onset, and rhymes that are not oa, oe or uy.
        {L"hoafng", L"hoàng", L"hoàng"}, {L"quyr", L"quỷ", L"quỷ"},
        {L"quas", L"quá", L"quá"},     {L"cuar", L"của", L"của"},
        {L"mias", L"mía", L"mía"},     {L"tuyeets", L"tuyết", L"tuyết"},
        {L"khuya", L"khuya", L"khuya"}, {L"hoaif", L"hoài", L"hoài"},
    };
    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const CorrectionLevel level : {
                 CorrectionLevel::Off, CorrectionLevel::Normal,
                 CorrectionLevel::Experimental}) {
            for (const bool new_style : {true, false}) {
                for (const Case& c : cases) {
                    Engine engine(method);
                    engine.SetCorrectionLevel(level);
                    engine.SetNewStyleTonePlacement(new_style);
                    type_string(engine, c.keys);
                    assert_eq(engine.GetDisplayString(),
                              std::wstring(new_style ? c.new_style : c.old_style),
                              new_style ? "new-style placement at every level"
                                        : "old-style placement at every level");
                }
            }
        }
    }

    // The same words in VNI.
    {
        Engine engine(InputMethod::VNI);
        engine.SetNewStyleTonePlacement(false);
        type_string(engine, L"hoa2");
        assert_eq(engine.GetDisplayString(), L"hòa", "VNI old-style hoa2");
        engine.Clear();
        engine.SetNewStyleTonePlacement(true);
        type_string(engine, L"hoa2");
        assert_eq(engine.GetDisplayString(), L"hoà", "VNI new-style hoa2");
    }

    // The conversions change only open oa, oe and uy, and leave the rest of a
    // sentence - ASCII, other words, punctuation - exactly as it was.
    assert_eq(rules::ToOldStyleTonePlacement(
                  L"Hoà bình, sức khoẻ và thuỷ lợi - hoàng quỷ OK"),
              L"Hòa bình, sức khỏe và thủy lợi - hoàng quỷ OK",
              "ToOldStyleTonePlacement restyles only the open pairs");
    assert_eq(rules::ToNewStyleTonePlacement(L"Hòa bình, sức khỏe và thủy lợi"),
              L"Hoà bình, sức khoẻ và thuỷ lợi",
              "ToNewStyleTonePlacement is the inverse");

    // A fresh engine takes the process default, which the text service sets
    // from the configuration, so the engines it builds to replay keys agree.
    {
        const bool saved = Engine::DefaultNewStyleTonePlacement();
        Engine::SetDefaultNewStyleTonePlacement(false);
        Engine engine(InputMethod::Telex);
        type_string(engine, L"hoaf");
        const std::wstring shown = engine.GetDisplayString();
        Engine::SetDefaultNewStyleTonePlacement(saved);
        assert_eq(shown, L"hòa", "a new engine starts in the process default style");
    }

    // A correction made at commit is spelled from the dictionary; with old
    // style chosen, an old-style word is left in old style.
    {
        CommitTransformRequest request;
        request.raw_token = L"hoaf";
        request.display_token = L"hòa";
        request.method = InputMethod::Telex;
        request.correction_level = CorrectionLevel::Normal;
        request.delimiter = L' ';
        request.new_style_tone_placement = false;
        const CommitTransformDecision decision = DecideCommitTransform(request);
        assert_eq(decision.text, L"hòa",
                  "a commit leaves an old-style word in old style");
    }

    // A word that ends as a lone Telex w is w, not the u-horn shown while it
    // could still become ừ or ưa: w3schools, /w, "w." came out with ư. The
    // two-key uw is an ư the user asked for and is left alone.
    {
        const auto commit = [](InputMethod method, std::wstring_view raw,
                               std::wstring_view shown, wchar_t delimiter) {
            CommitTransformRequest request;
            request.raw_token = raw;
            request.display_token = shown;
            request.method = method;
            request.correction_level = CorrectionLevel::Normal;
            request.delimiter = delimiter;
            return DecideCommitTransform(request).text;
        };
        for (const wchar_t delimiter : {L'.', L'3', L'/', L' ', L'\0'}) {
            assert_eq(commit(InputMethod::Telex, L"w", L"ư", delimiter), L"w",
                      "a word ending as a lone Telex w is w");
        }
        assert_eq(commit(InputMethod::Telex, L"W", L"Ư", L'.'), L"W",
                  "a word ending as a lone capital Telex W is W");
        assert_eq(commit(InputMethod::Telex, L"uw", L"ư", L' '), L"ư",
                  "uw is an u-horn the user asked for");
        assert_eq(commit(InputMethod::Telex, L"wf", L"ừ", L' '), L"ừ",
                  "wf is still u-horn with a grave");
    }

    // New style is the default, and a registry from before the option reads
    // as new style.
    {
        vn_ime::IMEConfig config;
        assert_true(config.new_style_tone_placement,
                    "new-style tone placement is the default");
    }
}

void test_standalone_w_is_u_horn() {
    std::cout << "\nRunning test_standalone_w_is_u_horn..." << std::endl;

    const auto typed = [](InputMethod method, CorrectionLevel level,
                          std::wstring_view keys) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        return engine.GetDisplayString();
    };

    // A w with no vowel before it is ư in Telex, whatever follows. It used to
    // be read as a horn or breve typed early for the next vowel whenever one
    // came, so chwa was "chă", lwu "lư", and nwowcs "nớc" - the ư vanishing
    // the moment the o was typed.
    struct Case {
        std::wstring_view keys;
        std::wstring_view telex;
    };
    const Case cases[] = {
        {L"chwa", L"chưa"},   {L"mwa", L"mưa"},       {L"vwfa", L"vừa"},
        {L"lwu", L"lưu"},     {L"cwus", L"cứu"},      {L"gwir", L"gửi"},
        {L"nwowcs", L"nước"}, {L"ddwowngf", L"đường"}, {L"trwowngf", L"trường"},
        {L"mwowif", L"mười"}, {L"twowng", L"tương"},  {L"hwowng", L"hương"},
        {L"w", L"ư"},         {L"W", L"Ư"},           {L"wf", L"ừ"},
        {L"wa", L"ưa"},       {L"wng", L"ưng"},       {L"wowcs", L"ước"},
        {L"wowts", L"ướt"},   {L"wu", L"ưu"},
        // A second w gives the ư back as w and is a w itself, and any after
        // that are letters: there was no way to type exactly ww - two
        // presses made w and a third made www. A w that marked a vowel is
        // still taken back singly, "aww" is aw.
        {L"ww", L"ww"},       {L"www", L"www"},       {L"wwww", L"wwww"},
        {L"Ww", L"Ww"},       {L"aww", L"aw"},        {L"uww", L"uw"},
        {L"owwn", L"own"},
        {L"nhwngx", L"những"}, {L"thwj", L"thự"},
    };
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Normal,
             CorrectionLevel::Experimental}) {
        for (const Case& c : cases) {
            assert_eq(typed(InputMethod::Telex, level, c.keys),
                      std::wstring(c.telex),
                      "Telex standalone w is u-horn");
        }
        // The early horn is kept for the words that need it: there is no
        // u-horn reading of vwat, ưa taking no final consonant.
        assert_eq(typed(InputMethod::Telex, level, L"vwatj"), L"vặt",
                  "Telex vwatj still puts the breve on the a");
        // English that starts with w is not Vietnamese once it is typed.
        for (const std::wstring_view english : {
                 std::wstring_view(L"web"), std::wstring_view(L"wifi"),
                 std::wstring_view(L"windows"), std::wstring_view(L"word"),
                 std::wstring_view(L"want"), std::wstring_view(L"was"),
                 std::wstring_view(L"way"), std::wstring_view(L"www"),
                 std::wstring_view(L"world")}) {
            assert_eq(typed(InputMethod::Telex, level, english),
                      std::wstring(english),
                      "Telex English starting with w stays English");
        }
        // A word no list knows is handed back as typed once it cannot be
        // Vietnamese - from Normal up. Off shows what the Telex rules make of
        // the keys and nothing else, as it does for "swift", so there it is
        // ưget, which is also what Telex gives anywhere else.
        if (level != CorrectionLevel::Off) {
            assert_eq(typed(InputMethod::Telex, level, L"wget"), L"wget",
                      "Telex unlisted English starting with w stays English");
        }
    }

    // Simple Telex is Telex without the lone w: the w only ever marks a vowel
    // typed before it. Until now the two were the same code path in every
    // branch, so choosing Simple Telex changed nothing.
    for (const std::wstring_view keys : {
             std::wstring_view(L"w"), std::wstring_view(L"wf"),
             std::wstring_view(L"tw"), std::wstring_view(L"ww"),
             std::wstring_view(L"nhwng"), std::wstring_view(L"chwa")}) {
        assert_eq(typed(InputMethod::SimpleTelex, CorrectionLevel::Off, keys),
                  std::wstring(keys),
                  "Simple Telex leaves a lone w alone");
    }
    assert_eq(typed(InputMethod::SimpleTelex, CorrectionLevel::Off, L"nhuwngx"),
              L"những", "Simple Telex uw is still u-horn");
    assert_eq(typed(InputMethod::SimpleTelex, CorrectionLevel::Off, L"nuwowcs"),
              L"nước", "Simple Telex uwow is still u-horn and o-horn");
    assert_eq(typed(InputMethod::SimpleTelex, CorrectionLevel::Off, L"aw"),
              L"ă", "Simple Telex aw is still a-breve");
}

void test_realtime_modifier_tone_before_vowel() {
    std::cout << "\nRunning test_realtime_modifier_tone_before_vowel..." << std::endl;

    // Telex cases
    {
        Engine engine(InputMethod::Telex);
        engine.SetAutoCorrect(false); // disable speller to test pure engine behavior
        
        type_string(engine, L"vwatj");
        assert_eq(engine.GetDisplayString(), L"vặt", "Telex realtime vwatj -> vặt");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetAutoCorrect(false);
        
        type_string(engine, L"vwt");
        assert_eq(engine.GetDisplayString(), L"vưt", "Telex realtime vwt -> vưt");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetAutoCorrect(false);
        
        type_string(engine, L"vws");
        assert_eq(engine.GetDisplayString(), L"vứ", "Telex realtime vws -> vứ");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetAutoCorrect(false);
        
        type_string(engine, L"vwat");
        assert_eq(engine.GetDisplayString(), L"văt", "Telex realtime vwat -> văt");
    }

    // VNI cases
    {
        Engine engine(InputMethod::VNI);
        engine.SetAutoCorrect(false);
        
        type_string(engine, L"v6ay5");
        assert_eq(engine.GetDisplayString(), L"vậy", "VNI realtime v6ay5 -> vậy");
    }
    {
        Engine engine(InputMethod::VNI);
        engine.SetAutoCorrect(false);
        
        type_string(engine, L"v6t");
        assert_eq(engine.GetDisplayString(), L"v6t", "VNI realtime v6t -> v6t (literal flush)");
    }
    {
        Engine engine(InputMethod::VNI);
        engine.SetAutoCorrect(false);
        
        type_string(engine, L"v7e");
        assert_eq(engine.GetDisplayString(), L"v7e", "VNI realtime v7e -> v7e (incompatible, literal flush)");
    }
    {
        Engine engine(InputMethod::VNI);
        engine.SetAutoCorrect(false);
        
        type_string(engine, L"v1a");
        assert_eq(engine.GetDisplayString(), L"vá", "VNI realtime v1a -> vá");
    }
    {
        Engine engine(InputMethod::VNI);
        engine.SetAutoCorrect(false);
        
        type_string(engine, L"2a");
        assert_eq(engine.GetDisplayString(), L"2a", "VNI realtime 2a -> 2a (starts with digit bypass)");
    }
}

void test_redundant_horn_key_dropping_for_uy() {
    std::cout << "\nRunning test_redundant_horn_key_dropping_for_uy..." << std::endl;

    // Telex tests under default Normal correction level
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        type_string(engine, L"uyewe");
        assert_eq(engine.GetDisplayString(), L"uyê", "Telex uyewe -> uyê (redundant w dropped)");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        type_string(engine, L"uyewen");
        assert_eq(engine.GetDisplayString(), L"uyên", "Telex uyewen -> uyên (redundant w dropped)");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        type_string(engine, L"uyew");
        assert_eq(engine.GetDisplayString(), L"uye", "Telex uyew -> uye (redundant w dropped)");
    }
    
    // Telex test under Off level (no dropping)
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Off);
        type_string(engine, L"uyew");
        assert_eq(engine.GetDisplayString(), L"ưye", "Telex uyew -> ưye under Off level");
    }

    // VNI tests under default Normal correction level
    {
        Engine engine(InputMethod::VNI);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        type_string(engine, L"uye67n");
        assert_eq(engine.GetDisplayString(), L"uyên", "VNI uye67n -> uyên (redundant 7 dropped)");
    }
    {
        Engine engine(InputMethod::VNI);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        type_string(engine, L"uye76n");
        assert_eq(engine.GetDisplayString(), L"uyên", "VNI uye76n -> uyên (redundant 7 dropped)");
    }
    {
        Engine engine(InputMethod::VNI);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        type_string(engine, L"uye7");
        assert_eq(engine.GetDisplayString(), L"uye", "VNI uye7 -> uye (redundant 7 dropped)");
    }

    // VNI test under Off level (no dropping)
    {
        Engine engine(InputMethod::VNI);
        engine.SetCorrectionLevel(CorrectionLevel::Off);
        type_string(engine, L"uye7");
        assert_eq(engine.GetDisplayString(), L"ưye", "VNI uye7 -> ưye under Off level");
    }
}

void test_stale_modifier_override_correction() {
    std::cout << "\nRunning test_stale_modifier_override_correction..." << std::endl;

    {
        Engine engine(InputMethod::VNI);
        type_string(engine, L"ho7a8");
        assert_eq(engine.GetDisplayString(), L"hoă",
                  "VNI Normal keeps latest 8: ho7a8 -> hoă");
        assert_eq(engine.GetRawString(), L"ho7a8",
                  "VNI stale modifier correction preserves raw keys");

        engine.Backspace();
        assert_eq(engine.GetRawString(), L"ho7a",
                  "VNI stale modifier Backspace removes only latest raw key");
        assert_eq(engine.GetDisplayString(), L"hơa",
                  "VNI stale modifier Backspace restores the remaining 7 effect");
        engine.ProcessKey(L'8');
        assert_eq(engine.GetDisplayString(), L"hoă",
                  "VNI stale modifier correction reapplies after retyping 8");
    }

    assert_engine_output(InputMethod::VNI, L"ho7ac8", L"hoăc",
                         "VNI stale horn before post-coda 8 -> hoăc");
    assert_engine_output(InputMethod::VNI, L"ho7ac85", L"hoặc",
                         "VNI ho7ac85 -> hoặc");
    assert_engine_output(InputMethod::VNI, L"ho7ac58", L"hoặc",
                         "VNI stale horn correction supports tone before 8");
    assert_engine_output(InputMethod::VNI, L"ho6ac85", L"hoặc",
                         "VNI stale circumflex before 8 -> hoặc");
    assert_engine_output(InputMethod::VNI, L"Ho7ac85", L"Hoặc",
                         "VNI stale modifier correction preserves title case");

    {
        Engine engine(InputMethod::VNI);
        engine.SetCorrectionLevel(CorrectionLevel::Off);
        type_string(engine, L"ho7a8");
        assert_eq(engine.GetDisplayString(), L"hơă",
                  "VNI Off does not remove the stale modifier");
    }
    for (const CorrectionLevel level : {
             CorrectionLevel::Advanced,
             CorrectionLevel::Experimental}) {
        Engine engine(InputMethod::VNI);
        engine.SetCorrectionLevel(level);
        type_string(engine, L"ho7ac85");
        assert_eq(engine.GetDisplayString(), L"hoặc",
                  "VNI Advanced/Experimental inherits stale modifier correction");
    }

    assert_engine_output(InputMethod::Telex, L"hoaw", L"hoă",
                         "Telex oa+w targets breve on a");
    assert_engine_output(InputMethod::Telex, L"hoawcj", L"hoặc",
                         "Telex canonical hoawcj -> hoặc");
    assert_engine_output(InputMethod::Telex, L"hoacwj", L"hoặc",
                         "Telex post-coda w in hoacwj -> hoặc");
    assert_engine_output(InputMethod::Telex, L"howaw", L"hoă",
                         "Telex keeps latest w: howaw -> hoă");
    assert_engine_output(InputMethod::Telex, L"howawcj", L"hoặc",
                         "Telex howawcj -> hoặc");
    assert_engine_output(InputMethod::Telex, L"howacwj", L"hoặc",
                         "Telex stale w supports post-coda modifier");
    assert_engine_output(InputMethod::Telex, L"hooacwj", L"hoặc",
                         "Telex stale oo modifier is removed before latest w");
    assert_engine_output(InputMethod::Telex, L"aaw", L"ă",
                         "Telex latest w overrides stale aa modifier");
    assert_engine_output(InputMethod::SimpleTelex, L"howacwj", L"hoặc",
                         "SimpleTelex inherits stale modifier correction");

    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Off);
        type_string(engine, L"howaw");
        assert_eq(engine.GetDisplayString(), L"hơă",
                  "Telex Off does not remove the stale modifier");
    }
    for (const CorrectionLevel level : {
             CorrectionLevel::Advanced,
             CorrectionLevel::Experimental}) {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(level);
        type_string(engine, L"howacwj");
        assert_eq(engine.GetDisplayString(), L"hoặc",
                  "Telex Advanced/Experimental inherits stale modifier correction");
    }

    {
        const auto result = speller::CorrectWordEx(
            L"hơă", L"ho7a8", CorrectionLevel::Normal,
            InputMethod::VNI);
        assert_true(result.changed,
                    "Stale modifier correction reports a changed candidate");
        assert_eq(result.word, L"hoă",
                  "Stale modifier correction candidate is hoă");
        assert_true(
            result.kind == speller::CorrectionKind::StaleModifierOverride,
            "Stale modifier correction reports its dedicated kind");
        assert_true(result.high_confidence,
                    "Stale modifier correction is high confidence");
    }
    {
        const auto result = speller::CorrectWordEx(
            L"hơă", L"ho7a8a7a8a7a8", CorrectionLevel::Normal,
            InputMethod::VNI);
        assert_true(
            result.kind != speller::CorrectionKind::StaleModifierOverride,
            "Stale modifier correction rejects excessive modifier events");
    }

    assert_engine_output(InputMethod::Telex, L"uow", L"ươ",
                         "Telex valid uow horn pair remains unchanged");
    assert_engine_output(InputMethod::Telex, L"aww", L"aw",
                         "Telex ww escape after a remains unchanged");
    assert_engine_output(InputMethod::Telex, L"uww", L"uw",
                         "Telex ww escape after u remains unchanged");
    assert_engine_output(InputMethod::VNI, L"a68", L"ă",
                         "VNI same-vowel a68 override remains unchanged");
    assert_engine_output(InputMethod::VNI, L"a86", L"â",
                         "VNI same-vowel a86 override remains unchanged");
    assert_engine_output(InputMethod::VNI, L"thuo7c65", L"thuộc",
                         "VNI valid multi-modifier sequence remains unchanged");
    assert_engine_output(InputMethod::VNI, L"u77", L"u7",
                         "VNI doubled modifier escape remains unchanged");

    for (const std::wstring_view english : {
             L"power", L"hardware", L"download", L"workflow"}) {
        assert_engine_output(InputMethod::Telex, english,
                             std::wstring(english),
                             "English word remains protected from modifier recovery");
    }
}

void test_auto_word_segmentation_candidates() {
    std::cout << "\nRunning test_auto_word_segmentation_candidates..." << std::endl;

    auto build_from_engine = [](
        InputMethod method,
        std::wstring_view raw,
        CorrectionLevel level = CorrectionLevel::Experimental) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
        engine.SetSmartContextProtection(false);
        type_string(engine, raw);
        return speller::BuildAutoWordSegmentationCandidate(
            raw, engine.GetDisplayString(), method, level);
    };

    const auto vni = build_from_engine(InputMethod::VNI, L"tuttat1");
    assert_true(vni.has_value() && vni->high_confidence &&
                    vni->score >= 1500 && vni->runner_up_score == 0,
                "VNI attached token produces one high-confidence candidate");
    if (vni) {
        assert_eq(vni->text, L"t\u00FAt t\u00E1t",
                  "VNI tuttat1 segments to t\u00FAt t\u00E1t");
    }

    const auto telex = build_from_engine(InputMethod::Telex, L"tuttats");
    assert_true(telex.has_value(),
                "Telex attached token produces a segmentation candidate");
    if (telex) {
        assert_eq(telex->text, L"t\u00FAt t\u00E1t",
                  "Telex tuttats segments to t\u00FAt t\u00E1t");
    }

    const auto simple_telex =
        build_from_engine(InputMethod::SimpleTelex, L"tuttats");
    assert_true(simple_telex.has_value(),
                "Simple Telex shares method-aware segmentation evidence");

    const auto vni_per_syllable =
        speller::BuildAutoWordSegmentationCandidate(
            L"hoang2hon6", L"hoang2hon6", InputMethod::VNI,
            CorrectionLevel::Experimental);
    assert_true(vni_per_syllable.has_value(),
                "VNI per-syllable evidence produces a segmentation candidate");
    if (vni_per_syllable) {
        assert_eq(vni_per_syllable->text, L"ho\u00E0ng h\u00F4n",
                  "VNI hoang2hon6 segments to ho\u00E0ng h\u00F4n");
    }

    const auto telex_per_syllable =
        speller::BuildAutoWordSegmentationCandidate(
            L"hoangfhoon", L"hoangfhoon", InputMethod::Telex,
            CorrectionLevel::Experimental);
    assert_true(telex_per_syllable.has_value(),
                "Telex per-syllable evidence produces a segmentation candidate");
    if (telex_per_syllable) {
        assert_eq(telex_per_syllable->text, L"ho\u00E0ng h\u00F4n",
                  "Telex hoangfhoon segments to ho\u00E0ng h\u00F4n");
    }

    struct DynamicBigramCase {
        InputMethod method;
        std::wstring_view raw;
        std::wstring_view expected;
    };
    for (const DynamicBigramCase& test_case : {
             DynamicBigramCase{
                 InputMethod::VNI, L"may1tinh1",
                 L"m\u00E1y t\u00EDnh"},
             DynamicBigramCase{
                 InputMethod::Telex, L"maystinhs",
                 L"m\u00E1y t\u00EDnh"},
             DynamicBigramCase{
                 InputMethod::VNI, L"phan62mem62",
                 L"ph\u1EA7n m\u1EC1m"},
             DynamicBigramCase{
                 InputMethod::Telex, L"phaanfmeemf",
                 L"ph\u1EA7n m\u1EC1m"},
             DynamicBigramCase{
                 InputMethod::VNI, L"viet65nam",
                 L"Vi\u1EC7t Nam"},
             DynamicBigramCase{
                 InputMethod::Telex, L"vieetjnam",
                 L"Vi\u1EC7t Nam"},
             DynamicBigramCase{
                 InputMethod::VNI, L"kie63mtra",
                 L"ki\u1EC3m tra"},
             DynamicBigramCase{
                 InputMethod::Telex, L"kieemrtra",
                 L"ki\u1EC3m tra"},
             DynamicBigramCase{
                 InputMethod::VNI, L"kinhnghie65m",
                 L"kinh nghi\u1EC7m"},
             DynamicBigramCase{
                 InputMethod::Telex, L"kinhnghieemj",
                 L"kinh nghi\u1EC7m"},
             DynamicBigramCase{
                 InputMethod::VNI, L"phongphu1",
                 L"phong ph\u00FA"},
             DynamicBigramCase{
                 InputMethod::Telex, L"phongphus",
                 L"phong ph\u00FA"},
         }) {
        const auto candidate = build_from_engine(
            test_case.method, test_case.raw);
        assert_true(
            candidate.has_value(),
            "Dynamic split finds a curated two-word bigram");
        if (candidate) {
            assert_eq(
                candidate->text, std::wstring(test_case.expected),
                "Dynamic split replays both words with method-specific keys");
        }
    }

    assert_true(
        speller::BuildAutoWordSegmentationCandidate(
            L"tuttat1", L"tuttat1", InputMethod::VNI,
            CorrectionLevel::Experimental).has_value() &&
        speller::BuildAutoWordSegmentationCandidate(
            L"tuttats", L"tuttats", InputMethod::Telex,
            CorrectionLevel::Experimental).has_value() &&
        speller::BuildAutoWordSegmentationCandidate(
            L"tuttats", L"tuttats", InputMethod::SimpleTelex,
            CorrectionLevel::Experimental).has_value(),
        "Builder derives evidence when the runtime display is raw literal");

    const auto title_case = speller::BuildAutoWordSegmentationCandidate(
        L"Tuttat1", L"Tutt\u00E1t", InputMethod::VNI,
        CorrectionLevel::Experimental);
    assert_true(title_case.has_value(),
                "Segmentation accepts explicit title casing");
    if (title_case) {
        assert_eq(title_case->text, L"T\u00FAt t\u00E1t",
                  "Segmentation preserves title casing");
    }

    const auto upper_case = speller::BuildAutoWordSegmentationCandidate(
        L"TUTTAT1", L"TUTT\u00C1T", InputMethod::VNI,
        CorrectionLevel::Experimental);
    assert_true(upper_case.has_value(),
                "Experimental segmentation accepts uppercase input");
    if (upper_case) {
        assert_eq(upper_case->text, L"T\u00DAT T\u00C1T",
                  "Segmentation preserves all-uppercase casing");
    }

    assert_true(
        !speller::BuildAutoWordSegmentationCandidate(
             L"tuttat2", L"tutt\u00E0t", InputMethod::VNI,
             CorrectionLevel::Experimental) &&
        !speller::BuildAutoWordSegmentationCandidate(
             L"tuttat1", L"tutt\u00E1t", InputMethod::Telex,
             CorrectionLevel::Experimental),
        "Wrong explicit tone or input-method key rejects the candidate");

    assert_true(
        !speller::BuildAutoWordSegmentationCandidate(
             L"banhang", L"banhang", InputMethod::Telex,
             CorrectionLevel::Experimental) &&
        !speller::BuildAutoWordSegmentationCandidate(
             L"banhangf", L"banh\u00E0ng", InputMethod::Telex,
             CorrectionLevel::Experimental) &&
        !speller::BuildAutoWordSegmentationCandidate(
             L"banhang2", L"banh\u00E0ng", InputMethod::VNI,
             CorrectionLevel::Experimental),
        "Missing evidence and tied banhang candidates remain unchanged");
    assert_true(
        speller::CuratedWordSegmentationBigramCount() >= 600 &&
            speller::HasCuratedWordSegmentationPhrase(
            L"b\u1EA1n h\u00E0ng") &&
            speller::HasCuratedWordSegmentationPhrase(
                L"ph\u1EA7n m\u1EC1m") &&
            !speller::HasCuratedWordSegmentationPhrase(
                L"b\u1EA3n h\u00E0ng"),
        "Ambiguous phrase data contains bạn hàng, not bản hàng");

    assert_true(
        !build_from_engine(
             InputMethod::VNI, L"tuttat1", CorrectionLevel::Off) &&
        !build_from_engine(
             InputMethod::Telex, L"tuttats", CorrectionLevel::Normal) &&
        !build_from_engine(
             InputMethod::Telex, L"tuttats", CorrectionLevel::Advanced),
        "Only Experimental enables auto segmentation");

    const auto shaped_vni = speller::BuildAutoWordSegmentationCandidate(
        L"sanxuat61", L"sanxuat61", InputMethod::VNI,
        CorrectionLevel::Experimental);
    assert_true(shaped_vni.has_value(),
                "VNI vowel-shape evidence can select a curated phrase");
    if (shaped_vni) {
        assert_eq(shaped_vni->text, L"s\u1EA3n xu\u1EA5t",
                  "Segmentation preserves explicit VNI vowel shape and tone");
    }

    const std::wstring long_raw(
        speller::kMaxAutoWordSegmentationRawLength + 1, L'a');
    assert_true(
        !speller::BuildAutoWordSegmentationCandidate(
             long_raw, long_raw, InputMethod::Telex,
             CorrectionLevel::Experimental),
        "Auto segmentation rejects raw tokens longer than 24 characters");

    constexpr size_t kWarmupIterations = 100;
    constexpr size_t kLatencyIterations = 10000;
    size_t observed_candidates = 0;
    for (size_t iteration = 0; iteration < kWarmupIterations; ++iteration) {
        observed_candidates +=
            speller::BuildAutoWordSegmentationCandidate(
                L"tuttats", L"tutt\u00E1t", InputMethod::Telex,
                CorrectionLevel::Experimental).has_value();
    }
    const auto start = std::chrono::steady_clock::now();
    for (size_t iteration = 0; iteration < kLatencyIterations; ++iteration) {
        observed_candidates +=
            speller::BuildAutoWordSegmentationCandidate(
                L"tuttats", L"tutt\u00E1t", InputMethod::Telex,
                CorrectionLevel::Experimental).has_value();
    }
    const double latency_us = std::chrono::duration<double, std::micro>(
        std::chrono::steady_clock::now() - start).count() /
        static_cast<double>(kLatencyIterations);
    std::cout << "  Auto word segmentation candidate average: "
              << latency_us << " us/call" << std::endl;
    assert_true(
        observed_candidates == kWarmupIterations + kLatencyIterations,
        "Segmentation latency loop retains every candidate");
    assert_true(latency_us < 1000.0,
                "Segmentation candidate builder stays under 1 ms/call");
}

void test_auto_word_segmentation_commit_decision() {
    std::cout << "\nRunning test_auto_word_segmentation_commit_decision..."
              << std::endl;

    const auto decide = [](
        std::wstring_view raw, std::wstring_view display,
        InputMethod method,
        wchar_t delimiter = L' ',
        CorrectionLevel level = CorrectionLevel::Experimental,
        bool enabled = true,
        bool secure = false,
        bool shorthand = false) {
        return DecideCommitTransform({
            raw, display, method, level, delimiter,
            enabled, secure, shorthand,
        });
    };

    const auto vni = decide(L"tuttat1", L"tuttat1", InputMethod::VNI);
    assert_true(
        vni.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::WordSegmentation,
        "Commit decision accepts VNI raw-literal runtime display");
    assert_eq(vni.text, L"t\u00FAt t\u00E1t",
              "VNI commit decision segments raw-literal token");

    const auto telex = decide(
        L"tuttats", L"tuttats", InputMethod::Telex);
    assert_true(
        telex.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::WordSegmentation,
        "Commit decision accepts Telex raw-literal runtime display");
    assert_eq(telex.text, L"t\u00FAt t\u00E1t",
              "Telex commit decision segments raw-literal token");

    const auto per_syllable_vni = decide(
        L"hoang2hon6", L"hoang2hon6", InputMethod::VNI);
    assert_true(
        per_syllable_vni.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::WordSegmentation,
        "Commit decision accepts canonical VNI keys for both syllables");
    assert_eq(per_syllable_vni.text, L"ho\u00E0ng h\u00F4n",
              "VNI commit decision segments hoang2hon6");

    const auto kiem_tra_vni = decide(
        L"kie63mtra", L"kie63mtra", InputMethod::VNI);
    assert_true(
        kiem_tra_vni.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::WordSegmentation,
        "Commit decision recognizes VNI kiem tra bigram");
    assert_eq(kiem_tra_vni.text, L"ki\u1EC3m tra",
              "VNI commit decision segments kie63mtra");

    const auto english = decide(
        L"access", L"access", InputMethod::Telex);
    assert_true(
        english.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::None &&
            english.text == L"access",
        "Exact common English token bypasses commit segmentation");

    // A pair is two positions in DICTIONARY, so the lookups that replaced the
    // phrase strings have to agree with the dictionary they index.
    {
        const int first = speller::DictionaryIndexOf(L"chúng");
        const int second = speller::DictionaryIndexOf(L"tôi");
        assert_true(first >= 0 && second >= 0,
                    "Both halves of a pair are dictionary syllables");
        assert_true(speller::DictionarySyllable(first) == L"chúng" &&
                        speller::DictionarySyllable(second) == L"tôi",
                    "A dictionary position round-trips to its syllable");
        assert_true(speller::HasVietnameseBigram(first, second),
                    "chúng tôi is a pair the table holds");
        assert_true(!speller::HasVietnameseBigram(second, first),
                    "The table is ordered: tôi chúng is not chúng tôi");
        assert_true(speller::DictionaryIndexOf(L"zzzz") < 0,
                    "A word the dictionary lacks has no position");
        assert_true(!speller::HasVietnameseBigram(-1, second) &&
                        !speller::HasVietnameseBigram(first, -1),
                    "A missing half is not a pair");
        assert_true(speller::DictionarySyllable(-1).empty() &&
                        speller::DictionarySyllable(1 << 20).empty(),
                    "An out-of-range position yields nothing");
    }
    // A word is not two words. "học" has a boundary in it - "họ" and "có" are
    // both real - so the splitter used to cut a correctly typed syllable in
    // half. Asking the dictionary first closes the whole class: eight of the
    // dictionary's own syllables were being split, and none is now.
    {
        for (const wchar_t* raw : {L"hocj", L"namas", L"chonos", L"nocos"}) {
            Engine engine(InputMethod::Telex);
            engine.SetCorrectionLevel(CorrectionLevel::Off);
            for (const wchar_t* key = raw; *key; ++key) {
                engine.ProcessKey(*key);
            }
            const std::wstring display = engine.GetDisplayString();
            if (!speller::IsInDictionary(display)) {
                continue;  // only the ones that really are one word
            }
            const auto decided = decide(raw, display, InputMethod::Telex);
            assert_eq(decided.text, display,
                      "A token that is already a word is never segmented");
        }
    }
    // It costs the pairs whose halves run together spell a third word - ten of
    // the 6,269 the table can split, and in each the single word is the
    // commoner reading. The pairs that do not collide still split.
    {
        const auto still = decide(L"chungstooi", L"chungstooi",
                                  InputMethod::Telex);
        assert_eq(still.text, L"chúng tôi",
                  "A pair that is not also one word still segments");
    }
    // One table, two thresholds. Segmentation invents a cut with every pair it
    // is allowed, so it reads only the ones marked common enough; the word the
    // corrector consults to break a tie reads the whole table. A pair the
    // corpus ranks deep is therefore in the table and not available to split.
    {
        const auto at_commit = [](std::wstring_view previous,
                                  std::wstring_view raw,
                                  InputMethod method,
                                  CorrectionLevel level) {
            Engine engine(method);
            engine.SetCorrectionLevel(level);
            for (wchar_t key : raw) {
                engine.ProcessKey(key);
            }
            CommitTransformRequest request;
            request.raw_token = raw;
            request.display_token = engine.GetDisplayString();
            request.method = method;
            request.correction_level = level;
            request.delimiter = L' ';
            request.previous_token = previous;
            return DecideCommitTransform(request).text;
        };

        // "phood" is phố or phổ and the keys do not say; "thành phố" is a pair
        // the corpus recorded and "thành phổ" is not.
        assert_eq(at_commit(L"thành", L"phood", InputMethod::Telex,
                            CorrectionLevel::Experimental),
                  L"phố", "The previous word decides between two readings");
        assert_eq(at_commit(L"dân", L"sood", InputMethod::Telex,
                            CorrectionLevel::Experimental),
                  L"số", "dân số is chosen over dân sổ");
        // "tie6nr" is tiễn or tiện; "thuận tiện" is the recorded pair. This
        // was "sử dungr", whose keys have no digit for VNI to read r as one.
        assert_eq(at_commit(L"thuận", L"tie6nr", InputMethod::VNI,
                            CorrectionLevel::Experimental),
                  L"tiện", "VNI reads the previous word the same way");
        assert_eq(at_commit(L"sử", L"dungr", InputMethod::VNI,
                            CorrectionLevel::Experimental),
                  L"dungr", "VNI dungr, with no digit, is left as typed");

        // Experimental only. Below it the corrector declines as before.
        for (CorrectionLevel level : {CorrectionLevel::Normal,
                                      CorrectionLevel::Advanced}) {
            assert_eq(at_commit(L"thành", L"phood", InputMethod::Telex, level),
                      L"phood",
                      "Context is not consulted below Experimental");
        }
        // No previous word, and a previous word the dictionary does not know:
        // both are silence, not a guess.
        assert_eq(at_commit(L"", L"phood", InputMethod::Telex,
                            CorrectionLevel::Experimental),
                  L"phood", "No context means no decision");
        assert_eq(at_commit(L"zzzz", L"phood", InputMethod::Telex,
                            CorrectionLevel::Experimental),
                  L"phood", "An unknown previous word decides nothing");
    }
    // The table is lowercase because DICTIONARY is, so the handful of pairs
    // that are place names carry their capitals beside it. Without that,
    // "vietnam" would segment to "việt nam".
    {
        const auto proper = decide(L"vieejtnam", L"vieejtnam",
                                   InputMethod::Telex);
        assert_eq(proper.text, L"Việt Nam",
                  "A proper-noun pair keeps its capitals");
        const auto river = decide(L"soonghoongf", L"soonghoongf",
                                  InputMethod::Telex);
        assert_eq(river.text, L"sông Hồng",
                  "Only the capitalised half is capitalised");
    }

    for (const auto& blocked : {
             decide(L"tuttats", L"tuttats", InputMethod::Telex,
                    L' ', CorrectionLevel::Experimental, false),
             decide(L"tuttats", L"tuttats", InputMethod::Telex,
                    L' ', CorrectionLevel::Normal),
             decide(L"tuttats", L"tuttats", InputMethod::Telex,
                    L' ', CorrectionLevel::Advanced),
             decide(L"tuttats", L"tuttats", InputMethod::Telex, L'.'),
             decide(L"tuttats", L"tuttats", InputMethod::Telex,
                    L' ', CorrectionLevel::Experimental, true, true)}) {
        assert_true(
            blocked.transform_kind ==
                    vn_ime::CommitUndoEntry::TransformKind::None &&
                blocked.text == L"tuttats",
            "Option, level, delimiter, and secure gates preserve original text");
    }

    assert_true(
        IsNarrowSegmentationProtectedToken(
            L"toan@gmail.com") &&
            IsNarrowSegmentationProtectedToken(L"sha256") &&
            !IsNarrowSegmentationProtectedToken(L"hoang2hon6"),
        "Smart Context blocks email/code without blocking VNI phrase evidence");

    const auto shorthand = decide(
        L"vn", L"Vi\u1EC7t Nam", InputMethod::Telex,
        L' ', CorrectionLevel::Experimental, true, false, true);
    assert_true(
        shorthand.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::ShorthandExpansion &&
            shorthand.text == L"Vi\u1EC7t Nam",
        "Exact shorthand takes precedence over segmentation");

    const auto title = decide(
        L"Tuttat1", L"Tuttat1", InputMethod::VNI);
    assert_eq(title.text, L"T\u00FAt t\u00E1t",
              "Commit decision preserves title casing");

    const auto direct_parity = decide(
        L"tuttats", L"tuttats", InputMethod::SimpleTelex);
    assert_true(
        direct_parity.transform_kind == telex.transform_kind &&
            direct_parity.text == telex.text,
        "Shared commit decision gives TSF/direct-inline parity");

    const auto web_space_plan = DecideHostOwnedSpaceCommit(
        true, true, false, true, false);
    assert_true(
        web_space_plan.target == HostOwnedSpaceCommitTarget::Composition &&
            web_space_plan.host_owned_commit_delimiter == L' ' &&
            web_space_plan.ime_insertion_character == L'\0' &&
            web_space_plan.pass_key_to_host,
        "Web native Space supplies transform boundary without IME insertion");
    assert_true(
        ResolveCommitTransformDelimiter(
            web_space_plan.ime_insertion_character,
            web_space_plan.host_owned_commit_delimiter) == L' ',
        "Host-owned web Space reaches the shared commit transform");

    const auto word_composition_space_plan = DecideHostOwnedSpaceCommit(
        true, false, true, true, false);
    const auto word_direct_space_plan = DecideHostOwnedSpaceCommit(
        true, false, true, false, true);
    assert_true(
        word_composition_space_plan.target ==
                HostOwnedSpaceCommitTarget::Composition &&
            word_direct_space_plan.target ==
                HostOwnedSpaceCommitTarget::DirectInline &&
            word_direct_space_plan.host_owned_commit_delimiter == L'\0' &&
            word_direct_space_plan.ime_insertion_character == L' ' &&
            !word_direct_space_plan.pass_key_to_host &&
            ResolveCommitTransformDelimiter(
                word_direct_space_plan.ime_insertion_character,
                word_direct_space_plan.host_owned_commit_delimiter) == L' ',
        "Word direct-inline Space stays inside the edit-session transaction");

    const auto native_punctuation_plan = DecideHostOwnedSpaceCommit(
        false, true, false, true, false);
    assert_true(
        native_punctuation_plan.target ==
                HostOwnedSpaceCommitTarget::None &&
            native_punctuation_plan.host_owned_commit_delimiter == L'\0' &&
            ResolveCommitTransformDelimiter(L'\0', L'\0') == L'\0',
        "Native punctuation has no segmentation boundary or IME insertion");

    const auto utf16_span = ComputeDirectCommitRewriteSpan(
        109, 9, std::wstring_view(L"s\u1EA3n xu\u1EA5t").length());
    assert_true(
        utf16_span.has_value() && utf16_span->start == 100 &&
            utf16_span->old_end == 109 &&
            utf16_span->new_caret == 108,
        "Changed-length direct rewrite updates UTF-16 caret before Space");

    const size_t segmented_utf8_length =
        to_utf8(L"t\u00FAt t\u00E1t").length();
    const auto utf8_span = ComputeDirectCommitRewriteSpan(
        207, 7, segmented_utf8_length);
    assert_true(
        utf8_span.has_value() && utf8_span->start == 200 &&
            utf8_span->old_end == 207 &&
            utf8_span->new_caret == 200 + segmented_utf8_length,
        "Changed-length Scintilla rewrite updates UTF-8 byte caret before Space");
}

std::wstring reference_strip_all_accents(std::wstring_view value) {
    std::wstring result;
    result.reserve(value.length());
    for (const wchar_t character : value) {
        rules::VowelData vowel{};
        if (rules::GetVowelData(character, vowel)) {
            result.push_back(vowel.raw);
        } else if (character == L'\u0111' || character == L'\u0110') {
            result.push_back(L'd');
        } else {
            result.push_back(rules::ToLower(character));
        }
    }
    return result;
}

size_t reference_damerau_levenshtein(
    std::wstring_view first,
    std::wstring_view second) {
    if (first.length() > 14 || second.length() > 14) {
        return 999;
    }
    int distance[16][16]{};
    for (size_t index = 0; index <= first.length(); ++index) {
        distance[index][0] = static_cast<int>(index);
    }
    for (size_t index = 0; index <= second.length(); ++index) {
        distance[0][index] = static_cast<int>(index);
    }
    for (size_t first_index = 1; first_index <= first.length();
         ++first_index) {
        for (size_t second_index = 1; second_index <= second.length();
             ++second_index) {
            const int cost = first[first_index - 1] == second[second_index - 1]
                ? 0 : 1;
            distance[first_index][second_index] = (std::min)({
                distance[first_index - 1][second_index] + 1,
                distance[first_index][second_index - 1] + 1,
                distance[first_index - 1][second_index - 1] + cost,
            });
            if (first_index > 1 && second_index > 1 &&
                first[first_index - 1] == second[second_index - 2] &&
                first[first_index - 2] == second[second_index - 1]) {
                distance[first_index][second_index] = (std::min)(
                    distance[first_index][second_index],
                    distance[first_index - 2][second_index - 2] + cost);
            }
        }
    }
    return static_cast<size_t>(distance[first.length()][second.length()]);
}

std::optional<std::wstring> reference_experimental_damerau_candidate(
    std::wstring_view input,
    size_t* minimum_match_count = nullptr) {
    const std::wstring flat_input = reference_strip_all_accents(input);
    if (flat_input.length() > 14) {
        if (minimum_match_count) {
            *minimum_match_count = 0;
        }
        return std::nullopt;
    }
    const size_t max_distance = 1;
    size_t minimum_distance = max_distance + 1;
    size_t match_count = 0;
    std::wstring_view best_match;
    for (const std::wstring_view dictionary_word : speller::DICTIONARY) {
        const std::wstring flat_dictionary =
            reference_strip_all_accents(dictionary_word);
        const size_t length_difference =
            flat_dictionary.length() > flat_input.length()
            ? flat_dictionary.length() - flat_input.length()
            : flat_input.length() - flat_dictionary.length();
        if (length_difference > max_distance) {
            continue;
        }
        const size_t distance = reference_damerau_levenshtein(
            flat_input, flat_dictionary);
        if (distance > max_distance) {
            continue;
        }
        if (distance < minimum_distance) {
            minimum_distance = distance;
            best_match = dictionary_word;
            match_count = 1;
        } else if (distance == minimum_distance) {
            ++match_count;
        }
    }
    if (minimum_match_count) {
        *minimum_match_count = match_count;
    }
    if (match_count != 1 || best_match.empty()) {
        return std::nullopt;
    }
    return std::wstring(best_match);
}

void test_damerau_levenshtein_experimental() {
    std::cout << "\nRunning test_damerau_levenshtein_experimental..." << std::endl;

    // 1. English word "is" protection: must not be corrected to "si"
    {
        speller::CorrectionResult res = speller::CorrectWordEx(L"is", L"is", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(!res.changed, "is is not corrected to si under Advanced level");
        assert_eq(res.word, L"is", "Word stays is under Advanced level");
    }
    {
        speller::CorrectionResult res = speller::CorrectWordEx(L"is", L"is", CorrectionLevel::Experimental, InputMethod::Telex);
        assert_true(!res.changed, "is is not corrected to si under Experimental level");
        assert_eq(res.word, L"is", "Word stays is under Experimental level");
    }

    // 2. Experimental Damerau-Levenshtein typo correction (scrambled words)
    {
        speller::CorrectionResult res = speller::CorrectWordEx(L"đườgn", L"dduowgnf", CorrectionLevel::Experimental, InputMethod::Telex);
        assert_true(res.changed, "Experimental corrects dduowgnf/đườgn");
        assert_eq(res.word, L"đường", "đườgn corrected to đường");
    }
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Experimental);
        type_string(engine, L"dduowgnf");
        assert_eq(engine.GetDisplayString(), L"đường", "Engine typed dduowgnf -> đường under Experimental");
    }

    // 3. English words protection (struct, github, const)
    {
        speller::CorrectionResult res = speller::CorrectWordEx(L"struct", L"struct", CorrectionLevel::Experimental, InputMethod::Telex);
        assert_true(!res.changed, "struct is not corrected under Experimental");
    }
    {
        speller::CorrectionResult res = speller::CorrectWordEx(L"github", L"github", CorrectionLevel::Experimental, InputMethod::Telex);
        assert_true(!res.changed, "github is not corrected under Experimental");
    }
    {
        speller::CorrectionResult res = speller::CorrectWordEx(L"const", L"const", CorrectionLevel::Experimental, InputMethod::Telex);
        assert_true(!res.changed, "const is not corrected under Experimental");
    }

    // 4. Casing preservation
    {
        speller::CorrectionResult res = speller::CorrectWordEx(L"Đườgn", L"Dduowgnf", CorrectionLevel::Experimental, InputMethod::Telex);
        assert_true(res.changed, "Đườgn is corrected under Experimental");
        assert_eq(res.word, L"Đường", "Đườgn corrected to Đường with casing preserved");
    }

    // Direct Experimental Damerau path: score 850 distinguishes it from the
    // earlier Advanced swap rules, which use score 900.
    for (const auto& [input, expected] :
         std::array<std::pair<std::wstring_view, std::wstring_view>, 2>{
             std::pair{L"b\u00F3ogn", L"boong"},
             std::pair{L"B\u00F3ogn", L"Boong"},
         }) {
        const speller::CorrectionResult result = speller::CorrectWordEx(
            input, input, CorrectionLevel::Experimental,
            InputMethod::Telex, EnglishProtectionLevel::Off);
        assert_true(result.changed && result.score == 850 &&
                        result.kind == speller::CorrectionKind::EditDistance,
                    "Experimental direct Damerau transposition keeps kind and score");
        assert_eq(result.word, std::wstring(expected),
                  "Experimental direct Damerau preserves casing");
    }

    for (const CorrectionLevel level : {
             CorrectionLevel::Normal, CorrectionLevel::Advanced}) {
        const speller::CorrectionResult result = speller::CorrectWordEx(
            L"b\u00F3ogn", L"b\u00F3ogn", level,
            InputMethod::Telex, EnglishProtectionLevel::Off);
        assert_eq(result.word, L"b\u00F3ogn",
                  "Normal and Advanced do not enable general Damerau");
    }

    const speller::CorrectionResult miss = speller::CorrectWordEx(
        L"zzzzzf", L"zzzzzf", CorrectionLevel::Experimental,
        InputMethod::Telex, EnglishProtectionLevel::Off);
    assert_true(!miss.changed && miss.score == 0,
                "Experimental Damerau miss stays unchanged");

    size_t ambiguous_match_count = 0;
    const auto ambiguous_reference =
        reference_experimental_damerau_candidate(
            L"\u0129a", &ambiguous_match_count);
    const speller::CorrectionResult ambiguous = speller::CorrectWordEx(
        L"\u0129a", L"\u0129a", CorrectionLevel::Experimental,
        InputMethod::Telex, EnglishProtectionLevel::Off);
    assert_true(!speller::IsInDictionary(L"\u0129a") &&
                    !ambiguous_reference && ambiguous_match_count > 1 &&
                    !ambiguous.changed && ambiguous.score == 0,
                "Experimental ambiguous minimum stays unchanged");

    const speller::CorrectionResult short_distance_two =
        speller::CorrectWordEx(
            L"b\u00F3ogx", L"b\u00F3ogx",
            CorrectionLevel::Experimental, InputMethod::Telex,
            EnglishProtectionLevel::Off);
    assert_true(std::wstring_view(L"b\u00F3ogx").length() == 5 &&
                    reference_damerau_levenshtein(
                        reference_strip_all_accents(L"b\u00F3ogx"),
                        L"boong") == 2 &&
                    !reference_experimental_damerau_candidate(L"b\u00F3ogx") &&
                    !short_distance_two.changed,
                "Five-character input rejects distance two");

    const speller::CorrectionResult long_distance_two =
        speller::CorrectWordEx(
            L"cq\u00FA\u00EAcx", L"cq\u00FA\u00EAcx",
            CorrectionLevel::Experimental, InputMethod::Telex,
            EnglishProtectionLevel::Off);
    assert_true(std::wstring_view(L"cq\u00FA\u00EAcx").length() == 6 &&
                    reference_damerau_levenshtein(
                        reference_strip_all_accents(L"cq\u00FA\u00EAcx"),
                        L"chu\u00EAch") == 2 &&
                    !long_distance_two.changed &&
                    long_distance_two.score == 0,
                "Six-character input rejects distance two");
    assert_eq(long_distance_two.word, L"cq\u00FA\u00EAcx",
              "Distance-two candidate is rejected");

    for (const std::wstring_view input : {
             L"b\u00F3ogn", L"B\u00F3ogn", L"zzzzzf", L"\u0129a",
             L"b\u00F3ogx", L"cq\u00FA\u00EAcx"}) {
        const auto reference = reference_experimental_damerau_candidate(input);
        const speller::CorrectionResult optimized = speller::CorrectWordEx(
            input, input, CorrectionLevel::Experimental,
            InputMethod::Telex, EnglishProtectionLevel::Off);
        const std::wstring expected = reference
            ? speller::PreserveCasing(input, *reference)
            : std::wstring(input);
        assert_eq(optimized.word, expected,
                  "Optimized Damerau matches full-matrix reference corpus");
    }

    constexpr size_t latency_iterations = 1200;
    size_t observed_hits = 0;
    for (size_t iteration = 0; iteration < 100; ++iteration) {
        observed_hits += speller::CorrectWordEx(
            L"b\u00F3ogn", L"b\u00F3ogn",
            CorrectionLevel::Experimental, InputMethod::Telex,
            EnglishProtectionLevel::Off).changed;
    }
    const auto latency_start = std::chrono::steady_clock::now();
    for (size_t iteration = 0; iteration < latency_iterations; ++iteration) {
        observed_hits += speller::CorrectWordEx(
            L"b\u00F3ogn", L"b\u00F3ogn",
            CorrectionLevel::Experimental, InputMethod::Telex,
            EnglishProtectionLevel::Off).changed;
    }
    const double latency_us = std::chrono::duration<double, std::micro>(
        std::chrono::steady_clock::now() - latency_start).count() /
        static_cast<double>(latency_iterations);
    std::cout << "  Experimental Damerau optimized average: "
              << latency_us << " us/call" << std::endl;
    assert_true(observed_hits == latency_iterations + 100,
                "Damerau latency loop retains every unique hit");
    assert_true(latency_us < 1500.0,
                "Damerau optimized path stays under broad latency guard");

    // 5. Adjacent Initial Key Swap (Advanced level and above)
    {
        speller::CorrectionResult resN = speller::CorrectWordEx(L"gnon", L"gnon", CorrectionLevel::Normal, InputMethod::Telex);
        assert_true(!resN.changed, "gnon unchanged under Normal");

        speller::CorrectionResult resA = speller::CorrectWordEx(L"gnon", L"gnon", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(resA.changed, "Advanced corrects gnon -> ngon");
        assert_eq(resA.word, L"ngon", "gnon corrected to ngon");
    }
    {
        speller::CorrectionResult resA = speller::CorrectWordEx(L"hcao", L"hcao", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(resA.changed, "Advanced corrects hcao -> chao");
        assert_eq(resA.word, L"chao", "hcao corrected to chao");
    }
    {
        speller::CorrectionResult resA = speller::CorrectWordEx(L"hpong", L"hpong", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(resA.changed, "Advanced corrects hpong -> phong");
        assert_eq(resA.word, L"phong", "hpong corrected to phong");
    }
    {
        speller::CorrectionResult resA = speller::CorrectWordEx(L"hnay", L"hnay", CorrectionLevel::Advanced, InputMethod::Telex);
        assert_true(resA.changed, "Advanced corrects hnay -> nhay");
        assert_eq(resA.word, L"nhay", "hnay corrected to nhay");
    }
}

void test_english_word_protection() {
    std::cout << "\nRunning test_english_word_protection..." << std::endl;
    const wchar_t* words[] = {
        L"us", L"is", L"in", L"on", L"at", L"by", L"to", L"if", L"me", L"we",
        L"do", L"go", L"no", L"so", L"up", L"app", L"api", L"git", L"dev", L"sql", L"code"
    };

    for (const wchar_t* w : words) {
        speller::CorrectionResult resProt = speller::CorrectWordEx(w, w, CorrectionLevel::Experimental, InputMethod::Telex, true);
        assert_true(!resProt.changed, "English word is protected when protection is enabled");
        assert_eq(resProt.word, w, "Word remains unchanged");
    }

    Engine engine;
    engine.SetInputMethod(InputMethod::VNI);
    engine.SetCorrectionLevel(CorrectionLevel::Experimental);
    engine.SetEnglishProtection(true);

    // "arm", not "us". The point is that turning protection off means
    // preferring Vietnamese, and this showed it with a two-letter word until
    // the rules that guess grew a floor: at two letters a swap is not a repair,
    // it is the other word, and "us" now stays "us" whatever the protection
    // setting says. Three letters still reaches the rule, so the setting is
    // still what decides.
    speller::CorrectionResult resProt = speller::CorrectWordEx(
        L"arm", L"arm", CorrectionLevel::Experimental, InputMethod::VNI, true);
    assert_eq(resProt.word, L"arm",
              "speller output for 'arm' with English protection enabled");

    speller::CorrectionResult resNoProt = speller::CorrectWordEx(
        L"arm", L"arm", CorrectionLevel::Experimental, InputMethod::VNI, false);
    assert_eq(resNoProt.word, L"ram",
              "speller output for 'arm' with English protection disabled");

    // And the two-letter case the floor now covers, protection or not.
    for (bool protect : {true, false}) {
        speller::CorrectionResult res = speller::CorrectWordEx(
            L"us", L"us", CorrectionLevel::Experimental, InputMethod::VNI,
            protect);
        assert_eq(res.word, L"us",
                  "A two-letter token is left alone whatever the protection");
    }
    // The report that found this: VNI at Experimental turned "qw" into "qu",
    // because w passes the modifier-key gate on a method where it means
    // nothing, and "qw" is one edit from a real syllable.
    for (CorrectionLevel level : {CorrectionLevel::Normal,
                                  CorrectionLevel::Advanced,
                                  CorrectionLevel::Experimental}) {
        speller::CorrectionResult res = speller::CorrectWordEx(
            L"qw", L"qw", level, InputMethod::VNI);
        assert_eq(res.word, L"qw", "qw is not a mistyped qu at any level");
    }

    assert_true(speller::CommonEnglishWordsAreSorted(),
                "Common English constexpr data remains sorted");
    assert_true(
        speller::BilingualEnglishWordCount() == 12668 &&
            speller::BilingualEnglishCommonWordCount() == 5313 &&
            speller::BilingualEnglishExtendedWordCount() == 7355,
        "Bilingual English lexicon exposes stable tier counts");
    assert_true(
        speller::LookupBilingualEnglishWord(L"Addressed") ==
                speller::EnglishLexiconTier::Common &&
            speller::LookupBilingualEnglishWord(L"researcher") ==
                speller::EnglishLexiconTier::Extended &&
            speller::LookupBilingualEnglishWord(L"kubernetes") ==
                speller::EnglishLexiconTier::Extended &&
            speller::LookupBilingualEnglishWord(L"alo") ==
                speller::EnglishLexiconTier::None &&
            speller::LookupBilingualEnglishWord(L"notawordzz") ==
                speller::EnglishLexiconTier::None &&
            speller::LookupBilingualEnglishWord(L"tiếng") ==
                speller::EnglishLexiconTier::None,
        "Packed bilingual lookup handles common, extended, mixed-case and non-ASCII words");

    size_t generated_common = 0;
    size_t generated_extended = 0;
    size_t generated_preserved = 0;
    bool generated_lookup_valid = true;
    for (size_t index = 0;
         index < speller::data::kEnglishLexiconWordCount; ++index) {
        const char* ascii = speller::data::kEnglishLexiconBlob +
            speller::data::kEnglishLexiconOffsets[index];
        const std::string_view ascii_word(ascii);
        const std::wstring word(ascii_word.begin(), ascii_word.end());
        const auto expected_tier = static_cast<speller::EnglishLexiconTier>(
            speller::data::kEnglishLexiconTiers[index]);
        generated_common +=
            expected_tier == speller::EnglishLexiconTier::Common;
        generated_extended +=
            expected_tier == speller::EnglishLexiconTier::Extended;
        generated_lookup_valid = generated_lookup_valid &&
            speller::LookupBilingualEnglishWord(word) == expected_tier;
        for (const InputMethod method : {
                 InputMethod::Telex,
                 InputMethod::SimpleTelex,
                 InputMethod::VNI}) {
            generated_preserved +=
                speller::ClassifyEnglishProtection(
                    word, L"", method,
                    EnglishProtectionLevel::EnglishFirst) ==
                speller::EnglishProtectionDecision::PreserveRaw;
        }
    }
    assert_true(
        generated_lookup_valid &&
            generated_common == speller::BilingualEnglishCommonWordCount() &&
            generated_extended == speller::BilingualEnglishExtendedWordCount() &&
            generated_preserved == speller::BilingualEnglishWordCount() * 3,
        "Every generated word round-trips and English First protects all methods");
    assert_true(speller::IsCommonEnglishWord(L"exe"), "Sorted English lookup finds exe");
    assert_true(speller::IsCommonEnglishWord(L"exec"), "Sorted English lookup finds exec");
    assert_true(speller::IsCommonEnglishWord(L"res"), "Sorted English lookup finds res");
    assert_true(speller::IsCommonEnglishWord(L"reset"), "Sorted English lookup finds reset");
    assert_true(
        speller::StrongEnglishProtectionWords().size() == 89 &&
            speller::IsStrongEnglishProtectionWord(L"DNA") &&
            speller::IsStrongEnglishProtectionWord(L"rna") &&
            speller::IsStrongEnglishProtectionWord(L"mit") &&
            speller::IsStrongEnglishProtectionWord(L"GNU") &&
            speller::IsStrongEnglishProtectionWord(L"VNI") &&
            speller::IsStrongEnglishProtectionWord(L"macOS") &&
            speller::IsCommonEnglishWord(L"status") &&
            speller::IsCommonEnglishWord(L"ssh"),
        "Strong English lookup covers conflict words and technical acronyms");

    auto typed = [](InputMethod method, CorrectionLevel correction,
                    EnglishProtectionLevel protection, std::wstring_view keys,
                    bool smart_context_protection = true) {
        Engine e(method);
        e.SetCorrectionLevel(correction);
        e.SetEnglishProtectionLevel(protection);
        e.SetSmartContextProtection(smart_context_protection);
        type_string(e, keys);
        return e.GetDisplayString();
    };

    for (const InputMethod method : {
             InputMethod::Telex,
             InputMethod::SimpleTelex,
             InputMethod::VNI}) {
        assert_eq(
            typed(method, CorrectionLevel::Experimental,
                  EnglishProtectionLevel::Balanced, L"addressed", false),
            L"addressed",
            "Balanced protects a generated Common English word");
        assert_eq(
            typed(method, CorrectionLevel::Experimental,
                  EnglishProtectionLevel::EnglishFirst, L"researcher", false),
            L"researcher",
            "English First protects a generated Extended English word");
    }
    // "hex" is Extended-only, and without the lists it is hẽ. ("researcher"
    // was the example until its repeated e and r stopped taking back marks
    // that were never on screen: it now keeps its keys with no list at all.)
    const std::wstring hex_without_bilingual = typed(
        InputMethod::Telex, CorrectionLevel::Experimental,
        EnglishProtectionLevel::Off, L"hex", false);
    assert_true(
        hex_without_bilingual != L"hex" &&
            typed(InputMethod::Telex, CorrectionLevel::Experimental,
                  EnglishProtectionLevel::Balanced, L"hex", false) ==
                hex_without_bilingual &&
            typed(InputMethod::Telex, CorrectionLevel::Experimental,
                  EnglishProtectionLevel::EnglishFirst, L"hex", false) == L"hex",
        "Balanced does not consume the Extended-only English tier");

    // The strong list was written as English that collides with Telex keys,
    // and for twelve of its words the keys are the standard Telex spelling of
    // a Vietnamese syllable. In Telex those are the syllable, at every level,
    // and the English word is the mark key doubled - the way every Telex user
    // already types an s after a vowel - or Esc. Everything else on the list,
    // and all of it in VNI, stays English. Listed by hand so that a new strong
    // word colliding with a syllable is a decision somebody makes, not a side
    // effect.
    struct TelexYield {
        std::wstring_view english;
        std::wstring_view vietnamese;
        std::wstring_view english_keys;
    };
    const TelexYield telex_yields[] = {
        {L"cow", L"cơ", L"coww"},   {L"gif", L"gì", L"giff"},
        {L"tar", L"tả", L"tarr"},   {L"too", L"tô", L"tooo"},
        {L"chef", L"chè", L"cheff"}, {L"mix", L"mĩ", L"mixx"},
        {L"low", L"lơ", L"loww"},   {L"nor", L"nỏ", L"norr"},
        {L"sir", L"sỉ", L"sirr"},   {L"vow", L"vơ", L"voww"},
        {L"rar", L"rả", L"rarr"},   {L"room", L"rôm", L"rooom"},
    };
    const auto telex_yield_for =
        [&](std::wstring_view word) -> const TelexYield* {
        for (const TelexYield& yield : telex_yields) {
            if (yield.english == word) {
                return &yield;
            }
        }
        return nullptr;
    };
    bool strong_words_as_intended = true;
    for (const std::wstring_view word :
         speller::StrongEnglishProtectionWords()) {
        if (!speller::IsCommonEnglishWord(word) ||
            speller::ClassifyEnglishProtection(
                word, L"", InputMethod::Telex,
                EnglishProtectionLevel::Balanced) !=
                speller::EnglishProtectionDecision::PreserveRaw) {
            strong_words_as_intended = false;
            break;
        }
        const TelexYield* yield = telex_yield_for(word);
        for (const InputMethod method : {
                 InputMethod::Telex,
                 InputMethod::SimpleTelex,
                 InputMethod::VNI}) {
            const bool yields =
                yield && method != InputMethod::VNI;
            const std::wstring shown = typed(
                method, CorrectionLevel::Experimental,
                EnglishProtectionLevel::Balanced, word, false);
            if (shown != (yields ? yield->vietnamese : word)) {
                strong_words_as_intended = false;
                break;
            }
            // English First yields the same twelve in Telex: Vietnamese
            // first, with the doubled key - or Esc - for the English word.
            if (yields &&
                (typed(method, CorrectionLevel::Experimental,
                       EnglishProtectionLevel::Balanced,
                       yield->english_keys, false) != word ||
                 typed(method, CorrectionLevel::Normal,
                       EnglishProtectionLevel::EnglishFirst, word,
                       false) != yield->vietnamese ||
                 typed(method, CorrectionLevel::Normal,
                       EnglishProtectionLevel::EnglishFirst,
                       yield->english_keys, false) != word)) {
                strong_words_as_intended = false;
                break;
            }
        }
        if (!strong_words_as_intended) {
            break;
        }
    }
    assert_true(
        strong_words_as_intended,
        "Balanced keeps the strong English words, except twelve that are Telex syllables and double a key for English");

    // The standard Telex spelling of a common syllable is Vietnamese at the
    // default settings. These came out as the English word, because only the
    // marks-at-the-end spelling counted as standard.
    for (const InputMethod method : {
             InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const CorrectionLevel level : {
                 CorrectionLevel::Normal, CorrectionLevel::Experimental}) {
            assert_eq(typed(method, level, EnglishProtectionLevel::Balanced,
                            L"teen"), L"tên",
                      "Telex teen is ten with a circumflex at Balanced");
            assert_eq(typed(method, level, EnglishProtectionLevel::Balanced,
                            L"been"), L"bên",
                      "Telex been is ben with a circumflex at Balanced");
            assert_eq(typed(method, level, EnglishProtectionLevel::Balanced,
                            L"own"), L"ơn",
                      "Telex own is on with a horn, as in cam on");
            // However rare the syllable: these used to stay English because
            // sên, rôm, dơn, sôn and kên are uncommon, and so could not be
            // typed the standard way at all. The English word is the mark key
            // doubled. keeps gives back its e, and from there, no longer
            // Vietnamese, it shows the keys as typed: its s is an s.
            struct RareCollision {
                std::wstring_view keys;
                std::wstring_view vietnamese;
                std::wstring_view english_keys;
                std::wstring_view english;
            };
            const RareCollision rare[] = {
                {L"room", L"rôm", L"rooom", L"room"},
                {L"seen", L"sên", L"seeen", L"seen"},
                {L"down", L"dơn", L"dowwn", L"down"},
                {L"soon", L"sôn", L"sooon", L"soon"},
                {L"keen", L"kên", L"keeen", L"keen"},
                {L"keeps", L"kếp", L"keeeps", L"keeps"},
            };
            for (const RareCollision& c : rare) {
                for (const EnglishProtectionLevel protection : {
                         EnglishProtectionLevel::Balanced,
                         EnglishProtectionLevel::EnglishFirst}) {
                    assert_eq(typed(method, level, protection, c.keys),
                              std::wstring(c.vietnamese),
                              "Telex standard spelling of a rare syllable is the syllable");
                    assert_eq(typed(method, level, protection, c.english_keys),
                              std::wstring(c.english),
                              "Telex types the English word with the mark key doubled");
                }
            }
            // And the English word is one doubled key away.
            assert_eq(typed(method, level, EnglishProtectionLevel::Balanced,
                            L"teeen"), L"teen",
                      "Telex teeen types the English teen");
            assert_eq(typed(method, level, EnglishProtectionLevel::Balanced,
                            L"beeen"), L"been",
                      "Telex beeen types the English been");
            assert_eq(typed(method, level, EnglishProtectionLevel::Balanced,
                            L"owwn"), L"own",
                      "Telex owwn types the English own");
        }
    }

    // A third press of a doubled vowel or d takes the mark back, as a second
    // press of w or a tone key does. Without it the oo of xoong, boong and
    // rơ-moóc could not be typed.
    for (const InputMethod method : {
             InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const CorrectionLevel level : {
                 CorrectionLevel::Off, CorrectionLevel::Normal,
                 CorrectionLevel::Experimental}) {
            const auto shown = [&](std::wstring_view keys) {
                return typed(method, level, EnglishProtectionLevel::Balanced,
                             keys);
            };
            assert_eq(shown(L"aaa"), L"aa", "Telex aaa is aa");
            assert_eq(shown(L"eee"), L"ee", "Telex eee is ee");
            assert_eq(shown(L"ooo"), L"oo", "Telex ooo is oo");
            assert_eq(shown(L"ddd"), L"dd", "Telex ddd is dd");
            assert_eq(shown(L"aaaa"), L"aaa",
                      "Telex a fourth a does not reach back for a circumflex");
            assert_eq(shown(L"xooong"), L"xoong", "Telex xooong is xoong");
            assert_eq(shown(L"booong"), L"boong", "Telex booong is boong");
            assert_eq(shown(L"XOOONG"), L"XOONG", "Telex keeps capitals through the escape");
            assert_eq(shown(L"mooocs"), L"moóc", "Telex mooocs is mooc with an acute");
            // A late circumflex is placement, not a third press.
            assert_eq(shown(L"tana"), L"tân", "Telex tana is still tan with a circumflex");
            assert_eq(shown(L"tieengs"), L"tiếng", "Telex tieengs is unchanged");
            assert_eq(shown(L"ddaay"), L"đây", "Telex ddaay is unchanged");
        }
    }

    // z takes the tone off; with no tone to take off it is a z. It used to
    // vanish - "voz" was vo, and pizza came out piza - and the corrector must
    // not then read the kept z as a slip for the s or x beside it.
    for (const InputMethod method : {
             InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const CorrectionLevel level : {
                 CorrectionLevel::Off, CorrectionLevel::Normal,
                 CorrectionLevel::Experimental}) {
            const auto shown = [&](std::wstring_view keys) {
                return typed(method, level, EnglishProtectionLevel::Balanced,
                             keys);
            };
            assert_eq(shown(L"voz"), L"voz", "Telex z with no tone is a z");
            assert_eq(shown(L"vozz"), L"vozz", "Telex zz with no tone is zz");
            assert_eq(shown(L"vosz"), L"vo", "Telex z still takes a tone off");
            assert_eq(shown(L"voszz"), L"voz",
                      "Telex a second z after taking a tone off gives the z back");
            assert_eq(shown(L"dduowcjz"), L"đươc",
                      "Telex z takes the tone and leaves the other marks");
            for (const std::wstring_view word : {
                     std::wstring_view(L"pizza"), std::wstring_view(L"jazz"),
                     std::wstring_view(L"quiz"), std::wstring_view(L"quaz"),
                     std::wstring_view(L"hoaz"), std::wstring_view(L"lazy")}) {
                assert_eq(shown(word), std::wstring(word),
                          "Telex word with a z keeps every letter");
            }
        }
        assert_true(!BuildReconversionCandidate(L"vo", L'z', method),
                    "Telex z after a finished word with no tone is typed");
        assert_eq(BuildReconversionCandidate(L"vó", L'z', method)
                      .value_or(L""),
                  L"vo", "Telex z after a finished word takes its tone off");
    }
    // Two more ways of typing a syllable count as standard, so the Vietnamese
    // wins over an English word spelled the same: the tone straight after its
    // vowel ("vary" for vảy), and the marks after the letters with the tone
    // first ("there" for thể). The English word is the tone key doubled, and
    // after a doubled key no later mark reaches back across it.
    {
        struct OrderCollision {
            std::wstring_view keys;
            std::wstring_view vietnamese;
            std::wstring_view english_keys;
        };
        const OrderCollision order_collisions[] = {
            {L"vary", L"vảy", L"varry"},   {L"visa", L"vía", L"vissa"},
            {L"usa", L"úa", L"ussa"},      {L"hero", L"hẻo", L"herro"},
            {L"there", L"thể", L"therre"}, {L"these", L"thế", L"thesse"},
            {L"here", L"hể", L"herre"},    {L"sense", L"sến", L"sensse"},
            {L"laura", L"lẩu", L"laurra"},
        };
        for (const InputMethod method : {
                 InputMethod::Telex, InputMethod::SimpleTelex}) {
            for (const EnglishProtectionLevel protection : {
                     EnglishProtectionLevel::Balanced,
                     EnglishProtectionLevel::EnglishFirst}) {
                for (const OrderCollision& c : order_collisions) {
                    std::wstring english(c.keys);
                    assert_eq(typed(method, CorrectionLevel::Normal, protection,
                                    c.keys),
                              std::wstring(c.vietnamese),
                              "Telex tone after its vowel, or marks after the letters tone first, is the syllable");
                    assert_eq(typed(method, CorrectionLevel::Normal, protection,
                                    c.english_keys),
                              english,
                              "Telex types that English word with its tone key doubled");
                }
                // A tone between a vowel and its own shape key is not one of
                // them: reset is not rết.
                assert_eq(typed(method, CorrectionLevel::Normal, protection,
                                L"reset"),
                          L"reset", "Telex reset stays reset");
            }
        }
    }

    // huơ and thuở horn the o alone. "huow" used to come out hươ - uo and w
    // horned both vowels, and hươ is no word - and thuở only reached the page
    // because the corrector took the extra horn off again.
    for (const InputMethod method : {
             InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const CorrectionLevel level : {
                 CorrectionLevel::Off, CorrectionLevel::Normal}) {
            const auto shown = [&](std::wstring_view keys) {
                return typed(method, level, EnglishProtectionLevel::Balanced,
                             keys);
            };
            assert_eq(shown(L"huow"), L"huơ", "Telex huow is huơ");
            assert_eq(shown(L"thuowr"), L"thuở", "Telex thuowr is thuở");
            assert_eq(shown(L"huowng"), L"hương",
                      "Telex huowng horns both vowels");
            assert_eq(shown(L"huowngs"), L"hướng", "Telex huowngs is hướng");
            assert_eq(shown(L"huowu"), L"hươu", "Telex huowu is hươu");
            assert_eq(shown(L"thuowng"), L"thương", "Telex thuowng is thương");
        }
    }
    // VNI's 7 went on horning both until the sweep of every syllable found it
    // (2026-10-01): "huo7" was hươ while typing, and stayed hươ with
    // correction Off, where no delimiter repair runs.
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Normal}) {
        const auto shown = [&](std::wstring_view keys) {
            return typed(InputMethod::VNI, level, EnglishProtectionLevel::Balanced, keys);
        };
        assert_eq(shown(L"huo7"), L"huơ", "VNI huo7 is huơ");
        assert_eq(shown(L"HUO7"), L"HUƠ", "VNI HUO7 is HUƠ");
        assert_eq(shown(L"thuo7"), L"thuơ", "VNI thuo7 horns the o alone");
        assert_eq(shown(L"thuo73"), L"thuở", "VNI thuo73 is thuở");
        assert_eq(shown(L"huo7u"), L"hươu", "VNI huo7u is hươu");
        assert_eq(shown(L"huo7ng"), L"hương", "VNI huo7ng horns both vowels");
        assert_eq(shown(L"huo7ng1"), L"hướng", "VNI huo7ng1 is hướng");
        assert_eq(shown(L"thuo7ng"), L"thương", "VNI thuo7ng is thương");
        assert_eq(shown(L"tuo7i"), L"tươi", "VNI tuo7i still horns both");
        assert_eq(shown(L"nguo7i2"), L"người", "VNI nguo7i2 still horns both");
        assert_eq(shown(L"d9uo7c5"), L"được", "VNI d9uo7c5 still horns both");
        assert_eq(shown(L"quo7"), L"quơ", "VNI quo7 keeps qu's u plain");
    }
    {
        CommitTransformRequest request;
        request.raw_token = L"huwow";
        request.display_token = L"hươ";
        request.method = InputMethod::Telex;
        request.correction_level = CorrectionLevel::Normal;
        request.delimiter = L' ';
        assert_eq(DecideCommitTransform(request).text, L"huơ",
                  "A finished hươ, which is no word, is huơ at the delimiter");
    }

    // The same for 0 in VNI.
    for (const CorrectionLevel level : {
             CorrectionLevel::Off, CorrectionLevel::Normal}) {
        const auto shown = [&](std::wstring_view keys) {
            return typed(InputMethod::VNI, level,
                         EnglishProtectionLevel::Balanced, keys);
        };
        assert_eq(shown(L"vo0"), L"vo0", "VNI 0 with no tone is a 0");
        assert_eq(shown(L"vo10"), L"vo", "VNI 0 still takes a tone off");
        assert_eq(shown(L"vo100"), L"vo0",
                  "VNI a second 0 after taking a tone off gives the 0 back");
        assert_eq(shown(L"vie6t10"), L"viêt",
                  "VNI 0 takes the tone and leaves the circumflex");
    }
    assert_eq(
        typed(InputMethod::Telex, CorrectionLevel::Experimental,
              EnglishProtectionLevel::Balanced, L"macOS", false),
        L"macOS", "Strong English lookup preserves mixed casing");
    assert_eq(
        typed(InputMethod::Telex, CorrectionLevel::Normal,
              EnglishProtectionLevel::Off, L"too", false),
        L"t\u00F4", "Turning English protection Off restores native Telex rules");

    assert_true(
        speller::HasProtectedEnglishBigramSplit(L"statusbar") &&
            speller::HasProtectedEnglishBigramSplit(L"vnimode") &&
            speller::HasProtectedEnglishBigramSplit(L"mitlinux") &&
            !speller::HasProtectedEnglishBigramSplit(L"researcherbarrister") &&
            !speller::HasProtectedEnglishBigramSplit(L"antam") &&
            !speller::HasProtectedEnglishBigramSplit(L"trangweb"),
        "Bigram guard protects two English words without blocking mixed Vietnamese phrases");

    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const CorrectionLevel correction : {
                 CorrectionLevel::Normal,
                 CorrectionLevel::Advanced,
                 CorrectionLevel::Experimental}) {
            // res is not here: its keys are the standard spelling of ré, and
            // in Telex that wins; ress types the word. See the URL tests.
            for (const std::wstring_view word : {
                     L"access", L"class", L"password", L"reset",
                     L"user", L"text", L"exe", L"book"}) {
                assert_eq(typed(method, correction, EnglishProtectionLevel::Balanced, word),
                          std::wstring(word),
                          "Balanced Engine path preserves certain English/code word");
            }
        }
    }

    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const CorrectionLevel correction : {
                 CorrectionLevel::Advanced, CorrectionLevel::Experimental}) {
            assert_eq(typed(method, correction, EnglishProtectionLevel::Balanced, L"book"),
                      L"book", "Balanced Engine path protects book at high correction levels");
        }
    }

    struct EnglishVietnameseCollision {
        std::wstring_view raw;
        std::wstring_view vietnamese;
    };
    static constexpr EnglishVietnameseCollision collisions[] = {
        {L"as", L"\u00E1"}, {L"is", L"\u00ED"}, {L"us", L"\u00FA"},
        {L"if", L"\u00EC"}, {L"of", L"\u00F2"}, {L"or", L"\u1ECF"},
        {L"bar", L"b\u1EA3"}, {L"best", L"b\u00E9t"}, {L"bus", L"b\u00FA"},
        {L"car", L"c\u1EA3"}, {L"host", L"h\u00F3t"}, {L"last", L"l\u00E1t"},
        {L"list", L"l\u00EDt"}, {L"max", L"m\u00E3"}, {L"test", L"t\u00E9t"},
        {L"this", L"th\u00ED"}, {L"var", L"v\u1EA3"},
    };
    for (const auto& collision : collisions) {
        assert_true(speller::IsInDictionary(collision.vietnamese),
                    "Balanced collision output exists in Vietnamese dictionary");
        for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
            assert_eq(typed(method, CorrectionLevel::Normal,
                            EnglishProtectionLevel::Balanced, collision.raw),
                      std::wstring(collision.vietnamese),
                      "Balanced keeps canonical Vietnamese collision through Engine");
        }
    }

    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
        // In Telex a common Vietnamese syllable wins even at English First:
        // otherwise á, í and vả could not be typed at all, while the English
        // word is the mark key doubled - "ass" is as - or Esc. A word on the
        // curated common list keeps its English over a rarer reading: test is
        // not tét here. Any other word yields to a standard spelling whatever
        // the syllable's frequency, as at Balanced: hangs is háng.
        struct EnglishFirstCollision {
            std::wstring_view keys;
            std::wstring_view shown;
            std::wstring_view english_keys;
            std::wstring_view english;
        };
        const EnglishFirstCollision english_first[] = {
            {L"as", L"á", L"ass", L"as"},
            {L"is", L"í", L"iss", L"is"},
            {L"var", L"vả", L"varr", L"var"},
            {L"test", L"tét", L"tesst", L"test"},
            {L"hangs", L"háng", L"hangss", L"hangs"},
        };
        for (const EnglishFirstCollision& c : english_first) {
            assert_eq(typed(method, CorrectionLevel::Experimental,
                            EnglishProtectionLevel::EnglishFirst, c.keys),
                      std::wstring(c.shown),
                      "English First gives a common Telex syllable its Vietnamese reading");
            assert_eq(typed(method, CorrectionLevel::Experimental,
                            EnglishProtectionLevel::EnglishFirst, c.english_keys),
                      std::wstring(c.english),
                      "English First types the English word with the mark key doubled");
        }
        // Reported from Opera: háng came out some of the time and hangs the
        // rest. A tone key added to a word already committed goes through
        // reconversion, which reads it as Vietnamese; typed straight through,
        // English First kept hangs. The two now agree.
        for (const std::wstring_view word : {
                 std::wstring_view(L"hang"), std::wstring_view(L"sit"),
                 std::wstring_view(L"chat")}) {
            const std::optional<std::wstring> reconverted =
                BuildReconversionCandidate(word, L's', method);
            std::wstring keys(word);
            keys.push_back(L's');
            assert_true(reconverted.has_value() &&
                            *reconverted ==
                                typed(method, CorrectionLevel::Normal,
                                      EnglishProtectionLevel::EnglishFirst, keys),
                        "English First gives a tone typed straight through the same word as one added to the finished word");
        }
        // Even the English words typed all day give way, at English First as
        // at Balanced: or is ỏ, if ì, tax tã - each the only way to type its
        // syllable. The English word is the mark key doubled. of is the one
        // that has no such key, since off is a word of its own: Esc.
        struct CommonEnglishCollision {
            std::wstring_view keys;
            std::wstring_view vietnamese;
            std::wstring_view english_keys;
        };
        const CommonEnglishCollision common_collisions[] = {
            {L"or", L"ỏ", L"orr"},     {L"if", L"ì", L"iff"},
            {L"how", L"hơ", L"howw"},  {L"us", L"ú", L"uss"},
            {L"most", L"mót", L"mosst"}, {L"best", L"bét", L"besst"},
            {L"post", L"pót", L"posst"}, {L"tax", L"tã", L"taxx"},
            {L"bar", L"bả", L"barr"},  {L"box", L"bõ", L"boxx"},
        };
        for (const CommonEnglishCollision& c : common_collisions) {
            assert_eq(typed(method, CorrectionLevel::Normal,
                            EnglishProtectionLevel::EnglishFirst, c.keys),
                      std::wstring(c.vietnamese),
                      "English First gives a common English word's keys to their syllable");
            assert_eq(typed(method, CorrectionLevel::Normal,
                            EnglishProtectionLevel::EnglishFirst, c.english_keys),
                      std::wstring(c.keys),
                      "English First types the common English word with the mark key doubled");
        }
        assert_eq(typed(method, CorrectionLevel::Normal,
                        EnglishProtectionLevel::EnglishFirst, L"of"),
                  L"ò", "Telex of is o with a grave");
        assert_eq(typed(method, CorrectionLevel::Normal,
                        EnglishProtectionLevel::EnglishFirst, L"off"),
                  L"off", "Telex off stays the English off");
        // A doubled key reaches the English word even when the doubled
        // spelling is a word too - ass, hiss - but only then: a word ending in
        // a doubled letter that nothing took from English keeps it.
        for (const EnglishProtectionLevel protection : {
                 EnglishProtectionLevel::Balanced,
                 EnglishProtectionLevel::EnglishFirst}) {
            for (const CorrectionLevel correction : {
                     CorrectionLevel::Normal, CorrectionLevel::Experimental}) {
                assert_eq(typed(method, correction, protection, L"ass"), L"as",
                          "Telex ass is the English as");
                assert_eq(typed(method, correction, protection, L"hiss"), L"his",
                          "Telex hiss is the English his");
                assert_eq(typed(method, correction, protection, L"thiss"), L"this",
                          "Telex thiss is the English this");
                for (const std::wstring_view english : {
                         std::wstring_view(L"class"), std::wstring_view(L"off"),
                         std::wstring_view(L"less"), std::wstring_view(L"miss"),
                         std::wstring_view(L"pass"),
                         std::wstring_view(L"staff"), std::wstring_view(L"success")}) {
                    assert_eq(typed(method, correction, protection, english),
                              std::wstring(english),
                              "Telex English word ending in a doubled letter keeps it");
                }
                // boss is only in the extended lexicon, so Balanced reads the
                // second s as the Telex escape - bos - as it always has, and
                // English First keeps it.
                if (protection == EnglishProtectionLevel::EnglishFirst) {
                    assert_eq(typed(method, correction, protection, L"boss"),
                              L"boss",
                              "English First keeps an extended word ending in a doubled letter");
                }
            }
        }
        assert_eq(typed(method, CorrectionLevel::Normal,
                        EnglishProtectionLevel::Off, L"as"),
                  L"\u00E1", "English protection Off keeps pure Telex conversion");
        assert_eq(typed(method, CorrectionLevel::Normal,
                        EnglishProtectionLevel::Off, L"reset"),
                  L"r\u1EBFt", "Off exposes noncanonical English token conversion");
    }

    static constexpr std::wstring_view top_100_english_smoke[] = {
        L"the", L"be", L"to", L"of", L"and", L"a", L"in", L"that", L"have", L"it",
        L"for", L"not", L"on", L"with", L"he", L"as", L"you", L"do", L"at", L"this",
        L"but", L"his", L"by", L"from", L"they", L"we", L"say", L"her", L"she", L"or",
        L"an", L"will", L"my", L"one", L"all", L"would", L"there", L"their", L"what", L"so",
        L"up", L"out", L"if", L"about", L"who", L"get", L"which", L"go", L"me", L"when",
        L"make", L"can", L"like", L"time", L"no", L"just", L"him", L"know", L"take", L"people",
        L"into", L"year", L"your", L"good", L"some", L"could", L"them", L"see", L"other", L"than",
        L"then", L"now", L"look", L"only", L"come", L"its", L"over", L"think", L"also", L"back",
        L"after", L"use", L"two", L"how", L"our", L"work", L"first", L"well", L"way", L"even",
        L"new", L"want", L"because", L"these", L"give", L"day", L"most", L"us",
    };
    // Fourteen of the hundred are the standard Telex keys of a Vietnamese
    // syllable, and in Telex those are the syllable even at English First.
    // there and these are thể and thế with the marks after the letters, tone
    // first - a real way to type them.
    // The English word is the mark key doubled - "of" alone has none, off
    // being a word itself, and takes Esc. Listed by hand, so a change in which
    // words yield is a decision rather than a side effect. VNI keeps all
    // hundred.
    struct TopYield {
        std::wstring_view word;
        std::wstring_view english_keys;  // empty: Esc only
    };
    static constexpr TopYield telex_yields_at_english_first[] = {
        {L"as", L"ass"},   {L"this", L"thiss"}, {L"his", L"hiss"},
        {L"see", L"seee"}, {L"now", L"noww"},   {L"its", L"itss"},
        {L"of", L""},      {L"or", L"orr"},     {L"if", L"iff"},
        {L"how", L"howw"}, {L"most", L"mosst"}, {L"us", L"uss"},
        {L"there", L"therre"}, {L"these", L"thesse"},
    };
    const auto yield_in_telex = [&](std::wstring_view word) -> const TopYield* {
        for (const TopYield& yield : telex_yields_at_english_first) {
            if (yield.word == word) {
                return &yield;
            }
        }
        return nullptr;
    };
    for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
        for (const CorrectionLevel correction : {
                 CorrectionLevel::Normal, CorrectionLevel::Experimental}) {
            for (const std::wstring_view word : top_100_english_smoke) {
                const std::wstring shown = typed(
                    method, correction, EnglishProtectionLevel::EnglishFirst, word);
                const TopYield* yield = yield_in_telex(word);
                if (!yield) {
                    assert_eq(shown, std::wstring(word),
                              "English First preserves curated top-100 word through Engine");
                    continue;
                }
                assert_true(shown != word && speller::IsInDictionary(shown),
                            "English First yields a top-100 word only to a dictionary syllable");
                if (yield->english_keys.empty()) {
                    continue;
                }
                assert_eq(typed(method, correction,
                                EnglishProtectionLevel::EnglishFirst,
                                yield->english_keys),
                          std::wstring(word),
                          "English First types a yielded top-100 word with its mark key doubled");
            }
        }
    }
    for (const std::wstring_view word : top_100_english_smoke) {
        assert_eq(typed(InputMethod::VNI, CorrectionLevel::Normal,
                        EnglishProtectionLevel::EnglishFirst, word),
                  std::wstring(word),
                  "English First in VNI preserves every top-100 word");
    }

    struct NewBalancedCollision {
        std::wstring_view raw;
        std::wstring_view expected;
        speller::EnglishProtectionDecision decision;
    };
    static constexpr NewBalancedCollision new_balanced_collisions[] = {
        {L"his", L"h\u00ED", speller::EnglishProtectionDecision::AmbiguousVietnamese},
        {L"her", L"her", speller::EnglishProtectionDecision::PreserveRaw},
        {L"she", L"she", speller::EnglishProtectionDecision::PreserveRaw},
        // Marks after the letters, tone first: thể. "therre" is there.
        {L"there", L"thể", speller::EnglishProtectionDecision::AmbiguousVietnamese},
        {L"who", L"who", speller::EnglishProtectionDecision::PreserveRaw},
        {L"now", L"n\u01A1", speller::EnglishProtectionDecision::AmbiguousVietnamese},
        {L"its", L"\u00EDt", speller::EnglishProtectionDecision::AmbiguousVietnamese},
        {L"two", L"two", speller::EnglishProtectionDecision::PreserveRaw},
        {L"how", L"h\u01A1", speller::EnglishProtectionDecision::AmbiguousVietnamese},
        {L"these", L"thế", speller::EnglishProtectionDecision::AmbiguousVietnamese},
        {L"most", L"m\u00F3t", speller::EnglishProtectionDecision::AmbiguousVietnamese},
    };
    for (const auto& collision : new_balanced_collisions) {
        for (const InputMethod method : {InputMethod::Telex, InputMethod::SimpleTelex}) {
            const std::wstring processed = typed(
                method, CorrectionLevel::Normal, EnglishProtectionLevel::Off, collision.raw);
            assert_true(speller::ClassifyEnglishProtection(
                            collision.raw, processed, method,
                            EnglishProtectionLevel::Balanced) == collision.decision,
                        "Balanced classifies new common-English collision by canonical Vietnamese output");
            assert_eq(typed(method, CorrectionLevel::Normal,
                            EnglishProtectionLevel::Balanced, collision.raw),
                      std::wstring(collision.expected),
                      "Balanced applies intentional policy for new common-English collision");
        }
    }
    assert_eq(typed(InputMethod::Telex, CorrectionLevel::Experimental,
                    EnglishProtectionLevel::Balanced, L"Access"),
              L"Access", "Balanced raw restore preserves English casing");

    bool all_vni_words_preserved = true;
    for (const std::wstring_view word : speller::CommonEnglishWords()) {
        if (typed(InputMethod::VNI, CorrectionLevel::Experimental,
                  EnglishProtectionLevel::Balanced, word) != word) {
            all_vni_words_preserved = false;
            break;
        }
    }
    assert_true(all_vni_words_preserved,
                "VNI Balanced preserves every letter-only common English word through Engine");

    for (const std::wstring_view code : {L"win11", L"windows11", L"sha256", L"utf8"}) {
        assert_eq(typed(InputMethod::VNI, CorrectionLevel::Experimental,
                        EnglishProtectionLevel::Balanced, code),
                  std::wstring(code), "VNI Balanced preserves multi-character code token");
    }
    assert_eq(typed(InputMethod::VNI, CorrectionLevel::Experimental,
                    EnglishProtectionLevel::Off, L"windows11", false),
              L"windows1",
              "Disabling both protections restores native VNI digit processing");
    assert_eq(typed(InputMethod::VNI, CorrectionLevel::Normal,
                    EnglishProtectionLevel::Balanced, L"a1"),
              L"\u00E1", "VNI Balanced keeps a1 canonical");
    assert_eq(typed(InputMethod::VNI, CorrectionLevel::Normal,
                    EnglishProtectionLevel::Balanced, L"e6"),
              L"\u00EA", "VNI Balanced keeps e6 canonical");
    assert_eq(typed(InputMethod::VNI, CorrectionLevel::Normal,
                    EnglishProtectionLevel::Balanced, L"o6"),
              L"\u00F4", "VNI Balanced keeps o6 canonical");
    assert_eq(typed(InputMethod::VNI, CorrectionLevel::Normal,
                    EnglishProtectionLevel::Balanced, L"u7"),
              L"\u01B0", "VNI Balanced keeps u7 canonical");
    assert_eq(typed(InputMethod::VNI, CorrectionLevel::Normal,
                    EnglishProtectionLevel::Balanced, L"a8"),
              L"\u0103", "VNI Balanced keeps a8 canonical");
    assert_eq(typed(InputMethod::VNI, CorrectionLevel::Experimental,
                    EnglishProtectionLevel::EnglishFirst, L"a1"),
              L"\u00E1", "VNI English First does not disable canonical digit rules");

    assert_eq(type_text_committing_on_spaces(InputMethod::Telex, L"access ddas"),
              L"access \u0111\u00E1", "Mixed English/Vietnamese sentence commits correctly");

    constexpr size_t iterations = 100000;
    size_t preserved = 0;
    const auto start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < iterations; ++i) {
        preserved += speller::ClassifyEnglishProtection(
            L"researcher", L"r\u1EBFearcher", InputMethod::Telex,
            EnglishProtectionLevel::EnglishFirst) ==
            speller::EnglishProtectionDecision::PreserveRaw;
    }
    const auto elapsed = std::chrono::duration<double, std::micro>(
        std::chrono::steady_clock::now() - start).count();
    const double average_us = elapsed / static_cast<double>(iterations);
    std::cout << "  Bilingual English classifier average: " << average_us << " us/call" << std::endl;
    assert_true(preserved == iterations, "Classifier latency loop executes all decisions");
    assert_true(average_us < 5.0, "Bilingual English classifier stays under latency guard");

    size_t protected_bigrams = 0;
    const auto bigram_start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < iterations; ++i) {
        protected_bigrams += speller::HasProtectedEnglishBigramSplit(
            (i & 1) == 0 ? L"statusbar" : L"vnimode");
    }
    const double bigram_average_us =
        std::chrono::duration<double, std::micro>(
            std::chrono::steady_clock::now() - bigram_start).count() /
        static_cast<double>(iterations);
    std::cout << "  English bigram guard average: "
              << bigram_average_us << " us/call" << std::endl;
    assert_true(
        protected_bigrams == iterations,
        "English bigram latency loop detects every protected split");
    assert_true(
        bigram_average_us < 5.0,
        "English bigram guard stays under broad latency threshold");
}

void test_password_context_policy() {
    std::cout << "\n[Testing Password Context Policy]" << std::endl;

    using vn_ime::password_context::IsSecureInputContext;
    using vn_ime::password_context::SecureInputDecisionInput;
    using vn_ime::password_context::SupportsPasswordCharacterMessage;

    assert_true(SupportsPasswordCharacterMessage(L"Edit"),
                "Win32 Edit supports the password-character message");
    assert_true(SupportsPasswordCharacterMessage(L"richedit20a"),
                "ANSI RichEdit20A is recognized case-insensitively");
    assert_true(SupportsPasswordCharacterMessage(L"RICHEDIT50W"),
                "RichEdit50W supports the password-character message");
    assert_true(!SupportsPasswordCharacterMessage(L"WinDocumentView"),
                "CorelDRAW canvas is not queried with EM_GETPASSWORDCHAR");

    SecureInputDecisionInput input{};
    assert_true(IsSecureInputContext(input),
                "Missing focus HWND fails closed");

    input.has_window = true;
    assert_true(IsSecureInputContext(input),
                "Missing window class fails closed");

    input.class_name_available = true;
    assert_true(!IsSecureInputContext(input),
                "Known non-edit canvas remains an ordinary input context");

    input.password_message_control = true;
    assert_true(IsSecureInputContext(input),
                "Failed password-character query fails closed");

    input.password_query_succeeded = true;
    assert_true(!IsSecureInputContext(input),
                "Ordinary Edit with no password character is not secure input");

    input.password_character = L'*';
    assert_true(IsSecureInputContext(input),
                "Password character marks Edit as secure input");

    input.password_character = 0;
    input.password_style = true;
    assert_true(IsSecureInputContext(input),
                "ES_PASSWORD marks Edit as secure input");

    input = {};
    input.secure_desktop = true;
    assert_true(IsSecureInputContext(input),
                "Secure Desktop always disables text processing");

    input = {};
    input.password_input_scope = true;
    assert_true(IsSecureInputContext(input),
                "TSF password InputScope always disables text processing");
}

void test_fake_backspace_and_coreldraw_compatibility() {
    std::cout << "\n[Testing Fake Backspace & CorelDRAW Compatibility]" << std::endl;

    // CorelDRAW process detection
    assert_true(vn_ime::fake_backspace::IsCorelDrawProcess(L"coreldrw.exe"), "Detects coreldrw.exe");
    assert_true(vn_ime::fake_backspace::IsCorelDrawProcess(L"CorelDRW.exe"), "Detects CorelDRW.exe (case insensitive)");
    assert_true(vn_ime::fake_backspace::IsCorelDrawProcess(L"coreldraw.exe"), "Detects alternate coreldraw.exe name");
    assert_true(vn_ime::fake_backspace::IsCorelDrawProcess(L"CorelDRW2025.exe"), "Detects CorelDRW2025.exe");
    assert_true(vn_ime::fake_backspace::IsCorelDrawProcess(L"CorelDRW_x64.exe"), "Detects CorelDRW_x64.exe");
    assert_true(vn_ime::fake_backspace::IsCorelDrawProcess(L"CorelDRAW 2025.exe"), "Detects CorelDRAW 2025.exe");
    assert_true(vn_ime::fake_backspace::IsCorelDrawProcess(L"C:\\Program Files\\Corel\\CorelDRAW Graphics Suite 2024\\Programs64\\CorelDRW.exe"), "Detects CorelDRW path");
    assert_true(vn_ime::fake_backspace::IsCorelDrawProcess(L"C:\\Program Files\\Corel\\CorelDRAW Graphics Suite 2025\\Programs64\\CorelDRW2025.exe"), "Detects CorelDRW2025 path");
    assert_true(!vn_ime::fake_backspace::IsCorelDrawProcess(L"corelpp.exe"), "Does not widen CorelDRAW routing to PHOTO-PAINT");
    assert_true(!vn_ime::fake_backspace::IsCorelDrawProcess(L"fontmanager.exe"), "Does not widen CorelDRAW routing to Font Manager");
    assert_true(!vn_ime::fake_backspace::IsCorelDrawProcess(L"notepad.exe"), "Does not match notepad.exe as Corel");
    assert_true(!vn_ime::fake_backspace::IsCorelDrawProcess(L"chrome.exe"), "Does not match chrome.exe as Corel");

    // Photoshop draws its own text, so it gets the same synthetic-key routing
    // as CorelDRAW: with nothing composing, it has no composition box to show.
    assert_true(vn_ime::fake_backspace::IsPhotoshopProcess(L"photoshop.exe"),
                "Detects photoshop.exe");
    assert_true(vn_ime::fake_backspace::IsPhotoshopProcess(L"Photoshop.exe"),
                "Detects Photoshop.exe (case insensitive)");
    assert_true(vn_ime::fake_backspace::IsPhotoshopProcess(
                    L"C:\\Program Files\\Adobe\\Adobe Photoshop 2025\\Photoshop.exe"),
                "Detects Photoshop path");
    assert_true(!vn_ime::fake_backspace::IsPhotoshopProcess(L"illustrator.exe"),
                "Does not widen Photoshop routing to Illustrator");
    assert_true(!vn_ime::fake_backspace::IsPhotoshopProcess(L"photoshopelements.exe"),
                "Does not widen Photoshop routing to Elements");
    assert_true(vn_ime::fake_backspace::IsFakeBackspaceTargetApp(
                    L"photoshop.exe", L""),
                "Photoshop takes the synthetic-key path");

    // Direct app modes: "app.exe", "app.exe:commit", "app.exe:sendkey"
    assert_true(vn_ime::ParseDirectAppEntry(L"tool.exe").mode ==
                    vn_ime::DirectAppMode::Inline &&
                    vn_ime::ParseDirectAppEntry(L"tool.exe").process_name ==
                        L"tool.exe",
                "A bare process name means direct inline");
    assert_true(vn_ime::ParseDirectAppEntry(L"tool.exe:commit").mode ==
                    vn_ime::DirectAppMode::Commit &&
                    vn_ime::ParseDirectAppEntry(L"tool.exe:commit")
                            .process_name == L"tool.exe",
                "The commit mode still parses");
    assert_true(vn_ime::ParseDirectAppEntry(L"photoshop.exe:sendkey").mode ==
                    vn_ime::DirectAppMode::SendKey,
                "The sendkey mode parses");
    assert_true(vn_ime::ParseDirectAppEntry(L"tool.exe: SendKey ").mode ==
                    vn_ime::DirectAppMode::SendKey,
                "Mode matching ignores case and padding");
    assert_true(vn_ime::ParseDirectAppEntry(L"tool.exe:nonsense").mode ==
                    vn_ime::DirectAppMode::Inline,
                "An unknown mode falls back to inline");
    assert_true(vn_ime::ParseDirectAppEntry(L"c:\\apps\\tool.exe").process_name ==
                    L"c:\\apps\\tool.exe" &&
                    vn_ime::ParseDirectAppEntry(L"c:\\apps\\tool.exe").mode ==
                        vn_ime::DirectAppMode::Inline,
                "A drive letter is not read as a mode separator");
    assert_true(vn_ime::ParseDirectAppEntry(L"c:\\apps\\tool.exe:sendkey")
                        .process_name == L"c:\\apps\\tool.exe" &&
                    vn_ime::ParseDirectAppEntry(L"c:\\apps\\tool.exe:sendkey").mode ==
                        vn_ime::DirectAppMode::SendKey,
                "A full path can still carry a mode");
    // composition: the ordinary TSF composition, over the built-in lists.
    assert_true(vn_ime::ParseDirectAppEntry(L"mumunxdevice.exe:composition").mode ==
                        vn_ime::DirectAppMode::Composition &&
                    std::wstring(vn_ime::DirectAppModeName(
                        vn_ime::DirectAppMode::Composition)) == L"composition",
                "The composition mode parses and writes back");

    // MuMu Player's emulator window, by each name it has had.
    for (const wchar_t* mumu : {L"MuMuNxDevice.exe", L"mumuplayer.exe",
                                L"NemuPlayer.exe",
                                L"C:\\Program Files\\Netease\\MuMuPlayer\\nx_device\\12.0\\shell\\MuMuNxDevice.exe"}) {
        assert_true(vn_ime::fake_backspace::IsAndroidEmulatorProcess(mumu) &&
                        vn_ime::fake_backspace::IsFakeBackspaceTargetApp(mumu, L""),
                    "MuMu Player takes the synthetic-key path");
    }
    assert_true(!vn_ime::fake_backspace::IsAndroidEmulatorProcess(L"MuMuNxMain.exe") &&
                    !vn_ime::fake_backspace::IsAndroidEmulatorProcess(L"mumu.exe"),
                "Only the emulator window's process, not MuMu's launcher");

    // Terminal / Console app detection
    assert_true(vn_ime::fake_backspace::IsTerminalProcess(L"windowsterminal.exe"), "Detects windowsterminal.exe");
    assert_true(vn_ime::fake_backspace::IsTerminalProcess(L"pwsh.exe"), "Detects pwsh.exe");
    assert_true(vn_ime::fake_backspace::IsTerminalProcess(L"cmd.exe"), "Detects cmd.exe");
    assert_true(vn_ime::fake_backspace::IsTerminalProcess(L"anydesk.exe"), "Detects anydesk.exe");
    for (const wchar_t* terminal : {L"wezterm-gui.exe", L"WezTerm.exe", L"alacritty.exe",
                                    L"Tabby.exe",
                                    L"C:\\Program Files\\WezTerm\\wezterm-gui.exe"}) {
        assert_true(vn_ime::fake_backspace::IsTerminalProcess(terminal) &&
                        vn_ime::fake_backspace::IsFakeBackspaceTargetApp(terminal, L""),
                    "WezTerm, Alacritty and Tabby take the synthetic-key path");
    }

    // General Fake Backspace target detection
    assert_true(vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"coreldrw.exe", L""), "CorelDRAW host uses fake backspace");
    assert_true(vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"", L"CorelDRW.exe"), "Focused CorelDRAW process uses fake backspace");
    assert_true(vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"windowsterminal.exe", L""), "Target app for terminal");
    assert_true(vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"devenv.exe", L""), "Target app for Visual Studio");
    // VS Code, its forks and the JetBrains IDEs draw their own underline under
    // a composition, so they are typed with real keys, as Visual Studio is.
    for (const wchar_t* editor : {L"Code.exe", L"Code - Insiders.exe", L"VSCodium.exe",
                                  L"Cursor.exe", L"Windsurf.exe", L"Antigravity.exe",
                                  L"C:\\Users\\me\\AppData\\Local\\Programs\\Microsoft VS Code\\Code.exe"}) {
        assert_true(vn_ime::fake_backspace::IsVsCodeFamilyProcess(editor) &&
                        vn_ime::fake_backspace::IsFakeBackspaceTargetApp(editor, L"") &&
                        vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"", editor),
                    "VS Code and its forks take the synthetic-key path");
    }
    for (const wchar_t* ide : {L"idea64.exe", L"WebStorm64.exe", L"pycharm64.exe",
                               L"rider64.exe", L"studio64.exe",
                               L"C:\\Program Files\\JetBrains\\IntelliJ IDEA 2026.2\\bin\\idea64.exe"}) {
        assert_true(vn_ime::fake_backspace::IsJetBrainsIdeProcess(ide) &&
                        vn_ime::fake_backspace::IsFakeBackspaceTargetApp(ide, L"") &&
                        vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"", ide),
                    "JetBrains IDEs take the synthetic-key path");
        // IntelliJ hands the odd injected Backspace back without the marker:
        // "kiểm tra gõ" came out "kiêểm tra goõ". Its keys are counted off
        // as they return, as MuMu's are.
        assert_true(vn_ime::fake_backspace::LosesInjectedKeyMarker(ide),
                    "JetBrains IDEs never trust the injected-key marker");
        // And the letter right behind a Backspace could go missing: "go4"
        // came out "g". Its rewrites send the Backspaces first, the text later.
        assert_true(vn_ime::fake_backspace::PacesRewrites(ide) &&
                        !vn_ime::fake_backspace::IsAndroidEmulatorProcess(ide),
                    "JetBrains IDEs pace their rewrites, without MuMu's lane gap");
    }
    {
        namespace fb = vn_ime::fake_backspace;
        // The gaps IntelliJ is paced with: the Backspace gap, and no lane gap
        // (it is passed 0), so letters of either kind follow at once.
        assert_true(fb::EmulatorGapBetween(fb::EmulatorInputLane::Key, true,
                                           fb::EmulatorInputLane::Text, 30, 0) == 30,
                    "IntelliJ: the text waits out the Backspace gap");
        assert_true(fb::EmulatorGapBetween(fb::EmulatorInputLane::Text, false,
                                           fb::EmulatorInputLane::Key, 30, 0) == 0 &&
                        fb::EmulatorGapBetween(fb::EmulatorInputLane::Key, false,
                                               fb::EmulatorInputLane::Text, 30, 0) == 0,
                    "IntelliJ: no wait between Vietnamese and ASCII letters");
    }
    assert_true(vn_ime::fake_backspace::PacesRewrites(L"MuMuNxDevice.exe"),
                "MuMu still paces its rewrites");
    for (const wchar_t* unpaced : {L"code.exe", L"devenv.exe", L"wezterm-gui.exe",
                                   L"notepad.exe", L""}) {
        assert_true(!vn_ime::fake_backspace::PacesRewrites(unpaced),
                    "Other hosts get a rewrite in one burst, as before");
    }
    assert_true(vn_ime::fake_backspace::LosesInjectedKeyMarker(L"MuMuNxDevice.exe"),
                "MuMu still never trusts the marker");
    for (const wchar_t* trusted : {L"code.exe", L"devenv.exe", L"windowsterminal.exe",
                                   L"notepad.exe", L""}) {
        assert_true(!vn_ime::fake_backspace::LosesInjectedKeyMarker(trusted),
                    "Hosts that keep the marker are left to it");
    }
    assert_true(!vn_ime::fake_backspace::IsVsCodeFamilyProcess(L"codex.exe") &&
                    !vn_ime::fake_backspace::IsVsCodeFamilyProcess(L"vscode-helper.exe") &&
                    !vn_ime::fake_backspace::IsJetBrainsIdeProcess(L"studio.exe") &&
                    !vn_ime::fake_backspace::IsJetBrainsIdeProcess(L"gateway.exe") &&
                    !vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"codex.exe", L"rstudio.exe"),
                "Only those exact names: not codex.exe, not a bare studio.exe or gateway.exe");
    assert_true(!vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"notepad.exe", L"notepad.exe"), "Notepad is not fake backspace target");
    assert_true(vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"olk.exe", L""), "olk.exe host uses fake backspace");
    assert_true(vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"", L"olk.exe"), "Focused olk.exe uses fake backspace");
    assert_true(vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"outlook.exe", L""), "Classic Outlook host uses fake backspace");

    // Outlook process detection
    assert_true(vn_ime::fake_backspace::IsOutlookProcess(L"olk.exe"), "Detects olk.exe (New Outlook)");
    assert_true(vn_ime::fake_backspace::IsOutlookProcess(L"OLK.EXE"), "Detects OLK.EXE (case insensitive)");
    assert_true(vn_ime::fake_backspace::IsOutlookProcess(L"outlook.exe"), "Detects outlook.exe (Classic Outlook)");
    assert_true(vn_ime::fake_backspace::IsOutlookProcess(L"OUTLOOK.EXE"), "Detects OUTLOOK.EXE (case insensitive)");
    assert_true(vn_ime::fake_backspace::IsOutlookProcess(L"C:\\Program Files\\WindowsApps\\Microsoft.OutlookForWindows_1.2026.818.100_x64__8wekyb3d8bbwe\\olk.exe"), "Detects full path to olk.exe");
    assert_true(vn_ime::fake_backspace::IsOutlookProcess(L"C:\\Program Files\\Microsoft Office\\root\\Office16\\OUTLOOK.EXE"), "Detects full path to OUTLOOK.EXE");
    assert_true(!vn_ime::fake_backspace::IsOutlookProcess(L"notepad.exe"), "Notepad is not outlook");

    // Excel and Native Enter Replay app detection
    assert_true(vn_ime::fake_backspace::IsExcelProcess(L"excel.exe"), "Detects excel.exe");
    assert_true(vn_ime::fake_backspace::IsExcelProcess(L"EXCEL.EXE"), "Detects EXCEL.EXE (case insensitive)");
    assert_true(vn_ime::fake_backspace::IsExcelProcess(L"C:\\Program Files\\Microsoft Office\\root\\Office16\\EXCEL.EXE"), "Detects full path to EXCEL.EXE");
    assert_true(!vn_ime::fake_backspace::IsExcelProcess(L"notepad.exe"), "Notepad is not excel.exe");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"excel.exe", L""), "Excel host is native enter replay app");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"EXCEL.EXE"), "Excel focused process is native enter replay app");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"telegram.exe"), "Telegram is native enter replay app");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"viber.exe"), "Viber is native enter replay app");
    // PDF-XChange builds its own controls - its search box and its annotation
    // box are the same window class - and declares no input scope, so nothing
    // about the surface identifies it and the program has to be named. Without
    // this the first Enter after typing only committed the word and the search
    // did not run until a second one.
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"PDFXEdit.exe"),
                "PDF-XChange is a native enter replay app");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(
                    L"C:\\Program Files\\Tracker Software\\PDF Editor\\PDFXEdit.exe", L""),
                "and is recognised from a full path as the host process");
    assert_true(!vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"pdfxedit_helper.exe"),
                "a program that merely starts with the same name is not it");
    // Version 11 is PXCEditor.exe. Its search box underlined the word and took
    // two Enters, so it is typed with real keys; the Enter replay stays for
    // "pxceditor.exe:composition".
    for (const wchar_t* pxc : {L"PXCEditor.exe",
                               L"C:\\Program Files\\PDF-XChange\\PDF Editor\\PXCEditor.exe"}) {
        assert_true(vn_ime::fake_backspace::IsPdfXChangeEditor11Process(pxc) &&
                        vn_ime::fake_backspace::IsFakeBackspaceTargetApp(pxc, L"") &&
                        vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"", pxc) &&
                        vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(pxc, L""),
                    "PDF-XChange Editor 11 takes the synthetic-key path and keeps the Enter replay");
    }
    assert_true(!vn_ime::fake_backspace::IsFakeBackspaceTargetApp(L"PDFXEdit.exe", L"") &&
                    !vn_ime::fake_backspace::IsPdfXChangeEditor11Process(L"PDFXEdit.exe"),
                "PDFXEdit.exe keeps its composition");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"notepad++.exe"), "Notepad++ is native enter replay app");
    // Every browser, because a browser runs pages it did not write. A page that
    // guards Enter on event.isComposing - which is how the check is normally
    // written - throws away a key pressed while a composition was still open,
    // however quickly that composition is closed within the same event. That is
    // what made Gemini in Opera need Enter twice while the log showed nothing
    // being eaten. Replaying puts the key in an event of its own, after the
    // composition has ended.
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"chrome.exe"), "Chrome needs Enter replayed");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"msedge.exe"), "Edge needs Enter replayed");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"opera.exe", L""), "Opera needs Enter replayed");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"brave.exe"), "Brave needs Enter replayed");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"vivaldi.exe"), "Vivaldi needs Enter replayed");
    // An Electron program ships the input handling for its own window, and
    // these two were measured to send on the first Enter without help. Sharing
    // an engine with a browser is not the point; writing the page is.
    assert_true(!vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"claude.exe"), "An Electron program writes its own page and is left alone");
    assert_true(!vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"zalo.exe"), "Zalo sends on the first Enter without a replay");
    // A WebView2 host is web content under a name that contains edge, so it is
    // matched. The cost of being wrong here is small and one-sided: the key is
    // eaten and one Enter is sent in its place, never two.
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"msedgewebview2.exe"), "A WebView2 host is web content and is matched by name");
    // Firefox was never in doubt: it acts on the answer to OnTestKeyDown
    // instead of waiting for OnKeyDown, which is what drops a key handed back -
    // the same property that keeps it out of the web rich-text branch.
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"firefox.exe"), "Firefox still needs Enter replayed");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"firefox.exe", L"textinputhost.exe"), "Firefox as the host counts as well as focused");
    assert_true(!vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"notepad.exe"), "Notepad is not native enter replay app");
    assert_true(!vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"cmd.exe", L""), "Command prompt is not native enter replay app");

    // LibreOffice Calc and suite detection
    assert_true(vn_ime::fake_backspace::IsLibreOfficeProcess(L"soffice.bin"), "Detects soffice.bin");
    assert_true(vn_ime::fake_backspace::IsLibreOfficeProcess(L"soffice.exe"), "Detects soffice.exe");
    assert_true(vn_ime::fake_backspace::IsLibreOfficeProcess(L"SOFFICE.BIN"), "Detects SOFFICE.BIN (case insensitive)");
    assert_true(vn_ime::fake_backspace::IsLibreOfficeProcess(L"scalc.exe"), "Detects scalc.exe");
    assert_true(vn_ime::fake_backspace::IsLibreOfficeProcess(L"swriter.exe"), "Detects swriter.exe");
    assert_true(vn_ime::fake_backspace::IsLibreOfficeProcess(L"C:\\Program Files\\LibreOffice\\program\\soffice.bin"), "Detects full path to soffice.bin");
    assert_true(!vn_ime::fake_backspace::IsLibreOfficeProcess(L"notepad.exe"), "Notepad is not libreoffice");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"soffice.bin", L""), "LibreOffice host is native enter replay app");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"", L"soffice.bin"), "LibreOffice focused process is native enter replay app");
    assert_true(vn_ime::fake_backspace::IsNativeEnterReplayTargetApp(L"scalc.exe", L""), "LibreOffice Calc host is native enter replay app");

    // ProcessFakeBackspaceChar inline buffer tracking
    Engine engine;
    engine.SetInputMethod(InputMethod::Telex);
    size_t inline_len = 0;

    const auto no_host_input =
        vn_ime::fake_backspace::HostInputDispatch::SuppressForTesting;

    // Type 'h', 'o', 'c', 'j'
    bool r1 = vn_ime::fake_backspace::ProcessFakeBackspaceChar(
        engine, L'h', inline_len, nullptr, false, no_host_input);
    assert_true(r1 && inline_len == 1, "Fake backspace processes 'h'");
    bool r2 = vn_ime::fake_backspace::ProcessFakeBackspaceChar(
        engine, L'o', inline_len, nullptr, false, no_host_input);
    assert_true(r2 && inline_len == 2, "Fake backspace processes 'ho'");
    bool r3 = vn_ime::fake_backspace::ProcessFakeBackspaceChar(
        engine, L'c', inline_len, nullptr, false, no_host_input);
    assert_true(r3 && inline_len == 3, "Fake backspace processes 'hoc'");
    bool r4 = vn_ime::fake_backspace::ProcessFakeBackspaceChar(
        engine, L'j', inline_len, nullptr, false, no_host_input);
    assert_true(r4 && inline_len == 3, "Fake backspace processes tone 'j' -> 'học'");
    assert_eq(engine.GetDisplayString(), L"học", "Engine display matches 'học'");

    // Test backspace
    bool rb = vn_ime::fake_backspace::ProcessFakeBackspaceBackspace(
        engine, inline_len, nullptr, false, no_host_input);
    assert_true(rb, "Fake backspace processes backspace");
    assert_eq(engine.GetDisplayString(), L"họ", "Engine display after backspace matches 'họ'");
    assert_true(inline_len == 2, "Inline length matches 'họ' length (2)");

    // Test Fake Backspace Word Recovery (VNI & Telex)
    // 1. VNI: "viet1" -> "viết" + Space -> Backspace #1 -> type '5' -> "việt"
    Engine engine_vni;
    engine_vni.SetInputMethod(InputMethod::VNI);
    size_t vni_len = 0;
    for (wchar_t ch : std::wstring(L"viet1")) {
        vn_ime::fake_backspace::ProcessFakeBackspaceChar(
            engine_vni, ch, vni_len, nullptr, false, no_host_input);
    }
    assert_eq(engine_vni.GetDisplayString(), L"viết", "VNI produces 'viết'");
    assert_true(vni_len == 4, "VNI inline length is 4");

    // Word committed with Space: captured raw keys "viet1", display "viết"
    std::wstring captured_vni_raw = engine_vni.GetRawString();
    std::wstring captured_vni_disp = engine_vni.GetDisplayString();
    engine_vni.Clear();
    vni_len = 0;

    // Backspace #1: resumes "viết" into engine
    for (wchar_t k : captured_vni_raw) {
        engine_vni.ProcessKey(k);
    }
    vni_len = captured_vni_disp.length();
    assert_eq(engine_vni.GetDisplayString(), L"viết", "Resumed engine display is 'viết'");
    assert_true(vni_len == 4, "Resumed inline length is 4");

    // Next key: '5' (nặng) -> transforms "viết" into "việt"
    bool r_vni_tone = vn_ime::fake_backspace::ProcessFakeBackspaceChar(
        engine_vni, L'5', vni_len, nullptr, false, no_host_input);
    assert_true(r_vni_tone, "VNI tone key 5 processed");
    assert_eq(engine_vni.GetDisplayString(), L"việt", "VNI tone key 5 transforms 'viết' into 'việt'");
    assert_true(vni_len == 4, "VNI 'việt' inline length is 4");

    // 2. Backspace #2: starting from resumed "viết", backspace #2 pops last char
    Engine engine_vni_bs2;
    engine_vni_bs2.SetInputMethod(InputMethod::VNI);
    for (wchar_t k : captured_vni_raw) {
        engine_vni_bs2.ProcessKey(k);
    }
    size_t vni_bs2_len = captured_vni_disp.length();
    bool r_vni_bs2 = vn_ime::fake_backspace::ProcessFakeBackspaceBackspace(
        engine_vni_bs2, vni_bs2_len, nullptr, false, no_host_input);
    assert_true(r_vni_bs2, "Backspace #2 processed on resumed word");
    // The acute stays on the ê: iê carries its mark on the second vowel even
    // while the final consonant is gone. It used to jump to the i, "víê".
    assert_eq(engine_vni_bs2.GetDisplayString(), L"viế", "Backspace #2 on 'viết' produces 'viế'");
    assert_true(vni_bs2_len == 3, "Inline length after Backspace #2 is 3");

    // 3. Telex: "viets" -> "viết" + Space -> Backspace #1 -> type 'j' -> "việt"
    Engine engine_telex;
    engine_telex.SetInputMethod(InputMethod::Telex);
    size_t telex_len = 0;
    for (wchar_t ch : std::wstring(L"viets")) {
        vn_ime::fake_backspace::ProcessFakeBackspaceChar(
            engine_telex, ch, telex_len, nullptr, false, no_host_input);
    }
    assert_eq(engine_telex.GetDisplayString(), L"viết", "Telex produces 'viết'");
    std::wstring captured_telex_raw = engine_telex.GetRawString();
    std::wstring captured_telex_disp = engine_telex.GetDisplayString();
    engine_telex.Clear();
    telex_len = 0;

    // Backspace #1: resumes "viết" into engine
    for (wchar_t k : captured_telex_raw) {
        engine_telex.ProcessKey(k);
    }
    telex_len = captured_telex_disp.length();

    // Next key: 'j' (nặng) -> transforms "viết" into "việt"
    bool r_telex_tone = vn_ime::fake_backspace::ProcessFakeBackspaceChar(
        engine_telex, L'j', telex_len, nullptr, false, no_host_input);
    assert_true(r_telex_tone, "Telex tone key j processed");
    assert_eq(engine_telex.GetDisplayString(), L"việt", "Telex tone key j transforms 'viết' into 'việt'");
    assert_true(telex_len == 4, "Telex 'việt' inline length is 4");

    // Mechanism 2: In-place Reconversion without underline for direct / fake backspace
    // 1. Telex: clicking after "toan" + 's' -> candidate is "toán"
    auto cand_toan = BuildReconversionCandidate(L"toan", L's', InputMethod::Telex);
    assert_true(cand_toan.has_value(), "Reconversion finds candidate for 'toan' + 's'");
    assert_eq(*cand_toan, L"toán", "Reconversion replacement is 'toán'");

    // 2. Telex: clicking after "nguoi" + 'w' -> candidate is "ngươi"
    auto cand_nguoi = BuildReconversionCandidate(L"nguoi", L'w', InputMethod::Telex);
    assert_true(cand_nguoi.has_value(), "Reconversion finds candidate for 'nguoi' + 'w'");
    assert_eq(*cand_nguoi, L"ngươi", "Reconversion replacement is 'ngươi'");

    // 3. VNI: clicking after "viêt" + '5' -> candidate is "việt"
    auto cand_vni_viet = BuildReconversionCandidate(L"viêt", L'5', InputMethod::VNI);
    assert_true(cand_vni_viet.has_value(), "VNI reconversion finds candidate for 'viêt' + '5'");
    assert_eq(*cand_vni_viet, L"việt", "VNI reconversion replacement is 'việt'");

    // 4. Tone / modification key detection gates
    assert_true(rules::IsToneKey(L's', InputMethod::Telex), "'s' is tone key in Telex");
    assert_true(rules::IsToneKey(L'j', InputMethod::Telex), "'j' is tone key in Telex");
    assert_true(rules::IsModificationKey(L'w', InputMethod::Telex), "'w' is mod key in Telex");
    assert_true(rules::IsToneKey(L'5', InputMethod::VNI), "'5' is tone key in VNI");
    assert_true(rules::IsModificationKey(L'7', InputMethod::VNI), "'7' is mod key in VNI");
    assert_true(!rules::IsToneKey(L'c', InputMethod::Telex), "'c' is not tone key in Telex");
    assert_true(!rules::IsModificationKey(L'c', InputMethod::Telex), "'c' is not mod key in Telex");

    // 5. CorelDRAW edits are dispatched as ONE atomic SendInput batch.
    // Windows only guarantees that events inside a single SendInput array are
    // never interspersed with the user's real keystrokes, so the ordering and
    // the completeness of that array is what keeps CorelDRAW in sync.
    constexpr size_t kBatchCap = vn_ime::fake_backspace::kMaxSyntheticEditInputs;
    INPUT batch[kBatchCap]{};
    const size_t written = vn_ime::fake_backspace::BuildSyntheticEditInputs(
        2, L"\u1ed7i", batch, kBatchCap);
    assert_true(written == 8, "2 backspaces + 2 chars build 8 INPUT records");
    assert_true(batch[0].type == INPUT_KEYBOARD &&
                batch[0].ki.wVk == VK_BACK &&
                (batch[0].ki.dwFlags & KEYEVENTF_KEYUP) == 0,
                "Batch starts with a Backspace key down");
    assert_true(batch[1].ki.wVk == VK_BACK &&
                (batch[1].ki.dwFlags & KEYEVENTF_KEYUP) != 0,
                "Backspace key down is paired with its key up");
    assert_true(batch[0].ki.wScan != 0,
                "Synthetic Backspace carries a hardware scan code");
    assert_true(batch[2].ki.wVk == VK_BACK && batch[3].ki.wVk == VK_BACK,
                "Both backspaces precede the replacement text");
    assert_true(batch[4].ki.wVk == 0 &&
                (batch[4].ki.dwFlags & KEYEVENTF_UNICODE) != 0 &&
                batch[4].ki.wScan == static_cast<WORD>(L'\u1ed7'),
                "Replacement text follows as Unicode input");
    assert_true(batch[6].ki.wScan == static_cast<WORD>(L'i'),
                "Replacement characters keep their order");
    bool all_marked = true;
    for (size_t i = 0; i < written; ++i) {
        if (batch[i].ki.dwExtraInfo != static_cast<ULONG_PTR>(0xDEADC0DEu)) {
            all_marked = false;
        }
    }
    assert_true(all_marked,
                "Every record carries the 0xDEADC0DE marker so OnKeyDown ignores it");
    assert_true(vn_ime::fake_backspace::BuildSyntheticEditInputs(
                    2, L"\u1ed7i", batch, 4) == 0,
                "Undersized buffer is rejected instead of truncated");

    // 5a. SendInput stops at the first event it cannot insert. Whatever it
    // pressed and did not release goes back up, newest first, once each.
    {
        using vn_ime::fake_backspace::BuildReleaseOfHalfSentKeys;
        INPUT owed[8]{};
        const auto is_up = [](const INPUT& input, WORD vk) {
            return input.type == INPUT_KEYBOARD && input.ki.wVk == vk &&
                   (input.ki.dwFlags & KEYEVENTF_KEYUP) != 0;
        };
        const size_t classic = vn_ime::fake_backspace::BuildSyntheticEditInputs(
            2, L"\u1ed7i", batch, kBatchCap);
        assert_true(BuildReleaseOfHalfSentKeys(batch, 2, owed, 8) == 0 &&
                        BuildReleaseOfHalfSentKeys(batch, 4, owed, 8) == 0,
                    "A send that stopped between pairs owes nothing");
        assert_true(BuildReleaseOfHalfSentKeys(batch, 3, owed, 8) == 1 &&
                        is_up(owed[0], VK_BACK) &&
                        owed[0].ki.dwExtraInfo ==
                            static_cast<ULONG_PTR>(0xDEADC0DEu),
                    "A Backspace pressed and not released is released, marked");
        assert_true(BuildReleaseOfHalfSentKeys(batch, 5, owed, 8) == 1 &&
                        (owed[0].ki.dwFlags &
                         (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP)) ==
                            (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP) &&
                        owed[0].ki.wScan == static_cast<WORD>(L'\u1ed7'),
                    "A character pressed and not released is released");
        assert_true(BuildReleaseOfHalfSentKeys(batch, classic, owed, 8) == 0,
                    "A complete send owes nothing");

        vn_ime::fake_backspace::BuildSyntheticEditInputs(
            2, L"\u1ed7i", batch, kBatchCap, true);
        assert_true(BuildReleaseOfHalfSentKeys(batch, 4, owed, 8) == 2 &&
                        is_up(owed[0], VK_LEFT) && is_up(owed[1], VK_SHIFT) &&
                        (owed[0].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0,
                    "A selection cut short releases its Left, then its Shift");
        assert_true(BuildReleaseOfHalfSentKeys(batch, 3, owed, 8) == 1 &&
                        is_up(owed[0], VK_SHIFT),
                    "A selection cut short between pairs still releases Shift");

        INPUT twice[2]{};
        twice[0].type = twice[1].type = INPUT_KEYBOARD;
        twice[0].ki.wVk = twice[1].ki.wVk = VK_SHIFT;
        assert_true(BuildReleaseOfHalfSentKeys(twice, 2, owed, 8) == 1,
                    "A key pressed twice is released once");
        assert_true(BuildReleaseOfHalfSentKeys(twice, 0, owed, 8) == 0 &&
                        BuildReleaseOfHalfSentKeys(nullptr, 2, owed, 8) == 0,
                    "Nothing sent owes nothing");
        SecureZeroMemory(owed, sizeof(owed));
    }

    // 5b. The selection form: CorelDRAW accepts a Backspace, echoes it back and
    // then does not apply it, so a rewrite there selects what it replaces and
    // types over it rather than deleting first.
    {
        const size_t sel = vn_ime::fake_backspace::BuildSyntheticEditInputs(
            2, L"\u1ed7i", batch, kBatchCap, true);
        assert_true(sel == 10,
                    "Selection form adds the Shift down/up around the arrows");
        assert_true(batch[0].ki.wVk == VK_SHIFT &&
                        (batch[0].ki.dwFlags & KEYEVENTF_KEYUP) == 0,
                    "Selection form opens with Shift held down");
        assert_true(batch[1].ki.wVk == VK_LEFT && batch[3].ki.wVk == VK_LEFT,
                    "One Left per character being replaced");
        assert_true((batch[1].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0 &&
                        (batch[2].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0,
                    "Left carries the extended-key flag on both down and up");
        assert_true(batch[5].ki.wVk == VK_SHIFT &&
                        (batch[5].ki.dwFlags & KEYEVENTF_KEYUP) != 0,
                    "Shift is released before the replacement is typed");
        assert_true(batch[6].ki.wVk == 0 &&
                        batch[6].ki.wScan == static_cast<WORD>(L'\u1ed7'),
                    "Replacement text follows the selection");
        bool no_backspace = true;
        for (size_t i = 0; i < sel; ++i) {
            if (batch[i].ki.wVk == VK_BACK) {
                no_backspace = false;
            }
        }
        assert_true(no_backspace,
                    "The selection form sends no Backspace at all");

        // A pure deletion has nothing to select over, so it keeps Backspace.
        const size_t del = vn_ime::fake_backspace::BuildSyntheticEditInputs(
            2, L"", batch, kBatchCap, true);
        assert_true(del == 4 && batch[0].ki.wVk == VK_BACK,
                    "A deletion with no replacement still uses Backspace");

        // Too small for the two extra records: fall back rather than refuse.
        const size_t tight = vn_ime::fake_backspace::BuildSyntheticEditInputs(
            1, L"\u1ed7", batch, 4, true);
        assert_true(tight == 4 && batch[0].ki.wVk == VK_BACK,
                    "Selection form falls back to Backspace when it will not fit");
    }

    // 5c. MuMu: a rewrite queued while the text of the word's previous one is
    // still waiting out its gap. "da" then 6 queues one Backspace and "â";
    // u queues "u" behind it; 1 then asks for two Backspaces and "ấu". None of
    // the waiting text is on screen, so it is taken off in the queue.
    {
        namespace fb = vn_ime::fake_backspace;
        auto merge = fb::MergeRewriteIntoWaitingText(L"u", 2, L"ấu");
        assert_true(merge.backspaces == 1 && merge.text == L"ấu",
                    "Backspaces beyond the waiting text are still to send");
        merge = fb::MergeRewriteIntoWaitingText(L"â", merge.backspaces, merge.text);
        assert_true(merge.backspaces == 0 && merge.text == L"ấu",
                    "Folded through both waiting bursts, the word needs no further Backspace");
        merge = fb::MergeRewriteIntoWaitingText(L"âu", 0, L"n");
        assert_true(merge.backspaces == 0 && merge.text == L"âun",
                    "A plain append joins the waiting text");
        merge = fb::MergeRewriteIntoWaitingText(L"ab", 2, L"");
        assert_true(merge.backspaces == 0 && merge.text.empty(),
                    "Taking back exactly the waiting text leaves nothing to send");

        // Esc on a word typed with Backspaces and characters: one edit to its
        // keys. Claude's passive word "boi", typed "bio", came out "boiboi".
        auto revert = fb::PlanRevertToKeys(L"boi", L"bio");
        assert_true(revert.backspaces == 2 && revert.text == L"io",
                    "Esc on boi typed as bio keeps the b and retypes io");
        revert = fb::PlanRevertToKeys(L"việt", L"vieejt");
        assert_true(revert.backspaces == 2 && revert.text == L"eejt",
                    "Esc on viet with marks gives back its Telex keys after the shared vi");
        revert = fb::PlanRevertToKeys(L"an", L"an");
        assert_true(revert.backspaces == 0 && revert.text.empty(),
                    "A word that is its own keys needs no edit");
        revert = fb::PlanRevertToKeys(L"đ", L"dd");
        assert_true(revert.backspaces == 1 && revert.text == L"dd",
                    "Nothing shared: the whole word goes");

        INPUT text_burst[kBatchCap]{};
        const size_t text_records = fb::BuildSyntheticEditInputs(
            0, L"âu", text_burst, kBatchCap);
        std::wstring read;
        assert_true(fb::ReadUnicodeTextBurst(text_burst, text_records, read) &&
                        read == L"âu",
                    "A text burst reads back as its characters");
        assert_true(!fb::IsBackspaceBurst(text_burst, text_records),
                    "A text burst is not a Backspace burst");

        INPUT edit_burst[kBatchCap]{};
        const size_t edit_records = fb::BuildSyntheticEditInputs(
            1, L"â", edit_burst, kBatchCap);
        assert_true(!fb::ReadUnicodeTextBurst(edit_burst, edit_records, read) &&
                        read.empty(),
                    "A burst with a Backspace in it is not waiting text");
        assert_true(fb::IsBackspaceBurst(edit_burst, 2) &&
                        !fb::IsBackspaceBurst(edit_burst, edit_records),
                    "Only a run of Backspaces alone is a Backspace burst");

        INPUT key_burst[2]{};
        assert_true(fb::BuildSyntheticNativeKeyInputs(VK_SPACE, false, key_burst, 2) == 2 &&
                        !fb::ReadUnicodeTextBurst(key_burst, 2, read),
                    "A replayed Space is never folded into: the word ended there");

        // 5d. MuMu: "ệt" sent in one burst came out "tệ" in a game. A
        // Vietnamese letter reaches the game as text, an ASCII letter as a
        // key, and the two do not keep their order; the text is split where
        // it changes lane and a short gap goes between.
        using fb::EmulatorInputLane;
        assert_true(fb::EmulatorLaneOf(text_burst[0]) == EmulatorInputLane::Text &&
                        fb::EmulatorLaneOf(text_burst[2]) == EmulatorInputLane::Key &&
                        fb::EmulatorLaneOf(edit_burst[0]) == EmulatorInputLane::Key &&
                        fb::EmulatorLaneOf(key_burst[0]) == EmulatorInputLane::Key,
                    "Vietnamese letters go as text; ASCII, Backspace and replayed keys as keys");
        INPUT viet[kBatchCap]{};
        const size_t viet_records = fb::BuildSyntheticEditInputs(
            0, L"ệt", viet, kBatchCap);
        assert_true(fb::EmulatorSameLaneRunLength(viet, viet_records) == 2 &&
                        fb::EmulatorSameLaneRunLength(viet + 2, viet_records - 2) == 2,
                    "\"ệt\" splits into \"ệ\" and \"t\"");
        INPUT muon[kBatchCap]{};
        const size_t muon_records = fb::BuildSyntheticEditInputs(
            0, L"uốn", muon, kBatchCap);
        assert_true(fb::EmulatorSameLaneRunLength(muon, muon_records) == 2,
                    "\"uốn\" splits after the u, before the ố");
        INPUT plain[kBatchCap]{};
        const size_t plain_records = fb::BuildSyntheticEditInputs(
            0, L"o1co", plain, kBatchCap);
        assert_true(fb::EmulatorSameLaneRunLength(plain, plain_records) == plain_records,
                    "Text in one lane stays one burst");
        assert_true(fb::EmulatorGapBetween(EmulatorInputLane::Key, true,
                                           EmulatorInputLane::Text, 60, 25) == 60,
                    "Text after Backspaces still waits the Backspace gap");
        assert_true(fb::EmulatorGapBetween(EmulatorInputLane::Text, false,
                                           EmulatorInputLane::Key, 60, 25) == 25 &&
                        fb::EmulatorGapBetween(EmulatorInputLane::Key, false,
                                               EmulatorInputLane::Text, 60, 25) == 25,
                    "A change of lane waits the shorter gap, either way round");
        assert_true(fb::EmulatorGapBetween(EmulatorInputLane::Text, false,
                                           EmulatorInputLane::Text, 60, 25) == 0 &&
                        fb::EmulatorGapBetween(EmulatorInputLane::None, false,
                                               EmulatorInputLane::Key, 60, 25) == 0,
                    "Nothing waits within a lane, or with nothing sent before");
    }

    // 5bis. A rolled onset. Two letters can reach Windows inside one USB
    // polling interval and be expanded in scan order rather than press order,
    // so "thu" typed as one roll arrives as "htu" - and the engine used to
    // resolve that by deleting the t, silently losing a letter. The repair
    // fires only when the pair arrived faster than a person can order it AND
    // the next key is a vowel, which is what keeps "html" out of it.
    {
        auto typed = [](InputMethod method, std::wstring_view keys,
                        unsigned interval_ms) {
            Engine engine(method);
            for (wchar_t c : keys) {
                engine.SetLastKeyIntervalMs(interval_ms);
                engine.ProcessKey(c);
            }
            return engine.GetDisplayString();
        };
        assert_eq(typed(InputMethod::VNI, L"htu73", 5), L"th\u1eed",
                  "A rolled 'ht' becomes 'th' once the vowel arrives");
        assert_eq(typed(InputMethod::VNI, L"htu73", 200), L"htu73",
                  "Deliberately typed 'ht' is left alone");
        assert_eq(typed(InputMethod::VNI, L"thu73", 5), L"th\u1eed",
                  "A correctly ordered onset is untouched");
        assert_eq(typed(InputMethod::Telex, L"gnooi", 5), L"ng\u00f4i",
                  "A rolled 'gn' becomes 'ng'");
        assert_eq(typed(InputMethod::Telex, L"hnaf", 5), L"nh\u00e0",
                  "A rolled 'hn' becomes 'nh'");
        assert_eq(typed(InputMethod::Telex, L"Htu73", 5).substr(0, 2), L"Th",
                  "The capital travels with its own letter");
        // Correction off is to change nothing that was typed.
        for (const wchar_t* keys : {L"GNU", L"gnomeShell", L"htu", L"igor", L"hcao"}) {
            for (const InputMethod method :
                 {InputMethod::Telex, InputMethod::SimpleTelex, InputMethod::VNI}) {
                Engine engine(method);
                engine.SetCorrectionLevel(CorrectionLevel::Off);
                for (const wchar_t* c = keys; *c; ++c) {
                    engine.SetLastKeyIntervalMs(c == keys + 1 ? 12 : 300);
                    engine.ProcessKey(*c);
                }
                assert_eq(engine.GetRawString(), keys,
                          "With correction off a fast pair keeps its order");
            }
        }
        // The third key decides. A consonant means this was never a Vietnamese
        // onset, so nothing is swapped.
        assert_eq(typed(InputMethod::Telex, L"html", 5), L"html",
                  "'html' keeps its letters - the third key is not a vowel");
        // Without a measured interval - every caller that does not time
        // keystrokes - the repair can never fire.
        {
            Engine engine(InputMethod::VNI);
            for (wchar_t c : std::wstring(L"htu73")) {
                engine.ProcessKey(c);
            }
            assert_eq(engine.GetDisplayString(), L"htu73",
                      "No timing reported means no repair");
        }
        // Backspacing into the pair makes its old timing meaningless.
        {
            Engine engine(InputMethod::VNI);
            for (wchar_t c : std::wstring(L"htx")) {
                engine.SetLastKeyIntervalMs(5);
                engine.ProcessKey(c);
            }
            engine.Backspace();
            engine.SetLastKeyIntervalMs(5);
            engine.ProcessKey(L'u');
            assert_eq(engine.GetDisplayString(), L"htu",
                      "An edited word is deliberate, so the onset stands");
        }
    }

    // 5c. The selection half on its own. CorelDRAW loses the deletion whenever
    // it dequeues the arrows and the replacement in one pump iteration, so the
    // two halves travel in separate SendInput batches a timer apart, and the
    // first half must be a complete, balanced key sequence on its own.
    {
        const size_t prefix = vn_ime::fake_backspace::BuildSelectionPrefixInputs(
            2, batch, kBatchCap);
        assert_true(prefix == 6,
                    "Selection prefix is Shift down, two Left pairs, Shift up");
        assert_true(batch[0].ki.wVk == VK_SHIFT &&
                        (batch[0].ki.dwFlags & KEYEVENTF_KEYUP) == 0,
                    "Selection prefix opens with Shift held down");
        assert_true(batch[1].ki.wVk == VK_LEFT && batch[3].ki.wVk == VK_LEFT,
                    "One Left per character being replaced");
        assert_true((batch[1].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0 &&
                        (batch[2].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) != 0,
                    "Left carries the extended-key flag on both down and up");
        assert_true(batch[5].ki.wVk == VK_SHIFT &&
                        (batch[5].ki.dwFlags & KEYEVENTF_KEYUP) != 0,
                    "Shift comes back up inside the same batch");
        bool prefix_typed_nothing = true;
        for (size_t i = 0; i < prefix; ++i) {
            if (batch[i].ki.wVk == 0 || batch[i].ki.wVk == VK_BACK) {
                prefix_typed_nothing = false;
            }
        }
        assert_true(prefix_typed_nothing,
                    "The selection half neither types nor deletes anything");
        assert_true(vn_ime::fake_backspace::BuildSelectionPrefixInputs(
                        0, batch, kBatchCap) == 0,
                    "Nothing to select produces no INPUT records");
        assert_true(vn_ime::fake_backspace::BuildSelectionPrefixInputs(
                        2, batch, 4) == 0,
                    "Undersized buffer is rejected instead of truncated");
    }
    assert_true(vn_ime::fake_backspace::BuildSyntheticEditInputs(
                    0, L"", batch, kBatchCap) == 0,
                "Empty edit produces no INPUT records");

    // 6. A plain append is replayed as its own virtual key, so the host keeps
    // resolving single-letter accelerators (CorelDRAW: select two objects, press
    // C). Only edits that actually rewrite earlier characters need a packet.
    {
        Engine plain(InputMethod::Telex);
        size_t plain_len = 0;
        assert_true(vn_ime::fake_backspace::IsIdentityAppendEdit(plain, L'c', plain_len),
                    "'c' on an empty buffer is a plain append");
        vn_ime::fake_backspace::ProcessFakeBackspaceChar(
            plain, L'c', plain_len, nullptr, false, no_host_input);
        assert_true(vn_ime::fake_backspace::IsIdentityAppendEdit(plain, L'e', plain_len),
                    "'e' after 'c' is still a plain append");

        Engine toned(InputMethod::Telex);
        size_t toned_len = 0;
        for (wchar_t ch : std::wstring(L"loo")) {
            vn_ime::fake_backspace::ProcessFakeBackspaceChar(
                toned, ch, toned_len, nullptr, false, no_host_input);
        }
        assert_eq(toned.GetDisplayString(), L"lô", "Telex 'loo' produces 'lô'");
        assert_true(!vn_ime::fake_backspace::IsIdentityAppendEdit(toned, L'x', toned_len),
                    "A tone key that rewrites the word is not a plain append");
        assert_true(vn_ime::fake_backspace::IsIdentityAppendEdit(toned, L'i', toned_len),
                    "A letter that only extends the word is a plain append");

        // The probe must not disturb the engine it inspects.
        Engine untouched(InputMethod::Telex);
        size_t untouched_len = 0;
        vn_ime::fake_backspace::ProcessFakeBackspaceChar(
            untouched, L'a', untouched_len, nullptr, false, no_host_input);
        vn_ime::fake_backspace::IsIdentityAppendEdit(untouched, L'w', untouched_len);
        vn_ime::fake_backspace::IsIdentityAppendEdit(untouched, L'x', untouched_len);
        assert_eq(untouched.GetDisplayString(), L"a",
                  "IsIdentityAppendEdit leaves the engine untouched");
        assert_true(untouched_len == 1, "IsIdentityAppendEdit leaves the inline length untouched");
    }

    // A replayed virtual key must be guarded like any other injected key: if it
    // came back unrecognised it would be replayed again, forever.
    {
        vn_ime::SyntheticEditEchoState replay;
        const ULONGLONG t = 1000000;
        replay.BeginNativeKey('C', t);
        assert_true(replay.IsPending(t), "Native-key replay arms the echo guard");
        assert_true(replay.Consume('C', 0, t), "The replayed key is recognised as our own");
        assert_true(!replay.IsPending(t), "One replay drains the guard");
        assert_true(!replay.Consume('C', 0, t + 41),
                    "The next press of that key belongs to the user");
        replay.NoteMarkerSeen('C');
        replay.BeginNativeKey('C', t);
        assert_true(!replay.IsPending(t),
                    "A host with a working marker never arms the replay guard");
    }

    // The paced queue in MuMu sends a run of replayed keys at once - a Left and
    // an Enter pressed while a rewrite waited out its gap. Keeping only the
    // last one let the Left come back looking like the user's.
    {
        vn_ime::SyntheticEditEchoState run;
        run.marker_unreliable = true;
        const ULONGLONG t = 1000000;
        run.BeginNativeKey(VK_LEFT, t);
        run.BeginNativeKey(VK_RETURN, t);
        assert_true(run.pending_native_keys == 2,
                    "Two replayed keys in flight are both held");
        assert_true(run.Consume(VK_LEFT, 1, t + 1),
                    "The first replayed key is still recognised after the second was sent");
        assert_true(run.Consume(VK_RETURN, 2, t + 2),
                    "So is the second");
        assert_true(!run.Consume(VK_LEFT, 3, t + 60),
                    "The next Left belongs to the user");

        run.BeginNativeKey(VK_RETURN, t + 1000);
        run.BeginNativeKey(VK_LEFT, t + 1000);
        assert_true(run.Consume(VK_LEFT, 4, t + 1001) &&
                        run.Consume(VK_RETURN, 5, t + 1002),
                    "Replayed keys may come back in either order");

        vn_ime::SyntheticEditEchoState full;
        for (size_t i = 0; i <= vn_ime::SyntheticEditEchoState::kMaxPendingNativeKeys; ++i) {
            full.BeginNativeKey('A' + static_cast<WPARAM>(i), t);
        }
        assert_true(full.pending_native_keys ==
                        vn_ime::SyntheticEditEchoState::kMaxPendingNativeKeys,
                    "A run longer than the list keeps the list's length");
        assert_true(!full.Consume('A', 1, t) && full.Consume('B', 2, t),
                    "It drops the oldest key, not the newest");
    }

    // A SendInput call that delivers only part of a burst: the keys that never
    // went out will never come back, so they come off the guard.
    {
        vn_ime::SyntheticEditEchoState partial;
        partial.marker_unreliable = true;
        const ULONGLONG t = 1000000;
        partial.Begin(2, 3, t);
        partial.Forget(1, 3);
        assert_true(partial.pending_backspaces == 1 && partial.pending_chars == 0,
                    "Forget takes back the undelivered keys");
        assert_true(partial.Consume(VK_BACK, 1, t + 1),
                    "The delivered Backspace is still recognised");
        assert_true(!partial.IsPending(t + 1),
                    "Nothing is left waiting once the delivered keys are back");
        assert_true(!partial.Consume(VK_BACK, 2, t + 60),
                    "The user's next Backspace is the user's");

        partial.BeginNativeKey(VK_LEFT, t + 1000);
        partial.BeginNativeKey(VK_RETURN, t + 1000);
        partial.ForgetNativeKey(VK_RETURN);
        assert_true(partial.pending_native_keys == 1 &&
                        !partial.Consume(VK_RETURN, 3, t + 1001) &&
                        partial.Consume(VK_LEFT, 4, t + 1002),
                    "ForgetNativeKey takes back only the key that was not sent");
        partial.Forget(5, 5);
        assert_true(!partial.IsPending(t + 1002),
                    "Forgetting more than is pending leaves nothing pending");
    }

    // 7. The echo guard must never swallow a keystroke the user actually typed.
    // A host that reports the 0xDEADC0DE marker correctly needs no guard for the
    // keys a keyboard can produce, so seeing the marker once hands those back to
    // the marker for the life of the process.
    {
        vn_ime::SyntheticEditEchoState healthy;
        const ULONGLONG t = 1000000;
        healthy.Begin(2, 2, t);
        healthy.NoteMarkerSeen(VK_BACK);
        assert_true(healthy.pending_backspaces == 0,
                    "A confirmed marker surrenders Backspace to the marker");
        assert_true(!healthy.Consume(VK_BACK, 0, t),
                    "A real Backspace is never swallowed once the marker is trusted");
        healthy.Begin(2, 0, t);
        assert_true(healthy.pending_backspaces == 0,
                    "Later edits in that host arm no Backspace guard either");
        assert_true(!healthy.Consume(VK_BACK, 0, t),
                    "Backspace stays the user's in a marker-preserving host");
    }

    // A packet is not a key any keyboard can produce, so it stays guarded even
    // after the marker has been confirmed. Excel's Save As box hands some
    // injected packets back with the marker and some without; a packet that
    // slipped the guard was read as the user's own keystroke and cleared the
    // word being composed, so the tone key after it had nothing to work on and
    // stayed in the file name as a bare digit - "hoang2" instead of "hoàng".
    {
        vn_ime::SyntheticEditEchoState mixed;
        const ULONGLONG t = 1000000;
        mixed.Begin(0, 1, t);
        mixed.NoteMarkerSeen(VK_PACKET);
        assert_true(mixed.pending_chars == 0,
                    "A packet that kept its marker accounts for itself");
        mixed.Begin(0, 2, t);
        assert_true(mixed.IsPending(t),
                    "Packets keep being counted after the marker is confirmed");
        assert_true(mixed.Consume(VK_PACKET, 1, t),
                    "A packet that lost its marker is still recognised as ours");
        assert_true(mixed.Consume(VK_PACKET, 2, t + 41),
                    "So is the next one in the batch");
        assert_true(!mixed.Consume(VK_PACKET, 3, t + 82),
                    "A packet past the batch is not ours to swallow");
        assert_true(!mixed.Consume(VK_BACK, 0, t + 82),
                    "The packet guard does not extend to keys the user can press");
    }

    // A host that has lost the marker keeps the counters live.
    {
        vn_ime::SyntheticEditEchoState broken;
        const ULONGLONG t = 1000000;
        broken.Begin(2, 2, t);
        assert_true(broken.IsPending(t), "Echo armed while the marker is unproven");
        // OnTestKeyDown and OnKeyDown both report the same physical keystroke.
        const LPARAM bs_lparam = 0x000E0001;
        assert_true(broken.Consume(VK_BACK, bs_lparam, t),
                    "First sink consumes the injected Backspace");
        assert_true(broken.Consume(VK_BACK, bs_lparam, t),
                    "Second sink recognises the same keystroke");
        assert_true(broken.pending_backspaces == 1,
                    "One keystroke drains the echo exactly once");
        assert_true(broken.Consume(VK_BACK, bs_lparam, t + 41),
                    "A later Backspace past the dedupe window drains the second");
        assert_true(broken.pending_backspaces == 0, "Both backspaces accounted for");
        assert_true(!broken.Consume(VK_BACK, bs_lparam, t + 100),
                    "A third Backspace belongs to the user, not the echo");
        assert_true(broken.Consume(VK_PACKET, 0, t + 100) &&
                    broken.Consume(VK_PACKET, 0, t + 141),
                    "Injected unicode packets drain too");
        assert_true(!broken.IsPending(t + 141), "Echo cleared once fully drained");
    }

    // MuMu Player hands most injected Backspaces back with the marker and the
    // odd one without: "go4" and "thu7" each lost the Backspace of their tone,
    // taken for the user's own. There a marked key must not hand Backspace over
    // to the marker, and identical Backspaces from one burst, reported by one
    // sink, are that many keystrokes rather than one.
    {
        vn_ime::SyntheticEditEchoState mumu;
        mumu.marker_unreliable = true;
        const ULONGLONG t = 1000000;
        const LPARAM bs_lparam = 0x000E0001;
        const auto test_sink = vn_ime::EchoSink::TestKeyDown;
        mumu.Begin(1, 1, t);
        mumu.NoteMarkerSeen(VK_BACK);
        assert_true(!mumu.marker_confirmed,
                    "An unreliable marker never takes Backspace off the counters");
        assert_true(mumu.Consume(VK_BACK, bs_lparam, t, test_sink) &&
                        mumu.pending_backspaces == 0,
                    "A Backspace that kept its marker is counted off");

        mumu.Begin(1, 1, t + 200);
        assert_true(mumu.pending_backspaces == 1,
                    "The next tone still arms the Backspace guard");
        assert_true(mumu.Consume(VK_BACK, bs_lparam, t + 201, test_sink),
                    "The tone's Backspace that lost its marker is still ours");
        assert_true(!mumu.Consume(VK_BACK, bs_lparam, t + 300, test_sink),
                    "The user's own Backspace after it is the user's");

        mumu.Begin(2, 2, t + 1000);
        assert_true(mumu.Consume(VK_BACK, bs_lparam, t + 1000, test_sink) &&
                        mumu.Consume(VK_BACK, bs_lparam, t + 1001, test_sink),
                    "Both Backspaces of one burst are recognised");
        assert_true(mumu.pending_backspaces == 0,
                    "Identical Backspaces seen by one sink each drain the echo");

        mumu.Begin(2, 0, t + 2000);
        assert_true(mumu.Consume(VK_BACK, bs_lparam, t + 2000, test_sink) &&
                        mumu.Consume(VK_BACK, bs_lparam, t + 2000,
                                     vn_ime::EchoSink::KeyDown),
                    "One keystroke reported to both sinks is recognised by both");
        assert_true(mumu.pending_backspaces == 1,
                    "One keystroke reported to both sinks drains the echo once");

        // Chromium proves the marker on one edit and loses it on a later one:
        // "mình" typed back over "minh" came out mmìn.
        vn_ime::SyntheticEditEchoState chromium;
        const auto down_sink = vn_ime::EchoSink::KeyDown;
        chromium.Begin(1, 1, t);
        chromium.NoteMarkerSeen(VK_BACK);
        assert_true(chromium.marker_confirmed,
                    "The marker proved itself on an earlier edit");
        chromium.Clear();
        chromium.CountEveryKey();
        for (int i = 0; i < 4; ++i) chromium.Begin(1, 0, t + 500);
        for (int i = 0; i < 4; ++i) chromium.Begin(0, 1, t + 500);
        bool all_ours = true;
        for (int i = 0; i < 4; ++i) {
            all_ours = all_ours &&
                chromium.Consume(VK_BACK, bs_lparam, t + 504, down_sink);
        }
        for (int i = 0; i < 4; ++i) {
            all_ours = all_ours &&
                chromium.Consume(VK_PACKET, 1, t + 505, down_sink);
        }
        assert_true(all_ours && !chromium.IsPending(t + 505),
                    "All eight keys of the rewrite are known, marked or not");
        assert_true(!chromium.Consume(VK_BACK, bs_lparam, t + 510, down_sink),
                    "A Backspace right after them is the user's");

        // A real Backspace within 40 ms of the echo: the first sink lets it
        // through, and the second must not then take it for the echo's own
        // trailing report - the host would delete a letter the engine kept.
        vn_ime::SyntheticEditEchoState quick;
        quick.marker_unreliable = true;
        quick.Begin(1, 0, t + 3000);
        assert_true(quick.Consume(VK_BACK, bs_lparam, t + 3000, test_sink) &&
                        quick.Consume(VK_BACK, bs_lparam, t + 3000,
                                      vn_ime::EchoSink::KeyDown),
                    "The echo is recognised by both sinks");
        assert_true(!quick.Consume(VK_BACK, bs_lparam, t + 3010, test_sink),
                    "A real Backspace 10 ms later passes the first sink");
        assert_true(!quick.Consume(VK_BACK, bs_lparam, t + 3010,
                                   vn_ime::EchoSink::KeyDown),
                    "and the second sink does not swallow it");
    }

    // Backspace on a word shown as its keys. It used to type what was left
    // again and put the marks back: "buowcdk" went to "bươcd" and "backspace"
    // to "bấckpc". It now takes one key off and the word stays its keys.
    {
        const auto no_input = vn_ime::fake_backspace::HostInputDispatch::SuppressForTesting;
        const auto type = [&](Engine& e, size_t& len, std::wstring_view keys) {
            for (const wchar_t ch : keys) {
                vn_ime::fake_backspace::ProcessFakeBackspaceChar(
                    e, ch, len, nullptr, false, no_input);
            }
        };
        const auto backspace = [&](Engine& e, size_t& len) {
            vn_ime::fake_backspace::ProcessFakeBackspaceBackspace(
                e, len, nullptr, false, no_input);
            return e.GetDisplayString();
        };

        Engine mistyped(InputMethod::Telex);
        size_t len = 0;
        type(mistyped, len, L"buowcdk");
        assert_eq(mistyped.GetDisplayString(), L"buowcdk",
                  "A Vietnamese word gone wrong shows its keys");
        assert_eq(backspace(mistyped, len), L"buowcd",
                  "Backspace takes one key off and puts no mark back");
        assert_eq(backspace(mistyped, len), L"buowc",
                  "and the next Backspace another");
        type(mistyped, len, L"j");
        assert_eq(mistyped.GetDisplayString(), L"bược",
                  "The next key typed reads the whole word afresh");

        for (const auto level : {EnglishProtectionLevel::Balanced,
                                 EnglishProtectionLevel::EnglishFirst}) {
            Engine english(InputMethod::Telex);
            english.SetEnglishProtectionLevel(level);
            size_t english_len = 0;
            type(english, english_len, L"backspace");
            assert_eq(backspace(english, english_len), L"backspac",
                      "An English word loses its last letter, not its shape");
        }

        // VNI's marks are digits, never letters: the first Backspace takes
        // them all off and keeps every letter.
        Engine vni(InputMethod::VNI);
        size_t vni_len = 0;
        type(vni, vni_len, L"buo7c5dk");
        assert_eq(backspace(vni, vni_len), L"buocdk",
                  "VNI's first Backspace drops the mark digits, not a letter");
        assert_eq(backspace(vni, vni_len), L"buocd",
                  "the next Backspace takes a letter");
        assert_eq(backspace(vni, vni_len), L"buoc", "and the next another");
        type(vni, vni_len, L"75");
        assert_eq(vni.GetDisplayString(), L"bược",
                  "The letters take the marks again");

        Engine vni_code(InputMethod::VNI);
        size_t vni_code_len = 0;
        type(vni_code, vni_code_len, L"abc123");
        assert_eq(backspace(vni_code, vni_code_len), L"abc12",
                  "Digits that were never marks stay");

        Engine email(InputMethod::Telex);
        size_t email_len = 0;
        type(email, email_len, L"max@");
        assert_eq(backspace(email, email_len), L"max",
                  "An address less its @ keeps its keys");

        Engine url(InputMethod::Telex);
        size_t url_len = 0;
        type(url, url_len, L"github.com");
        assert_eq(backspace(url, url_len), L"github.co",
                  "A URL loses its last character");

        Engine valid(InputMethod::Telex);
        size_t valid_len = 0;
        type(valid, valid_len, L"dduwowcj");
        assert_eq(backspace(valid, valid_len), L"đượ",
                  "A Vietnamese word is edited as before");
    }

    // Experimental: a Vietnamese word gone wrong goes back to its letters.
    {
        assert_true(!vn_ime::IMEConfig{}.strip_marks_on_backspace,
                    "Dropping marks on Backspace is off by default");
        const auto no_input = vn_ime::fake_backspace::HostInputDispatch::SuppressForTesting;
        const auto type = [&](Engine& e, size_t& len, std::wstring_view keys) {
            for (const wchar_t ch : keys) {
                vn_ime::fake_backspace::ProcessFakeBackspaceChar(
                    e, ch, len, nullptr, false, no_input);
            }
        };
        const auto backspace = [&](Engine& e, size_t& len) {
            vn_ime::fake_backspace::ProcessFakeBackspaceBackspace(
                e, len, nullptr, false, no_input);
            return e.GetDisplayString();
        };
        const auto stripping = [](InputMethod method) {
            Engine e(method);
            e.SetStripMarksOnBackspace(true);
            return e;
        };

        Engine mistyped = stripping(InputMethod::Telex);
        size_t len = 0;
        type(mistyped, len, L"buowcdk");
        assert_eq(backspace(mistyped, len), L"buocd",
                  "Backspace takes the mistyped word back to its letters");
        assert_eq(backspace(mistyped, len), L"buoc",
                  "and keeps taking letters off");
        type(mistyped, len, L"w");
        assert_eq(mistyped.GetDisplayString(), L"bươc",
                  "The letters take marks again");
        type(mistyped, len, L"j");
        assert_eq(mistyped.GetDisplayString(), L"bược",
                  "all of them");

        Engine capital = stripping(InputMethod::Telex);
        size_t capital_len = 0;
        type(capital, capital_len, L"Buowcdk");
        assert_eq(backspace(capital, capital_len), L"Buocd",
                  "Letters keep their case");

        Engine vni = stripping(InputMethod::VNI);
        size_t vni_len = 0;
        type(vni, vni_len, L"buo7c5dk");
        assert_eq(backspace(vni, vni_len), L"buocdk",
                  "VNI drops its digits the same way with the option on");

        for (const auto& [keys, expected] :
             {std::pair<std::wstring_view, std::wstring_view>{L"backspace", L"backspac"},
              {L"work", L"wor"},
              {L"window", L"windo"},
              {L"github.com", L"github.co"}}) {
            Engine english = stripping(InputMethod::Telex);
            size_t english_len = 0;
            type(english, english_len, keys);
            assert_eq(backspace(english, english_len), std::wstring(expected),
                      "English and URLs lose one key, even with the option on");
        }

        // In none of the English lists, and shown as Vietnamese on the way
        // (té): it still loses one key, because its vowels are two runs and
        // no one syllable typed wrong has two.
        for (const auto& [keys, expected] :
             {std::pair<std::wstring_view, std::wstring_view>{L"tesla", L"tesl"},
              {L"academically", L"academicall"},
              {L"achievable", L"achievabl"},
              {L"Tesla", L"Tesl"}}) {
            Engine english = stripping(InputMethod::Telex);
            size_t english_len = 0;
            type(english, english_len, keys);
            assert_eq(english.GetDisplayString(), std::wstring(keys),
                      "An English word missing from the lists is shown as its keys");
            assert_eq(backspace(english, english_len), std::wstring(expected),
                      "and loses one key, not its tone letters");
        }

        // One syllable gone wrong still loses its marks, however its marks
        // were typed: tone after the vowels, or the circumflex after the
        // final consonant (biemes is biếm).
        for (const auto& [keys, expected] :
             {std::pair<std::wstring_view, std::wstring_view>{L"tiesngdk", L"tiengd"},
              {L"biemesdk", L"biemd"},
              {L"huongwfkb", L"huongk"}}) {
            Engine mistyped_order = stripping(InputMethod::Telex);
            size_t order_len = 0;
            type(mistyped_order, order_len, keys);
            assert_eq(backspace(mistyped_order, order_len), std::wstring(expected),
                      "A syllable typed in another order is still taken back to its letters");
        }

        Engine valid = stripping(InputMethod::Telex);
        size_t valid_len = 0;
        type(valid, valid_len, L"dduwowcj");
        assert_eq(backspace(valid, valid_len), L"đượ",
                  "A Vietnamese word keeps its marks with the option on");
    }

    {
        vn_ime::SyntheticEditEchoState expiring;
        const ULONGLONG t = 1000000;
        expiring.Begin(1, 0, t);
        assert_true(!expiring.Consume(VK_BACK, 0, t + 151),
                    "Echo expires with its window");
        expiring.Begin(1, 0, t);
        assert_true(!expiring.Consume(L'A', 0, t),
                    "Unrelated virtual keys are never swallowed");
        expiring.Clear();
        assert_true(!expiring.IsPending(t), "Clear() disarms the echo");
    }

    // 7b. Two edits dispatched inside one window must both be accounted for.
    // A queued edit that is flushed to let a newer one through puts both
    // batches on the wire at once; if the second Begin() replaced the counts,
    // the first batch's keys would come back looking like the user's own.
    {
        const ULONGLONG t = 900000;
        vn_ime::SyntheticEditEchoState merged;
        merged.Begin(1, 1, t);
        merged.Begin(1, 1, t);
        assert_true(merged.pending_backspaces == 2 && merged.pending_chars == 2,
                    "Echo counts accumulate inside one window");
        assert_true(merged.Consume(VK_BACK, 1, t), "First flushed Backspace is echo");
        assert_true(merged.Consume(VK_BACK, 2, t + 1), "Second Backspace is echo");
        assert_true(!merged.Consume(VK_BACK, 3, t + 2),
                    "A third Backspace still belongs to the user");

        vn_ime::SyntheticEditEchoState stale;
        stale.Begin(1, 1, t);
        stale.Begin(1, 1, t + 500);
        assert_true(stale.pending_backspaces == 1 && stale.pending_chars == 1,
                    "An expired echo is discarded rather than accumulated");

        vn_ime::SyntheticEditEchoState replay_over_edit;
        replay_over_edit.Begin(0, 1, t);
        replay_over_edit.BeginNativeKey(L'T', t);
        assert_true(replay_over_edit.pending_chars == 1,
                    "A native replay does not erase an outstanding packet echo");
        assert_true(replay_over_edit.Consume(L'T', 1, t),
                    "The replayed key is still recognised");
    }

    // Test multi-backspace tone words (typing tone at word end vs after vowel)
    // Word: "lỗi" (Telex: "looix")
    Engine engine_looi;
    engine_looi.SetInputMethod(InputMethod::Telex);
    size_t looi_len = 0;
    for (wchar_t ch : std::wstring(L"looix")) {
        vn_ime::fake_backspace::ProcessFakeBackspaceChar(
            engine_looi, ch, looi_len, nullptr, false, no_host_input);
    }
    assert_eq(engine_looi.GetDisplayString(), L"lỗi", "Telex 'looix' produces 'lỗi' in fake-backspace mode");
    assert_true(looi_len == 3, "Inline length of 'lỗi' is 3");

    // Word: "tiếp" (Telex: "tieeps")
    Engine engine_tieep;
    engine_tieep.SetInputMethod(InputMethod::Telex);
    size_t tieep_len = 0;
    for (wchar_t ch : std::wstring(L"tieeps")) {
        vn_ime::fake_backspace::ProcessFakeBackspaceChar(
            engine_tieep, ch, tieep_len, nullptr, false, no_host_input);
    }
    assert_eq(engine_tieep.GetDisplayString(), L"tiếp", "Telex 'tieeps' produces 'tiếp' in fake-backspace mode");
    assert_true(tieep_len == 4, "Inline length of 'tiếp' is 4");
}

void test_fuzzy_input_decisions() {
    std::cout << "\nRunning test_fuzzy_input_decisions..." << std::endl;

    struct SingleCase {
        std::wstring_view source;
        std::wstring_view expected;
        FuzzyInputFlags flags;
        FuzzyInputFlags expected_matched_flags;
        const char* name;
    };

    constexpr FuzzyInputFlags ln_flag =
        ToFuzzyInputFlags(FuzzyInputFlag::LAndN);
    constexpr FuzzyInputFlags sx_flag =
        ToFuzzyInputFlags(FuzzyInputFlag::SAndX);
    constexpr FuzzyInputFlags tone_flag =
        ToFuzzyInputFlags(FuzzyInputFlag::HookAndTilde);

    const std::array single_cases{
        SingleCase{L"nàm", L"làm", ln_flag, ln_flag,
                   "Fuzzy L/N corrects unique invalid syllable"},
        SingleCase{L"xữa", L"sữa", sx_flag, sx_flag,
                   "Fuzzy S/X corrects unique invalid syllable"},
        SingleCase{L"chuyễn", L"chuyển", tone_flag, tone_flag,
                   "Fuzzy hoi/nga corrects unique invalid syllable"},
        SingleCase{L"NÀM", L"LÀM", ln_flag, ln_flag,
                   "Fuzzy single-token correction preserves all caps"},
        SingleCase{L"nưởi", L"lưỡi", ln_flag | tone_flag,
                   ln_flag | tone_flag,
                   "Fuzzy combines one initial and one tone confusion"},
    };

    for (const auto& test : single_cases) {
        const FuzzyInputDecision decision =
            DecideFuzzyInput(test.source, test.flags);
        assert_true(decision.Changed(), test.name);
        assert_eq(decision.original, std::wstring(test.source),
                  std::string(test.name) + " original span");
        assert_eq(decision.replacement, std::wstring(test.expected),
                  std::string(test.name) + " replacement");
        assert_true(decision.scope == FuzzyInputScope::CurrentToken,
                    std::string(test.name) + " current-token scope");
        assert_true(decision.matched_flags == test.expected_matched_flags,
                    std::string(test.name) + " matched flags");
    }

    struct BigramCase {
        std::wstring_view previous;
        std::wstring_view current;
        FuzzyInputFlags flags;
        std::wstring_view expected;
        const char* name;
    };

    const std::array bigram_cases{
        BigramCase{L"nàm", L"việc", ln_flag, L"làm việc",
                   "Fuzzy bigram corrects nam viec"},
        BigramCase{L"xin", L"nỗi", ln_flag, L"xin lỗi",
                   "Fuzzy bigram corrects xin noi"},
        BigramCase{L"nòng", L"nợn", ln_flag, L"lòng lợn",
                   "Fuzzy bigram corrects dialect long lon"},
        BigramCase{L"nha", L"chang",
                   ToFuzzyInputFlags(FuzzyInputFlag::TrAndCh),
                   L"nha trang", "Fuzzy shared bigram corrects nha chang"},
        BigramCase{L"Nha", L"Chang",
                   ToFuzzyInputFlags(FuzzyInputFlag::TrAndCh),
                   L"Nha Trang", "Fuzzy shared bigram preserves place casing"},
        BigramCase{L"chung", L"tâm",
                   ToFuzzyInputFlags(FuzzyInputFlag::TrAndCh),
                   L"trung tâm", "Fuzzy bigram corrects chung tam"},
        BigramCase{L"xinh", L"hoạt", sx_flag, L"sinh hoạt",
                   "Fuzzy bigram corrects xinh hoat"},
        BigramCase{L"dữ", L"gìn",
                   ToFuzzyInputFlags(FuzzyInputFlag::RAndDAndGi),
                   L"giữ gìn", "Fuzzy bigram corrects du gin"},
        BigramCase{L"suy", L"nghỉ", tone_flag, L"suy nghĩ",
                   "Fuzzy bigram corrects suy nghi"},
        BigramCase{L"nghĩ", L"ngơi", tone_flag, L"nghỉ ngơi",
                   "Fuzzy bigram corrects nghi ngoi"},
        BigramCase{L"XIN", L"NỖI", ln_flag, L"XIN LỖI",
                   "Fuzzy bigram preserves all caps"},
    };

    for (const auto& test : bigram_cases) {
        const FuzzyInputDecision decision = DecideFuzzyInput(
            test.previous, test.current, test.flags);
        assert_true(decision.Changed(), test.name);
        assert_eq(decision.replacement, std::wstring(test.expected),
                  std::string(test.name) + " replacement");
        assert_true(
            decision.scope == FuzzyInputScope::PreviousAndCurrent,
            std::string(test.name) + " two-token scope");
    }

    struct NegativeCase {
        std::wstring_view previous;
        std::wstring_view current;
        FuzzyInputFlags flags;
        const char* name;
    };

    const std::array negative_cases{
        NegativeCase{L"nghỉ", L"lại", tone_flag,
                     "Fuzzy preserves valid nghi lai"},
        NegativeCase{L"nghĩ", L"lại", tone_flag,
                     "Fuzzy preserves valid nghi~ lai"},
        NegativeCase{L"xin", L"lỗi", ln_flag,
                     "Fuzzy directional rules do not rewrite their targets"},
        NegativeCase{L"", L"nên", ln_flag,
                     "Fuzzy preserves valid L/N ambiguity without context"},
        NegativeCase{L"", L"nỗi", ln_flag,
                     "Fuzzy preserves dictionary-valid syllable without rule"},
        NegativeCase{L"xin", L"nỗi", sx_flag,
                     "Fuzzy bigram requires its selected option"},
        NegativeCase{L"", L"roan",
                     ToFuzzyInputFlags(FuzzyInputFlag::RAndDAndGi),
                     "Fuzzy abstains on multiple dictionary candidates"},
        NegativeCase{L"", L"xữa", sx_flag | tone_flag,
                     "Fuzzy abstains when enabled groups yield multiple candidates"},
        NegativeCase{L"", L"nưởi", ln_flag,
                     "Fuzzy combined correction requires the tone option"},
        NegativeCase{L"", L"nưởi", tone_flag,
                     "Fuzzy combined correction requires the initial option"},
        NegativeCase{L"", L"giữ",
                     ToFuzzyInputFlags(FuzzyInputFlag::RAndDAndGi),
                     "Fuzzy never emits spurious giu onset spellings"},
        NegativeCase{L"", L"gia",
                     ToFuzzyInputFlags(FuzzyInputFlag::RAndDAndGi),
                     "Fuzzy never emits spurious gia onset spellings"},
        NegativeCase{L"", L"nàm", 0,
                     "Fuzzy is inert when no option is selected"},
        NegativeCase{L"", L"abc-def", kAllFuzzyInputFlags,
                     "Fuzzy rejects non-token punctuation"},
        NegativeCase{L"", L"nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn",
                     kAllFuzzyInputFlags,
                     "Fuzzy rejects oversized tokens"},
    };

    for (const auto& test : negative_cases) {
        const FuzzyInputDecision decision = DecideFuzzyInput(
            test.previous, test.current, test.flags);
        assert_true(!decision.Changed() &&
                        decision.scope == FuzzyInputScope::None,
                    test.name);
    }

    assert_true(
        SanitizeFuzzyInputFlags(0xffffffffu) == kAllFuzzyInputFlags,
        "Fuzzy masks unknown persisted option bits");
}

void test_fuzzy_commit_integration_policy() {
    std::cout << "\nRunning test_fuzzy_commit_integration_policy..."
              << std::endl;

    constexpr FuzzyInputFlags ln_flag =
        ToFuzzyInputFlags(FuzzyInputFlag::LAndN);
    constexpr FuzzyInputFlags tr_ch_flag =
        ToFuzzyInputFlags(FuzzyInputFlag::TrAndCh);

    const auto decide = [](
        std::wstring_view raw,
        std::wstring_view display,
        std::wstring_view previous,
        FuzzyInputFlags flags,
        bool allow_previous = true,
        wchar_t delimiter = L' ',
        bool secure = false,
        bool shorthand = false,
        bool segmentation = false) {
        CommitTransformRequest request;
        request.raw_token = raw;
        request.display_token = display;
        request.method = InputMethod::VNI;
        request.correction_level = CorrectionLevel::Off;
        request.delimiter = delimiter;
        request.enable_auto_word_segmentation = segmentation;
        request.secure_input = secure;
        request.shorthand_applied = shorthand;
        request.enable_fuzzy_input = true;
        request.fuzzy_input_flags = flags;
        request.previous_token = previous;
        request.allow_previous_token_rewrite = allow_previous;
        return DecideCommitTransform(request);
    };

    const CommitTransformDecision single = decide(
        L"namf", L"nàm", L"", ln_flag);
    assert_true(
        single.RequiresRewrite() &&
            single.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::FuzzyInput &&
            single.rewrite_scope == CommitRewriteScope::CurrentToken,
        "Fuzzy commit runs independently when Correction Level is Off");
    assert_eq(single.expected_source, L"nàm",
              "Fuzzy current commit verifies the typed token");
    assert_eq(single.text, L"làm",
              "Fuzzy current commit emits its unique target");

    CommitTransformRequest telex_request;
    telex_request.raw_token = L"namf";
    telex_request.display_token = L"nàm";
    telex_request.method = InputMethod::Telex;
    telex_request.correction_level = CorrectionLevel::Off;
    telex_request.delimiter = L' ';
    telex_request.enable_fuzzy_input = true;
    telex_request.fuzzy_input_flags = ln_flag;
    const CommitTransformDecision telex_single =
        DecideCommitTransform(telex_request);
    assert_true(
        telex_single.RequiresRewrite() &&
            telex_single.expected_source == single.expected_source &&
            telex_single.text == single.text,
        "Fuzzy Unicode decision is identical for Telex and VNI");

    const CommitTransformDecision current_bigram = decide(
        L"nooix", L"nỗi", L"xin", ln_flag);
    assert_true(
        current_bigram.RequiresRewrite() &&
            current_bigram.rewrite_scope == CommitRewriteScope::CurrentToken,
        "Bigram changing only current token narrows the host transaction");
    assert_eq(current_bigram.expected_source, L"nỗi",
              "Current-only bigram verifies only current token");
    assert_eq(current_bigram.text, L"lỗi",
              "Current-only bigram selects xin loi");

    const CommitTransformDecision previous_bigram = decide(
        L"tam", L"tâm", L"chung", tr_ch_flag);
    assert_true(
        previous_bigram.RequiresRewrite() &&
            previous_bigram.rewrite_scope ==
                CommitRewriteScope::PreviousAndCurrent,
        "Bigram changing previous token requests an explicit two-token span");
    assert_eq(previous_bigram.expected_source, L"chung tâm",
              "Previous-token fuzzy verifies the exact source pair");
    assert_eq(previous_bigram.text, L"trung tâm",
              "Previous-token fuzzy emits the reviewed target pair");

    Engine vni_pre_speller(InputMethod::VNI);
    vni_pre_speller.SetCorrectionLevel(CorrectionLevel::Experimental);
    vni_pre_speller.SetEnglishProtectionLevel(
        EnglishProtectionLevel::Balanced);
    type_string(vni_pre_speller, L"non75");
    const std::wstring vni_source =
        vni_pre_speller.GetPreCorrectionDisplayString();
    const std::wstring vni_speller_display =
        vni_pre_speller.GetDisplayString();
    assert_eq(vni_source, L"nợn",
              "VNI exposes the normalized token before spelling correction");
    assert_eq(vni_speller_display, L"nợn",
              "Experimental spelling preserves the valid dialect tone in nợn");

    CommitTransformRequest pre_speller_request;
    pre_speller_request.raw_token = L"non75";
    pre_speller_request.display_token = vni_speller_display;
    pre_speller_request.pre_speller_token = vni_source;
    pre_speller_request.previous_token = L"nòng";
    pre_speller_request.method = InputMethod::VNI;
    pre_speller_request.correction_level = CorrectionLevel::Experimental;
    pre_speller_request.delimiter = L' ';
    pre_speller_request.enable_fuzzy_input = true;
    pre_speller_request.fuzzy_input_flags = ln_flag;
    pre_speller_request.allow_previous_token_rewrite = true;
    const CommitTransformDecision pre_speller_decision =
        DecideCommitTransform(pre_speller_request);
    assert_eq(pre_speller_decision.expected_source, L"nòng nợn",
              "Fuzzy verifies the actual post-speller host pair");
    assert_eq(pre_speller_decision.text, L"lòng lợn",
              "Fuzzy runs on the pre-speller pair before Experimental");
    assert_eq(pre_speller_decision.undo_text, L"nòng nợn",
              "Smart Undo retains the literal pre-speller dialect pair");

    const auto pair_plan = BuildCompositionPairRewritePlan(
        pre_speller_decision, L"nòng", L"nợn");
    assert_true(
        pair_plan && pair_plan->source_previous == L"nòng" &&
            pair_plan->source_current == L"nợn" &&
            pair_plan->target_previous == L"lòng" &&
            pair_plan->target_current == L"lợn" &&
            pair_plan->CurrentChanges(),
        "Standard composition accepts a verified Fuzzy pair changing both tokens");

    // Also verify nòng nơn -> lòng lợn via directional bigram rule
    CommitTransformRequest non_request = pre_speller_request;
    non_request.display_token = L"nơn";
    non_request.pre_speller_token = L"nơn";
    const CommitTransformDecision non_decision =
        DecideCommitTransform(non_request);
    assert_eq(non_decision.expected_source, L"nòng nơn",
              "Directional rule matches nòng nơn expected source");
    assert_eq(non_decision.text, L"lòng lợn",
              "Directional rule rewrites nòng nơn to lòng lợn");

    const auto non_pair_plan = BuildCompositionPairRewritePlan(
        non_decision, L"nòng", L"nơn");
    assert_true(
        non_pair_plan && non_pair_plan->source_previous == L"nòng" &&
            non_pair_plan->source_current == L"nơn" &&
            non_pair_plan->target_previous == L"lòng" &&
            non_pair_plan->target_current == L"lợn",
        "Directional rule pair plan rewrites nòng nơn to lòng lợn");

    const auto previous_only_plan = BuildCompositionPairRewritePlan(
        previous_bigram, L"chung", L"tâm");
    assert_true(
        previous_only_plan && !previous_only_plan->CurrentChanges() &&
            previous_only_plan->target_previous == L"trung" &&
            previous_only_plan->target_current == L"tâm",
        "Previous-only Fuzzy pair produces one exact atomic rewrite plan");
    assert_true(
        !BuildCompositionPairRewritePlan(
            pre_speller_decision, L"nòng", L"nơn"),
        "Composition pair plan rejects a host source mismatch");
    vni_pre_speller.SecureClear();

    const CommitTransformDecision denied_previous = decide(
        L"tam", L"tâm", L"chung", tr_ch_flag, false);
    assert_true(
        !denied_previous.RequiresRewrite() &&
            denied_previous.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::None,
        "Host without previous-token capability abstains");

    for (const CommitTransformDecision& blocked : {
             decide(L"namf", L"nàm", L"", ln_flag, true, L'.'),
             decide(L"namf", L"nàm", L"", ln_flag, true, L' ', true),
             decide(L"namf", L"nàm", L"", 0),
             decide(L"sha256", L"sha256", L"", ln_flag)}) {
        assert_true(
            !blocked.RequiresRewrite() &&
                blocked.transform_kind ==
                    vn_ime::CommitUndoEntry::TransformKind::None,
            "Fuzzy commit respects delimiter, secure, option and code gates");
    }

    const CommitTransformDecision shorthand = decide(
        L"vn", L"Việt Nam", L"", ln_flag, true, L' ', false, true);
    assert_true(
        shorthand.transform_kind ==
                vn_ime::CommitUndoEntry::TransformKind::ShorthandExpansion &&
            !shorthand.RequiresRewrite(),
        "Explicit shorthand wins before Fuzzy");

    const auto previous = ExtractImmediatePreviousToken(
        L"abc chung tâm", L"tâm");
    assert_true(previous && *previous == L"chung",
                "Fuzzy context extracts one immediate previous token");
    const auto long_suffix_previous = ExtractImmediatePreviousToken(
        L"đoạn văn bản đủ dài ở phía trước chung tâm", L"tâm", true);
    assert_true(
        long_suffix_previous && *long_suffix_previous == L"chung",
        "Fuzzy truncated host suffix remains usable when the previous token is complete");
    assert_true(
        !ExtractImmediatePreviousToken(L"abc  tâm", L"tâm") &&
            !ExtractImmediatePreviousToken(L"abc\ttâm", L"tâm") &&
            !ExtractImmediatePreviousToken(L"abc tâm", L"tâm", true) &&
            !ExtractImmediatePreviousToken(L"abc tâm!", L"tâm"),
        "Fuzzy context rejects double-space, tab, truncation and suffix mismatch");

    assert_true(
        !vn_ime::IMEConfig{}.enable_fuzzy_input &&
            vn_ime::IMEConfig{}.fuzzy_input_flags == 0,
        "Fuzzy configuration defaults off with no selected rules");
    assert_true(
        vn_ime::NormalizeFuzzyInputFlags(0xffffffffu) ==
                vn_ime::FUZZY_INPUT_VALID_FLAGS &&
            !vn_ime::IsFuzzyInputEffectivelyEnabled(true, 0) &&
            vn_ime::IsFuzzyInputEffectivelyEnabled(
                true, vn_ime::FUZZY_INPUT_FLAG_L_N),
        "Fuzzy Registry flags mask unknown bits and require a selected rule");

    vn_ime::CommitUndoEntry fuzzy_undo;
    fuzzy_undo.raw_keys = L"tam";
    fuzzy_undo.original_text = L"chung tâm";
    fuzzy_undo.display_text = L"trung tâm";
    fuzzy_undo.transform_kind =
        vn_ime::CommitUndoEntry::TransformKind::FuzzyInput;
    assert_true(
        vn_ime::ShouldCaptureSmartUndo(fuzzy_undo) &&
            vn_ime::CommitUndoRestoreText(fuzzy_undo) == L"chung tâm",
        "Smart Undo restores literal two-token Fuzzy source text");
    vn_ime::SecureClearCommitUndoEntry(fuzzy_undo);
    assert_true(
        fuzzy_undo.raw_keys.empty() && fuzzy_undo.original_text.empty() &&
            fuzzy_undo.display_text.empty(),
        "Secure clear erases Fuzzy literal undo text");
}

// Corpus-scale invariants for the correction pipeline. These are cheap standing
// guards, not example-based tests: they are what caught the word-initial r-/tr-
// loss and the English-lexicon leak, and a rule change that breaks either shows
// up here instead of in someone's typing.
void test_correction_corpus_invariants() {
    std::cout << "\nRunning test_correction_corpus_invariants..." << std::endl;

    using namespace vn_ime::core::speller;

    const auto typed = [](std::wstring_view raw, InputMethod method,
                          CorrectionLevel level) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        for (const wchar_t key : raw) {
            engine.ProcessKey(key);
        }
        return engine.GetDisplayString();
    };

    // 1. Every dictionary word, typed with the keys that produce it, comes back
    // unchanged - except a small known set (older tone placement, doubled-vowel
    // escapes). That set must be IDENTICAL at all three levels: a level that
    // silently "fixes" or breaks one of them is the regression to catch.
    for (const auto& [method, limit] :
         std::array<std::pair<InputMethod, size_t>, 2>{
             // 60 since êu and uyu became vowel groups the validator knows
             // and a reach-back stopped making ôe out of oeo; it was 80.
             std::pair{InputMethod::Telex, size_t{60}},
             std::pair{InputMethod::VNI, size_t{15}},
         }) {
        size_t mismatches[3] = {0, 0, 0};
        for (size_t index = 0; index < DICTIONARY_SIZE; ++index) {
            const std::wstring word(DICTIONARY[index]);
            const std::wstring raw = rules::ReconstructRawKeys(word, method);
            if (raw.empty()) {
                continue;
            }
            for (int level = 0; level < 3; ++level) {
                if (typed(raw, method,
                          static_cast<CorrectionLevel>(level + 1)) != word) {
                    ++mismatches[level];
                }
            }
        }
        assert_true(
            mismatches[0] == mismatches[1] && mismatches[1] == mismatches[2],
            "Dictionary round-trip mismatches are the same at Normal, "
            "Advanced and Experimental");
        assert_true(mismatches[0] <= limit,
                    "Dictionary round-trip mismatches stay within the known set");
    }

    // 2. A valid Vietnamese syllable that happens to fall outside the
    // dictionary must never lose its initial consonant.
    // NormalizeModifierBeforeVowel used to read a word-initial r/s/x as a tone
    // key typed too early: "rại" reached the page as "ại", "trạ" as "tạ".
    {
        static constexpr std::wstring_view kOnsets[] = {
            L"", L"b", L"c", L"ch", L"d", L"đ", L"g", L"gh", L"gi", L"h",
            L"k", L"kh", L"l", L"m", L"n", L"ng", L"ngh", L"nh", L"ph", L"qu",
            L"r", L"s", L"t", L"th", L"tr", L"v", L"x",
        };
        static constexpr std::wstring_view kRimes[] = {
            L"a", L"ai", L"an", L"ang", L"anh", L"ao", L"au", L"ay", L"am",
            L"ap", L"at", L"ac", L"ach", L"e", L"en", L"eo", L"em", L"ep",
            L"et", L"ec", L"i", L"in", L"inh", L"ich", L"im", L"ip", L"it",
            L"o", L"on", L"ong", L"oc", L"om", L"op", L"ot", L"u", L"un",
            L"ung", L"uc", L"um", L"up", L"ut", L"uy", L"ia", L"ua",
        };
        static constexpr ToneMark kTones[] = {
            ToneMark::None, ToneMark::Sacute, ToneMark::Grave,
            ToneMark::Hook, ToneMark::Tilde, ToneMark::Dot,
        };

        size_t checked = 0;
        size_t dropped_onsets = 0;
        for (const std::wstring_view onset : kOnsets) {
            for (const std::wstring_view rime : kRimes) {
                for (const ToneMark tone : kTones) {
                    const std::wstring word = rules::ApplyTone(
                        std::wstring(onset) + std::wstring(rime), tone);
                    if (word.empty() ||
                        !rules::IsValidVietnamese(word, false) ||
                        IsInDictionary(word)) {
                        continue;
                    }
                    for (const InputMethod method : {
                             InputMethod::Telex, InputMethod::VNI}) {
                        const std::wstring raw =
                            rules::ReconstructRawKeys(word, method);
                        if (raw.empty()) {
                            continue;
                        }
                        ++checked;
                        const std::wstring out =
                            typed(raw, method, CorrectionLevel::Advanced);
                        if (out.length() < word.length() &&
                            word.compare(word.length() - out.length(),
                                         out.length(), out) == 0) {
                            ++dropped_onsets;
                        }
                    }
                }
            }
        }
        assert_true(checked > 2000,
                    "Non-dictionary syllable corpus is populated");
        assert_true(dropped_onsets == 0,
                    "No valid syllable outside the dictionary loses its "
                    "initial consonant");
    }

    // 3. Raising the correction level must not change a single word of the
    // bilingual English lexicon. This is the guard that stopped bash -> bạ,
    // obj -> bọ and, at Experimental, bathroom -> thôm.
    for (const InputMethod method : {InputMethod::Telex, InputMethod::VNI}) {
        size_t advanced_changes = 0;
        size_t experimental_changes = 0;
        for (size_t index = 0; index < data::kEnglishLexiconWordCount;
             ++index) {
            const char* bytes =
                data::kEnglishLexiconBlob + data::kEnglishLexiconOffsets[index];
            std::wstring word;
            for (const char* cursor = bytes; *cursor != '\0'; ++cursor) {
                word.push_back(static_cast<wchar_t>(*cursor));
            }
            const std::wstring at_normal =
                typed(word, method, CorrectionLevel::Normal);
            const std::wstring at_advanced =
                typed(word, method, CorrectionLevel::Advanced);
            const std::wstring at_experimental =
                typed(word, method, CorrectionLevel::Experimental);
            if (at_advanced != at_normal) {
                ++advanced_changes;
            }
            if (at_experimental != at_advanced) {
                ++experimental_changes;
            }
        }
        assert_true(advanced_changes == 0,
                    "Advanced changes no English lexicon word that Normal "
                    "left alone");
        assert_true(experimental_changes == 0,
                    "Experimental changes no English lexicon word that "
                    "Advanced left alone");
    }
}

// Two rules added 2026-09-06: dropping a bounced key (Normal) and reordering
// two raw keys anywhere in the word (Experimental).
void test_bounced_and_transposed_keys() {
    std::cout << "\nRunning test_bounced_and_transposed_keys..." << std::endl;

    using namespace vn_ime::core::speller;

    const auto typed = [](std::wstring_view keys, InputMethod method,
                          CorrectionLevel level) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        return engine.GetDisplayResult();
    };
    // What the word becomes when Space commits it.
    const auto committed = [](std::wstring_view keys, InputMethod method,
                              CorrectionLevel level) -> std::wstring {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        const std::wstring raw = engine.GetRawString();
        const std::wstring display = engine.GetDisplayString();
        const std::wstring pre = engine.GetPreCorrectionDisplayString();
        CommitTransformRequest request;
        request.raw_token = raw;
        request.display_token = display;
        request.pre_speller_token = pre;
        request.method = method;
        request.correction_level = level;
        request.delimiter = L' ';
        request.keeps_typed_spelling = engine.KeepsTypedSpelling();
        const auto decision = DecideCommitTransform(request);
        return decision.text.empty() ? display : std::wstring(decision.text);
    };

    // A bounced key is dropped from Normal upward: at once when another key
    // follows it, and at commit when it is the last key typed.
    for (const CorrectionLevel level : {CorrectionLevel::Normal,
                                        CorrectionLevel::Advanced,
                                        CorrectionLevel::Experimental}) {
        const auto result = typed(L"nnhaf", InputMethod::Telex, level);
        assert_eq(result.text, L"nhà", "nnhaf drops the bounced n");
        assert_true(result.correction_kind == CorrectionKind::KeyBounce,
                    "nnhaf reports KeyBounce");
        assert_eq(typed(L"chuungs", InputMethod::Telex, level).text, L"chúng",
                  "chuungs drops the bounced u");
        assert_eq(committed(L"bangg", InputMethod::Telex, level), L"bang",
                  "bangg drops the bounced g at commit");
        // VNI has no doubled-letter spellings at all, so the same applies.
        assert_eq(typed(L"xaay", InputMethod::VNI, level).text, L"xay",
                  "VNI xaay drops the bounced a");
        // A swap of the first two letters explains these too - mem, nan,
        // tít, năn - and Advanced used to take it. The commoner word wins.
        assert_eq(committed(L"emm", InputMethod::Telex, level), L"em",
                  "emm is em at every level, not mem");
        assert_eq(committed(L"ann", InputMethod::VNI, level), L"an",
                  "VNI ann is an at every level, not nan");
        assert_eq(typed(L"itt1", InputMethod::VNI, level).text, L"ít",
                  "VNI itt1 is ít at every level, not tít");
        assert_eq(committed(L"a8nn", InputMethod::VNI, level), L"ăn",
                  "VNI a8nn is ăn at every level, not năn");
    }

    // While the word is still being typed, a double that ends on the key just
    // struck stays on screen: "comm" on its way to comment showed com, the
    // second m looked swallowed, and a third m made it commment.
    for (const InputMethod method : {InputMethod::VNI, InputMethod::Telex}) {
        for (const CorrectionLevel level : {CorrectionLevel::Normal,
                                            CorrectionLevel::Experimental}) {
            for (const wchar_t* keys : {L"comm", L"conn", L"summ", L"hamm",
                                        L"dinn", L"runn"}) {
                assert_eq(typed(keys, method, level).text, std::wstring(keys),
                          "A double on the last key typed stays while typing");
            }
            assert_eq(typed(L"bangg", method, level).text, L"bangg",
                      "bangg shows its second g until the word is committed");
            assert_eq(typed(L"nhh", method, level).text, L"nhh",
                      "nhh shows its second h while it is the last key");
            assert_eq(typed(L"nhha", method, level).text, L"nha",
                      "nhha: a key follows the double, which is dropped");
        }
        for (const wchar_t* word : {L"comment", L"commit", L"connect",
                                    L"summer", L"hammer", L"dinner",
                                    L"running"}) {
            assert_eq(typed(word, method, CorrectionLevel::Normal).text,
                      std::wstring(word),
                      "The finished English word keeps its double");
        }
    }

    // A double that MEANS something is never touched: aa/ee/oo are Telex
    // circumflexes, dd is đ, and VNI tone digits double as escapes.
    for (const CorrectionLevel level : {CorrectionLevel::Normal,
                                        CorrectionLevel::Experimental}) {
        assert_eq(typed(L"chaam", InputMethod::Telex, level).text, L"châm",
                  "Telex aa stays a circumflex");
        assert_eq(typed(L"tooi", InputMethod::Telex, level).text, L"tôi",
                  "Telex oo stays a circumflex");
        assert_eq(typed(L"ddaau", InputMethod::Telex, level).text, L"đâu",
                  "Telex dd stays đ");
        assert_eq(typed(L"ba55n", InputMethod::VNI, level).text, L"ba5n",
                  "VNI doubled tone digit stays an escape");
    }

    // An English word keeps its doubles even when the lexicon does not know it:
    // collapsing them reaches nothing in the dictionary, so the rule declines.
    for (const wchar_t* word : {L"coffee", L"hello", L"committee"}) {
        assert_eq(typed(word, InputMethod::Telex,
                        CorrectionLevel::Experimental).text,
                  std::wstring(word), "English doubles are left alone");
    }

    // Transposition anywhere is Experimental only. The first and last pairs are
    // already handled at Advanced; this covers the middle of the word.
    {
        assert_eq(typed(L"bnag", InputMethod::Telex, CorrectionLevel::Normal).text,
                  L"bnag", "bnag is untouched at Normal");
        assert_eq(typed(L"bnag", InputMethod::Telex, CorrectionLevel::Advanced).text,
                  L"bnag", "bnag is untouched at Advanced");
        const auto result =
            typed(L"bnag", InputMethod::Telex, CorrectionLevel::Experimental);
        assert_eq(result.text, L"bang", "bnag is repaired at Experimental");
        assert_true(result.correction_kind == CorrectionKind::TransposedKeys,
                    "bnag reports TransposedKeys");
        assert_true(!result.correction_high_confidence,
                    "TransposedKeys is not high confidence");
        assert_eq(typed(L"bnah", InputMethod::Telex,
                        CorrectionLevel::Experimental).text,
                  L"banh", "bnah is repaired at Experimental");
    }

    // Neither rule may touch a word that still reads as Vietnamese in progress.
    // Without that guard the transposition rule rewrote 2883 in-progress words
    // across the dictionary instead of 14.
    {
        Engine engine(InputMethod::Telex);
        engine.SetCorrectionLevel(CorrectionLevel::Experimental);
        size_t rewrites = 0;
        for (const wchar_t key : std::wstring_view(L"nghieengs")) {
            engine.ProcessKey(key);
            if (engine.GetDisplayResult().correction_changed) {
                ++rewrites;
            }
        }
        assert_eq(engine.GetDisplayString(), L"nghiếng",
                  "A correctly typed word still arrives intact");
        assert_true(rewrites == 0,
                    "Typing a correct word triggers no mid-word rewrite");
    }
}

void test_tray_input_mode_transport() {
    namespace ipc = vn_ime::tray_ipc;
    std::atomic<int> state{0};
    std::promise<HWND> ready;
    auto future = ready.get_future();
    // A separate window/thread exercises actual WM_COPYDATA and timeout
    // behavior without touching the user's running tray or registry.
    std::thread receiver([&] {
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"NeokeyTestInputProfileReceiver";
        wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_COPYDATA) {
                const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lp);
                if (!data || data->dwData != ipc::kConfigRequestId ||
                    data->cbData != sizeof(ipc::ConfigRequest)) return 0;
                const auto* request = static_cast<const ipc::ConfigRequest*>(data->lpData);
                if (request->kind != static_cast<uint32_t>(ipc::RequestKind::QueryInputMode) ||
                    std::wstring(request->process_name) != L"chatgpt.exe") return 0;
                const int mode = reinterpret_cast<std::atomic<int>*>(
                    GetWindowLongPtrW(hwnd, GWLP_USERDATA))->load();
                if (mode == 2) { Sleep(120); return 0; }
                if (mode == 3) return TRUE; // legacy/invalid answer
                return static_cast<LRESULT>(ipc::EncodeInputProfile(
                    {true, mode == 1, InputMethod::VNI}));
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        };
        const ATOM registered = RegisterClassW(&wc);
        HWND hwnd = registered ? CreateWindowW(wc.lpszClassName, L"", 0,
            0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr) : nullptr;
        if (hwnd) SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
        ready.set_value(hwnd);
        if (hwnd) {
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
            DestroyWindow(hwnd);
        }
        if (registered) UnregisterClassW(wc.lpszClassName, wc.hInstance);
    });
    const HWND hwnd = future.get();
    assert_true(hwnd != nullptr, "IPC test receiver starts");
    if (hwnd) {
        auto reply = ipc::QueryInputProfileFromWindow(hwnd, L"chatgpt.exe");
        assert_true(reply && !reply->enabled && reply->has_explicit_profile,
            "live tray E overrides the host's old V state");
        state = 1;
        reply = ipc::QueryInputProfileFromWindow(hwnd, L"chatgpt.exe");
        assert_true(reply && reply->enabled && reply->input_method == InputMethod::VNI,
            "next query sees V without waiting for registry polling");
        assert_true(!ipc::QueryInputProfileFromWindow(hwnd, L"opera.exe"),
            "query carries the requested host identity");
        state = 3;
        assert_true(!ipc::QueryInputProfileFromWindow(hwnd, L"chatgpt.exe"),
            "legacy boolean acknowledgement is not a mode reply");
        state = 2;
        assert_true(!ipc::QueryInputProfileFromWindow(hwnd, L"chatgpt.exe"),
            "busy receiver times out without inventing a mode");
        PostThreadMessageW(GetWindowThreadProcessId(hwnd, nullptr), WM_QUIT, 0, 0);
    }
    receiver.join();
    assert_true(!ipc::QueryInputProfileFromWindow(nullptr, L"chatgpt.exe"),
        "absent tray leaves no authoritative answer");
}

// A c or n on its way to ch, ng or nh. Called invalid, they let the corrector
// read the letter as a slipped tone key - "thic" showed thì and "tuwn" tự while
// thích and từng were being typed - and a Backspace there took letters with it.
void test_half_typed_codas() {
    std::cout << "\nRunning test_half_typed_codas..." << std::endl;
    const auto run = [](InputMethod method, std::wstring_view script) {
        Engine engine(method);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        for (const wchar_t key : script) {
            if (key == L'<') {
                engine.BackspaceDisplayChar();
            } else {
                engine.ProcessKey(key);
            }
        }
        return engine.GetDisplayString();
    };
    assert_eq(run(InputMethod::Telex, L"thic"), L"thic", "Telex thic is thích half typed, not thì");
    assert_eq(run(InputMethod::Telex, L"tuwn"), L"tưn", "Telex tuwn is từng half typed, not tự");
    assert_eq(run(InputMethod::Telex, L"nghic"), L"nghic", "Telex nghic is nghịch half typed");
    assert_eq(run(InputMethod::Telex, L"leec"), L"lêc", "Telex leec is lệch half typed");
    assert_eq(run(InputMethod::Telex, L"thichs"), L"thích", "Telex thichs is thích");
    assert_eq(run(InputMethod::Telex, L"tuwngf"), L"từng", "Telex tuwngf is từng");
    assert_eq(run(InputMethod::Telex, L"thic<"), L"thi", "Telex thic then Backspace is thi");
    assert_eq(run(InputMethod::Telex, L"tuwn<"), L"tư", "Telex tuwn then Backspace is tư");
    assert_eq(run(InputMethod::VNI, L"tu7n<"), L"tư", "VNI tu7n then Backspace is tư");
    assert_eq(run(InputMethod::VNI, L"tu7n<ng2"), L"từng", "VNI tu7n, Backspace, ng2 is từng");
    assert_eq(run(InputMethod::VNI, L"d9ic<"), L"đi", "VNI d9ic then Backspace is đi");
    assert_eq(run(InputMethod::VNI, L"le6c"), L"lêc", "VNI le6c is lệch half typed");
    assert_true(rules::ValidateVietnameseSyllable(L"thic") == rules::SyllableValidity::ValidPrefix,
                "thic is a prefix of thích");
    assert_true(rules::ValidateVietnameseSyllable(L"tưn") == rules::SyllableValidity::ValidPrefix,
                "tưn is a prefix of từng");
    assert_true(rules::ValidateVietnameseSyllable(L"tyn") == rules::SyllableValidity::Invalid,
                "tyn has no longer coda to grow into");
    assert_true(rules::ValidateVietnameseSyllable(L"thíc") == rules::SyllableValidity::ValidPrefix,
                "thíc is still a prefix, not a word");
}

// ưm is written, if only in interjections - ừm, hừm, hửm. Refused, "um72"
// stayed as its keys from Normal up, and Experimental swapped it into "mừ".
void test_um_interjection() {
    std::cout << "\nRunning test_um_interjection..." << std::endl;
    const auto run = [](InputMethod method, CorrectionLevel level, std::wstring_view keys) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        return engine.GetDisplayString();
    };
    for (const CorrectionLevel level : {CorrectionLevel::Normal, CorrectionLevel::Advanced,
                                        CorrectionLevel::Experimental}) {
        assert_eq(run(InputMethod::VNI, level, L"um72"), L"ừm", "VNI um72 is ừm at every level");
        assert_eq(run(InputMethod::VNI, level, L"hu7m2"), L"hừm", "VNI hu7m2 is hừm");
        assert_eq(run(InputMethod::Telex, level, L"uwmf"), L"ừm", "Telex uwmf is ừm");
        assert_eq(run(InputMethod::Telex, level, L"huwmr"), L"hửm", "Telex huwmr is hửm");
    }
    assert_true(rules::ValidateVietnameseSyllable(L"ừm") == rules::SyllableValidity::Valid,
                "ừm is a syllable");
    assert_true(rules::ValidateVietnameseSyllable(L"tưn") == rules::SyllableValidity::ValidPrefix,
                "ưn is still only on its way to ưng");
    assert_true(rules::ValidateVietnameseSyllable(L"ym") == rules::SyllableValidity::Invalid,
                "y before m is still refused");
}

// A typo, Backspace back to the first letter or to the whole onset, and the
// rest typed again give the word typed straight: "trọng" after "t", "khảo"
// after "k", as a typist fixes a word. Reported as sometimes failing, with
// "kao3" for khảo; the engine was clean over 1.4 million such runs (typos
// of every kind, Normal and Experimental, with and without key timing, and
// with the word committed and reopened), so the report is the host losing
// a key. This keeps the engine's half of it from regressing: the common
// syllables, the composition path's ProcessKey and BackspaceDisplayChar, and
// the same after Space and Backspace reopen the word (RestoreWord).
// A word edited with Backspace, closed and reopened, is as it was before it
// was closed: shown the same, still the user's spelling, and the next key reads
// the same as if it had never been closed.
void test_reopened_word_keeps_spelling() {
    std::cout << "\nRunning test_reopened_word_keeps_spelling..." << std::endl;
    size_t runs = 0, shown_differs = 0, flag_differs = 0, next_differs = 0;
    for (const InputMethod method : {InputMethod::Telex, InputMethod::VNI}) {
        for (const CorrectionLevel level : {CorrectionLevel::Normal, CorrectionLevel::Experimental}) {
            for (size_t i = 0; i < speller::DICTIONARY_SIZE; i += 23) {
                std::wstring keys = rules::ReconstructRawKeys(speller::DICTIONARY[i], method);
                if (keys.empty()) continue;
                keys.push_back(keys.back());
                Engine typed(method);
                typed.SetCorrectionLevel(level);
                for (const wchar_t key : keys) typed.ProcessKey(key);
                typed.ProcessKey(L'k');
                typed.BackspaceDisplayChar();
                const std::wstring raw = typed.GetRawString();
                const std::wstring shown = typed.GetDisplayString();
                if (raw.empty() || !typed.KeepsTypedSpelling()) continue;
                ++runs;
                Engine reopened(method);
                reopened.SetCorrectionLevel(level);
                reopened.RestoreWord(raw, shown, typed.KeepsTypedSpelling());
                shown_differs += reopened.GetDisplayString() != shown;
                flag_differs += !reopened.KeepsTypedSpelling();
                typed.ProcessKey(L'n');
                reopened.ProcessKey(L'n');
                next_differs += typed.GetDisplayString() != reopened.GetDisplayString() ||
                    typed.KeepsTypedSpelling() != reopened.KeepsTypedSpelling();
            }
        }
    }
    assert_true(runs > 500, "Reopened words: enough of them were tried");
    assert_true(shown_differs == 0, "A reopened word shows what was on screen");
    assert_true(flag_differs == 0, "A reopened word is still the user's spelling");
    assert_true(next_differs == 0, "The next key reads a reopened word as it was");

    Engine plain(InputMethod::Telex);
    plain.RestoreWord(L"emm", L"emm");
    assert_true(!plain.KeepsTypedSpelling(),
                "A word nobody edited is not marked as the user's spelling");
}

void test_typo_backspace_retype() {
    std::cout << "\nRunning test_typo_backspace_retype..." << std::endl;
    struct Canon {
        std::wstring keys;
        size_t onset = 0;
    };
    const auto canonical = [](std::wstring_view word, InputMethod method) -> std::optional<Canon> {
        const bool telex = method != InputMethod::VNI;
        Canon c;
        ToneMark tone = ToneMark::None;
        bool seen_vowel = false;
        for (const wchar_t ch : word) {
            rules::VowelData vd{};
            if (ch == L'đ') {
                c.keys += telex ? L"dd" : L"d9";
            } else if (rules::GetVowelData(ch, vd)) {
                if (!seen_vowel) {
                    c.onset = c.keys.size();
                    seen_vowel = true;
                }
                c.keys += vd.base;
                if (vd.raw == L'ă') {
                    c.keys += telex ? L'w' : L'8';
                } else if (vd.raw == L'â' || vd.raw == L'ê' || vd.raw == L'ô') {
                    c.keys += telex ? vd.base : L'6';
                } else if (vd.raw == L'ơ' || vd.raw == L'ư') {
                    c.keys += telex ? L'w' : L'7';
                }
                if (vd.tone != ToneMark::None) {
                    tone = vd.tone;
                }
            } else if (ch >= L'a' && ch <= L'z') {
                c.keys += ch;
            } else {
                return std::nullopt;
            }
        }
        if (!seen_vowel) {
            return std::nullopt;
        }
        if (tone != ToneMark::None) {
            static constexpr wchar_t kTelexTones[] = L" sfrxj";
            static constexpr wchar_t kVniTones[] = L" 12345";
            c.keys += (telex ? kTelexTones : kVniTones)[static_cast<int>(tone)];
        }
        return c;
    };
    // One neighbouring key each - enough to make every position wrong.
    const auto neighbour = [](wchar_t key) -> wchar_t {
        static constexpr std::wstring_view kRows[] = {L"qwertyuiop", L"asdfghjkl", L"zxcvbnm", L"1234567890"};
        for (const std::wstring_view row : kRows) {
            const size_t at = row.find(key);
            if (at != std::wstring_view::npos) {
                return at + 1 < row.size() ? row[at + 1] : row[at - 1];
            }
        }
        return 0;
    };
    const auto configure = [](Engine& engine, InputMethod method) {
        engine.SetInputMethod(method);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        engine.SetNewStyleTonePlacement(true);
    };
    const auto type = [&](InputMethod method, std::wstring_view keys) {
        Engine engine(method);
        configure(engine, method);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        return engine.GetDisplayString();
    };

    std::vector<std::wstring> words{L"trọng", L"khảo"};
    for (size_t i = 0; i < vn_ime::core::speller::DICTIONARY_SIZE; ++i) {
        const std::wstring_view word = vn_ime::core::speller::DICTIONARY[i];
        if (vn_ime::core::speller::SyllableFrequencyTier(word) >= 16) {
            words.emplace_back(word);
        }
    }

    size_t runs = 0;
    size_t failures = 0;
    for (const InputMethod method : {InputMethod::VNI, InputMethod::Telex}) {
        for (const bool reopen : {false, true}) {
            for (const std::wstring& word : words) {
                const auto canon = canonical(word, method);
                // Telex types the "oo" rhyme as "ooo"; canonical keys give ô.
                if (!canon || canon->onset == 0 ||
                    (method != InputMethod::VNI && canon->keys.find(L"oo") != std::wstring::npos) ||
                    type(method, canon->keys) != word) {
                    continue;
                }
                const std::wstring& keys = canon->keys;
                for (const size_t cut : {size_t{1}, canon->onset}) {
                    if (cut > canon->onset) {
                        continue;
                    }
                    const std::wstring prefix = type(method, keys.substr(0, cut));
                    std::vector<std::wstring> typos;
                    for (size_t i = cut; i < keys.size(); ++i) {
                        if (const wchar_t near_key = neighbour(keys[i])) {
                            std::wstring wrong = keys;
                            wrong[i] = near_key;
                            typos.push_back(wrong);
                            typos.push_back(wrong.substr(0, i + 1));
                        }
                        if (i + 1 < keys.size() && keys[i] != keys[i + 1]) {
                            std::wstring swapped = keys;
                            std::swap(swapped[i], swapped[i + 1]);
                            typos.push_back(swapped);
                        }
                        typos.push_back(keys.substr(0, i) + keys[i] + keys.substr(i));
                        typos.push_back(keys.substr(0, i) + keys.substr(i + 1));
                    }
                    for (const std::wstring& typed : typos) {
                        if (typed.size() <= cut) {
                            continue;
                        }
                        Engine engine(method);
                        configure(engine, method);
                        unsigned tick = 0;
                        // Every third key comes within the rolled-onset window.
                        const auto interval = [&tick]() { return (++tick % 3 == 0) ? 12u : 90u; };
                        for (const wchar_t key : typed) {
                            engine.SetLastKeyIntervalMs(interval());
                            engine.ProcessKey(key);
                        }
                        if (reopen) {
                            const std::wstring raw = engine.GetRawString();
                            const std::wstring shown = engine.GetDisplayString();
                            engine.SecureClear();
                            engine.SetLastKeyIntervalMs(Engine::kUnknownKeyInterval);
                            engine.RestoreWord(raw, shown);
                        }
                        int guard = 0;
                        while (engine.GetDisplayString() != prefix &&
                               engine.GetDisplayString().size() > prefix.size() && guard++ < 40) {
                            engine.SetLastKeyIntervalMs(interval());
                            engine.BackspaceDisplayChar();
                        }
                        if (engine.GetDisplayString() != prefix) {
                            // The typo made a different letter (d became đ), so a
                            // typist would delete it too; not this scenario.
                            continue;
                        }
                        for (const wchar_t key : keys.substr(cut)) {
                            engine.SetLastKeyIntervalMs(interval());
                            engine.ProcessKey(key);
                        }
                        ++runs;
                        const std::wstring got = engine.GetDisplayString();
                        if (got != word) {
                            if (++failures <= 10) {
                                std::cout << "  typo " << to_utf8(typed) << ", Backspace to "
                                          << to_utf8(prefix) << ", then " << to_utf8(keys.substr(cut))
                                          << (reopen ? " (reopened)" : "") << ": " << to_utf8(got)
                                          << " instead of " << to_utf8(word) << std::endl;
                            }
                        }
                    }
                }
            }
        }
    }
    std::cout << "  " << runs << " typo-Backspace-retype runs over " << words.size() << " words" << std::endl;
    assert_true(runs > 20000, "the sweep reaches the common syllables in both methods");
    assert_true(failures == 0, "a typo fixed by Backspace and retyped gives the word typed straight");
}

// A shorthand takes the case its key was typed in. "K" was read as all
// capitals and gave KHÔNG; a key of digits set its whole text in capitals.
void test_shorthand_typed_casing() {
    std::cout << "\nRunning test_shorthand_typed_casing..." << std::endl;
    assert_eq(rules::ApplyTypedCasing(L"ko", L"không"), L"không", "ko is không");
    assert_eq(rules::ApplyTypedCasing(L"Ko", L"không"), L"Không", "Ko is Không");
    assert_eq(rules::ApplyTypedCasing(L"KO", L"không"), L"KHÔNG", "KO is KHÔNG");
    assert_eq(rules::ApplyTypedCasing(L"K", L"không"), L"Không", "one capital is a capitalised word");
    assert_eq(rules::ApplyTypedCasing(L"kO", L"không"), L"không", "a capital after the first letter changes nothing");
    assert_eq(rules::ApplyTypedCasing(L"123", L"một hai ba"), L"một hai ba", "a key with no letters changes nothing");
    assert_eq(rules::ApplyTypedCasing(L"Đc", L"được"), L"Được", "a Vietnamese capital counts");
    assert_eq(rules::ApplyTypedCasing(L"ĐC", L"được"), L"ĐƯỢC", "Vietnamese capitals count");
    assert_eq(rules::ApplyTypedCasing(L"K1", L"không một"), L"Không một", "digits are not letters");
    assert_eq(rules::ApplyTypedCasing(L"KO", L""), L"", "an empty text stays empty");
}

// A mark key pressed twice asks for the letter. After a tone key given back
// the word is English, so later mark keys are letters too; and the commit
// must not repair a spelling the user gave back on purpose.
void test_given_back_keys() {
    std::cout << "\nRunning test_given_back_keys..." << std::endl;
    const auto run = [](InputMethod method, std::wstring_view keys) {
        Engine engine(method);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        return engine.GetDisplayString();
    };
    // ss gives one s back, as in every Telex; the r after it is a letter now,
    // where it used to put a hook on the o (paspỏt).
    assert_eq(run(InputMethod::Telex, L"passport"), L"pasport", "Telex passport: the r after ss stays a letter");
    assert_eq(run(InputMethod::Telex, L"passsport"), L"passport", "Telex passsport is passport");
    // Unless the word starts the way no Vietnamese word does: st, gr, dr, bl.
    // There ff, ss are two letters, with no Vietnamese reading to step out of.
    for (const wchar_t* english : {L"stuffs", L"grass", L"dress", L"bless", L"bluff", L"glossy"}) {
        assert_eq(run(InputMethod::Telex, english), std::wstring(english),
                  "Telex keeps a doubled key in a word no Vietnamese onset starts");
    }
    assert_eq(run(InputMethod::Telex, L"herro"), L"hero",
              "A doubled key after a Vietnamese onset still gives one letter back");
    assert_eq(run(InputMethod::Telex, L"asss"), L"ass", "Telex asss is ass");
    assert_eq(run(InputMethod::Telex, L"classroom"), L"classroom", "Telex classroom keeps its oo after ss");
    assert_eq(run(InputMethod::Telex, L"tieengss"), L"tiêngs", "Telex tieengss gives the s back");
    assert_eq(run(InputMethod::VNI, L"a111"), L"a11", "VNI a111 is a11");
    assert_eq(run(InputMethod::VNI, L"a11y"), L"a1y", "VNI a11y is a1y");
    assert_eq(run(InputMethod::VNI, L"a11y5"), L"a1y5", "VNI a11y5: the 5 after 11 stays a digit");
    // A shape key given back still lets the word take its tone.
    assert_eq(run(InputMethod::Telex, L"gooongf"), L"goòng", "Telex gooongf is goòng");
    assert_eq(run(InputMethod::Telex, L"booong"), L"boong", "Telex booong is boong");

    const auto committed = [](InputMethod method, std::wstring_view script) {
        Engine engine(method);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        for (const wchar_t key : script) {
            if (key == L'<') {
                engine.BackspaceDisplayChar();
            } else {
                engine.ProcessKey(key);
            }
        }
        const std::wstring raw = engine.GetRawString();
        const std::wstring display = engine.GetDisplayString();
        const std::wstring pre = engine.GetPreCorrectionDisplayString();
        CommitTransformRequest request;
        request.raw_token = raw;
        request.display_token = display;
        request.pre_speller_token = pre;
        request.method = method;
        request.correction_level = CorrectionLevel::Normal;
        request.delimiter = L' ';
        request.keeps_typed_spelling = engine.KeepsTypedSpelling();
        const auto decision = DecideCommitTransform(request);
        return decision.text.empty() ? display : decision.text;
    };
    assert_eq(committed(InputMethod::VNI, L"vie66t"), L"vie6t", "VNI vie66t commits as shown, not việt");
    assert_eq(committed(InputMethod::VNI, L"nam22"), L"nam2", "VNI nam22 commits as shown, not nám");
    assert_eq(committed(InputMethod::VNI, L"duong77"), L"duong7", "VNI duong77 commits as shown");
    assert_eq(committed(InputMethod::VNI, L"vaqq<"), L"vaq", "A word edited with Backspace commits as shown");
    assert_eq(committed(InputMethod::VNI, L"hoa75c"), L"hoặc", "A real slip is still repaired at commit");
}

// Backspace shows the word less one character. It rebuilt the keys from the
// screen and typed them again, which lost what the screen cannot show: Telex
// "lắm" became the English "laws", "hoặc" became họă, "there" (typed therre)
// became thẻ. And a stray key after a finished word gives the word back.
void test_backspace_shows_the_word_less_one() {
    std::cout << "\nRunning test_backspace_shows_the_word_less_one..." << std::endl;
    const auto run = [](InputMethod method, std::wstring_view script, bool old_style = false) {
        Engine engine(method);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        engine.SetNewStyleTonePlacement(!old_style);
        for (const wchar_t key : script) {
            if (key == L'<') {
                engine.BackspaceDisplayChar();
            } else {
                engine.ProcessKey(key);
            }
        }
        return engine.GetDisplayString();
    };
    assert_eq(run(InputMethod::Telex, L"lawms<"), L"lắ", "Telex lắm less m is lắ, not laws");
    assert_eq(run(InputMethod::Telex, L"lawms<<"), L"l", "Telex lắm less two is l, not law");
    assert_eq(run(InputMethod::Telex, L"lawms<m"), L"lắm", "Telex lắm, Backspace, m is lắm again");
    assert_eq(run(InputMethod::Telex, L"LAWMS<"), L"LẮ", "Telex LẮM less M is LẮ");
    assert_eq(run(InputMethod::Telex, L"seeps<"), L"sế", "Telex sếp less p is sế, not sees");
    assert_eq(run(InputMethod::Telex, L"rawng<<"), L"ră", "Telex răng less ng is ră, not raw");
    assert_eq(run(InputMethod::Telex, L"hoawcj<"), L"hoặ", "Telex hoặc less c is hoặ, not họă");
    assert_eq(run(InputMethod::VNI, L"hoa8c5<"), L"hoặ", "VNI hoặc less c is hoặ");
    assert_eq(run(InputMethod::Telex, L"therre<"), L"ther", "Telex there (therre) less e is ther, not thẻ");
    assert_eq(run(InputMethod::Telex, L"therre<e"), L"there", "Telex ther then e is there again");
    assert_eq(run(InputMethod::Telex, L"ddda<"), L"dd", "Telex dda less a is dd, not đ");
    assert_eq(run(InputMethod::VNI, L"to66i<"), L"to6", "VNI to6i less i is to6, not tô");
    assert_eq(run(InputMethod::Telex, L"xooong<<ng"), L"xoong", "Telex xoong keeps its oo after Backspace");
    assert_eq(run(InputMethod::Telex, L"ww<"), L"w", "Telex ww less w is w");
    assert_eq(run(InputMethod::Telex, L"hoaf<", true), L"hò", "Old style hòa less a is hò");
    assert_eq(run(InputMethod::Telex, L"tieengs<"), L"tiến", "Telex tiếng less g is tiến");
    // A stray key after a finished word: its keys came back (tieengs) and
    // were committed as keys. The user's choice: the word comes back.
    assert_eq(run(InputMethod::Telex, L"tieengsk<"), L"tiếng", "Telex tiếng+k less k is tiếng");
    assert_eq(run(InputMethod::Telex, L"dduwowcjk<"), L"được", "Telex được+k less k is được");
    assert_eq(run(InputMethod::VNI, L"tie61ngk<"), L"tiếng", "VNI tiếng+k less k is tiếng");
    assert_eq(run(InputMethod::VNI, L"d9u7o7c5k<"), L"được", "VNI được+k less k is được");
    // What stays as before.
    assert_eq(run(InputMethod::Telex, L"buowcdk<"), L"buowcd", "Telex buowcdk less k is still no word: keys");
    assert_eq(run(InputMethod::VNI, L"buo7c5dk<"), L"buocdk", "VNI buo7c5dk drops its mark digits first");
    assert_eq(run(InputMethod::Telex, L"max@<"), L"max", "max@ less @ is max");
    assert_eq(run(InputMethod::Telex, L"backspace<"), L"backspac", "backspace less e is backspac");
    assert_eq(run(InputMethod::Telex, L"work<"), L"wor", "work less k is wor");

    // Resuming a committed word puts it back as it was on screen, not as its
    // keys type on their own: "lắ" was left by a Backspace over the keys
    // "laws", and replaying them brought back laws.
    {
        Engine typed(InputMethod::Telex);
        for (const wchar_t key : std::wstring_view(L"lawms")) {
            typed.ProcessKey(key);
        }
        typed.BackspaceDisplayChar();
        const std::wstring raw = typed.GetRawString();
        const std::wstring shown = typed.GetDisplayString();
        assert_eq(shown, L"lắ", "lắm less m is lắ");

        Engine resumed(InputMethod::Telex);
        resumed.RestoreWord(raw, shown);
        assert_eq(resumed.GetDisplayString(), L"lắ", "RestoreWord brings lắ back, not laws");
        resumed.ProcessKey(L'm');
        assert_eq(resumed.GetDisplayString(), L"lắm", "and m on top is lắm");

        Engine plain(InputMethod::Telex);
        plain.RestoreWord(L"tieengs", L"tiếng");
        assert_eq(plain.GetDisplayString(), L"tiếng", "RestoreWord of a plain word is that word");
        plain.BackspaceDisplayChar();
        assert_eq(plain.GetDisplayString(), L"tiến", "and Backspace works on it as usual");
    }
}

// English words the slip repair used to rewrite. The user's choice: VNI does
// not read a letter as a mark in a word typed without a digit, and Telex keeps
// its repairs but leaves common English words alone - unless the same keys
// are also a Vietnamese word slipped, where Vietnamese comes first and Esc or
// Backspace gives the English back.
void test_slip_repair_leaves_english_alone() {
    std::cout << "\nRunning test_slip_repair_leaves_english_alone..." << std::endl;
    const auto shown = [](InputMethod method, std::wstring_view keys) {
        Engine engine(method);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        return engine.GetDisplayString();
    };
    const auto committed = [](InputMethod method, std::wstring_view keys) {
        Engine engine(method);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        const std::wstring raw = engine.GetRawString();
        const std::wstring display = engine.GetDisplayString();
        const std::wstring pre = engine.GetPreCorrectionDisplayString();
        CommitTransformRequest request;
        request.raw_token = raw;
        request.display_token = display;
        request.pre_speller_token = pre;
        request.method = method;
        request.correction_level = CorrectionLevel::Normal;
        request.delimiter = L' ';
        request.keeps_typed_spelling = engine.KeepsTypedSpelling();
        const auto decision = DecideCommitTransform(request);
        return decision.text.empty() ? display : decision.text;
    };

    // VNI: hạ, sạ, kị, tỉ, bê, mô at Space, and CỎ and Sơn while typing.
    for (const wchar_t* word : {L"hat", L"sat", L"kit", L"tie", L"bye", L"mot", L"VAT"}) {
        assert_eq(committed(InputMethod::VNI, word), std::wstring(word),
                  "VNI: a word with no digit commits as typed");
    }
    assert_eq(shown(InputMethod::VNI, L"CEO"), L"CEO", "VNI CEO is not CỎ while typing");
    assert_eq(shown(InputMethod::VNI, L"Sony"), L"Sony", "VNI Sony is not Sơn while typing");
    // The slips VNI keeps repairing: one digit onto the next, and a letter
    // for a digit in a word that was typed with marks.
    assert_eq(committed(InputMethod::VNI, L"hoa75c"), L"hoặc", "VNI hoa75c is still hoặc");
    assert_eq(shown(InputMethod::VNI, L"ve6q"), L"về", "VNI ve6q is still về");

    // Telex: a key put back that lands as a letter is not a mark put back.
    // "tea" read its e as the r of "tra", "ceo" its c as the x of "xeo".
    assert_eq(shown(InputMethod::Telex, L"tea"), L"tea", "Telex tea is not tra");
    assert_eq(shown(InputMethod::Telex, L"ceo"), L"ceo", "Telex ceo is not xeo");
    // And English words the repair rewrote are in the lexicon now.
    for (const wchar_t* word : {L"theirs", L"queues", L"caches", L"exits",
                                L"merges", L"macros", L"barista", L"Theirs"}) {
        assert_eq(committed(InputMethod::Telex, word), std::wstring(word),
                  "Telex: a common English word commits as typed");
    }
    // Where the keys are also a Vietnamese word with a mark key slipped onto
    // its neighbour, Vietnamese comes first: lag is laf, navy is nafy.
    // Not hat: its letters are hát and hạt typed without marks, which is how
    // a chat is typed, so it is left as typed (test_unmarked_typing_is_left_alone).
    assert_eq(committed(InputMethod::Telex, L"hat"), L"hat", "Telex hat, hát typed without marks, stays hat");
    assert_eq(committed(InputMethod::Telex, L"lag"), L"là", "Telex lag is là: Vietnamese first");
    assert_eq(committed(InputMethod::Telex, L"navy"), L"này", "Telex navy is này: Vietnamese first");
    // The repairs Telex keeps.
    assert_eq(committed(InputMethod::Telex, L"binhg"), L"bình", "Telex binhg is still bình");
    // vat is vật without marks for the same reason, and stays vat.
    assert_eq(committed(InputMethod::Telex, L"vat"), L"vat", "Telex vat, vật typed without marks, stays vat");
    assert_eq(committed(InputMethod::Telex, L"cuae"), L"của", "Telex cuae is still của");
    assert_eq(committed(InputMethod::Telex, L"bih"), L"bị", "Telex bih is still bị");

    // Typed all in capitals, a word is an acronym before it is a slip: VIE
    // was VỈ, VAT VÀ, NATO NÀO. The slip rules leave it; small letters, a
    // capital first, and a word typed right in capitals are as they were.
    for (const wchar_t* acronym : {L"VIE", L"VAT", L"NATO", L"CUAE"}) {
        assert_eq(committed(InputMethod::Telex, acronym), std::wstring(acronym),
                  "Telex: no slip is read into a word typed in capitals");
    }
    assert_eq(committed(InputMethod::VNI, L"VIE6TT"), L"VIE6TT",
              "VNI: no slip is read into a word typed in capitals");
    assert_eq(committed(InputMethod::Telex, L"vie"), L"vỉ", "Telex vie in small letters is still vỉ");
    assert_eq(committed(InputMethod::Telex, L"Cuae"), L"Của", "Telex Cuae, one capital, is still Của");
    assert_eq(committed(InputMethod::VNI, L"vie6tt"), L"việt", "VNI vie6tt is still việt");
    assert_eq(committed(InputMethod::Telex, L"CUAR"), L"CỦA", "Telex CUAR is CỦA");
    assert_eq(committed(InputMethod::VNI, L"VIE65T"), L"VIỆT", "VNI VIE65T is VIỆT");
}

// The u of qu and the i of gi are part of the onset. Read as part of the
// vowel group they made quay, quanh, quách, quăng, quẹo and giành invalid,
// and que, quen and quét never complete; every quă- word showed its keys
// while typed, and free typing could not finish Quách or giành at all.
void test_qu_gi_onsets() {
    std::cout << "\nRunning test_qu_gi_onsets..." << std::endl;
    using rules::SyllableValidity;
    for (const wchar_t* word : {L"quanh", L"quay", L"quách", L"quặng", L"quới", L"gianh",
                                L"giành", L"quăng", L"quắc", L"quạnh", L"quẳng", L"quặt",
                                L"quăn", L"quặp", L"quẹo", L"queo", L"quắt", L"quen",
                                L"quét", L"que", L"quẻ", L"què", L"quẹt"}) {
        assert_true(rules::ValidateVietnameseSyllable(word) == SyllableValidity::Valid,
                    "a qu/gi word is a complete syllable");
    }
    // gi + e and ê, which the frequency corpus has and the validator took for
    // iê half typed.
    for (const wchar_t* word : {L"giẻ", L"gié", L"giẽ", L"giê", L"gièm", L"gien"}) {
        assert_true(rules::ValidateVietnameseSyllable(word) == SyllableValidity::Valid,
                    "a word the corpus has is a complete syllable");
    }
    // What has to stay as it was.
    for (const wchar_t* word : {L"quă", L"quô", L"quâ", L"quyê", L"gieng", L"giă", L"giét"}) {
        assert_true(rules::ValidateVietnameseSyllable(word) == SyllableValidity::ValidPrefix,
                    "a half-typed qu/gi word is a prefix");
    }
    for (const wchar_t* word : {L"giếng", L"giữa", L"gì", L"quốc", L"quyền", L"quỳnh"}) {
        assert_true(rules::ValidateVietnameseSyllable(word) == SyllableValidity::Valid,
                    "the other qu/gi words are still complete");
    }
    for (const wchar_t* word : {L"quoe", L"quua", L"quie"}) {
        assert_true(rules::ValidateVietnameseSyllable(word) == SyllableValidity::Invalid,
                    "qu + o, u, ư or ie spells nothing");
    }

    const auto shown = [](InputMethod method, std::wstring_view keys, bool free_typing) {
        Engine engine(method);
        engine.SetCorrectionLevel(CorrectionLevel::Normal);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        engine.SetFreeTyping(free_typing);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
        }
        return engine.GetDisplayString();
    };
    for (const bool free_typing : {false, true}) {
        assert_eq(shown(InputMethod::Telex, L"quaw", free_typing), L"quă", "Telex quaw shows quă, not its keys");
        assert_eq(shown(InputMethod::Telex, L"quawngr", free_typing), L"quẳng", "Telex quawngr is quẳng");
        assert_eq(shown(InputMethod::Telex, L"Quachs", free_typing), L"Quách", "Telex Quachs is Quách");
        assert_eq(shown(InputMethod::Telex, L"gianhf", free_typing), L"giành", "Telex gianhf is giành");
        assert_eq(shown(InputMethod::Telex, L"queoj", free_typing), L"quẹo", "Telex queoj is quẹo");
        assert_eq(shown(InputMethod::VNI, L"qua8", free_typing), L"quă", "VNI qua8 shows quă, not its keys");
        assert_eq(shown(InputMethod::VNI, L"Quach1", free_typing), L"Quách", "VNI Quach1 is Quách");
        assert_eq(shown(InputMethod::VNI, L"gianh2", free_typing), L"giành", "VNI gianh2 is giành");
    }
    // English with a qu that is no Vietnamese word stays English.
    assert_eq(shown(InputMethod::Telex, L"queues", false), L"queues", "Telex queues stays queues");
    assert_eq(shown(InputMethod::Telex, L"quire", false), L"quire", "Telex quire stays quire");
}

// Free typing, at the Advanced level the settings switch it to.
void test_free_typing_backspace_and_names() {
    std::cout << "\nRunning test_free_typing_backspace_and_names..." << std::endl;
    const auto run = [](InputMethod method, std::wstring_view script) {
        Engine engine(method);
        engine.SetCorrectionLevel(CorrectionLevel::Advanced);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        engine.SetFreeTyping(true);
        std::wstring committed;
        for (const wchar_t key : script) {
            if (key == L'<') {
                engine.BackspaceDisplayChar();
            } else if (key == L' ') {
                const std::wstring raw = engine.GetRawString();
                const std::wstring display = engine.GetDisplayString();
                const std::wstring pre = engine.GetPreCorrectionDisplayString();
                CommitTransformRequest request;
                request.raw_token = raw;
                request.display_token = display;
                request.pre_speller_token = pre;
                request.method = method;
                request.correction_level = CorrectionLevel::Advanced;
                request.delimiter = L' ';
                request.keeps_typed_spelling = engine.KeepsTypedSpelling();
                const auto decision = DecideCommitTransform(request);
                committed += decision.text.empty() ? display : decision.text;
                committed += L'|';
                engine.Clear();
            } else {
                engine.ProcessKey(key);
            }
        }
        return committed + engine.GetDisplayString();
    };
    // Backspace rebuilt the syllable with its shape keys at the end, and a
    // d, a, e or o reshaping a letter further back opened a new syllable.
    assert_eq(run(InputMethod::Telex, L"dduwowcj<"), L"đượ", "free: được less c is đượ, not duodự");
    assert_eq(run(InputMethod::Telex, L"ddeens<"), L"đế", "free: đến less n is đế, not dedé");
    assert_eq(run(InputMethod::Telex, L"tieengs<"), L"tiến", "free: tiếng less g is tiến");
    assert_eq(run(InputMethod::Telex, L"coongj<"), L"cộn", "free: cộng less g is cộn");
    assert_eq(run(InputMethod::Telex, L"DDEENS<"), L"ĐẾ", "free: ĐẾN less N is ĐẾ");
    assert_eq(run(InputMethod::Telex, L"dduwowcj<c"), L"được", "free: được, Backspace, c is được");
    assert_eq(run(InputMethod::Telex, L"hoangfdduwowcj<"), L"hoàngđượ", "free: inside a run too");
    // A word shown as its keys loses one key.
    assert_eq(run(InputMethod::Telex, L"window<"), L"windo", "free: window less w is windo, not ưind");
    assert_eq(run(InputMethod::Telex, L"work<"), L"wor", "free: work less k is wor");
    assert_eq(run(InputMethod::Telex, L"max@<"), L"max", "free: max@ less @ is max, not mã");
    assert_eq(run(InputMethod::Telex, L"window<w"), L"window", "free: and w on top is window again");
    // A capital per syllable is a name, not camelCase.
    assert_eq(run(InputMethod::Telex, L"NguyeenxVawnAn"), L"NguyễnVănAn", "free: NguyeenxVawnAn is NguyễnVănAn");
    assert_eq(run(InputMethod::Telex, L"HoangfLinh"), L"HoàngLinh", "free: HoangfLinh is HoàngLinh");
    assert_eq(run(InputMethod::Telex, L"DDaminhNguyeenx"), L"ĐaminhNguyễn", "free: DDaminhNguyeenx is ĐaminhNguyễn");
    assert_eq(run(InputMethod::VNI, L"Nguye64nVa8nAn"), L"NguyễnVănAn", "free: VNI Nguye64nVa8nAn is NguyễnVănAn");
    // ... and code is still code.
    for (const wchar_t* code : {L"isDone", L"hasData", L"maxValue", L"useState", L"fooBar"}) {
        assert_eq(run(InputMethod::Telex, code), std::wstring(code), "free: camelCase code keeps its keys");
    }
    assert_eq(run(InputMethod::VNI, L"TongHop2026"), L"TongHop2026", "free: VNI TongHop2026 keeps its digits");
    // The corrector is for one syllable, not the run: the first key of the
    // next syllable is not a slipped tone key.
    assert_eq(run(InputMethod::Telex, L"trant"), L"trant", "free: tran then t is not tràn");
    assert_eq(run(InputMethod::Telex, L"minhd"), L"minhd", "free: minh then d is not mình");
    assert_eq(run(InputMethod::Telex, L"minhd "), L"minhd|", "free: and minhd commits as minhd");
    assert_eq(run(InputMethod::Telex, L"nguyeexnv"), L"nguyễnv", "free: nguyễn then v keeps the v");
    // The tail repair is unchanged.
    assert_eq(run(InputMethod::Telex, L"goijlag"), L"gọilà", "free: goijlag is still gọilà");
}

// A word typed with no mark, whose letters are a real syllable's letters, is
// somebody writing without marks - not a slip. Normal used to read its last
// consonant as the tone key beside it at Space ("hoc" committed as hò) and
// rewrote some while they were typed ("tieu" was tỉu, "cuu" lost a u).
void test_unmarked_typing_is_left_alone() {
    std::cout << "\nRunning test_unmarked_typing_is_left_alone..." << std::endl;

    // What the IME does at Space: the engine's display, then the commit
    // transform over it.
    const auto committed = [](InputMethod method, std::wstring_view keys,
                              CorrectionLevel level = CorrectionLevel::Normal) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        type_string(engine, keys);
        const std::wstring raw = engine.GetRawString();
        const std::wstring display = engine.GetDisplayString();
        const std::wstring pre = engine.GetPreCorrectionDisplayString();
        CommitTransformRequest request;
        request.raw_token = raw;
        request.display_token = display;
        request.pre_speller_token = pre;
        request.method = method;
        request.correction_level = level;
        request.delimiter = L' ';
        request.keeps_typed_spelling = engine.KeepsTypedSpelling();
        const auto decision = DecideCommitTransform(request);
        return decision.text.empty() ? display : decision.text;
    };
    const auto shown = [](InputMethod method, std::wstring_view keys,
                          CorrectionLevel level = CorrectionLevel::Normal) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        type_string(engine, keys);
        return engine.GetDisplayString();
    };

    // Every mark off, the shape marks as well: tiêu is tieu, được is duoc.
    const auto unmarked = [](const std::wstring& text) {
        std::wstring letters;
        for (const wchar_t c : text) {
            rules::VowelData vowel{};
            if (rules::GetVowelData(c, vowel)) {
                letters.push_back(rules::ToLower(vowel.base));
            } else if (c == L'đ' || c == L'Đ') {
                letters.push_back(L'd');
            } else {
                letters.push_back(rules::ToLower(c));
            }
        }
        return letters;
    };

    const wchar_t* const finished_words[] = {
        L"hoc", L"cac", L"cach", L"chien", L"khac", L"nhat", L"thuc",
        L"vat", L"mat", L"duc", L"vuc", L"hat", L"toc", L"het",
        L"giet", L"nghiem", L"tiem", L"thit", L"vit", L"giuong",
        L"khoac", L"lac", L"loc", L"phuc", L"truc", L"bach", L"thach",
        L"duong", L"truong", L"duoc"};
    // Normal, the default: committed exactly as typed.
    for (const wchar_t* word : finished_words) {
        assert_eq(committed(InputMethod::Telex, word), std::wstring(word),
                  "Telex Normal: an unmarked word commits as typed");
    }
    // Advanced and Experimental may still offer marks for it - phương for
    // phuong is what those levels are for - but never by replacing, dropping
    // or reordering a key: the letters come back as typed.
    for (const CorrectionLevel level :
         {CorrectionLevel::Advanced, CorrectionLevel::Experimental}) {
        for (const wchar_t* word : finished_words) {
            assert_eq(unmarked(committed(InputMethod::Telex, word, level)),
                      std::wstring(word),
                      "Telex Advanced+: an unmarked word keeps every letter");
        }
    }

    // Left alone while typed, too.
    for (const wchar_t* word :
         {L"tieu", L"bieu", L"thieu", L"benh", L"kenh", L"chenh", L"nghenh",
          L"keu", L"suoi", L"suong", L"leu", L"cuu", L"luu", L"huu", L"buu",
          L"muu", L"suu", L"tuu", L"nguu", L"truu", L"khuu"}) {
        assert_eq(shown(InputMethod::Telex, word), std::wstring(word),
                  "Telex: an unmarked word is not rewritten while typed");
        assert_eq(committed(InputMethod::Telex, word), std::wstring(word),
                  "Telex: and commits as typed");
    }
    for (const wchar_t* word : {L"cuu", L"luu", L"huu", L"tieu", L"benh"}) {
        assert_eq(committed(InputMethod::VNI, word), std::wstring(word),
                  "VNI: an unmarked word commits as typed");
    }

    // A capital changes nothing.
    assert_eq(committed(InputMethod::Telex, L"Hoc"), L"Hoc", "Telex Hoc commits as typed");
    assert_eq(committed(InputMethod::Telex, L"Cuu"), L"Cuu", "Telex Cuu keeps both u");

    // A sentence typed without marks lands as typed.
    {
        std::wstring sentence;
        std::wstring word;
        const std::wstring keys = L"toi di hoc o truong dai hoc ";
        for (const wchar_t key : keys) {
            if (key == L' ') {
                sentence += committed(InputMethod::Telex, word);
                sentence.push_back(L' ');
                word.clear();
            } else {
                word.push_back(key);
            }
        }
        assert_eq(sentence, keys, "Telex: toi di hoc o truong dai hoc lands as typed");
    }

    // Slips are still repaired where the letters are no syllable's letters,
    // or where a mark says the typist was writing with marks.
    assert_eq(committed(InputMethod::Telex, L"lag"), L"là", "Telex lag is still là");
    assert_eq(committed(InputMethod::Telex, L"cuae"), L"của", "Telex cuae is still của");
    assert_eq(committed(InputMethod::Telex, L"bih"), L"bị", "Telex bih is still bị");
    assert_eq(committed(InputMethod::Telex, L"ttoi"), L"toi", "Telex ttoi, no syllable's letters, still loses the bounce");
    assert_eq(committed(InputMethod::VNI, L"hoa75c"), L"hoặc", "VNI hoa75c is still hoặc");
    // A word typed with its marks is untouched, as always.
    assert_eq(committed(InputMethod::Telex, L"hojc"), L"học", "Telex hojc is học");
    assert_eq(committed(InputMethod::Telex, L"cuwus"), L"cứu", "Telex cuwus is cứu");
}

// A stray letter the corrector reads as the mark beside it changes the word
// on screen without adding a letter: "và" and a k is vạ. One Backspace takes
// that key off and gives "và" back, as without the corrector "vàk" and
// Backspace is "và". It used to take a character off what was shown: "v".
void test_backspace_takes_back_a_key_read_as_mark() {
    std::cout << "\nRunning test_backspace_takes_back_a_key_read_as_mark..." << std::endl;
    struct Case {
        InputMethod method;
        const wchar_t* word_keys;
        wchar_t stray;
        const wchar_t* word;
        const wchar_t* misread;
    };
    const Case cases[] = {
        {InputMethod::Telex, L"vaf", L'k', L"v\u00E0", L"v\u1EA1"},
        {InputMethod::Telex, L"cura", L'v', L"c\u1EE7a", L"c\u00F9a"},
        {InputMethod::Telex, L"cu", L'q', L"cu", L"c\u01B0"},
        {InputMethod::Telex, L"thafn", L'q', L"th\u00E0n", L"th\u1EB1n"},
        {InputMethod::VNI, L"tha2n", L'q', L"th\u00E0n", L"th\u00E1n"},
    };
    for (const Case& c : cases) {
        Engine engine(c.method);
        type_string(engine, c.word_keys);
        assert_eq(engine.GetDisplayString(), c.word, "the word before the stray key");
        engine.ProcessKey(c.stray);
        assert_eq(engine.GetDisplayString(), c.misread, "the stray key is read as a mark");
        engine.BackspaceDisplayChar();
        assert_eq(engine.GetDisplayString(), c.word, "one Backspace gives the word back");
        assert_eq(engine.GetRawString(), c.word_keys, "and its keys");
    }

    // Typing on after it is typing on from the word.
    {
        Engine engine(InputMethod::Telex);
        type_string(engine, L"thafnq");
        engine.BackspaceDisplayChar();
        engine.ProcessKey(L'h');
        assert_eq(engine.GetDisplayString(), L"th\u00E0nh", "thằn, Backspace, h is thành");
    }

    // A key that is a mark, or that added a letter, is undone the old way.
    {
        Engine engine(InputMethod::Telex);
        type_string(engine, L"vaf");
        engine.BackspaceDisplayChar();
        assert_eq(engine.GetDisplayString(), L"v", "và less one character is v");
    }
    {
        Engine engine(InputMethod::Telex);
        type_string(engine, L"vieetj");
        engine.BackspaceDisplayChar();
        assert_eq(engine.GetDisplayString(), L"vi\u1EC7", "việt less one character is việ");
    }
}

// Reported on 0.1.20 from Opera on one machine, where SendInput sent nothing,
// ever: "nhe" and a full stop by mistake, the stop and the e deleted, and then
// every e and every h typed after the committed letters vanished. Each was a
// reconversion of the committed word - take it out with Backspaces, type it
// back with the key - and none of it reached the page. The key that asked for
// a rewrite that never arrived is now typed into a composition, and a host
// that refuses injected input is not asked again.
void test_injected_input_refused() {
    std::cout << "\nRunning test_injected_input_refused..." << std::endl;
    using vn_ime::NativeResumeOutcome;

    // Counted in keystrokes: "n" then h is one Backspace and "nh", three.
    assert_true(vn_ime::ClassifyNativeResume(3, 0) == NativeResumeOutcome::NothingSent,
                "No keystroke out of three is nothing sent");
    assert_true(vn_ime::ClassifyNativeResume(3, 1) == NativeResumeOutcome::Partial,
                "One out of three is partial");
    assert_true(vn_ime::ClassifyNativeResume(3, 3) == NativeResumeOutcome::Complete,
                "All three is complete");
    assert_true(vn_ime::ClassifyNativeResume(0, 0) == NativeResumeOutcome::Complete,
                "A plan with nothing to send is complete");

    // Only a rewrite that changed nothing hands its key on.
    assert_true(vn_ime::ShouldTypeKeyAfterNativeResume(NativeResumeOutcome::NothingSent),
                "Nothing sent: the key is typed the ordinary way");
    assert_true(!vn_ime::ShouldTypeKeyAfterNativeResume(NativeResumeOutcome::Partial),
                "Partial: the page already changed, the key is not handed on");
    assert_true(!vn_ime::ShouldTypeKeyAfterNativeResume(NativeResumeOutcome::Complete),
                "Complete: the key was used");
    assert_true(!vn_ime::ShouldTypeKeyAfterNativeResume(NativeResumeOutcome::NoPlan),
                "No plan: nothing to decide");

    // A call that sent nothing is the host refusing; one that sent part is not.
    assert_true(vn_ime::IsInjectedInputRefused(2, 0), "Two asked, none sent: refused");
    assert_true(!vn_ime::IsInjectedInputRefused(2, 1), "One of two sent: not a refusal");
    assert_true(!vn_ime::IsInjectedInputRefused(2, 2), "Both sent: not a refusal");
    assert_true(!vn_ime::IsInjectedInputRefused(0, 0), "Nothing asked: not a refusal");

    // Once refused, a transitory store rewrites no committed word with real
    // keys; other hosts rewrite through the document and are not affected.
    assert_true(vn_ime::SkipsRealKeyRewrite(true, true),
                "Transitory store, refused: the rewrite is not tried");
    assert_true(!vn_ime::SkipsRealKeyRewrite(true, false),
                "Transitory store, not refused: rewritten as before");
    assert_true(!vn_ime::SkipsRealKeyRewrite(false, true),
                "Another host: unaffected by the refusal");

    // What the fallback types: the key starts a composition of its own after
    // the committed letters, and "nh" then e and 1 still reads nhé.
    Engine vni(InputMethod::VNI);
    type_string(vni, L"e1");
    assert_eq(L"nh" + vni.GetDisplayString(), L"nh\u00E9",
              "VNI: nh committed, e and 1 composed, reads nhé");
    Engine telex(InputMethod::Telex);
    type_string(telex, L"es");
    assert_eq(L"nh" + telex.GetDisplayString(), L"nh\u00E9",
              "Telex: nh committed, e and s composed, reads nhé");
}

// Opera, this machine: "kh", Space, and i 2 ms after the Space. The Space went
// to the page, which had not typed it yet when i came, so i still found "kh"
// at the caret and rewrote it as khi with real keys - two Backspaces and the
// word. The Space landed first, the Backspaces took it and the h, and the
// page read kkhi. A key that ends the word, left to the host a moment ago,
// now keeps the word before it from being rewritten: i starts a word of its
// own and the page reads kh i, which is what was typed.
void test_host_boundary_in_flight() {
    std::cout << "\nRunning test_host_boundary_in_flight..." << std::endl;

    // What ends the word when the host types it.
    assert_true(vn_ime::EndsWordWhenHostTypesIt(L' ', false, false),
                "Space ends the word");
    assert_true(vn_ime::EndsWordWhenHostTypesIt(L'.', false, false),
                "A full stop ends the word");
    assert_true(vn_ime::EndsWordWhenHostTypesIt(L'?', false, false),
                "A question mark ends the word");
    assert_true(vn_ime::EndsWordWhenHostTypesIt(L'1', false, false),
                "Telex: a digit is no letter and ends the word");
    assert_true(vn_ime::EndsWordWhenHostTypesIt(L'\r', false, true),
                "Enter ends the word");
    assert_true(vn_ime::EndsWordWhenHostTypesIt(L'\t', false, true),
                "Tab ends the word");
    assert_true(!vn_ime::EndsWordWhenHostTypesIt(L'i', true, false),
                "A letter goes on with a word");
    assert_true(!vn_ime::EndsWordWhenHostTypesIt(L'1', true, false),
                "A key that composes goes on with the word");
    assert_true(!vn_ime::EndsWordWhenHostTypesIt(L'\0', false, false),
                "A key that types nothing changes no text");
    assert_true(!vn_ime::EndsWordWhenHostTypesIt(L'\x16', false, false),
                "Ctrl+V types no character of its own");
    assert_true(!vn_ime::EndsWordWhenHostTypesIt(L'\x7f', false, false),
                "Ctrl+Backspace is no boundary");

    // Whether the word before the caret is left alone.
    assert_true(vn_ime::IsHostBoundaryInFlight(true, true, 1000, 1002),
                "i 2 ms after the Space: the word is left alone");
    assert_true(vn_ime::IsHostBoundaryInFlight(
                    true, true, 1000, 1000 + vn_ime::kHostBoundaryInFlightMs - 1),
                "Still within the window: left alone");
    assert_true(!vn_ime::IsHostBoundaryInFlight(
                    true, true, 1000, 1000 + vn_ime::kHostBoundaryInFlightMs),
                "The window is over: the page has typed it, or never will");
    assert_true(!vn_ime::IsHostBoundaryInFlight(true, false, 1000, 1002),
                "Another document: its words are not affected");
    assert_true(!vn_ime::IsHostBoundaryInFlight(false, true, 1000, 1002),
                "Nothing handed on (or another key since): reconverted as before");
    assert_true(!vn_ime::IsHostBoundaryInFlight(true, true, 1000, 999),
                "A clock that went back is no reason to hold back");

    // What the key does instead: it composes on its own after the Space.
    Engine telex(InputMethod::Telex);
    type_string(telex, L"i");
    assert_eq(L"kh " + telex.GetDisplayString(), L"kh i",
              "Telex: kh, Space, then i composes on its own: kh i");
    Engine vni(InputMethod::VNI);
    type_string(vni, L"i");
    assert_eq(L"kh " + vni.GetDisplayString(), L"kh i",
              "VNI: kh, Space, then i composes on its own: kh i");
}

// Review of 24/10, R1: with logging on, every letter typed went into the log as
// its virtual key - in a password field too. A log now shows how text was
// edited, never what it says.
void test_logged_keys_do_not_spell_text() {
    std::cout << "\nRunning test_logged_keys_do_not_spell_text..." << std::endl;
    using vn_ime::LoggableVirtualKey;

    assert_true(LoggableVirtualKey('A') == 0 && LoggableVirtualKey('Z') == 0,
                "Letters are not logged");
    assert_true(LoggableVirtualKey('0') == 0 && LoggableVirtualKey('9') == 0,
                "Digits are not logged");
    assert_true(LoggableVirtualKey(VK_NUMPAD5) == 0 &&
                    LoggableVirtualKey(VK_DIVIDE) == 0,
                "Keypad digits and operators are not logged");
    assert_true(LoggableVirtualKey(VK_OEM_1) == 0 &&
                    LoggableVirtualKey(VK_OEM_PERIOD) == 0 &&
                    LoggableVirtualKey(VK_OEM_7) == 0 &&
                    LoggableVirtualKey(VK_OEM_102) == 0,
                "Punctuation keys, whatever the layout puts on them, are not logged");
    assert_true(LoggableVirtualKey(VK_SPACE) == VK_SPACE,
                "Space is logged");
    assert_true(LoggableVirtualKey(VK_BACK) == VK_BACK &&
                    LoggableVirtualKey(VK_RETURN) == VK_RETURN &&
                    LoggableVirtualKey(VK_TAB) == VK_TAB &&
                    LoggableVirtualKey(VK_ESCAPE) == VK_ESCAPE,
                "Backspace, Enter, Tab and Esc are logged");
    assert_true(LoggableVirtualKey(VK_LEFT) == VK_LEFT &&
                    LoggableVirtualKey(VK_DELETE) == VK_DELETE &&
                    LoggableVirtualKey(VK_F5) == VK_F5,
                "Arrows, Delete and F-keys are logged");
    assert_true(LoggableVirtualKey(VK_PACKET) == VK_PACKET &&
                    LoggableVirtualKey(VK_PROCESSKEY) == VK_PROCESSKEY,
                "VK_PACKET and VK_PROCESSKEY carry no character and are logged");
}

// Review of 24/10, R4 and R5. SendInput counts events, not keystrokes: one of
// a press-and-release is the press, which has already deleted or typed. A
// Backspace of a rewrite sent that way was counted as nothing sent, and the
// key that asked for the rewrite was typed into the page as well; a key
// replayed behind an address-bar retype that never went out was eaten.
void test_half_sent_keystroke_counts() {
    std::cout << "\nRunning test_half_sent_keystroke_counts..." << std::endl;
    using vn_ime::NativeResumeOutcome;

    assert_true(!vn_ime::PairPressReachedHost(0), "No event: the press did not go");
    assert_true(vn_ime::PairPressReachedHost(1), "One of two: the press went");
    assert_true(vn_ime::PairPressReachedHost(2), "Both: the press went");

    // "kh" rewritten as khi: two Backspaces and three characters. SendInput
    // takes one event of the first Backspace's two.
    {
        vn_ime::NativeResumeTally tally;
        const bool go_on = tally.Note(vn_ime::PairPressReachedHost(1), false);
        assert_true(!go_on, "A keystroke that did not go out whole stops the rest");
        assert_true(tally.reached == 1, "But its press is counted");
        assert_true(vn_ime::ClassifyNativeResume(5, tally.reached) ==
                        NativeResumeOutcome::Partial,
                    "Half a Backspace sent is partial, not nothing");
        assert_true(!vn_ime::ShouldTypeKeyAfterNativeResume(
                        vn_ime::ClassifyNativeResume(5, tally.reached)),
                    "So the key that asked for it is not typed again");
    }
    {
        vn_ime::NativeResumeTally tally;
        tally.Note(vn_ime::PairPressReachedHost(0), false);
        assert_true(vn_ime::ClassifyNativeResume(5, tally.reached) ==
                        NativeResumeOutcome::NothingSent,
                    "Not one event: nothing sent, the key composes");
    }
    {
        vn_ime::NativeResumeTally tally;
        for (int i = 0; i < 5; ++i) {
            tally.Note(vn_ime::PairPressReachedHost(2), true);
        }
        assert_true(vn_ime::ClassifyNativeResume(5, tally.reached) ==
                        NativeResumeOutcome::Complete,
                    "Every keystroke whole: complete");
    }
    {
        vn_ime::NativeResumeTally tally;
        tally.Note(true, true);
        tally.Note(true, true);
        const bool go_on = tally.Note(false, false);
        assert_true(!go_on && tally.reached == 2 &&
                        vn_ime::ClassifyNativeResume(5, tally.reached) ==
                            NativeResumeOutcome::Partial,
                    "Two Backspaces out, the first character refused: partial");
    }

    // A replayed key with Shift: Shift down alone types nothing.
    const vn_ime::TelegramRawReplayKey plain{.virtual_key = 'I', .shift_down = false};
    const vn_ime::TelegramRawReplayKey shifted{.virtual_key = 'I', .shift_down = true};
    assert_true(!vn_ime::DecideTelegramRawReplaySend(plain, 0).key_pressed &&
                    vn_ime::DecideTelegramRawReplaySend(plain, 1).key_pressed &&
                    vn_ime::DecideTelegramRawReplaySend(plain, 2).key_pressed,
                "A plain key is typed once its press is out");
    assert_true(!vn_ime::DecideTelegramRawReplaySend(shifted, 1).key_pressed &&
                    vn_ime::DecideTelegramRawReplaySend(shifted, 2).key_pressed &&
                    vn_ime::DecideTelegramRawReplaySend(shifted, 4).key_pressed,
                "A shifted key is typed once Shift and its press are out, not Shift alone");
}

// Review of 24/10, R2: an app typed into with Backspaces and characters
// (CorelDRAW, a terminal, a passive word in a page) reported a key handled
// even when SendInput sent nothing. The key was lost, the word went on in the
// engine while the screen kept the old one, and the echo guard stayed armed
// for keys that would never come back.
namespace {
struct RecordingDispatchObserver final
    : vn_ime::fake_backspace::EditDispatchObserver {
    int edits_begun = 0;
    int edits_not_sent = 0;
    int keys_begun = 0;
    int keys_not_sent = 0;
    size_t not_sent_backspaces = 0;
    size_t not_sent_chars = 0;
    bool OnBeforeSyntheticEdit(size_t, std::wstring_view) override {
        ++edits_begun;
        return false;
    }
    bool OnBeforeSyntheticNativeKey(WORD) override {
        ++keys_begun;
        return false;
    }
    void OnSyntheticEditNotSent(size_t backspaces, std::wstring_view chars) override {
        ++edits_not_sent;
        not_sent_backspaces = backspaces;
        not_sent_chars = chars.length();
    }
    void OnSyntheticNativeKeyNotSent(WORD) override { ++keys_not_sent; }
};
}  // namespace

void test_refused_inline_edit_hands_key_on() {
    std::cout << "\nRunning test_refused_inline_edit_hands_key_on..." << std::endl;
    using vn_ime::fake_backspace::ClassifyEditDispatch;
    using vn_ime::fake_backspace::EditDispatchOutcome;
    using vn_ime::fake_backspace::HostInputDispatch;
    using vn_ime::fake_backspace::ProcessFakeBackspaceBackspace;
    using vn_ime::fake_backspace::ProcessFakeBackspaceChar;

    assert_true(ClassifyEditDispatch(4, 0) == EditDispatchOutcome::NothingSent,
                "No event of four: nothing sent");
    assert_true(ClassifyEditDispatch(4, 1) == EditDispatchOutcome::Partial,
                "One of four: partial");
    assert_true(ClassifyEditDispatch(4, 4) == EditDispatchOutcome::Complete,
                "All four: complete");

    Engine engine(InputMethod::Telex);
    size_t shown = 0;
    assert_true(ProcessFakeBackspaceChar(engine, L'v', shown, nullptr, false,
                                         HostInputDispatch::SuppressForTesting),
                "v typed");
    assert_true(ProcessFakeBackspaceChar(engine, L'i', shown, nullptr, false,
                                         HostInputDispatch::SuppressForTesting),
                "i typed");
    assert_true(shown == 2, "vi on screen");

    // The host refuses the e: nothing goes out.
    RecordingDispatchObserver observer;
    const bool handled = ProcessFakeBackspaceChar(
        engine, L'e', shown, nullptr, false,
        HostInputDispatch::RefuseForTesting, &observer);
    assert_true(!handled, "Nothing sent: the key is not reported handled");
    assert_true(shown == 2, "What the screen shows is still vi");
    assert_true(observer.edits_begun == 1 && observer.edits_not_sent == 1,
                "The guard armed for the edit is told it never went");
    assert_true(observer.not_sent_backspaces == 0 && observer.not_sent_chars == 1,
                "With the counts it was armed with");

    // A key replayed as itself (CorelDRAW's shortcuts), refused the same way.
    Engine corel(InputMethod::Telex);
    size_t corel_shown = 0;
    RecordingDispatchObserver key_observer;
    const bool key_handled = ProcessFakeBackspaceChar(
        corel, L'b', corel_shown, nullptr, false,
        HostInputDispatch::RefuseForTesting, &key_observer, 'B');
    assert_true(!key_handled && corel_shown == 0,
                "A refused replayed key is handed on too");
    assert_true(key_observer.keys_begun == 1 && key_observer.keys_not_sent == 1,
                "And its guard let go");

    // A Backspace refused: the host's own Backspace takes the character off.
    Engine bs_engine(InputMethod::Telex);
    size_t bs_shown = 0;
    ProcessFakeBackspaceChar(bs_engine, L'a', bs_shown, nullptr, false,
                             HostInputDispatch::SuppressForTesting);
    ProcessFakeBackspaceChar(bs_engine, L'n', bs_shown, nullptr, false,
                             HostInputDispatch::SuppressForTesting);
    RecordingDispatchObserver bs_observer;
    const bool bs_handled = ProcessFakeBackspaceBackspace(
        bs_engine, bs_shown, nullptr, false,
        HostInputDispatch::RefuseForTesting, &bs_observer);
    assert_true(!bs_handled && bs_shown == 2,
                "A refused Backspace is handed on, the count untouched");
    assert_true(bs_observer.edits_not_sent == 1,
                "And the guard armed for it let go");
}

// Review of 24/10, R6: Enter, Tab or an arrow pressed with a word composing is
// eaten and replayed by the session that commits the word. When the host
// refused that session now and for later, nothing replayed the key.
void test_key_held_for_commit_replay() {
    std::cout << "\nRunning test_key_held_for_commit_replay..." << std::endl;
    using vn_ime::EatsKeyHeldForCommitReplay;
    using vn_ime::IsEditSessionAccepted;

    assert_true(IsEditSessionAccepted(S_OK, S_OK), "Ran at once: accepted");
    assert_true(IsEditSessionAccepted(S_OK, TF_S_ASYNC),
                "Queued to run later (TF_S_ASYNC): accepted");
    assert_true(!IsEditSessionAccepted(TF_E_SYNCHRONOUS, E_FAIL),
                "Synchronous edit refused: not accepted");
    assert_true(!IsEditSessionAccepted(S_OK, E_FAIL),
                "Session ran and failed: not accepted");
    assert_true(!IsEditSessionAccepted(E_FAIL, S_OK),
                "Request refused: not accepted");

    assert_true(EatsKeyHeldForCommitReplay(true, true, true),
                "Commit accepted: Enter stays eaten, the session replays it");
    assert_true(!EatsKeyHeldForCommitReplay(true, true, false),
                "Commit refused now and later: Enter goes to the host");
    assert_true(EatsKeyHeldForCommitReplay(true, false, false),
                "A key eaten for another reason is not affected");
    assert_true(!EatsKeyHeldForCommitReplay(false, false, true),
                "A key the host gets anyway stays the host's");

    // Word's document and Windows 11's Notepad failed every input scope read,
    // and no word typed there came out Vietnamese. A failed read is ordinary
    // text in Word's document, which never takes a password, and in a window
    // that answers the password question itself (Edit, RichEdit). Anywhere
    // else - a browser, a WinUI box - it stays pending as before.
    for (const wchar_t* text : {L"_WwG", L"RichEditD2DPT", L"Edit", L"RICHEDIT50W"}) {
        assert_true(vn_ime::InputScopeFailureMeansOrdinaryText(text),
                    "A failed scope read is ordinary text in Word or a window that answers for itself");
    }
    for (const wchar_t* other : {L"Chrome_WidgetWin_1", L"InputSiteWindowClass",
                                 L"Windows.UI.Input.InputSite.WindowClass",
                                 L"_wwg", L"_WwG2", L""}) {
        assert_true(!vn_ime::InputScopeFailureMeansOrdinaryText(other),
                    "Anywhere else a failed scope read stays pending");
    }
    assert_true(vn_ime::password_context::SupportsPasswordCharacterMessage(L"RichEditD2DPT"),
                "Windows 11's Notepad is asked whether it is a password field");
}

// Review of 24/10, R3: the Enter held back 60 ms for a page to catch up went
// out without checking where the focus was by then.
void test_delayed_key_checks_its_target() {
    std::cout << "\nRunning test_delayed_key_checks_its_target..." << std::endl;
    using vn_ime::DelayedKeyStillOnTarget;
    const HWND field = reinterpret_cast<HWND>(static_cast<INT_PTR>(0x1010));
    const HWND window = reinterpret_cast<HWND>(static_cast<INT_PTR>(0x1000));
    const HWND other_field = reinterpret_cast<HWND>(static_cast<INT_PTR>(0x2010));
    const HWND other_window = reinterpret_cast<HWND>(static_cast<INT_PTR>(0x2000));

    assert_true(DelayedKeyStillOnTarget(field, window, window, field),
                "Same window in front, same focus: Enter goes");
    assert_true(DelayedKeyStillOnTarget(field, window, window, nullptr),
                "Same window, focus unreadable: Enter goes");
    assert_true(!DelayedKeyStillOnTarget(field, window, other_window, other_field),
                "Another window in front: Enter is dropped");
    assert_true(!DelayedKeyStillOnTarget(field, window, window, other_field),
                "Focus moved to another control in the window: Enter is dropped");
    assert_true(DelayedKeyStillOnTarget(nullptr, nullptr, other_window, other_field),
                "No window was known when it was pressed: Enter goes, as before");
}

// Review of 24/10, R8: the UI Automation object each thread creates was never
// given back. ReleaseThreadAutomation gives it back once, on its own thread.
namespace {
struct CountingUnknown final : IUnknown {
    ULONG releases = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        if (out) *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { ++releases; return 1; }
};
}  // namespace

void test_uia_object_given_back() {
    std::cout << "\nRunning test_uia_object_given_back..." << std::endl;
    namespace uia = vn_ime::uia;
    CountingUnknown fake;
    // Only IUnknown's slots are called on it.
    IUIAutomation* const as_automation =
        reinterpret_cast<IUIAutomation*>(static_cast<IUnknown*>(&fake));

    std::thread([&] {
        uia::detail::ThreadAutomationCache& cache =
            uia::detail::ThreadAutomationState();
        cache.automation = as_automation;
        cache.attempted = true;
        uia::ReleaseThreadAutomation();
        assert_true(cache.automation == nullptr && !cache.attempted,
                    "Released: the thread's cache is empty and will try again");
        uia::ReleaseThreadAutomation();
    }).join();
    assert_true(fake.releases == 1, "The reference was given back exactly once");

    // Another thread's cache was never touched.
    assert_true(uia::detail::ThreadAutomationState().automation == nullptr,
                "This thread holds nothing");
}

// RustDesk, VNI: an ID typed into its Flutter field came out longer than it
// was typed. Every digit went into a composition - "1", "12", "123" - and the
// field took each update as new text. A VNI digit with no word to mark now
// goes to the app as typed.
void test_vni_digit_without_word() {
    std::cout << "\nRunning test_vni_digit_without_word..." << std::endl;
    using vn_ime::DigitGoesStraightToApp;

    assert_true(DigitGoesStraightToApp(true, L'1', false, false),
                "VNI, no word, no shorthand: the digit goes to the app");
    assert_true(DigitGoesStraightToApp(true, L'0', false, false) &&
                    DigitGoesStraightToApp(true, L'9', false, false),
                "Every digit, 0 to 9");
    assert_true(!DigitGoesStraightToApp(true, L'1', true, false),
                "A word in progress: the digit is its mark (a1 is á)");
    assert_true(!DigitGoesStraightToApp(true, L'2', false, true),
                "A shorthand begins with it: it composes, so the shorthand expands");
    assert_true(!DigitGoesStraightToApp(false, L'1', false, false),
                "Telex: a digit never composed and is not this rule's");
    assert_true(!DigitGoesStraightToApp(true, L'a', false, false),
                "A letter starts a word as before");

    // A digit the app typed itself is no longer part of a word, so the word
    // before it is not rewritten behind it either.
    assert_true(vn_ime::EndsWordWhenHostTypesIt(L'1', false, false),
                "A digit on the page ends the word before it");

    // What the digits do in the engine is unchanged once a word is going:
    // a1 is á, d9 is đ.
    Engine vni(InputMethod::VNI);
    type_string(vni, L"a1");
    assert_eq(vni.GetDisplayString(), L"á", "VNI a1 is still á");
    Engine stroke(InputMethod::VNI);
    type_string(stroke, L"d9");
    assert_eq(stroke.GetDisplayString(), L"đ", "VNI d9 is still đ");
}

// ChatGPT: a long suggested reply ending in "nhé", and t typed to start a new
// message came out nhét. The suggestion is reported as text before the
// caret, so t was taken for the end of "nhé" and the word was typed again
// with real keys - whose first Backspace dismissed the suggestion. The same
// with one ending in "minh" and 2, typed to start a message: mình. Such a key
// is now typed as it is, unless the word is known to be the user's.
void test_append_only_reconversion() {
    std::cout << "\nRunning test_append_only_reconversion..." << std::endl;
    using vn_ime::LastKeyInText;
    using vn_ime::LastKeyWroteWordBeforeCaret;
    using vn_ime::ReconversionOnlyAppendsKey;
    using vn_ime::TransitoryRewriteAllowed;

    const auto candidate = [](std::wstring_view word, wchar_t key,
                              InputMethod method) {
        const auto c = BuildReconversionCandidateWithSelection(
            word, word.length(), word.length(), key, method);
        return c ? c->replacement : std::wstring();
    };

    // What the keys do to the word.
    const std::wstring nhet = candidate(L"nhé", L't', InputMethod::VNI);
    assert_eq(nhet, L"nhét", "nhé and t is nhét");
    assert_true(ReconversionOnlyAppendsKey(L"nhé", nhet, L't', true),
                "nhét is nhé with t added: only an append");
    const std::wstring voi = candidate(L"vơ", L'i', InputMethod::VNI);
    assert_true(ReconversionOnlyAppendsKey(L"vơ", voi, L'i', true),
                "vơ and i is vơi: only an append too");
    const std::wstring nhe_s = candidate(L"nhe", L's', InputMethod::Telex);
    assert_eq(nhe_s, L"nhé", "Telex nhe and s is nhé");
    assert_true(!ReconversionOnlyAppendsKey(L"nhe", nhe_s, L's', true),
                "A tone key changes the word: a real rewrite, kept");
    assert_true(!ReconversionOnlyAppendsKey(L"nhé", nhet, L't', false),
                "The caret inside the word: not an append at the end");

    // Whose word the last key shows it to be. The suggestion measured in
    // Chromium 158 is 18 characters, all of them before the caret.
    assert_true(LastKeyWroteWordBeforeCaret(
                    LastKeyInText::EditedBack, size_t{13}, 12, 0, L'h'),
                "Backspaced into the word: the user's");
    assert_true(LastKeyWroteWordBeforeCaret(
                    LastKeyInText::EditedBack, size_t{32}, 32, 0, L'h'),
                "A long text, as much before the caret as is ever read");
    assert_true(LastKeyWroteWordBeforeCaret(
                    LastKeyInText::EditedBack, size_t{2}, 3, 0, L'h'),
                "A letter typed just before the Backspace had not arrived yet");
    assert_true(LastKeyWroteWordBeforeCaret(
                    LastKeyInText::EditedBack, std::nullopt, 18, 0, L'h'),
                "The length could not be read: taken as before");
    assert_true(!LastKeyWroteWordBeforeCaret(
                    LastKeyInText::EditedBack, size_t{1}, 18, 0, L'h'),
                "The box was emptied, and text nobody typed is there");
    assert_true(LastKeyWroteWordBeforeCaret(
                    LastKeyInText::TypedWord, std::nullopt, 12, L'h', L'h'),
                "The word was being typed here");
    assert_true(LastKeyWroteWordBeforeCaret(
                    LastKeyInText::TypedWord, std::nullopt, 12, 0, L'h'),
                "Typed here, the letter not known: taken as before");
    assert_true(!LastKeyWroteWordBeforeCaret(
                    LastKeyInText::TypedWord, std::nullopt, 18, L'n', L'h'),
                "Sent with the mouse: the suggestion ends in another letter");

    // What stands in front of the word. A suggestion ending in the word the
    // message just sent ended in - "mình", both - has other text before it.
    const auto before = [](std::wstring_view text, bool starts_there = true) {
        return vn_ime::FingerprintTextBeforeWord(
            text, starts_there, [](wchar_t c) { return rules::IsWordChar(c); });
    };
    const std::uint64_t own = before(L"xin m\u00ECnh");
    assert_true(before(L"xin m") == own && before(L"xin minh") == own &&
                    before(L"xin ") == own,
                "The word's own letters, however far it has got, are not counted");
    assert_true(before(L"xin\u00A0m\u00ECnh") == own,
                "A no-break space is a space");
    assert_true(before(L"vi\u1EBFt ti\u1EBFp cho m\u00ECnh") != own &&
                    before(L"ch\u00E0o anh") != own,
                "Another text in front of the word");
    assert_true(before(L"cho m\u00ECnh") != before(L"gi\u00FAp cho m\u00ECnh"),
                "The same word in front, and more before it");
    assert_true(before(L"m\u00ECnh") != before(L"m\u00ECnh", false),
                "A text that starts there is not one cut off there");
    assert_true(before(L"0123456789, c\u1EA3m \u01A1n cho m\u00ECnh", false) ==
                    before(L"\u0111\u00E3 xong nh\u00E9. c\u1EA3m \u01A1n cho m\u00ECnh", false) &&
                    before(L" c\u1EA3m \u01A1n cho m\u00ECnh", false) !=
                        before(L".c\u1EA3m \u01A1n cho m\u00ECnh", false),
                "Twelve characters in front of the word are compared, no more");
    assert_true(LastKeyWroteWordBeforeCaret(
                    LastKeyInText::TypedWord, std::nullopt, 18, L'h', L'h',
                    own, own),
                "The word typed here, the same text in front of it");
    assert_true(!LastKeyWroteWordBeforeCaret(
                    LastKeyInText::TypedWord, std::nullopt, 18, L'h', L'h',
                    own, before(L"vi\u1EBFt ti\u1EBFp cho m\u00ECnh")),
                "Sent with the mouse: the suggestion ends in the same word");
    assert_true(LastKeyWroteWordBeforeCaret(
                    LastKeyInText::TypedWord, std::nullopt, 18, L'h', L'h',
                    own, std::nullopt) &&
                    LastKeyWroteWordBeforeCaret(
                        LastKeyInText::TypedWord, std::nullopt, 18, L'h', L'h',
                        std::nullopt, own),
                "The text in front could not be read: taken as before");
    assert_true(!LastKeyWroteWordBeforeCaret(
                    LastKeyInText::Other, std::nullopt, 18, 0, L'h') &&
                    !LastKeyWroteWordBeforeCaret(
                        LastKeyInText::MovedOrPasted, std::nullopt, 18, 0, L'h'),
                "After Enter, an arrow, nothing typed: not shown to be");

    // What that lets a key do.
    for (const LastKeyInText key :
         {LastKeyInText::Other, LastKeyInText::MovedOrPasted}) {
        assert_true(TransitoryRewriteAllowed(true, true, true, key) &&
                        TransitoryRewriteAllowed(true, false, true, key),
                    "The user's own word is rewritten");
        assert_true(!TransitoryRewriteAllowed(false, true, false, key),
                    "nhé and t, not known to be typed: the t is typed");
        assert_true(TransitoryRewriteAllowed(false, false, false, key),
                    "A mark key with text after the caret, or outside Chromium");
    }
    assert_true(!TransitoryRewriteAllowed(
                    false, false, true, LastKeyInText::Other),
                "minh and 2 at the end of the text after Enter: the 2 is typed");
    assert_true(TransitoryRewriteAllowed(
                    false, false, true, LastKeyInText::MovedOrPasted),
                "The suggestion accepted with Tab, or the caret moved there");
}

// Review of 27/11 (L1, L3, L4): a final consonant after a closed rhyme, a stop
// final under huyền, hỏi or ngã, the third o of xoong, and khoẻ spelled twice.
// Copies of the engine are made and dropped on every key in some hosts, each
// with the word in it. The memory of one that has gone holds no key of it.
void test_engine_leaves_no_keys_behind() {
    std::cout << "\nRunning test_engine_leaves_no_keys_behind..." << std::endl;
    alignas(Engine) static unsigned char memory[sizeof(Engine)];
    // Short enough to be stored inside the object itself.
    const std::wstring_view keys = L"zqxjk";
    // Without the first: a string that goes puts a zero there and no further.
    const std::wstring_view rest = keys.substr(1);
    const auto holds_keys = [&] {
        const volatile unsigned char* const bytes = memory;
        const size_t size = rest.size() * sizeof(wchar_t);
        const auto* const wanted =
            reinterpret_cast<const unsigned char*>(rest.data());
        for (size_t at = 0; at + size <= sizeof(memory); ++at) {
            size_t same = 0;
            while (same < size && bytes[at + same] == wanted[same]) ++same;
            if (same == size) return true;
        }
        return false;
    };
    Engine typed(InputMethod::Telex);
    type_string(typed, std::wstring(keys));
    Engine* const copy = new (memory) Engine(typed);
    assert_true(copy->GetRawString() == keys && holds_keys(),
                "a copy of the engine holds the keys typed");
    copy->~Engine();
    assert_true(!holds_keys(), "and none of them is left when it goes");
    assert_true(typed.GetRawString() == keys, "the engine it was copied from keeps them");
}

void test_closed_rhymes_oo_and_khoe() {
    std::cout << "\nRunning test_closed_rhymes_oo_and_khoe..." << std::endl;

    // L1: English that used to come out as a rhyme with a consonant it cannot
    // take, or a stop final under the wrong tone, is left as typed.
    for (CorrectionLevel level : {CorrectionLevel::Normal, CorrectionLevel::Experimental}) {
        for (const wchar_t* word : {L"swim", L"twin", L"chains", L"coins", L"baron",
                                    L"boring", L"motor", L"chart", L"hurt", L"arch",
                                    L"daft", L"loft"}) {
            Engine engine(InputMethod::Telex);
            engine.SetCorrectionLevel(level);
            type_string(engine, word);
            assert_eq(engine.GetDisplayString(), std::wstring(word),
                      "English stays as typed: " + to_utf8(word));
        }
    }
    for (const wchar_t* impossible : {L"chaín", L"sưim", L"baỏn", L"nôĩm", L"chảt",
                                      L"hủt", L"ảch", L"dàt", L"thìch"}) {
        assert_true(rules::ValidateVietnameseSyllable(impossible) ==
                        rules::SyllableValidity::Invalid,
                    "Not a syllable, not even half typed: " + to_utf8(impossible));
    }
    // The u of qu and the i of gi still take the final their vowel does, and
    // a stop final under sắc or nặng, or still waiting for its tone, is fine.
    for (const auto& [keys, expected] : std::initializer_list<std::pair<const wchar_t*, const wchar_t*>>{
             {L"quanh", L"quanh"}, {L"quaans", L"quấn"}, {L"giansg", L"giáng"},
             {L"gianhf", L"giành"}, {L"khuyeens", L"khuyến"}, {L"chats", L"chát"},
             {L"hocj", L"học"}, {L"tuana", L"tuân"}, {L"nguoiwf", L"người"},
             {L"tieengs", L"tiếng"}}) {
        Engine engine(InputMethod::Telex);
        type_string(engine, keys);
        assert_eq(engine.GetDisplayString(), std::wstring(expected),
                  "Vietnamese still typed: " + to_utf8(keys));
    }
    assert_true(rules::ValidateVietnameseSyllable(L"chat") ==
                    rules::SyllableValidity::ValidPrefix,
                "chat is chát or chạt on the way");
    {
        // The tone of nỗi moved to the i once an m followed; the Backspace that
        // took the m away then kept it there.
        Engine engine(InputMethod::Telex);
        type_string(engine, L"nooixm");
        engine.BackspaceDisplayChar();
        assert_eq(engine.GetDisplayString(), std::wstring(L"nỗi"),
                  "nooixm less its m is nỗi");
    }

    // L3: in Telex oo is ô, so the oo of xoong is typed - and rebuilt - with
    // a third o. VNI is not affected.
    assert_eq(rules::ReconstructRawKeys(L"xoong", InputMethod::Telex), std::wstring(L"xooong"),
              "xoong is xooong in Telex");
    assert_eq(rules::ReconstructRawKeys(L"khoòng", InputMethod::Telex), std::wstring(L"khooongf"),
              "khoòng is khooongf in Telex");
    assert_eq(rules::ReconstructRawKeys(L"XOONG", InputMethod::SimpleTelex), std::wstring(L"XOOONG"),
              "and in capitals, and in Simple Telex");
    assert_eq(rules::ReconstructRawKeys(L"đoòng", InputMethod::Telex), std::wstring(L"ddooongf"),
              "đ beside an oo is typed where it stands");
    assert_eq(rules::ReconstructRawKeys(L"đồng", InputMethod::Telex), std::wstring(L"dongdof"),
              "other words with đ keep their keys");
    assert_eq(rules::ReconstructRawKeys(L"xoong", InputMethod::VNI), std::wstring(L"xoong"),
              "VNI needs no third o");
    assert_eq(rules::ReconstructTelexKeysMarksInPlace(L"khoòng"), std::wstring(L"khooongf"),
              "marks in place: khoòng");
    // khoòng less its g, then g again, came back khồng.
    for (const auto& [keys, last_letter] : std::initializer_list<std::pair<const wchar_t*, wchar_t>>{
             {L"khooongf", L'g'}, {L"booongj", L'g'}, {L"cooocs", L'c'}}) {
        Engine engine(InputMethod::Telex);
        type_string(engine, keys);
        const std::wstring shown = engine.GetDisplayString();
        engine.BackspaceDisplayChar();
        engine.ProcessKey(last_letter);
        assert_eq(engine.GetDisplayString(), shown,
                  "Backspace and the last letter again give back " + to_utf8(shown));
    }

    // A d typed late for đ stopped at the given-back oo: "dooongdf" was
    // doòngd, so đoòng could only be typed with its dd first. It crosses an
    // oo now when what it makes has its final typed, and only then: the
    // doubled vowels of deed and doodle were given back to type the English.
    for (const auto& [keys, expected] : std::initializer_list<std::pair<const wchar_t*, const wchar_t*>>{
             {L"dooongdf", L"đoòng"}, {L"dooongfd", L"đoòng"}, {L"DOOONGDF", L"ĐOÒNG"},
             {L"ddooongf", L"đoòng"}, {L"dooocsd", L"đoóc"},
             {L"deeed", L"deed"}, {L"dooodle", L"doodle"}, {L"daaad", L"daad"},
             {L"dongdf", L"đòng"}, {L"duowngdf", L"đường"}}) {
        Engine engine(InputMethod::Telex);
        type_string(engine, keys);
        assert_eq(engine.GetDisplayString(), std::wstring(expected),
                  "A late d and given-back vowels: " + to_utf8(keys));
    }

    // L4: the dictionary keeps oe in the new style only. khóe and khỏe sat
    // beside khoé and khoẻ, and the pairs for sức khỏe went to the old one,
    // which the engine never produces.
    assert_true(speller::DictionaryIndexOf(L"khỏe") == speller::DictionaryIndexOf(L"khoẻ") &&
                    speller::DictionaryIndexOf(L"khóe") == speller::DictionaryIndexOf(L"khoé") &&
                    speller::DictionaryIndexOf(L"khoẻ") >= 0,
                "One entry for khoẻ, found by either spelling");
    for (const auto& [raw, expected] : std::initializer_list<std::pair<const wchar_t*, const wchar_t*>>{
             {L"suwcskhoer", L"sức khoẻ"}, {L"khoermanhj", L"khoẻ mạnh"}}) {
        auto candidate = speller::BuildAutoWordSegmentationCandidate(
            raw, raw, InputMethod::Telex, CorrectionLevel::Experimental);
        assert_eq(candidate ? candidate->text : std::wstring(L"(none)"), std::wstring(expected),
                  "Segmentation finds " + to_utf8(expected));
    }
}

// A doubled vowel of English is typed by pressing it a third time, which gives
// the circumflex back. What came after it was still read as Vietnamese - a w
// before it ư, a tone key after it a mark, a late d đ - so 418 of the 645
// English words with a doubled vowel could not be typed that way.
void test_given_back_vowels() {
    std::cout << "\nRunning test_given_back_vowels..." << std::endl;
    for (const auto& [keys, expected] : std::initializer_list<std::pair<const wchar_t*, const wchar_t*>>{
             {L"tweeet", L"tweet"}, {L"weeeks", L"weeks"}, {L"deeeds", L"deeds"},
             {L"dooodled", L"doodled"}, {L"booots", L"boots"}, {L"roooms", L"rooms"},
             {L"beeer", L"beer"}, {L"understoood", L"understood"}, {L"zooo", L"zoo"},
             {L"waterprooof", L"waterproof"}, {L"Tweeets", L"Tweets"},
             {L"deeed", L"deed"}, {L"dooodle", L"doodle"}, {L"tooo", L"too"},
             {L"teeen", L"teen"}, {L"meeekness", L"meekness"}, {L"woood", L"wood"},
             {L"keeeps", L"keeps"},
             // What is shown is what was typed: the s pressed again is an s.
             {L"keeepss", L"keepss"}}) {
        Engine engine(InputMethod::Telex);
        type_string(engine, keys);
        assert_eq(engine.GetDisplayString(), std::wstring(expected),
                  "Given-back vowel, English kept: " + to_utf8(keys));
    }
    // The oo of Vietnamese is closed by ng or c, and stays what it was.
    for (const auto& [keys, expected] : std::initializer_list<std::pair<const wchar_t*, const wchar_t*>>{
             {L"xooong", L"xoong"}, {L"xooongf", L"xoòng"}, {L"khooongf", L"khoòng"},
             {L"cooocs", L"coóc"}, {L"booong", L"boong"}, {L"dooongdf", L"đoòng"},
             {L"mooocj", L"moọc"}}) {
        Engine engine(InputMethod::Telex);
        type_string(engine, keys);
        assert_eq(engine.GetDisplayString(), std::wstring(expected),
                  "Given-back vowel, Vietnamese oo kept: " + to_utf8(keys));
    }
    using rules::SyllableValidity;
    assert_true(rules::ValidateVietnameseSyllable(L"boót") == SyllableValidity::Invalid &&
                    rules::ValidateVietnameseSyllable(L"roóm") == SyllableValidity::Invalid &&
                    rules::ValidateVietnameseSyllable(L"bóo") == SyllableValidity::Invalid,
                "oo takes no final but ng or c, and no mark without one");
    assert_true(rules::ValidateVietnameseSyllable(L"xoo") == SyllableValidity::ValidPrefix &&
                    rules::ValidateVietnameseSyllable(L"xoon") == SyllableValidity::ValidPrefix &&
                    rules::ValidateVietnameseSyllable(L"xoong") == SyllableValidity::Valid &&
                    rules::ValidateVietnameseSyllable(L"coóc") == SyllableValidity::Valid,
                "xoo and xoon are on their way to xoong");
    {
        // The word is committed as shown.
        Engine engine(InputMethod::Telex);
        type_string(engine, L"deeeds");
        const std::wstring raw = engine.GetRawString();
        const std::wstring shown = engine.GetDisplayString();
        const std::wstring pre = engine.GetPreCorrectionDisplayString();
        const auto decision = DecideCommitTransform({raw, shown, InputMethod::Telex,
            CorrectionLevel::Normal, L' ', false, false, false, false, 0, L"", false, pre,
            true, engine.KeepsTypedSpelling()});
        assert_eq(decision.text, std::wstring(L"deeds"), "deeeds commits as deeds");
        assert_eq(pre, std::wstring(L"deeds"), "and reads deeds before correction too");
    }
}

// Review of 27/11, the quick ones: L2b, L5, L6, L7, the length gate, and
// raw keys that outgrow their buffer.
void test_review_quick_fixes() {
    std::cout << "\nRunning test_review_quick_fixes..." << std::endl;
    const auto commit = [](Engine& engine, EnglishProtectionLevel protection,
                           bool smart_context) {
        const std::wstring raw = engine.GetRawString();
        const std::wstring shown = engine.GetDisplayString();
        const std::wstring pre = engine.GetPreCorrectionDisplayString();
        return DecideCommitTransform({raw, shown, InputMethod::Telex,
            engine.GetCorrectionLevel(), L' ', false, false, false, false, 0, L"", false,
            pre, true, engine.KeepsTypedSpelling(), protection, smart_context}).text;
    };

    // L2b: the commit takes the user's English protection. Off, a doubled
    // key is repaired at the Space as it is while typing; Balanced, the
    // English word stays.
    for (const wchar_t* word : {L"vii", L"inn"}) {
        Engine off(InputMethod::Telex);
        off.SetEnglishProtectionLevel(EnglishProtectionLevel::Off);
        type_string(off, word);
        const std::wstring expected(word, std::wcslen(word) - 1);
        assert_eq(commit(off, EnglishProtectionLevel::Off, true), expected,
                  "Protection Off: " + to_utf8(word) + " is repaired at commit");
        Engine balanced(InputMethod::Telex);
        type_string(balanced, word);
        assert_eq(commit(balanced, EnglishProtectionLevel::Balanced, true), std::wstring(word),
                  "Protection Balanced: " + to_utf8(word) + " stays");
    }
    assert_true(IsNarrowSegmentationProtectedToken(L"toan@", true, EnglishProtectionLevel::Balanced) &&
                    !IsNarrowSegmentationProtectedToken(L"toan@", false, EnglishProtectionLevel::Balanced),
                "Smart context off: an address-like token is no longer held back");
    assert_true(!IsNarrowSegmentationProtectedToken(L"inn", true, EnglishProtectionLevel::Off),
                "Protection Off: an English word is no longer held back");

    // L5: a word the display gives back as its keys is its keys before
    // correction too.
    for (const wchar_t* word : {L"render", L"ladder"}) {
        Engine engine(InputMethod::Telex);
        type_string(engine, word);
        assert_eq(engine.GetPreCorrectionDisplayString(), std::wstring(word),
                  "Before correction, as shown: " + to_utf8(word));
    }
    {
        Engine engine(InputMethod::Telex);
        type_string(engine, L"vieetj");
        assert_eq(engine.GetPreCorrectionDisplayString(), std::wstring(L"việt"),
                  "A Vietnamese word is still the word before correction");
    }

    // L6: a setting changed with a word in flight reads the word again.
    {
        Engine engine(InputMethod::Telex);
        type_string(engine, L"thanhtam");
        engine.SetFreeTyping(true);
        Engine fresh(InputMethod::Telex);
        fresh.SetFreeTyping(true);
        type_string(fresh, L"thanhtam");
        assert_eq(engine.GetDisplayString(), fresh.GetDisplayString(),
                  "Free typing turned on mid-word reads the word as free typing does");
        engine.SetFreeTyping(false);
        Engine plain(InputMethod::Telex);
        type_string(plain, L"thanhtam");
        assert_eq(engine.GetDisplayString(), plain.GetDisplayString(),
                  "and turned off again, as plain typing does");
    }

    // L7: only the ASCII alphabet and đ are a word's letters, besides its vowels.
    for (wchar_t foreign : {L'ü', L'ñ', L'ж', L'中'}) {
        assert_true(!rules::IsConsonant(foreign) && !rules::IsWordChar(foreign),
                    "Not a letter of a word typed here: " + to_utf8(std::wstring(1, foreign)));
    }
    for (wchar_t own : {L'b', L'Z', L'đ', L'Đ', L'é', L'ư'}) {
        assert_true(rules::IsWordChar(own),
                    "A letter of a word typed here: " + to_utf8(std::wstring(1, own)));
    }

    // The gate: a long run of keys over a short word is not corrected.
    {
        std::wstring raw = L"a";
        while (raw.size() < 60) raw += L"sf";
        const auto res = speller::CorrectWordEx(L"á", raw, CorrectionLevel::Experimental, InputMethod::Telex);
        assert_true(!res.changed, "Sixty keys for one letter are not a word to repair");
    }

    // Raw keys past their reserve keep growing, and show as typed.
    {
        Engine engine(InputMethod::Telex);
        std::wstring keys;
        for (int i = 0; i < 300; ++i) keys.push_back(L"bcdfghklmnpqrtv"[i % 15]);
        type_string(engine, keys);
        assert_eq(engine.GetRawString(), keys, "300 keys are all kept");
        assert_eq(engine.GetDisplayString(), keys, "and shown as typed");
    }
}

// Free typing: a tone already placed is not re-marked by the first letter of
// the next syllable; a syllable is read from at most kMaxSyllableKeys keys at
// a time; and what the engine keeps between keys about the run gives what a
// fresh engine typing the same keys gives.
void test_free_typing_split_and_caches() {
    std::cout << "\nRunning test_free_typing_split_and_caches..." << std::endl;

    const auto free_shown = [](InputMethod method, std::wstring_view keys,
                               CorrectionLevel level) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        engine.SetFreeTyping(true);
        for (const wchar_t key : keys) {
            engine.ProcessKey(key);
            (void)engine.GetDisplayString();
        }
        return engine.GetDisplayString();
    };
    for (const CorrectionLevel level :
         {CorrectionLevel::Normal, CorrectionLevel::Advanced}) {
        const auto t = [&](std::wstring_view keys) {
            return free_shown(InputMethod::Telex, keys, level);
        };
        assert_eq(t(L"hocjsinh"), L"họcsinh", "free: hocjsinh is họcsinh, not hócinh");
        assert_eq(t(L"hocjs"), L"họcs", "free: the s after học is the next letter");
        assert_eq(t(L"lichjsuwr"), L"lịchsử", "free: lichjsuwr is lịchsử, not líchử");
        assert_eq(t(L"taojra"), L"tạora", "free: taojra is tạora, not tảoa");
        assert_eq(t(L"ngoaifra"), L"ngoàira", "free: ngoaifra is ngoàira");
        assert_eq(t(L"thijxax"), L"thịxã", "free: thijxax is thịxã");
        assert_eq(t(L"NguyeexnSang"), L"NguyễnSang", "free: NguyeexnSang is NguyễnSang");
        // The first tone of a syllable still arrives as a tone.
        assert_eq(t(L"hocs"), L"hóc", "free: hocs is hóc");
        assert_eq(t(L"hoangf"), L"hoàng", "free: hoangf is hoàng");
        // A VNI tone key is a digit and opens no syllable: it may still re-mark.
        assert_eq(free_shown(InputMethod::VNI, L"hoc5sinh", level), L"họcsinh",
                  "free: VNI hoc5sinh is họcsinh");
        assert_eq(free_shown(InputMethod::VNI, L"ban51", level), L"bán",
                  "free: VNI ban51 still re-marks bạn as bán");
    }
    // Outside free typing a second tone key replaces the first, as before.
    {
        Engine engine(InputMethod::Telex);
        type_string(engine, L"hocjs");
        assert_eq(engine.GetDisplayString(), L"hóc", "hocjs outside free typing is hóc");
    }

    // A run that is no syllable is read whole once, not once per key.
    {
        std::wstring raw = L"f";
        while (raw.size() < 120) raw += L"bcdghklmnpqrtv";
        raw.resize(120);
        size_t calls = 0;
        size_t longest_before_last = 0;
        size_t last_length = 0;
        const free_typing::Composition composition =
            free_typing::Compose(raw, [&](const std::wstring& keys) {
                ++calls;
                longest_before_last = (std::max)(longest_before_last, last_length);
                last_length = keys.length();
                return keys;
            });
        assert_eq(composition.text, raw, "free: a run that is no syllable keeps every key");
        assert_true(composition.raw_segments.size() == 1, "free: and is one piece");
        assert_true(calls <= raw.size() + 1, "free: one reading per key at most");
        assert_true(longest_before_last <= free_typing::kMaxSyllableKeys,
                    "free: no reading but the last is longer than a syllable");
        assert_true(last_length == raw.size(), "free: the last reads it whole");
    }
    // A syllable that reads as Vietnamese however long it grows is closed.
    {
        const std::wstring raw(100, L'b');
        size_t longest = 0;
        const free_typing::Composition composition =
            free_typing::Compose(raw, [&](const std::wstring& keys) {
                longest = (std::max)(longest, keys.length());
                return std::wstring(L"a");
            });
        size_t total = 0;
        bool all_short = true;
        for (const std::wstring& segment : composition.raw_segments) {
            total += segment.length();
            all_short = all_short && segment.length() <= free_typing::kMaxSyllableKeys;
        }
        assert_true(total == raw.size(), "free: the pieces hold every key");
        assert_true(all_short, "free: no piece holds more keys than a syllable");
        assert_true(longest <= free_typing::kMaxSyllableKeys,
                    "free: nothing longer than a syllable is read");
    }

    // The run's shape and the escape found for one key are kept for the next:
    // after every key, and after a setting changes mid-word, the engine gives
    // what a fresh one typing the same keys gives.
    struct Setup {
        InputMethod method;
        bool free_typing;
        bool quick_telex;
        CorrectionLevel level;
    };
    const auto make = [](const Setup& s) {
        Engine engine(s.method);
        engine.SetCorrectionLevel(s.level);
        engine.SetFreeTyping(s.free_typing);
        engine.SetQuickTelex(s.quick_telex);
        return engine;
    };
    const auto describe = [](const Setup& s, std::wstring_view keys) {
        return std::string(s.method == InputMethod::VNI ? "VNI " : "Telex ") +
               (s.free_typing ? "free " : "") + (s.quick_telex ? "quick " : "") +
               to_utf8(std::wstring(keys));
    };
    const Setup setups[] = {
        {InputMethod::Telex, true, false, CorrectionLevel::Advanced},
        {InputMethod::Telex, true, true, CorrectionLevel::Normal},
        {InputMethod::Telex, false, false, CorrectionLevel::Normal},
        {InputMethod::Telex, false, true, CorrectionLevel::Advanced},
        {InputMethod::VNI, true, false, CorrectionLevel::Advanced},
        {InputMethod::VNI, false, false, CorrectionLevel::Normal},
    };
    const wchar_t* scripts[] = {
        L"teslas", L"keeepss", L"hocsss", L"NguyeenxVawnAnn", L"ttooiss",
        L"xooongf", L"dooodled", L"taojrass", L"ban511", L"hocjsinhss",
        L"thequickbrownfoxjumpsoverthelazydogandkeepsrunning",
        L"phaansoosdanhsachs", L"phaanssoosdduwara",
    };
    for (const Setup& setup : setups) {
        for (const wchar_t* script : scripts) {
            const std::wstring keys(script);
            Engine live = make(setup);
            bool same = true;
            for (size_t i = 0; i < keys.size() && same; ++i) {
                live.ProcessKey(keys[i]);
                const std::wstring shown = live.GetDisplayString();
                const std::wstring pre = live.GetPreCorrectionDisplayString();
                const bool keeps = live.KeepsTypedSpelling();
                Engine fresh = make(setup);
                for (size_t k = 0; k <= i; ++k) fresh.ProcessKey(keys[k]);
                same = fresh.GetDisplayString() == shown &&
                       fresh.GetPreCorrectionDisplayString() == pre &&
                       fresh.KeepsTypedSpelling() == keeps;
            }
            assert_true(same, "kept between keys, as fresh: " + describe(setup, keys));

            // Settings changed with the word in flight, its caches filled.
            Setup toggled = setup;
            toggled.free_typing = !setup.free_typing;
            live.SetFreeTyping(toggled.free_typing);
            Engine fresh = make(toggled);
            type_string(fresh, keys);
            assert_eq(live.GetDisplayString(), fresh.GetDisplayString(),
                      "free typing switched mid-word, as fresh: " + describe(setup, keys));
            assert_true(live.KeepsTypedSpelling() == fresh.KeepsTypedSpelling(),
                        "and keeps the spelling as fresh: " + describe(setup, keys));
            toggled.method = setup.method == InputMethod::VNI ? InputMethod::Telex
                                                               : InputMethod::VNI;
            live.SetInputMethod(toggled.method);
            Engine other = make(toggled);
            type_string(other, keys);
            assert_eq(live.GetDisplayString(), other.GetDisplayString(),
                      "method switched mid-word, as fresh: " + describe(setup, keys));
        }
    }
}

void test_free_typing_tone_key_or_onset() {
    std::cout << "\nRunning test_free_typing_tone_key_or_onset..." << std::endl;

    const auto make = [](InputMethod method, CorrectionLevel level, bool free_typing) {
        Engine engine(method);
        engine.SetCorrectionLevel(level);
        engine.SetEnglishProtectionLevel(EnglishProtectionLevel::Balanced);
        engine.SetSmartContextProtection(true);
        engine.SetFreeTyping(free_typing);
        return engine;
    };
    for (const CorrectionLevel level :
         {CorrectionLevel::Normal, CorrectionLevel::Advanced}) {
        const auto t = [&](std::wstring_view keys) {
            Engine engine = make(InputMethod::Telex, level, true);
            for (const wchar_t key : keys) {
                engine.ProcessKey(key);
                (void)engine.GetDisplayString();
            }
            return engine.GetDisplayString();
        };
        // The tone key is the next syllable's first letter where the language
        // has that pair and not the one with the tone.
        assert_eq(t(L"phaansoos"), L"phânsố", "free: phaansoos is phânsố, not phấnố");
        assert_eq(t(L"daansoos"), L"dânsố", "free: daansoos is dânsố");
        assert_eq(t(L"danhsachs"), L"danhsách", "free: danhsachs is danhsách");
        assert_eq(t(L"lieenxoo"), L"liênxô", "free: lieenxoo is liênxô");
        assert_eq(t(L"quaansuwj"), L"quânsự", "free: quaansuwj is quânsự");
        assert_eq(t(L"dduwara"), L"đưara", "free: dduwara is đưara");
        assert_eq(t(L"trongsoos"), L"trongsố", "free: trongsoos is trongsố");
        // And is taken while the second syllable is still being typed.
        assert_eq(t(L"phaanso"), L"phânso", "free: phaanso is already phânso");
        assert_eq(t(L"phaansoo"), L"phânsô", "free: phaansoo is phânsô");
        // The tone stays where the language has the pair with it.
        assert_eq(t(L"tuaansanh"), L"tuấnanh", "free: tuaansanh stays tuấnanh");
        assert_eq(t(L"camrown"), L"cảmơn", "free: camrown stays cảmơn");
        assert_eq(t(L"baatsan"), L"bấtan", "free: baatsan stays bấtan");
        assert_eq(t(L"phaans"), L"phấn", "free: a tone key with nothing after it is a tone");
        // A tone key typed twice keeps the tone and begins the next syllable.
        assert_eq(t(L"phaanssoos"), L"phấnsố", "free: phaanssoos keeps phấn");
        assert_eq(t(L"mowrroongj"), L"mởrộng", "free: mowrroongj is mởrộng");
        assert_eq(t(L"xayrra"), L"xảyra", "free: xayrra is xảyra");
        // VNI's tone keys are digits, which begin no syllable.
        Engine vni = make(InputMethod::VNI, level, true);
        type_string(vni, L"pha6n1o61");
        assert_eq(vni.GetDisplayString(), L"phấnố", "free: VNI keeps the tone it was given");

        // A Backspace comes back to the reading it left.
        Engine back = make(InputMethod::Telex, level, true);
        type_string(back, L"phaansoos");
        back.Backspace();
        assert_eq(back.GetDisplayString(), L"phânsô", "free: Backspace on phânsố is phânsô");
        back.Backspace();
        assert_eq(back.GetDisplayString(), L"phânso", "free: and then phânso");
    }
    // Outside free typing nothing is split, so nothing moves.
    {
        Engine engine = make(InputMethod::Telex, CorrectionLevel::Normal, false);
        type_string(engine, L"lieenxoo");
        assert_eq(engine.GetDisplayString(), L"liễnô", "lieenxoo outside free typing is as before");
    }

    // The pair lookup: what the second syllable can still grow into.
    assert_true(speller::HasVietnameseBigramGrowingInto(L"phân", L"số"),
                "pair: phân số is recorded");
    assert_true(speller::HasVietnameseBigramGrowingInto(L"phân", L"so"),
                "pair: so can still become số");
    assert_true(speller::HasVietnameseBigramGrowingInto(L"phân", L"s"),
                "pair: and so can s");
    assert_true(speller::HasVietnameseBigramGrowingInto(L"Phân", L"Số"),
                "pair: either half in any case");
    assert_true(speller::HasVietnameseBigramGrowingInto(L"tuấn", L"a"),
                "pair: a can still become anh");
    assert_true(!speller::HasVietnameseBigramGrowingInto(L"phấn", L"ố"),
                "pair: phấn ố is not recorded");
    assert_true(!speller::HasVietnameseBigramGrowingInto(L"phân", L"sá"),
                "pair: a tone typed is the syllable's");
    assert_true(!speller::HasVietnameseBigramGrowingInto(L"phân", L"sốx"),
                "pair: a letter typed is the syllable's");
    assert_true(!speller::HasVietnameseBigramGrowingInto(L"phân", L""),
                "pair: nothing typed grows into nothing");
    assert_true(!speller::HasVietnameseBigramGrowingInto(L"qwz", L"a"),
                "pair: a first half that is no syllable has no pairs");

    // Compose moves the key only when told the pair; without a table the split
    // is as before.
    {
        const free_typing::SyllableProcessor plain = [](const std::wstring& keys) {
            // s after a vowel is an acute on it, as in Telex; nothing else.
            std::wstring text;
            for (const wchar_t key : keys) {
                if (key == L's' && !text.empty() && text.back() == L'a') {
                    text.back() = L'á';
                } else {
                    text.push_back(key);
                }
            }
            return text;
        };
        const free_typing::Composition alone = free_typing::Compose(L"tasan", plain);
        const free_typing::Composition told = free_typing::Compose(
            L"tasan", plain, [](const std::wstring& first, const std::wstring& second) {
                return first == L"ta" && second.rfind(L"s", 0) == 0;
            });
        const free_typing::Composition refused = free_typing::Compose(
            L"tasan", plain,
            [](const std::wstring&, const std::wstring&) { return true; });
        assert_true(alone.raw_segments.size() == 2 && alone.raw_segments[0] == L"tas",
                    "compose: without a table the tone key stays");
        assert_eq(alone.text, L"táan", "compose: and the text is the split's");
        assert_true(told.raw_segments.size() == 2 && told.raw_segments[0] == L"ta" &&
                        told.raw_segments[1] == L"san",
                    "compose: a recorded pair takes the key");
        assert_eq(told.text, L"tasan", "compose: and the text follows it");
        assert_true(refused.raw_segments[0] == L"tas",
                    "compose: not when the split's own pair is recorded too");
    }
}

void test_letter_tables_and_long_runs() {
    std::cout << "\nRunning test_letter_tables_and_long_runs..." << std::endl;

    // GetVowelData and ToLower read flat tables made from their switches; the
    // answers are the switches'.
    rules::VowelData vowel{};
    assert_true(rules::GetVowelData(L'ự', vowel) && vowel.base == L'u' &&
                    vowel.raw == L'ư' && vowel.tone == ToneMark::Dot &&
                    !vowel.is_upper,
                "tables: ự is u, ư, dot, small");
    assert_true(rules::GetVowelData(L'Ấ', vowel) && vowel.base == L'a' &&
                    vowel.raw == L'â' && vowel.tone == ToneMark::Sacute &&
                    vowel.is_upper,
                "tables: Ấ is a, â, acute, capital");
    assert_true(rules::GetVowelData(L'Y', vowel) && vowel.base == L'y' && vowel.is_upper,
                "tables: Y is a vowel");
    assert_true(!rules::GetVowelData(L'b', vowel), "tables: b is no vowel");
    assert_true(!rules::GetVowelData(L'đ', vowel), "tables: đ is no vowel");
    assert_true(!rules::GetVowelData(L'ü', vowel), "tables: ü is no Vietnamese vowel");
    assert_true(!rules::GetVowelData(L'中', vowel), "tables: 中, outside both ranges");
    assert_true(rules::ToLower(L'Ấ') == L'ấ', "tables: Ấ lowers to ấ");
    assert_true(rules::ToLower(L'Đ') == L'đ', "tables: Đ lowers to đ");
    assert_true(rules::ToLower(L'Q') == L'q', "tables: Q lowers to q");
    assert_true(rules::ToLower(L'Ü') == L'Ü', "tables: Ü is left as it is");
    assert_true(rules::ToLower(L'Ж') == L'Ж', "tables: Ж, outside both ranges");
    // Every capital in the two ranges lowers to the letter that raises back to it.
    bool round_trips = true;
    for (wchar_t c = 0; c < 0x1F00 && round_trips; ++c) {
        const wchar_t lower = rules::ToLower(c);
        round_trips = lower == c || rules::ToUpper(lower) == c;
    }
    assert_true(round_trips, "tables: ToLower and ToUpper agree over both ranges");

    // A run with more letters than the word buffer keeps inside itself moves
    // to the heap and reads as before: what it shows is what a run of the
    // same keys built a key at a time shows.
    for (const bool free_typing : {false, true}) {
        Engine engine(InputMethod::Telex);
        engine.SetFreeTyping(free_typing);
        std::wstring keys;
        while (keys.size() < 90) keys += L"thanhphoohoof";
        keys.resize(90);
        type_string(engine, keys);
        const std::wstring shown = engine.GetDisplayString();
        assert_true(!shown.empty(), "long run: something is shown");
        Engine again(InputMethod::Telex);
        again.SetFreeTyping(free_typing);
        for (const wchar_t key : keys) {
            again.ProcessKey(key);
            (void)again.GetDisplayString();
        }
        assert_eq(again.GetDisplayString(), shown,
                  std::string("long run, read key by key, as at once") +
                      (free_typing ? " (free typing)" : ""));
        // And taken back a letter at a time, the keys cut down in one probe.
        std::wstring previous = shown;
        bool shrinks = true;
        for (int i = 0; i < 5 && shrinks; ++i) {
            engine.BackspaceDisplayChar();
            const std::wstring now = engine.GetDisplayString();
            shrinks = now.size() < previous.size();
            previous = now;
        }
        assert_true(shrinks, std::string("long run: each Backspace takes a letter") +
                                 (free_typing ? " (free typing)" : ""));
    }
}

void test_commit_tone_style_and_underscore() {
    std::cout << "\nRunning test_commit_tone_style_and_underscore..." << std::endl;

    // Fuzzy Input reads the tokens in the new tone style whatever the screen
    // has, so the old style gets the same repairs, restyled.
    const auto commit = [](bool new_style, std::wstring_view previous,
                           std::wstring_view keys) {
        Engine engine(InputMethod::Telex);
        engine.SetNewStyleTonePlacement(new_style);
        type_string(engine, keys);
        const std::wstring raw = engine.GetRawString();
        const std::wstring shown = engine.GetDisplayString();
        const std::wstring pre = engine.GetPreCorrectionDisplayString();
        CommitTransformRequest request;
        request.raw_token = raw;
        request.display_token = shown;
        request.method = InputMethod::Telex;
        request.correction_level = engine.GetCorrectionLevel();
        request.delimiter = L' ';
        request.enable_fuzzy_input = true;
        request.fuzzy_input_flags = kAllFuzzyInputFlags;
        request.previous_token = previous;
        request.allow_previous_token_rewrite = true;
        request.pre_speller_token = pre;
        request.new_style_tone_placement = new_style;
        request.keeps_typed_spelling = engine.KeepsTypedSpelling();
        return DecideCommitTransform(request);
    };
    {
        const CommitTransformDecision fresh = commit(true, L"soá", L"kys");
        const CommitTransformDecision old = commit(false, L"sóa", L"kys");
        assert_eq(fresh.text, L"xoá ký", "fuzzy, new style: soá ký is xoá ký");
        assert_eq(old.text, L"xóa ký", "fuzzy, old style: sóa ký is xóa ký");
        assert_true(old.RequiresRewrite() &&
                        old.rewrite_scope == CommitRewriteScope::PreviousAndCurrent,
                    "fuzzy, old style: both words are rewritten");
        assert_eq(old.undo_text, L"sóa ký", "fuzzy, old style: undo gives back what was on screen");
    }
    {
        const CommitTransformDecision old = commit(false, L"ũy", L"ban");
        assert_eq(old.text, L"ủy ban", "fuzzy, old style: ũy ban is ủy ban");
    }
    {
        const CommitTransformDecision fresh = commit(true, L"thuỵ", L"xix");
        const CommitTransformDecision old = commit(false, L"thụy", L"xix");
        assert_eq(fresh.text, L"sĩ", "fuzzy, new style: thuỵ xĩ puts right the second word");
        assert_eq(old.text, L"sĩ", "fuzzy, old style: thụy xĩ puts right the second word");
        assert_true(old.rewrite_scope == CommitRewriteScope::CurrentToken,
                    "fuzzy, old style: and leaves thụy alone");
    }

    // The underscore setting reaches the commit's protection, as it reaches
    // typing's.
    assert_true(IsNarrowSegmentationProtectedToken(L"user_name"),
                "underscore: user_name is code by default");
    assert_true(!IsNarrowSegmentationProtectedToken(
                    L"user_name", true, EnglishProtectionLevel::Balanced, true),
                "underscore: not when underscores separate words");
    assert_true(IsNarrowSegmentationProtectedToken(
                    L"userName", true, EnglishProtectionLevel::Balanced, true),
                "underscore: camelCase is code either way");
    {
        CommitTransformRequest request;
        assert_true(!request.underscore_starts_new_word,
                    "underscore: a request starts with the setting off");
    }
}

int main() {
    test_tray_input_mode_transport();
    SetConsoleOutputCP(CP_UTF8);
    std::cout << "========================================" << std::endl;
    std::cout << "   RUNNING CORE VIETNAMESE ENGINE TESTS " << std::endl;
    std::cout << "========================================" << std::endl;

    test_redundant_horn_key_dropping_for_uy();
    test_stale_modifier_override_correction();
    test_realtime_modifier_tone_before_vowel();
    test_standalone_w_is_u_horn();
    test_browser_url_native_reconversion_policy();
    test_key_translation_without_state_mutation();
    test_telex_tones();
    test_telex_modifications();
    test_vni();
    test_backspace_undo();
    test_telex_escapes();
    test_english_bypass();
    test_speller_corrections();
    test_reconversion_helpers();
    test_golden_corpus();
    test_reconversion_ad_hoc_corpus();
    test_reconversion_second_press();
    test_excel_formula_context();
    test_reconstruct_roundtrip_corpus();
    test_app_blocklist_config_helpers();
    test_release_update_check();
    test_reset_app_methods_to_global();
    test_scintilla_utf8_offsets();
    test_tray_glyphs();
    test_app_profile_forward_compatibility();
    test_legacy_app_profile_value_removal();
    test_app_input_profile_helpers();
    test_per_app_runtime_and_tray_policy();
    test_hotkey_toggle_state();
    test_global_hotkey_state();
    test_shorthand_config_helpers();
    test_dynamic_shorthand_templates();
    test_shorthand_reload_policy();
    test_correction_level_config_mapping();
    test_smart_context_protection();
    test_engine_secure_clear();
    test_word_direct_inline_casing_sync();
    test_word_direct_inline_edit_session_recovery();
    test_composition_length_guard();
    test_composition_overflow_backspace_recovery();
    test_reconversion_length_guard();
    test_stress_and_latency();
    test_reconversion_span_latency();
    test_long_token_guard_latency();
    test_long_reconversion_candidate_latency();
    test_esc_restore_capture_predicate();
    test_commit_undo_backspace_restore_gate_and_boundary_spans();
    test_secure_clear_commit_undo_entry();
    test_commit_transform_caret_policy();
    test_auto_capitalize_typed_context();
    test_excel_cell_start_accounting();
    test_excel_host_types_first_char();
    test_direct_apps_list_round_trip();
    test_dialog_vertical_fit_policy();
    test_smart_undo_metadata_gate_and_transaction();
    test_direct_inline_restore_span_verification();
    test_engine_correction_level_runtime();
    test_vietnamese_syllable_validity();
    test_speller_ex_candidates();
    test_advanced_correction_candidates();
    test_advanced_negative_cases();
    test_tone_placement_style();
    test_reach_back_and_closed_diphthongs();
    test_reconversion_caret_at_word_end();
    test_reconversion_caret_inside_word();
    test_auto_word_segmentation_candidates();
    test_auto_word_segmentation_commit_decision();
    test_fuzzy_input_decisions();
    test_fuzzy_commit_integration_policy();
    test_damerau_levenshtein_experimental();
    test_english_word_protection();
    test_bounced_and_transposed_keys();
    test_correction_corpus_invariants();
    test_password_context_policy();
    test_fake_backspace_and_coreldraw_compatibility();
    test_half_typed_codas();
    test_um_interjection();
    test_shorthand_typed_casing();
    test_typo_backspace_retype();
    test_reopened_word_keeps_spelling();
    test_given_back_keys();
    test_backspace_shows_the_word_less_one();
    test_slip_repair_leaves_english_alone();
    test_qu_gi_onsets();
    test_free_typing_backspace_and_names();
    test_unmarked_typing_is_left_alone();
    test_backspace_takes_back_a_key_read_as_mark();
    test_injected_input_refused();
    test_host_boundary_in_flight();
    test_logged_keys_do_not_spell_text();
    test_half_sent_keystroke_counts();
    test_refused_inline_edit_hands_key_on();
    test_key_held_for_commit_replay();
    test_delayed_key_checks_its_target();
    test_uia_object_given_back();
    test_vni_digit_without_word();
    test_append_only_reconversion();
    test_closed_rhymes_oo_and_khoe();
    test_given_back_vowels();
    test_review_quick_fixes();
    test_free_typing_split_and_caches();
    test_free_typing_tone_key_or_onset();
    test_letter_tables_and_long_runs();
    test_commit_tone_style_and_underscore();
    test_engine_leaves_no_keys_behind();
    vn_ime::tests::RunAutomaticProfileRestoreTests(assert_true);
    vn_ime::tests::RunTrayConfigCacheTests(assert_true);

    std::cout << "\n========================================" << std::endl;
    std::cout << " TESTS SUMMARY: " << std::endl;
    std::cout << "   PASSED: " << g_tests_passed << std::endl;
    std::cout << "   FAILED: " << g_tests_failed << std::endl;
    std::cout << "========================================" << std::endl;

    return g_tests_failed > 0 ? 1 : 0;
}
