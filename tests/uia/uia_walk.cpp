// Phase 13 part 3.1 (test-only): walks the UI Automation tree of one top-level window from a separate process, the way
// a screen reader sees it, and reports what an assistive technology would miss.
//
//   st_uia_walk --hwnd <hex> --name <entry> [--focusables <file>] [--expect-text <text>]
//               [--forbid-text <text>]...
//
// For every element: control type, name, automation id, class, framework, keyboard focusable, enabled, offscreen,
// bounding rectangle, and whether the Text pattern is available. Problems reported (one line each, "PROBLEM <kind>"):
//   no-name        an interactive control (button, edit, combo box, check box, radio button, list, tree, table, tab item,
//                  slider, spinner, menu item, hyperlink, document) that is on screen and has an empty Name
//   no-role        a keyboard-focusable element whose control type is Custom (no role a reader can announce)
//   unreachable    a widget the application lists as focusable (--focusables: "x y w h class objectName" per line, in
//                  physical screen pixels) for which no keyboard-focusable UIA element with the same top-left corner and
//                  height (and no greater width) exists
//   terminal-text  (with --expect-text) no element exposes that text through the Text pattern
//   hidden-text    (with --forbid-text, Phase 15) an element exposes that text, in its name or through the Text pattern,
//                  although it is hidden by a lock
// The walker runs in its own process because UI Automation calls into the window's own (GUI) thread; that thread
// must keep processing messages while the walk runs (the gallery waits with its event loop running).
#include <windows.h>
#include <ole2.h>
#include <UIAutomation.h>

#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

template <class T>
struct Com {
    T* p = nullptr;
    ~Com() {
        if (p != nullptr) p->Release();
    }
    T** put() { return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

std::string utf8(const wchar_t* w, int n = -1) {
    if (w == nullptr) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, n, out.data(), size, nullptr, nullptr);
    if (n == -1 && !out.empty()) out.pop_back();
    return out;
}

std::string bstr(BSTR b) { return b != nullptr ? utf8(b, static_cast<int>(SysStringLen(b))) : std::string(); }

std::string clean(std::string s) {
    for (char& c : s) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    return s;
}

const char* typeName(CONTROLTYPEID t) {
    switch (t) {
        case UIA_ButtonControlTypeId: return "Button";
        case UIA_CalendarControlTypeId: return "Calendar";
        case UIA_CheckBoxControlTypeId: return "CheckBox";
        case UIA_ComboBoxControlTypeId: return "ComboBox";
        case UIA_EditControlTypeId: return "Edit";
        case UIA_HyperlinkControlTypeId: return "Hyperlink";
        case UIA_ImageControlTypeId: return "Image";
        case UIA_ListItemControlTypeId: return "ListItem";
        case UIA_ListControlTypeId: return "List";
        case UIA_MenuControlTypeId: return "Menu";
        case UIA_MenuBarControlTypeId: return "MenuBar";
        case UIA_MenuItemControlTypeId: return "MenuItem";
        case UIA_ProgressBarControlTypeId: return "ProgressBar";
        case UIA_RadioButtonControlTypeId: return "RadioButton";
        case UIA_ScrollBarControlTypeId: return "ScrollBar";
        case UIA_SliderControlTypeId: return "Slider";
        case UIA_SpinnerControlTypeId: return "Spinner";
        case UIA_StatusBarControlTypeId: return "StatusBar";
        case UIA_TabControlTypeId: return "Tab";
        case UIA_TabItemControlTypeId: return "TabItem";
        case UIA_TextControlTypeId: return "Text";
        case UIA_ToolBarControlTypeId: return "ToolBar";
        case UIA_ToolTipControlTypeId: return "ToolTip";
        case UIA_TreeControlTypeId: return "Tree";
        case UIA_TreeItemControlTypeId: return "TreeItem";
        case UIA_CustomControlTypeId: return "Custom";
        case UIA_GroupControlTypeId: return "Group";
        case UIA_ThumbControlTypeId: return "Thumb";
        case UIA_DataGridControlTypeId: return "DataGrid";
        case UIA_DataItemControlTypeId: return "DataItem";
        case UIA_DocumentControlTypeId: return "Document";
        case UIA_SplitButtonControlTypeId: return "SplitButton";
        case UIA_WindowControlTypeId: return "Window";
        case UIA_PaneControlTypeId: return "Pane";
        case UIA_HeaderControlTypeId: return "Header";
        case UIA_HeaderItemControlTypeId: return "HeaderItem";
        case UIA_TableControlTypeId: return "Table";
        case UIA_TitleBarControlTypeId: return "TitleBar";
        case UIA_SeparatorControlTypeId: return "Separator";
        default: return "Other";
    }
}

bool interactive(CONTROLTYPEID t) {
    switch (t) {
        case UIA_ButtonControlTypeId:
        case UIA_CheckBoxControlTypeId:
        case UIA_ComboBoxControlTypeId:
        case UIA_EditControlTypeId:
        case UIA_HyperlinkControlTypeId:
        case UIA_ListControlTypeId:
        case UIA_MenuItemControlTypeId:
        case UIA_RadioButtonControlTypeId:
        case UIA_SliderControlTypeId:
        case UIA_SpinnerControlTypeId:
        case UIA_TabItemControlTypeId:
        case UIA_TreeControlTypeId:
        case UIA_TableControlTypeId:
        case UIA_DataGridControlTypeId:
        case UIA_DocumentControlTypeId:
        case UIA_SplitButtonControlTypeId: return true;
        default: return false;
    }
}

struct Element {
    CONTROLTYPEID type = 0;
    std::string name, id, cls, framework;
    bool focusable = false, enabled = false, offscreen = false, text = false;
    RECT rect{};
    int depth = 0;
    std::string textContent;  // Text pattern, first 400 characters (only collected with --expect-text)
};

struct Focusable {
    RECT rect{};
    std::string cls, name;
};

}  // namespace

