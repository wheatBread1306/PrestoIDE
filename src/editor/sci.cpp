#include "editor/sci.h"

#include <commctrl.h>
#include <ole2.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>

#include "core/text.h"
#include "editor/sci_impl.h"

#pragma warning(push, 0)
#include "ILexer.h"
#include "LexerModule.h"
#include "SciLexer.h"
#pragma warning(pop)

extern "C" int Scintilla_RegisterClasses(void* hInstance);

// Lexilla.cxx (全 lexer の一覧) を使わず、要るものだけを直接参照する (decisions.md D3)
extern const Lexilla::LexerModule lmCPP, lmCmake, lmJSON, lmMarkdown, lmPython, lmAsm, lmHTML, lmCss, lmProps;

namespace editor {

namespace {

namespace theme = ui::theme;

constexpr int kInlayHintStyle = 250;  // STYLE_LASTPREDEFINED (39) 以降、どの字句解析とも重ならない番号

constexpr const char* kCppKeywords =
    "alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t char32_t class co_await "
    "co_return co_yield compl concept const const_cast consteval constexpr constinit continue decltype default delete do double "
    "dynamic_cast else enum explicit export extern false final float for friend goto if import inline int long module mutable "
    "namespace new noexcept not not_eq nullptr operator or or_eq override private protected public register reinterpret_cast "
    "requires return short signed sizeof static static_assert static_cast struct switch template this thread_local throw true "
    "try typedef typeid typename union unsigned using virtual void volatile wchar_t while xor xor_eq";
constexpr const char* kPythonKeywords =
    "False None True and as assert async await break case class continue def del elif else except finally for from global if "
    "import in is lambda match nonlocal not or pass raise return try while with yield";
constexpr const char* kCmakeCommands =
    "add_compile_definitions add_compile_options add_custom_command add_custom_target add_definitions add_dependencies "
    "add_executable add_library add_link_options add_subdirectory add_test block break cmake_dependent_option "
    "cmake_minimum_required cmake_parse_arguments cmake_path cmake_policy configure_file continue else elseif enable_language "
    "enable_testing endblock endforeach endfunction endif endmacro endwhile execute_process export file find_file find_library "
    "find_package find_path find_program foreach function get_cmake_property get_directory_property get_filename_component "
    "get_property get_source_file_property get_target_property if include include_directories include_guard install "
    "link_directories link_libraries list macro mark_as_advanced math message option project return separate_arguments set "
    "set_directory_properties set_property set_source_files_properties set_target_properties set_tests_properties source_group "
    "string target_compile_definitions target_compile_features target_compile_options target_include_directories "
    "target_link_directories target_link_libraries target_link_options target_precompile_headers target_sources try_compile "
    "try_run unset while fetchcontent_declare fetchcontent_makeavailable";
// MSVC の x64 出力でよく出るもの。ここに無い命令は識別子の色になるだけ
constexpr const char* kAsmInstructions =
    "adc add and bsf bsr bswap bt btc btr bts call cdq cdqe cmova cmovae cmovb cmovbe cmove cmovg cmovge cmovl cmovle cmovne "
    "cmovns cmovs cmp cmpxchg cpuid cqo cwde dec div idiv imul inc int ja jae jb jbe je jg jge jl jle jmp jne jnp jns jo jp js "
    "lea leave lock lzcnt mov movabs movsx movsxd movzx mul neg nop not npad or pause pop popcnt push rep rdtsc ret rol ror sar "
    "sbb seta setae setb setbe sete setg setge setl setle setne setns sets shl shld shr shrd stosb stosd stosq movsb movsd movsq "
    "sub test tzcnt ud2 xadd xchg xor";
constexpr const char* kAsmExtended =
    "addpd addps addsd addss andnps andpd andps cmpps cmpss comisd comiss cvtdq2pd cvtdq2ps cvtsd2ss cvtsi2sd cvtsi2ss cvtss2sd "
    "cvttsd2si cvttss2si divpd divps divsd divss haddps maxps maxsd maxss minps minsd minss movapd movaps movd movdqa movdqu "
    "movhlps movhps movlhps movlps movmskps movq movss movupd movups mulpd mulps mulsd mulss orps paddd paddq pand pandn "
    "pcmpeqb pcmpeqd pmovmskb pmulld por pshufd psrldq pslld psrld psubd punpckldq punpcklqdq pxor shufps sqrtps sqrtsd sqrtss "
    "subpd subps subsd subss ucomisd ucomiss unpcklpd unpcklps xorpd xorps vaddpd vaddps vaddsd vaddss vbroadcastss "
    "vcvtsi2ss vdivps vdivss vextractf128 vfmadd132ss vfmadd213ps vfmadd213ss vfmadd231ps vfmadd231ss vinsertf128 vmovaps "
    "vmovd vmovdqa vmovdqu vmovss vmovsd vmovups vmulpd vmulps vmulsd vmulss vpaddd vpxor vshufps vsubps vsubss vxorps vzeroupper";
constexpr const char* kAsmRegisters =
    "rax rbx rcx rdx rsi rdi rbp rsp r8 r9 r10 r11 r12 r13 r14 r15 eax ebx ecx edx esi edi ebp esp r8d r9d r10d r11d r12d r13d "
    "r14d r15d ax bx cx dx si di bp sp r8w r9w r10w r11w r12w r13w r14w r15w al bl cl dl ah bh ch dh sil dil bpl spl r8b r9b "
    "r10b r11b r12b r13b r14b r15b xmm0 xmm1 xmm2 xmm3 xmm4 xmm5 xmm6 xmm7 xmm8 xmm9 xmm10 xmm11 xmm12 xmm13 xmm14 xmm15 ymm0 "
    "ymm1 ymm2 ymm3 ymm4 ymm5 ymm6 ymm7 ymm8 ymm9 ymm10 ymm11 ymm12 ymm13 ymm14 ymm15 rip cs ds es fs gs ss";
constexpr const char* kAsmDirectives = "align assume db dd dq dw end endp ends extrn include includelib proc public segment title";
constexpr const char* kAsmOperands = "byte dword flat mmword near offset oword ptr qword short tbyte word xmmword ymmword";
constexpr const char* kJsKeywords =
    "break case catch class const continue debugger default delete do else enum export extends false finally for function if import in "
    "instanceof new null return super switch this throw true try typeof var void while with yield let static await async of get set as "
    "from implements interface package private protected public type namespace declare abstract readonly keyof infer is satisfies undefined";
constexpr const char* kHtmlKeywords =
    "html head body div span a p ul ol li img script style link meta title header footer main nav section article aside button input form "
    "label select option textarea table tr td th thead tbody h1 h2 h3 h4 h5 h6 br hr pre code em strong slot template svg path class id "
    "href src alt type name value rel lang charset content width height style onclick for";

const std::string& codeFontName() {
    static const std::string name = [] {
        const HDC dc = GetDC(nullptr);
        LOGFONTW f{};
        f.lfCharSet = DEFAULT_CHARSET;
        wcscpy_s(f.lfFaceName, theme::codeFont);
        bool found = false;
        EnumFontFamiliesExW(
            dc, &f,
            [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int {
                *reinterpret_cast<bool*>(p) = true;
                return 0;
            },
            reinterpret_cast<LPARAM>(&found), 0);
        ReleaseDC(nullptr, dc);
        return found ? core::toUtf8(theme::codeFont) : std::string("Consolas");
    }();
    return name;
}

void fore(HWND h, std::initializer_list<int> styles, ui::Color c) {
    for (const int s : styles) sci(h, SCI_STYLESETFORE, static_cast<WPARAM>(s), static_cast<LPARAM>(c.ref()));
}
void bold(HWND h, std::initializer_list<int> styles) {
    for (const int s : styles) sci(h, SCI_STYLESETBOLD, static_cast<WPARAM>(s), 1);
}

LRESULT CALLBACK subclass(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    // 割り当ての無い Ctrl+英字で制御文字が入るのを防ぐ。Enter、Tab、Backspace は WM_KEYDOWN で処理済み
    if (msg == WM_CHAR && (w < 32 || w == 127)) return 0;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, subclass, id);
    return DefSubclassProc(h, msg, w, l);
}

}  // namespace

HWND createSci(HWND parent) {
    static const bool registered = Scintilla_RegisterClasses(GetModuleHandleW(nullptr)) != 0;
    if (!registered) return nullptr;
    const HWND h = CreateWindowExW(0, L"Scintilla", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL, 0, 0,
                                   0, 0, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!h) return nullptr;
    SetWindowSubclass(h, subclass, 1, 0);
    RevokeDragDrop(h);  // ファイルのドロップを、親のウィンドウで受けるため
    sci(h, SCI_SETDRAGDROPENABLED, 0);
    sci(h, SCI_SETCODEPAGE, SC_CP_UTF8);
    sci(h, SCI_SETTECHNOLOGY, SC_TECHNOLOGY_DEFAULT);
    sci(h, SCI_SETFONTQUALITY, SC_EFF_QUALITY_LCD_OPTIMIZED);
    sci(h, SCI_USEPOPUP, SC_POPUP_NEVER);
    sci(h, SCI_SETLAYOUTCACHE, SC_CACHE_PAGE);
    sci(h, SCI_SETSCROLLWIDTH, 1);
    sci(h, SCI_SETSCROLLWIDTHTRACKING, 1);
    sci(h, SCI_SETENDATLASTLINE, 0);
    for (WPARAM m = 0; m < 5; ++m) sci(h, SCI_SETMARGINWIDTHN, m, 0);
    sci(h, SCI_SETMARGINLEFT, 0, 4);
    sci(h, SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET, rgba(theme::caret));
    sci(h, SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_ADDITIONAL, rgba(theme::caret));
    sci(h, SCI_SETCARETWIDTH, 2);
    for (const int e : {SC_ELEMENT_SELECTION_BACK, SC_ELEMENT_SELECTION_ADDITIONAL_BACK, SC_ELEMENT_SELECTION_SECONDARY_BACK})
        sci(h, SCI_SETELEMENTCOLOUR, static_cast<WPARAM>(e), rgba(theme::selection));
    for (const int e : {SC_ELEMENT_SELECTION_INACTIVE_BACK, SC_ELEMENT_SELECTION_INACTIVE_ADDITIONAL_BACK})
        sci(h, SCI_SETELEMENTCOLOUR, static_cast<WPARAM>(e), rgba(theme::selectionInactive));
    sci(h, SCI_SETELEMENTCOLOUR, SC_ELEMENT_CARET_LINE_BACK, rgba(theme::caretLine));
    sci(h, SCI_SETEXTRAASCENT, 1);
    sci(h, SCI_SETEXTRADESCENT, 1);
    applyStyles(h, Language::Plain);
    ui::darkScrollBars(h);
    return h;
}

void updateInlayHintFontSize(HWND h) {
    const int z = static_cast<int>(sci(h, SCI_GETZOOM));
    const double targetPt = std::max(2.0, (static_cast<double>(theme::codePt) + z) * 0.85);
    const double basePt = std::max(1.0, targetPt - z);
    sci(h, SCI_STYLESETSIZEFRACTIONAL, kInlayHintStyle, static_cast<LPARAM>(std::lround(basePt * SC_FONT_SIZE_MULTIPLIER)));
}

void applyStyles(HWND h, Language lang) {
    sci(h, SCI_STYLESETFONT, STYLE_DEFAULT, reinterpret_cast<LPARAM>(codeFontName().c_str()));
    sci(h, SCI_STYLESETSIZEFRACTIONAL, STYLE_DEFAULT, static_cast<LPARAM>(theme::codePt * SC_FONT_SIZE_MULTIPLIER));
    sci(h, SCI_STYLESETFORE, STYLE_DEFAULT, static_cast<LPARAM>(theme::code.ref()));
    sci(h, SCI_STYLESETBACK, STYLE_DEFAULT, static_cast<LPARAM>(theme::editorBg.ref()));
    sci(h, SCI_STYLECLEARALL);
    fore(h, {STYLE_LINENUMBER}, theme::lineNumber);
    sci(h, SCI_STYLESETBACK, STYLE_LINENUMBER, static_cast<LPARAM>(theme::editorBg.ref()));  // CLEARALL で明るい灰色に戻る
    fore(h, {STYLE_BRACELIGHT}, theme::text);
    sci(h, SCI_STYLESETBACK, STYLE_BRACELIGHT, static_cast<LPARAM>(theme::braceMatch.ref()));
    fore(h, {STYLE_BRACEBAD}, theme::error);
    fore(h, {STYLE_INDENTGUIDE}, theme::border);
    sci(h, SCI_STYLESETFONT, kInlayHintStyle, reinterpret_cast<LPARAM>(codeFontName().c_str()));
    updateInlayHintFontSize(h);
    sci(h, SCI_SETINLAYHINTSTYLE, kInlayHintStyle);
    sci(h, SCI_SETINLAYHINTCOLOURS, static_cast<WPARAM>(theme::inlayHintText.ref()),
        rgba(theme::inlayHintBg, static_cast<unsigned>(std::lround(theme::inlayHintBg.alpha * 255.0f))));
    switch (lang) {
        case Language::Cpp:
        case Language::Js:
            fore(h, {SCE_C_COMMENT, SCE_C_COMMENTLINE, SCE_C_COMMENTDOC, SCE_C_COMMENTLINEDOC, SCE_C_COMMENTDOCKEYWORD,
                     SCE_C_COMMENTDOCKEYWORDERROR, SCE_C_PREPROCESSORCOMMENT, SCE_C_PREPROCESSORCOMMENTDOC, SCE_C_TASKMARKER},
                 theme::comment);
            fore(h, {SCE_C_NUMBER, SCE_C_USERLITERAL}, theme::number);
            fore(h, {SCE_C_WORD, SCE_C_ESCAPESEQUENCE}, theme::keyword);
            fore(h, {SCE_C_STRING, SCE_C_CHARACTER, SCE_C_STRINGEOL, SCE_C_STRINGRAW, SCE_C_VERBATIM, SCE_C_REGEX}, theme::string);
            fore(h, {SCE_C_PREPROCESSOR}, theme::preprocessor);
            break;
        case Language::Cmake:
            fore(h, {SCE_CMAKE_COMMENT}, theme::comment);
            fore(h, {SCE_CMAKE_STRINGDQ, SCE_CMAKE_STRINGLQ, SCE_CMAKE_STRINGRQ}, theme::string);
            fore(h, {SCE_CMAKE_COMMANDS, SCE_CMAKE_WHILEDEF, SCE_CMAKE_FOREACHDEF, SCE_CMAKE_IFDEFINEDEF, SCE_CMAKE_MACRODEF},
                 theme::keyword);
            fore(h, {SCE_CMAKE_VARIABLE, SCE_CMAKE_STRINGVAR}, theme::member);
            fore(h, {SCE_CMAKE_NUMBER}, theme::number);
            break;
        case Language::Json:
            fore(h, {SCE_JSON_NUMBER}, theme::number);
            fore(h, {SCE_JSON_STRING, SCE_JSON_STRINGEOL, SCE_JSON_URI, SCE_JSON_COMPACTIRI}, theme::string);
            fore(h, {SCE_JSON_PROPERTYNAME}, theme::member);
            fore(h, {SCE_JSON_ESCAPESEQUENCE, SCE_JSON_KEYWORD, SCE_JSON_LDKEYWORD}, theme::keyword);
            fore(h, {SCE_JSON_LINECOMMENT, SCE_JSON_BLOCKCOMMENT}, theme::comment);
            fore(h, {SCE_JSON_ERROR}, theme::error);
            break;
        case Language::Markdown:
            fore(h, {SCE_MARKDOWN_HEADER1, SCE_MARKDOWN_HEADER2, SCE_MARKDOWN_HEADER3, SCE_MARKDOWN_HEADER4, SCE_MARKDOWN_HEADER5,
                     SCE_MARKDOWN_HEADER6},
                 theme::function);
            bold(h, {SCE_MARKDOWN_HEADER1, SCE_MARKDOWN_HEADER2, SCE_MARKDOWN_HEADER3, SCE_MARKDOWN_STRONG1, SCE_MARKDOWN_STRONG2});
            fore(h, {SCE_MARKDOWN_CODE, SCE_MARKDOWN_CODE2, SCE_MARKDOWN_CODEBK, SCE_MARKDOWN_PRECHAR}, theme::string);
            fore(h, {SCE_MARKDOWN_ULIST_ITEM, SCE_MARKDOWN_OLIST_ITEM}, theme::keyword);
            fore(h, {SCE_MARKDOWN_BLOCKQUOTE, SCE_MARKDOWN_HRULE, SCE_MARKDOWN_STRIKEOUT}, theme::comment);
            fore(h, {SCE_MARKDOWN_LINK}, theme::link);
            break;
        case Language::Python:
            fore(h, {SCE_P_COMMENTLINE, SCE_P_COMMENTBLOCK}, theme::comment);
            fore(h, {SCE_P_NUMBER}, theme::number);
            fore(h, {SCE_P_STRING, SCE_P_CHARACTER, SCE_P_TRIPLE, SCE_P_TRIPLEDOUBLE, SCE_P_STRINGEOL, SCE_P_FSTRING, SCE_P_FCHARACTER,
                     SCE_P_FTRIPLE, SCE_P_FTRIPLEDOUBLE},
                 theme::string);
            fore(h, {SCE_P_WORD}, theme::keyword);
            fore(h, {SCE_P_CLASSNAME, SCE_P_DEFNAME}, theme::function);
            fore(h, {SCE_P_DECORATOR}, theme::preprocessor);
            break;
        case Language::Asm:
            fore(h, {SCE_ASM_COMMENT, SCE_ASM_COMMENTBLOCK, SCE_ASM_COMMENTDIRECTIVE}, theme::comment);
            fore(h, {SCE_ASM_NUMBER}, theme::number);
            fore(h, {SCE_ASM_STRING, SCE_ASM_CHARACTER, SCE_ASM_STRINGEOL, SCE_ASM_STRINGBACKQUOTE}, theme::string);
            fore(h, {SCE_ASM_CPUINSTRUCTION, SCE_ASM_MATHINSTRUCTION, SCE_ASM_EXTINSTRUCTION}, theme::keyword);
            fore(h, {SCE_ASM_REGISTER}, theme::member);
            fore(h, {SCE_ASM_DIRECTIVE, SCE_ASM_DIRECTIVEOPERAND}, theme::textDim);
            break;
        case Language::Html:
            fore(h, {SCE_H_TAG, SCE_H_TAGUNKNOWN, SCE_H_TAGEND, SCE_HJ_KEYWORD}, theme::keyword);
            fore(h, {SCE_H_ATTRIBUTE, SCE_H_ATTRIBUTEUNKNOWN}, theme::member);
            fore(h, {SCE_H_DOUBLESTRING, SCE_H_SINGLESTRING, SCE_H_VALUE, SCE_HJ_DOUBLESTRING, SCE_HJ_SINGLESTRING, SCE_HJ_STRINGEOL,
                     SCE_HJ_REGEX, SCE_HJ_TEMPLATELITERAL},
                 theme::string);
            fore(h, {SCE_H_COMMENT, SCE_H_XCCOMMENT, SCE_H_SGML_COMMENT, SCE_HJ_COMMENT, SCE_HJ_COMMENTLINE, SCE_HJ_COMMENTDOC},
                 theme::comment);
            fore(h, {SCE_H_NUMBER, SCE_HJ_NUMBER}, theme::number);
            fore(h, {SCE_H_ENTITY}, theme::preprocessor);
            break;
        case Language::Css:
            fore(h, {SCE_CSS_TAG, SCE_CSS_CLASS, SCE_CSS_ID, SCE_CSS_PSEUDOCLASS, SCE_CSS_EXTENDED_PSEUDOCLASS, SCE_CSS_PSEUDOELEMENT,
                     SCE_CSS_EXTENDED_PSEUDOELEMENT, SCE_CSS_UNKNOWN_PSEUDOCLASS},
                 theme::function);
            fore(h, {SCE_CSS_IDENTIFIER, SCE_CSS_IDENTIFIER2, SCE_CSS_IDENTIFIER3, SCE_CSS_EXTENDED_IDENTIFIER,
                     SCE_CSS_UNKNOWN_IDENTIFIER},
                 theme::member);
            fore(h, {SCE_CSS_DOUBLESTRING, SCE_CSS_SINGLESTRING}, theme::string);
            fore(h, {SCE_CSS_COMMENT}, theme::comment);
            fore(h, {SCE_CSS_DIRECTIVE, SCE_CSS_IMPORTANT, SCE_CSS_GROUP_RULE, SCE_CSS_VARIABLE}, theme::keyword);
            break;
        case Language::Props:
            fore(h, {SCE_PROPS_COMMENT}, theme::comment);
            fore(h, {SCE_PROPS_SECTION}, theme::keyword);
            fore(h, {SCE_PROPS_KEY}, theme::member);
            fore(h, {SCE_PROPS_ASSIGNMENT}, theme::textDim);
            break;
        case Language::Plain: break;
    }
}

void attachLexer(HWND h, const LanguageSpec& spec) {
    const auto words = [&](int set, const char* list) { sci(h, SCI_SETKEYWORDS, static_cast<WPARAM>(set), reinterpret_cast<LPARAM>(list)); };
    const auto property = [&](const char* key, const char* value) {
        sci(h, SCI_SETPROPERTY, reinterpret_cast<WPARAM>(key), reinterpret_cast<LPARAM>(value));
    };
    const Lexilla::LexerModule* module = nullptr;
    switch (spec.kind) {
        case Language::Cpp:
        case Language::Js: module = &::lmCPP; break;
        case Language::Cmake: module = &::lmCmake; break;
        case Language::Json: module = &::lmJSON; break;
        case Language::Markdown: module = &::lmMarkdown; break;
        case Language::Python: module = &::lmPython; break;
        case Language::Asm: module = &::lmAsm; break;
        case Language::Html: module = &::lmHTML; break;
        case Language::Css: module = &::lmCss; break;
        case Language::Props: module = &::lmProps; break;
        case Language::Plain: break;
    }
    sci(h, SCI_SETILEXER, 0, reinterpret_cast<LPARAM>(module ? module->Create() : nullptr));  // 持ち主は文書になる
    switch (spec.kind) {
        case Language::Cpp:
            property("lexer.cpp.track.preprocessor", "0");  // 有効な分岐は clangd しか知らない
            property("styling.within.preprocessor", "1");
            words(0, kCppKeywords);
            break;
        case Language::Js:
            property("lexer.cpp.backquoted.strings", "1");
            property("lexer.cpp.track.preprocessor", "0");
            property("lexer.cpp.allow.dollars", "1");
            property("styling.within.preprocessor", "0");
            words(0, kJsKeywords);
            break;
        case Language::Cmake: words(0, kCmakeCommands); break;
        case Language::Json:
            property("lexer.json.allow.comments", "1");
            property("lexer.json.escape.sequence", "1");
            words(0, "true false null");
            break;
        case Language::Python: words(0, kPythonKeywords); break;
        case Language::Asm:
            words(0, kAsmInstructions);
            words(2, kAsmRegisters);
            words(3, kAsmDirectives);
            words(4, kAsmOperands);
            words(5, kAsmExtended);
            break;
        case Language::Html:
            words(0, kHtmlKeywords);
            words(1, kJsKeywords);
            break;
        default: break;
    }
    for (size_t i = 0; i < spec.keywords.size(); ++i) {
        words(static_cast<int>(i), spec.keywords[i].c_str());
    }
    for (const auto& [k, v] : spec.properties) {
        property(k.c_str(), v.c_str());
    }
}

void attachLexer(HWND h, Language lang) {
    LanguageSpec spec;
    spec.kind = lang;
    attachLexer(h, spec);
}

void applyLanguage(HWND h, Language lang) {
    attachLexer(h, lang);
    applyStyles(h, lang);
}

}  // namespace editor
