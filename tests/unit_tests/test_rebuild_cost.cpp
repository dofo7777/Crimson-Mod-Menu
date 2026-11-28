// 验证注册表修订号只在内容真正变化时提升、模型重建沿用未变表格的测量，并可选测量重建耗时。
// Verify the registry revision bumps only on real changes, model rebuilds keep measurements of unchanged tables, and optionally time rebuilds.
#include "crimson_mod_menu.hpp"
#include "test_api_access.h"
#include "mod_discovery/cmm_registry.h"
#include "overlay/ui/cmm_ui_model.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
struct TableModState {
    std::vector<std::string> cellText;
    std::vector<const char*> cells;
    const char* headers[2]{"Name", "Value"};
    CrimsonModSettingItem items[1]{};
    CrimsonModSection section{};
    std::uint32_t columns = 2, rows = 0;
};

struct ProgressModState {
    CrimsonModSettingItem items[2]{};
    CrimsonModSection section{};
};

CrimsonModSettingItem ProgressItem(float value) {
    CrimsonModSettingItem item{};
    item.key = "progress";
    item.title = "Progress";
    item.control_type = CRIMSON_CONTROL_PROGRESS_BAR;
    item.default_value = crimson::Value(0.0f);
    item.current_value = crimson::Value(value);
    item.constraints.min_value = 0.0f;
    item.constraints.max_value = 100.0f;
    item.read_only = 1;
    return item;
}

void FillTable(TableModState& state, std::uint32_t rows, std::uint32_t columns) {
    state.rows = rows;
    state.columns = columns;
    state.cellText.resize(static_cast<std::size_t>(rows) * columns);
    for (std::size_t i = 0; i < state.cellText.size(); ++i) state.cellText[i] = "cell " + std::to_string(i);
    state.cells.clear();
    for (const auto& text : state.cellText) state.cells.push_back(text.c_str());
    auto& item = state.items[0];
    item = {};
    item.key = "table";
    item.title = "Table";
    item.control_type = CRIMSON_CONTROL_TABLE;
    item.constraints.table_headers = columns == 2 ? state.headers : nullptr;
    item.constraints.table_column_count = columns;
    item.constraints.table_cells = state.cells.data();
    item.constraints.table_row_count = rows;
    item.read_only = 1;
}

bool RegisterTableMod(TableModState& state) {
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "rebuild_table";
    reg.fallback_name = "Rebuild Table";
    reg.user_data = &state;
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tabs[]{{"data", "Data"}};
        out->tabs = tabs; out->tab_count = 1; return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void* user) -> int {
        auto& s = *static_cast<TableModState*>(user);
        s.section = {"data", "Data", s.items, 1};
        out->sections = &s.section; out->section_count = 1; return 1;
    };
    return TestApi().register_mod(&reg) != 0;
}

bool RegisterProgressMod(ProgressModState& state) {
    state.items[0] = ProgressItem(10.0f);
    state.items[1] = crimson::Toggle("toggle", "Toggle", false);
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "rebuild_progress";
    reg.fallback_name = "Rebuild Progress";
    reg.user_data = &state;
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tabs[]{{"status", "Status"}};
        out->tabs = tabs; out->tab_count = 1; return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void* user) -> int {
        auto& s = *static_cast<ProgressModState*>(user);
        s.section = {"status", "Status", s.items, 2};
        out->sections = &s.section; out->section_count = 1; return 1;
    };
    return TestApi().register_mod(&reg) != 0;
}

cmm::ui::DisplayRow* FindRow(cmm::ui::UiModel& model, cmm::ui::RowKind kind) {
    for (auto& row : model.rows) if (row.kind == kind) return &row;
    return nullptr;
}
}

