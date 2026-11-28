#include "overlay/ui/cmm_ui_controller.h"
#include "test_api_access.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace cmm::ui {
struct VisibleItemsTestAccess {
    static void Layout(UiController& c, const MouseState& mouse) {
        c.m_frameMouse = mouse;
        c.ComputeLayout(ComputeViewportMetrics(1920, 1080), InputDevice::KeyboardMouse, "eng");
    }
};
}

// 验证 get_visible_items 返回的键指针在 UI 每帧替换快照后仍然有效，且 is_hovered 跟随鼠标所在行。
// Verify that key pointers from get_visible_items survive the UI replacing the snapshot every frame, and that
// is_hovered follows the row under the mouse.
int TestVisibleItemsLifetime() {
    using namespace cmm;
    using namespace cmm::ui;
#define VISIBLE_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Visible items check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)
    auto& registry = ModRegistry::Instance();
    registry.Clear();
    registry.ClearVisibleItemsSnapshot();
    struct Cleanup {
        ~Cleanup() {
            ModRegistry::Instance().ClearVisibleItemsSnapshot();
            ModRegistry::Instance().Clear();
        }
    } cleanup;
    constexpr const char* kMod = "visible_lifetime_mod";
    // 长键超出 SSO 容量而位于堆上，短键内联在快照记录里；两类都要覆盖。
    // Long keys exceed the SSO capacity and live on the heap, short keys sit inline in the snapshot records; cover both.
    const std::string longTab = "Visible.Lifetime.Tab.With.A.Long.Key";
    const std::string longKey = "Visible.Lifetime.Item.With.A.Long.Key";
    const std::string shortKey = "Short";

    UiController controller;
    auto& model = controller.TestModel();
    model.activeModId = kMod;
    model.tabs.push_back({kMod, longTab, "Tab", 0, {}});
    model.activeTabIndex = 0;
    auto setRows = [&](const std::vector<std::string>& keys) {
        model.rows.clear();
        for (const auto& key : keys) {
            DisplayRow row;
            row.item.key = key;
            model.rows.push_back(row);
        }
    };
    setRows({longKey, shortKey});
    model.selectedRowIndex = 0;
    VisibleItemsTestAccess::Layout(controller, {});

    CrimsonVisibleItemInfo first[4]{};
    std::uint32_t total = 0;
    VISIBLE_CHECK(TestApi().get_visible_items(kMod, first, 4, &total) == 1);
    VISIBLE_CHECK(total == 2);
    VISIBLE_CHECK(std::strcmp(first[0].tab_key, longTab.c_str()) == 0);
    VISIBLE_CHECK(std::strcmp(first[0].item_key, longKey.c_str()) == 0);
    VISIBLE_CHECK(std::strcmp(first[1].item_key, shortKey.c_str()) == 0);
    VISIBLE_CHECK(first[0].is_focused == 1 && first[1].is_focused == 0);
    VISIBLE_CHECK(first[0].is_hovered == 0 && first[1].is_hovered == 0);

    // 下一帧：鼠标移到第二行，行集合扩大，快照向量被整体替换并重新分配。
    // Next frame: the mouse moves onto the second row and the row set grows, so the snapshot vector is replaced and reallocated.
    MouseState mouse{};
    mouse.valid = true;
    mouse.x = (model.rows[1].bounds.left + model.rows[1].bounds.right) * 0.5f;
    mouse.y = (model.rows[1].bounds.top + model.rows[1].bounds.bottom) * 0.5f;
    std::vector<std::string> grown{shortKey, longKey};
    for (int i = 0; i < 6; ++i) grown.push_back("Visible.Lifetime.Other.Row." + std::to_string(i));
    setRows(grown);
    VisibleItemsTestAccess::Layout(controller, mouse);
    // 用同尺寸的垃圾记录占用刚释放的堆块，旧实现中的悬垂指针此时会读到垃圾。
    // Occupy freshly freed heap blocks with same-sized garbage records; the old implementation's dangling pointers would read garbage now.
    std::vector<std::vector<VisibleItemRecord>> garbage;
    for (int i = 0; i < 16; ++i) {
        std::vector<VisibleItemRecord> recs;
        for (int j = 0; j < 2; ++j) recs.push_back({std::string(longTab.size(), 'X'), std::string(longKey.size(), 'Y'), 0, 0, false, false});
        garbage.push_back(std::move(recs));
    }
    registry.UpdateVisibleItemsSnapshot(kMod, {});
    VisibleItemsTestAccess::Layout(controller, mouse);

    VISIBLE_CHECK(std::strcmp(first[0].tab_key, longTab.c_str()) == 0);
    VISIBLE_CHECK(std::strcmp(first[0].item_key, longKey.c_str()) == 0);
    VISIBLE_CHECK(std::strcmp(first[1].tab_key, longTab.c_str()) == 0);
    VISIBLE_CHECK(std::strcmp(first[1].item_key, shortKey.c_str()) == 0);

    CrimsonVisibleItemInfo second[16]{};
    VISIBLE_CHECK(TestApi().get_visible_items(kMod, second, 16, &total) == 1);
    VISIBLE_CHECK(total >= 2 && total <= 16);
    // 同一键始终返回同一指针，证明字符串不再存放在每帧替换的快照中。
    // The same key always yields the same pointer, proving the strings no longer live in the per-frame snapshot.
    VISIBLE_CHECK(second[0].item_key == first[1].item_key && second[1].item_key == first[0].item_key);
    VISIBLE_CHECK(second[0].tab_key == first[0].tab_key);
    // 鼠标所在的第二行标记为悬停，焦点仍是第一行。
    // The row under the mouse is marked hovered while focus stays on the first row.
    std::uint32_t hovered = 0;
    for (std::uint32_t i = 0; i < total; ++i) hovered += second[i].is_hovered;
    VISIBLE_CHECK(hovered == 1 && second[1].is_hovered == 1 && second[0].is_focused == 1);
    for (std::uint32_t i = 2; i < total; ++i) {
        VISIBLE_CHECK(std::strcmp(second[i].item_key, grown[i].c_str()) == 0);
    }
#undef VISIBLE_CHECK
    return 0;
}
