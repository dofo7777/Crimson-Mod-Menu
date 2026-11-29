#pragma once
// 文件用途：宿主托管的模组设置存储（每个模组一个 INI，保留未加载页签与未知键，原子写入）
// File purpose: host-managed mod settings storage (one INI per mod, keeps unloaded tabs and unknown keys, atomic writes)
#include "cmm_registry.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cmm {

struct StoredEntry {
    std::string tab_key, item_key;
    OwnedSettingValue value;
};

// 存储层只负责文件与编码；值是否适用于具体控件由注册表校验。
// The store only handles files and encoding; whether a value suits a control is checked by the registry.
class ModPersistenceStore {
public:
    static ModPersistenceStore& Instance();

    // 默认目录为宿主模块同名的 .mods 文件夹；测试可改用临时目录，修改会清空缓存。
    // The default directory is the .mods folder named after the host module; tests may use a temp folder, which clears the cache.
    void SetDirectory(std::wstring directory);
    std::wstring GetDirectory() const;
    std::wstring PathFor(const std::string& mod_id) const;
    // 清除启用状态与缓存（单元测试使用）。
    // Clear enabled state and the cache (used by unit tests).
    void Clear();

    bool Enable(const std::string& mod_id, std::uint32_t flags);
    bool IsEnabled(const std::string& mod_id) const;

    // 读取单个或整个页签的已存储值；文件缺失或无法读取时为空。
    // Read one stored value or a whole tab; empty when the file is missing or unreadable.
    bool GetValue(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, OwnedSettingValue& out);
    std::unordered_map<std::string, OwnedSettingValue> GetTabValues(const std::string& mod_id, const std::string& tab_key);

    // 重新读取磁盘文件，清除 cleared_tabs 小节后合并条目并原子写回；文件存在但无法读取时拒绝覆盖。
    // Re-read the file, drop the cleared_tabs sections, merge the entries and write atomically; refuse to overwrite an existing unreadable file.
    bool Save(const std::string& mod_id, const std::vector<StoredEntry>& entries, const std::vector<std::string>& cleared_tabs);

    // 类型标签编码：b:1、i:-3、f:0.5、s:转义文本、c:RRGGBBAA。
    // Type-tagged encoding: b:1, i:-3, f:0.5, s:escaped text, c:RRGGBBAA.
    static std::string EncodeValue(const OwnedSettingValue& value);
    static bool DecodeValue(std::string_view text, OwnedSettingValue& out);

private:
    ModPersistenceStore() = default;
    struct CachedFile;
    CachedFile& LoadLocked(const std::string& mod_id);

    mutable std::mutex m_mutex;
    std::wstring m_directory;
    std::unordered_map<std::string, std::shared_ptr<CachedFile>> m_cache;
    // 启用集合单独加锁，注册表持锁查询时不会等待磁盘读写。
    // The enabled set has its own lock so registry queries under its lock never wait for disk I/O.
    mutable std::mutex m_enabled_mutex;
    std::unordered_set<std::string> m_enabled;
};

} // namespace cmm