int TestRebuildCost() {
    using namespace cmm;
    using namespace cmm::ui;
#define REBUILD_CHECK(x) do { if (!(x)) { std::printf("[FAIL] RebuildCost:%d: %s\n", __LINE__, #x); return 1; } } while (false)
    auto& registry = ModRegistry::Instance();
    registry.Clear();
    TableModState table;
    ProgressModState progress;
    FillTable(table, 64, 2);
    REBUILD_CHECK(RegisterTableMod(table));
    REBUILD_CHECK(RegisterProgressMod(progress));

    UiModel model;
    model.inDetail = true;
    model.activeModId = "rebuild_progress";
    model.Rebuild("eng");
    model.Rebuild("eng");
    REBUILD_CHECK(FindRow(model, RowKind::ProgressBar));

    // 相同内容的重复推送不提升修订号；真实变化才提升并刷新行。
    // Re-pushing identical content keeps the revision; only a real change bumps it and refreshes the row.
    auto revision = registry.GetRevision();
    REBUILD_CHECK(registry.UpdateItem("rebuild_progress", "status", "progress", ProgressItem(10.0f)));
    REBUILD_CHECK(registry.GetRevision() == revision);
    REBUILD_CHECK(registry.UpdateItem("rebuild_progress", "status", "progress", ProgressItem(55.0f)));
    REBUILD_CHECK(registry.GetRevision() > revision);
    model.Rebuild("eng");
    REBUILD_CHECK(FindRow(model, RowKind::ProgressBar)->item.current_value.float_val == 55.0f);
    CrimsonModTabContent content{};
    progress.items[0] = ProgressItem(55.0f);
    progress.section = {"status", "Status", progress.items, 2};
    content.sections = &progress.section; content.section_count = 1;
    // 首次推送记录当前界面语言（加载时用的是 "eng"）；同语言同内容的再次推送不提升修订号。
    // The first push records the active UI language (the load used "eng"); a repeat with the same language and content keeps the revision.
    REBUILD_CHECK(registry.UpdateTabContent("rebuild_progress", "status", &content));
    revision = registry.GetRevision();
    REBUILD_CHECK(registry.UpdateTabContent("rebuild_progress", "status", &content));
    REBUILD_CHECK(registry.GetRevision() == revision);
    progress.items[1] = crimson::Toggle("toggle", "Toggle renamed", false);
    REBUILD_CHECK(registry.UpdateTabContent("rebuild_progress", "status", &content));
    REBUILD_CHECK(registry.GetRevision() > revision);
    model.Rebuild("eng");
    REBUILD_CHECK(model.rows.size() >= 2);

    // 列表态只用元信息，仍列出两个模组并保留显示名称。
    // The list view uses metadata only and still lists both mods with their display names.
    UiModel list;
    list.Rebuild("eng");
    REBUILD_CHECK(list.rows.size() == 2 && list.rows[0].title_utf8 == "Rebuild Table" && list.rows[1].title_utf8 == "Rebuild Progress");

    // 表格测量在其他条目变化时沿用，表格内容变化时丢弃。
    // Table measurements survive changes to other items and are dropped when the table content changes.
    UiModel tableModel;
    tableModel.inDetail = true;
    tableModel.activeModId = "rebuild_table";
    tableModel.Rebuild("eng");
    tableModel.Rebuild("eng");
    auto* tableRow = FindRow(tableModel, RowKind::Table);
    REBUILD_CHECK(tableRow && tableRow->item.table_cells.size() == 128);
    tableRow->table_heights.assign(65, 77.0f);
    tableRow->table_offsets.assign(66, 1.0f);
    tableRow->table_measured.assign(65, 1);
    tableRow->table_next_measure = 65;
    tableRow->table_width = 123.0f;
    tableRow->table_format_revision = 9;
    REBUILD_CHECK(registry.SetSectionVisible("rebuild_progress", "status", "status", false));
    tableModel.Rebuild("eng");
    tableRow = FindRow(tableModel, RowKind::Table);
    REBUILD_CHECK(tableRow && tableRow->table_heights.size() == 65 && tableRow->table_heights[3] == 77.0f &&
        tableRow->table_next_measure == 65 && tableRow->table_width == 123.0f && tableRow->table_format_revision == 9);
    table.cellText[5] = "changed";
    table.cells[5] = table.cellText[5].c_str();
    REBUILD_CHECK(registry.UpdateItem("rebuild_table", "data", "table", table.items[0]));
    tableModel.Rebuild("eng");
    tableRow = FindRow(tableModel, RowKind::Table);
    REBUILD_CHECK(tableRow && tableRow->item.table_cells[5] == "changed" && tableRow->table_heights.empty() && tableRow->table_width == 0.0f);
    registry.Clear();
    std::printf("[PASS] TestRebuildCost\n");
    return 0;
#undef REBUILD_CHECK
}

// 基准：一个模组 16384x8 表格加另一模组刷新进度条；只用公开注册与重建接口，可在修改前后的代码上对比。
// Benchmark: one mod holds a 16384x8 table while another refreshes a progress bar; uses only public registration and rebuild entry points so it runs before and after the change.
int BenchmarkRebuildCost() {
    using namespace cmm;
    using namespace cmm::ui;
#define REBUILD_CHECK(x) do { if (!(x)) { std::printf("[FAIL] RebuildBench:%d: %s\n", __LINE__, #x); return 1; } } while (false)
    auto& registry = ModRegistry::Instance();
    registry.Clear();
    TableModState table;
    ProgressModState progress;
    FillTable(table, 64, 2);
    REBUILD_CHECK(RegisterTableMod(table));
    REBUILD_CHECK(RegisterProgressMod(progress));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    {
        FillTable(table, CRIMSON_TABLE_MAX_ROWS, CRIMSON_TABLE_MAX_COLUMNS);
        REBUILD_CHECK(registry.UpdateItem("rebuild_table", "data", "table", table.items[0]));
        for (const char* active : {"rebuild_progress", "rebuild_table"}) {
            UiModel bench;
            bench.inDetail = true;
            bench.activeModId = active;
            bench.Rebuild("eng");
            bench.Rebuild("eng");
            const int iterations = 20;
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < iterations; ++i) {
                REBUILD_CHECK(registry.UpdateItem("rebuild_progress", "status", "progress", ProgressItem(float(i % 100))));
                bench.Rebuild("eng");
            }
            const double changed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            const auto same = std::chrono::steady_clock::now();
            for (int i = 0; i < iterations; ++i) {
                REBUILD_CHECK(registry.UpdateItem("rebuild_progress", "status", "progress", ProgressItem(42.0f)));
                bench.Rebuild("eng");
            }
            const double unchanged = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - same).count();
            std::printf("[BENCH] rebuild active=%s table=16384x8 iterations=%d changed_ms_per_update=%.3f same_value_ms_per_update=%.3f\n",
                active, iterations, changed / iterations, unchanged / iterations);
        }
    }
    registry.Clear();
    return 0;
#undef REBUILD_CHECK
}
