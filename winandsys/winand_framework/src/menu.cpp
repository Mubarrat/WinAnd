#include "menu.h"
#include "config.h"

#include <CommCtrl.h>

#include <limits>

namespace winand::framework {

CMenu::~CMenu() {
    if (menu_) DestroyMenu(menu_);
}

bool CMenu::AppendCommand(UINT command, const wchar_t* label, bool enabled, bool checked) noexcept {
    if (!menu_ || !command || !label) return false;
    UINT flags = MF_STRING;
    if (!enabled) flags |= MF_GRAYED;
    if (checked) flags |= MF_CHECKED;
    return AppendMenuW(menu_, flags, command, label) != FALSE;
}

bool CMenu::AppendSeparator() noexcept {
    return menu_ && AppendMenuW(menu_, MF_SEPARATOR, 0, nullptr);
}

UINT CPopupMenu::Show(HWND owner, POINT screen_position) const noexcept {
    if (!Handle() || !owner) return 0;
    return static_cast<UINT>(TrackPopupMenuEx(Handle(),
        TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, screen_position.x, screen_position.y, owner, nullptr));
}

namespace {

using Presentation = CAndroidPopupMenu::Presentation;
using AndroidItem = CAndroidPopupMenu::Item;

Presentation ReadPresentation(const std::filesystem::path& config) {
    const auto settings = winand::load_config(config);
    return settings && settings->string({L"ui", L"androidPopupMenu"}) == L"material"
        ? Presentation::AndroidMaterial : Presentation::WindowsNative;
}

LRESULT CALLBACK DrawMaterialMenu(HWND window, UINT message, WPARAM word, LPARAM data,
                                  UINT_PTR, DWORD_PTR context) {
    const auto& entries = *reinterpret_cast<const std::vector<AndroidItem>*>(context);
    if (message == WM_MEASUREITEM && word == 0) {
        auto& item = *reinterpret_cast<MEASUREITEMSTRUCT*>(data);
        if (item.CtlType == ODT_MENU && item.itemID > 0 && item.itemID <= entries.size() &&
            item.itemData == reinterpret_cast<ULONG_PTR>(&entries[item.itemID - 1])) {
            const auto& entry = *reinterpret_cast<const AndroidItem*>(item.itemData);
            const auto dpi = GetDpiForWindow(window);
            const auto dc = GetDC(window);
            RECT text{};
            if (dc) {
                DrawTextW(dc, entry.label.c_str(), -1, &text, DT_SINGLELINE | DT_CALCRECT | DT_NOPREFIX);
                ReleaseDC(window, dc);
            }
            item.itemWidth = static_cast<UINT>(text.right + MulDiv(64, dpi, 96));
            item.itemHeight = static_cast<UINT>(MulDiv(48, dpi, 96));
            return TRUE;
        }
    }
    if (message == WM_DRAWITEM && word == 0) {
        const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(data);
        if (item.CtlType == ODT_MENU && item.itemID > 0 && item.itemID <= entries.size() &&
            item.itemData == reinterpret_cast<ULONG_PTR>(&entries[item.itemID - 1])) {
            const auto& entry = *reinterpret_cast<const AndroidItem*>(item.itemData);
            const bool selected = (item.itemState & ODS_SELECTED) != 0;
            const auto background = CreateSolidBrush(selected ? RGB(232, 222, 248) : RGB(243, 237, 247));
            if (background) {
                FillRect(item.hDC, &item.rcItem, background);
                DeleteObject(background);
            }
            const auto previous_mode = SetBkMode(item.hDC, TRANSPARENT);
            const auto previous_color = SetTextColor(item.hDC,
                entry.enabled ? RGB(29, 27, 32) : RGB(102, 98, 108));
            auto label = item.rcItem;
            const auto dpi = GetDpiForWindow(window);
            label.left += MulDiv(36, dpi, 96);
            if (entry.checked) {
                auto mark = item.rcItem;
                mark.left += MulDiv(12, dpi, 96);
                DrawTextW(item.hDC, L"\u2713", -1, &mark, DT_SINGLELINE | DT_VCENTER);
            }
            DrawTextW(item.hDC, entry.label.c_str(), -1, &label,
                      DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            SetTextColor(item.hDC, previous_color);
            SetBkMode(item.hDC, previous_mode);
            return TRUE;
        }
    }
    return DefSubclassProc(window, message, word, data);
}

} // namespace

CAndroidPopupMenu::CAndroidPopupMenu(std::span<const Item> items, const std::filesystem::path& config)
    : CAndroidPopupMenu(items, ReadPresentation(config)) {}

CAndroidPopupMenu::CAndroidPopupMenu(std::span<const Item> items, Presentation presentation)
    : presentation_(presentation) {
    if (!popup_.Handle() || items.empty() ||
        items.size() >= (std::numeric_limits<UINT>::max)()) return;
    ids_.reserve(items.size());
    if (presentation_ == Presentation::AndroidMaterial) {
        material_items_.assign(items.begin(), items.end());
        for (const auto& item : material_items_) {
            const UINT flags = MF_OWNERDRAW | (item.enabled ? MF_ENABLED : MF_GRAYED);
            if (!AppendMenuW(popup_.Handle(), flags, ids_.size() + 1,
                             reinterpret_cast<const wchar_t*>(&item))) return;
            ids_.push_back(item.id);
        }
        valid_ = true;
        return;
    }
    for (const auto& item : items) {
        const auto command = static_cast<UINT>(ids_.size() + 1);
        // Ampersands are literal in Android titles and denote mnemonics in Win32.
        std::wstring label;
        for (const auto character : item.label) {
            label += character;
            if (character == L'&') label += character;
        }
        if (!popup_.AppendCommand(command, label.c_str(), item.enabled, item.checked)) return;
        ids_.push_back(item.id);
    }
    valid_ = true;
}

std::optional<std::int32_t> CAndroidPopupMenu::Show(HWND owner, POINT screen_position) const noexcept {
    if (!valid_) return std::nullopt;
    const bool material = presentation_ == Presentation::AndroidMaterial;
    const auto subclass_id = reinterpret_cast<UINT_PTR>(this);
    if (material && (!owner || !SetWindowSubclass(owner, DrawMaterialMenu, subclass_id,
            reinterpret_cast<DWORD_PTR>(&material_items_))))
        return std::nullopt;
    const auto command = popup_.Show(owner, screen_position);
    if (material) RemoveWindowSubclass(owner, DrawMaterialMenu, subclass_id);
    if (!command || command > ids_.size()) return std::nullopt;
    return ids_[command - 1];
}

} // namespace winand::framework
