#pragma once

#include <Windows.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace winand::framework {

class CMenu {
public:
    CMenu() noexcept : CMenu(CreateMenu()) {}
    virtual ~CMenu();
    CMenu(const CMenu&) = delete;
    CMenu& operator=(const CMenu&) = delete;

    HMENU Handle() const noexcept { return menu_; }
    bool AppendCommand(UINT command, const wchar_t* label, bool enabled = true,
                       bool checked = false) noexcept;
    bool AppendSeparator() noexcept;

protected:
    explicit CMenu(HMENU menu) noexcept : menu_(menu) {}

private:
    HMENU menu_;
};

class CPopupMenu final : public CMenu {
public:
    CPopupMenu() noexcept : CMenu(CreatePopupMenu()) {}
    // Screen coordinates can fall outside the owner window.
    UINT Show(HWND owner, POINT screen_position) const noexcept;
};

class CAndroidPopupMenu {
public:
    struct Item {
        std::int32_t id;
        std::wstring label;
        bool enabled = true;
        bool checked = false;
    };

    enum class Presentation { WindowsNative, AndroidMaterial };
    explicit CAndroidPopupMenu(std::span<const Item> items,
                               Presentation presentation = Presentation::WindowsNative);
    CAndroidPopupMenu(std::span<const Item> items, const std::filesystem::path& config);
    Presentation Style() const noexcept { return presentation_; }
    bool IsValid() const noexcept { return valid_; }
    std::optional<std::int32_t> Show(HWND owner, POINT screen_position) const noexcept;

private:
    Presentation presentation_;
    CPopupMenu popup_;
    std::vector<Item> material_items_;
    std::vector<std::int32_t> ids_;
    bool valid_ = false;
};

} // namespace winand::framework