int wmain(int argc, wchar_t** argv) {
    HWND hwnd = nullptr;
    std::string entry = "window", focusFile, expectText;
    std::vector<std::string> forbidden;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::wstring a = argv[i];
        if (a == L"--hwnd") hwnd = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(std::wcstoull(argv[i + 1], nullptr, 16)));
        else if (a == L"--name") entry = utf8(argv[i + 1]);
        else if (a == L"--focusables") focusFile = utf8(argv[i + 1]);
        else if (a == L"--expect-text") expectText = utf8(argv[i + 1]);
        else if (a == L"--forbid-text") forbidden.push_back(utf8(argv[i + 1]));
    }
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        std::printf("ERROR %s: no such window\n", entry.c_str());
        return 2;
    }
    // Physical pixels, like the application's own report: a DPI-unaware client gets coordinates scaled to 96 DPI.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Com<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.put())))) {
        std::printf("ERROR %s: UI Automation is not available\n", entry.c_str());
        return 2;
    }
    Com<IUIAutomationCacheRequest> cache;
    uia->CreateCacheRequest(cache.put());
    for (PROPERTYID p : {UIA_ControlTypePropertyId, UIA_NamePropertyId, UIA_AutomationIdPropertyId, UIA_ClassNamePropertyId,
                         UIA_FrameworkIdPropertyId, UIA_IsKeyboardFocusablePropertyId, UIA_IsEnabledPropertyId,
                         UIA_IsOffscreenPropertyId, UIA_BoundingRectanglePropertyId, UIA_IsTextPatternAvailablePropertyId}) {
        cache->AddProperty(p);
    }
    Com<IUIAutomationTreeWalker> walker;
    uia->get_RawViewWalker(walker.put());
    Com<IUIAutomationElement> root;
    if (FAILED(uia->ElementFromHandleBuildCache(hwnd, cache.p, root.put())) || !root) {
        std::printf("ERROR %s: no UIA element for the window\n", entry.c_str());
        return 2;
    }
    std::vector<Element> elements;
    // Depth-first over the raw view (everything a client can see), bounded.
    struct Item {
        IUIAutomationElement* e;
        int depth;
    };
    std::vector<Item> stack;
    root->AddRef();
    stack.push_back({root.p, 0});
    while (!stack.empty() && elements.size() < 20000) {
        const Item it = stack.back();
        stack.pop_back();
        Element el;
        el.depth = it.depth;
        it.e->get_CachedControlType(&el.type);
        BSTR b = nullptr;
        if (SUCCEEDED(it.e->get_CachedName(&b))) el.name = clean(bstr(b));
        SysFreeString(b);
        b = nullptr;
        if (SUCCEEDED(it.e->get_CachedAutomationId(&b))) el.id = bstr(b);
        SysFreeString(b);
        b = nullptr;
        if (SUCCEEDED(it.e->get_CachedClassName(&b))) el.cls = bstr(b);
        SysFreeString(b);
        b = nullptr;
        if (SUCCEEDED(it.e->get_CachedFrameworkId(&b))) el.framework = bstr(b);
        SysFreeString(b);
        BOOL v = FALSE;
        if (SUCCEEDED(it.e->get_CachedIsKeyboardFocusable(&v))) el.focusable = v != FALSE;
        if (SUCCEEDED(it.e->get_CachedIsEnabled(&v))) el.enabled = v != FALSE;
        if (SUCCEEDED(it.e->get_CachedIsOffscreen(&v))) el.offscreen = v != FALSE;
        it.e->get_CachedBoundingRectangle(&el.rect);
        VARIANT textAvailable;
        VariantInit(&textAvailable);
        if (SUCCEEDED(it.e->GetCachedPropertyValue(UIA_IsTextPatternAvailablePropertyId, &textAvailable)) && textAvailable.vt == VT_BOOL) {
            el.text = textAvailable.boolVal != VARIANT_FALSE;
        }
        if (el.text && (!expectText.empty() || !forbidden.empty())) {
            Com<IUIAutomationTextPattern> pattern;
            if (SUCCEEDED(it.e->GetCurrentPatternAs(UIA_TextPatternId, IID_PPV_ARGS(pattern.put()))) && pattern) {
                Com<IUIAutomationTextRange> range;
                if (SUCCEEDED(pattern->get_DocumentRange(range.put())) && range) {
                    BSTR t = nullptr;
                    if (SUCCEEDED(range->GetText(4000, &t))) el.textContent = bstr(t);
                    SysFreeString(t);
                }
            }
        }
        elements.push_back(el);
        // Children, pushed in reverse so they are visited in order.
        std::vector<IUIAutomationElement*> children;
        IUIAutomationElement* child = nullptr;
        if (SUCCEEDED(walker->GetFirstChildElementBuildCache(it.e, cache.p, &child)) && child != nullptr) {
            while (child != nullptr && children.size() < 5000) {
                children.push_back(child);
                IUIAutomationElement* next = nullptr;
                if (FAILED(walker->GetNextSiblingElementBuildCache(child, cache.p, &next))) next = nullptr;
                child = next;
            }
        }
        for (auto c = children.rbegin(); c != children.rend(); ++c) stack.push_back({*c, it.depth + 1});
        it.e->Release();
    }
    for (const Item& rest : stack) rest.e->Release();

    int problems = 0;
    for (const Element& el : elements) {
        std::printf("ELEMENT %*s%s \"%s\" id=%s class=%s fw=%s%s%s%s%s [%ld,%ld %ldx%ld]\n", el.depth * 2, "", typeName(el.type), el.name.c_str(),
                    el.id.c_str(), el.cls.c_str(), el.framework.c_str(), el.focusable ? " focusable" : "", el.enabled ? "" : " disabled",
                    el.offscreen ? " offscreen" : "", el.text ? " text-pattern" : "", el.rect.left, el.rect.top, el.rect.right - el.rect.left,
                    el.rect.bottom - el.rect.top);
        if (el.offscreen || (el.rect.right - el.rect.left) <= 0) continue;
        if (interactive(el.type) && el.name.empty()) {
            std::printf("PROBLEM no-name %s %s class=%s [%ld,%ld %ldx%ld]\n", entry.c_str(), typeName(el.type), el.cls.c_str(), el.rect.left,
                        el.rect.top, el.rect.right - el.rect.left, el.rect.bottom - el.rect.top);
            ++problems;
        }
        if (el.focusable && el.type == UIA_CustomControlTypeId) {
            std::printf("PROBLEM no-role %s \"%s\" class=%s [%ld,%ld %ldx%ld]\n", entry.c_str(), el.name.c_str(), el.cls.c_str(), el.rect.left,
                        el.rect.top, el.rect.right - el.rect.left, el.rect.bottom - el.rect.top);
            ++problems;
        }
    }
    if (!focusFile.empty()) {
        std::ifstream in(focusFile);
        std::string line;
        int listed = 0;
        while (std::getline(in, line)) {
            std::istringstream s(line);
            Focusable f;
            long x = 0, y = 0, w = 0, h = 0;
            if (!(s >> x >> y >> w >> h >> f.cls)) continue;
            std::getline(s >> std::ws, f.name);
            ++listed;
            bool found = false;
            for (const Element& el : elements) {
                if (!el.focusable) continue;
                const auto within = [](long a, long b) { return a - b <= 3 && b - a <= 3; };
                // Same top-left and height; the width may differ (Qt reports a check box or radio button as wide as its
                // text, while the widget is as wide as its layout cell).
                if (within(el.rect.left, x) && within(el.rect.top, y) && within(el.rect.bottom, y + h) && el.rect.right - el.rect.left <= w + 3) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                std::printf("PROBLEM unreachable %s %s \"%s\" [%ld,%ld %ldx%ld]\n", entry.c_str(), f.cls.c_str(), f.name.c_str(), x, y, w, h);
                ++problems;
            }
        }
        std::printf("FOCUSABLES %s %d listed by the application\n", entry.c_str(), listed);
    }
    if (!expectText.empty()) {
        bool found = false;
        for (const Element& el : elements) found = found || el.textContent.find(expectText) != std::string::npos;
        if (!found) {
            std::printf("PROBLEM terminal-text %s: no element exposes \"%s\" through the Text pattern\n", entry.c_str(), expectText.c_str());
            ++problems;
        } else {
            std::printf("TERMINAL-TEXT %s: exposed through the Text pattern\n", entry.c_str());
        }
    }
    for (const std::string& text : forbidden) {
        int shown = 0;
        for (const Element& el : elements) shown += el.textContent.find(text) != std::string::npos || el.name.find(text) != std::string::npos ? 1 : 0;
        if (shown > 0) {
            std::printf("PROBLEM hidden-text %s: %d element(s) expose \"%s\"\n", entry.c_str(), shown, text.c_str());
            ++problems;
        } else {
            std::printf("HIDDEN-TEXT %s: \"%s\" is exposed nowhere\n", entry.c_str(), text.c_str());
        }
    }
    std::printf("SUMMARY %s %zu elements, %d problems\n", entry.c_str(), elements.size(), problems);
    CoUninitialize();
    return 0;
}
