#include "cmm_game_session.h"
#include "cmm_log.h"
#include "cmm_memory_scanner.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <span>

namespace cmm {
namespace {
std::atomic<GameSessionState> state{GameSessionState::Unknown};
std::atomic<GameMenuState> menuState{GameMenuState::Unknown};
GameSessionContract activeContract{};
GameMenuContract activeMenuContract{};
std::uintptr_t imageBase = 0;
// 跨版本指令模板（IDA 模式）：保留操作码与 ModRM 约束，放开对象链位移字节并在命中后反解验证，不固定 RVA 或偏移。
// Cross-version instruction templates (IDA pattern): fix opcodes and ModRM while wildcarding chain displacements and capturing/validating them from matched instructions.
constexpr const char* kGlobalPatternIda =
    "48 8B 05 ?? ?? ?? ?? 48 8B 48 ?? 4C 8D 45 E0 48 8D 54 24 28 48 8B 89 F0 00 00 00 E8 ?? ?? ?? ?? 90";
constexpr const char* kAccessorPrologueIda =
    "48 89 5C 24 18 48 89 54 24 10 55 56 57 41 56 41 57 48 83 EC 50";
// UIRootRegistry 与 UIManager::FindView 跨版本模板，用于只读定位原生 UI 菜单容器。
// Cross-version templates for UIRootRegistry and UIManager::FindView to locate the native UI menu container read-only.
constexpr const char* kUiRegistryPatternIda =
    "0F B6 41 ?? 48 8B D1 3C 03 74 ?? 48 8B 0D ?? ?? ?? ?? 8B D0 48 8B 41 ?? 48 8B 04 D0 C3";
constexpr const char* kFindViewPatternIda =
    "48 89 5C 24 08 57 48 83 EC 20 4C 8B 99 ?? ?? ?? ?? 48 8B FA 8B 81 ?? ?? ?? ?? 49 8D 1C C3 4C 3B";
bool ReadBytes(std::uintptr_t address, void* out, std::size_t bytes) {
    SIZE_T copied = 0;
    return address && out && bytes &&
           ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, bytes, &copied) &&
           copied == bytes;
}
bool ReadPointer(std::uintptr_t address, std::uintptr_t& value) {
    return ReadBytes(address, &value, sizeof(value));
}
bool FindLoadedMenuContract(const std::uint8_t* image, std::size_t size, GameMenuContract& out) noexcept {
    __try { return FindGameMenuContract(image, size, out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { out = {}; return false; }
}
bool FindLoadedContract(const std::uint8_t* image, std::size_t size, GameSessionContract& out) noexcept {
    // 游戏或加载器可保护映像页；读取失败时关闭自动检测，不让异常越过后台线程。
    // The game or loader may protect image pages; disable detection on read failures instead of unwinding the worker.
    __try { return FindGameSessionContract(image, size, out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { out = {}; return false; }
}
bool ValidOffset(std::size_t offset) noexcept {
    return offset >= sizeof(void*) && offset <= 0x1000u && (offset % alignof(void*)) == 0;
}
}

bool FindGameSessionContract(const std::uint8_t* image, std::size_t size, GameSessionContract& out) {
    out = {};
    const scanner::ImageView view = scanner::OpenMemoryImage(image, size);
    if (!view || view.size != size) return false;

    const auto copy = [&](const std::uint8_t* ptr, auto& value) {
        if (!ptr || ptr < view.base) return false;
        const auto offset = static_cast<std::size_t>(ptr - view.base);
        if (offset > view.size || sizeof(value) > view.size - offset) return false;
        std::memcpy(&value, ptr, sizeof(value));
        return true;
    };

    // 使用统一抽象扫描引擎定位唯一全局槽引用指令，并在存在 .pdata 时校验其位于合法函数内。
    // Locate the unique global-slot reference via the unified scanner and verify it lies inside a valid .pdata function when present.
    const std::uint8_t* const globalHit = scanner::FindUniqueCodePattern(view, kGlobalPatternIda);
    if (!globalHit) return false;
    const bool hasPdata = scanner::HasExceptionDirectory(view);
    if (hasPdata && !scanner::FindContainingFunction(view, globalHit)) return false;

    // 定位本地角色访问函数：在可执行节中验证序言 + 内部三条对象链读取指令唯一匹配，并校验 .pdata 函数入口边界。
    // Locate the local-actor accessor: require a unique match of prologue plus the three chain loads, and verify the .pdata function start.
    const std::uint8_t* accessorHit = nullptr;
    std::uint32_t accessorMatches = 0;
    const auto* sections = IMAGE_FIRST_SECTION(view.headers);
    for (std::uint16_t i = 0; i < view.headers->FileHeader.NumberOfSections && accessorMatches < 2; ++i) {
        const IMAGE_SECTION_HEADER& sec = sections[i];
        const std::size_t secSize = static_cast<std::size_t>(sec.Misc.VirtualSize);
        if ((sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || secSize < 0xf6u ||
            sec.VirtualAddress >= view.size || secSize > view.size - sec.VirtualAddress) {
            continue;
        }
        const std::uint8_t* const secBegin = view.base + sec.VirtualAddress;
        const std::uint8_t* const secEnd = secBegin + secSize;
        if (!scanner::IsReadableMemory(secBegin, secSize)) continue;

        CrimsonScanRequest req{};
        req.struct_size = sizeof(req);
        req.scope = CRIMSON_SCAN_SCOPE_ADDRESS_RANGE;
        req.range_start = const_cast<std::uint8_t*>(secBegin);
        req.range_end = const_cast<std::uint8_t*>(secEnd);
        req.pattern_ida = kAccessorPrologueIda;

        void* candidates[64]{};
        CrimsonScanResult res{};
        res.struct_size = sizeof(res);
        res.out_matches = candidates;
        res.max_matches = 64;
        if (!scanner::ScanPattern(&req, &res)) continue;
        for (std::uint32_t k = 0; k < res.returned_matches; ++k) {
            const auto* p = static_cast<const std::uint8_t*>(candidates[k]);
            if (p + 0xf6u > secEnd) continue;
            if (p[0x23] != 0x48 || p[0x24] != 0x8b || p[0x25] != 0x79 ||
                p[0xeb] != 0x49 || p[0xec] != 0x8b || p[0xed] != 0x46 ||
                p[0xef] != 0x4c || p[0xf0] != 0x8b || p[0xf1] != 0xb0) {
                continue;
            }
            if (hasPdata) {
                const scanner::CodeRange fn = scanner::FunctionRangeAt(view, p);
                if (!fn || p + 0xf6u > fn.end) continue;
            }
            accessorHit = p;
            ++accessorMatches;
            if (accessorMatches >= 2) break;
        }
    }
    if (accessorMatches != 1 || !accessorHit) return false;

    // 解析全局指针槽并校验其对齐且落在映像可写非可执行数据节中。
    // Resolve the global pointer slot and verify it is pointer-aligned inside a writable non-executable data section.
    const std::uint8_t* const targetPtr = scanner::ResolveRipRelative(globalHit, 3, 7);
    if (!targetPtr || targetPtr <= view.base) return false;
    const auto targetRva = static_cast<std::size_t>(targetPtr - view.base);
    if ((targetRva % alignof(void*)) != 0 || targetRva > view.size - sizeof(void*)) return false;
    if (!scanner::IsWritableImageDataRange(view, targetPtr, sizeof(void*))) return false;

    // 从命中指令反解对象链偏移（manager / activeUser / actor），并校验三者一致且对齐。
    // Capture the chain offsets (manager, activeUser, actor) directly from matched instructions and validate alignment and bounds.
    std::uint8_t managerDisp = 0, activeUserDisp1 = 0, activeUserDisp2 = 0;
    std::uint32_t actorDisp = 0;
    if (!copy(globalHit + 10, managerDisp) ||
        !copy(accessorHit + 0x26, activeUserDisp1) ||
        !copy(accessorHit + 0xee, activeUserDisp2) ||
        !copy(accessorHit + 0xf2, actorDisp)) return false;
    if (activeUserDisp1 != activeUserDisp2 ||
        !ValidOffset(managerDisp) || !ValidOffset(activeUserDisp1) || !ValidOffset(actorDisp)) return false;

    out.slot = targetRva;
    out.managerOffset = managerDisp;
    out.activeUserOffset = activeUserDisp1;
    out.actorOffset = actorDisp;
    return true;
}

std::size_t FindGameSessionSlot(const std::uint8_t* image, std::size_t size) {
    GameSessionContract contract{};
    return FindGameSessionContract(image, size, contract) ? contract.slot : 0;
}

GameSessionState ReadGameSession(const GameSessionContract& contract, std::uintptr_t baseAddress, GameSessionReadPointer read) {
    if (!contract.slot || contract.slot > std::numeric_limits<std::uintptr_t>::max() - baseAddress || !read ||
        !ValidOffset(contract.managerOffset) || !ValidOffset(contract.activeUserOffset) || !ValidOffset(contract.actorOffset))
        return GameSessionState::Unknown;
    // 服务 → 管理器 → 活跃用户 → 本地角色；只读取签名反解校验过的三个字段，不调用游戏函数。
    // Services → manager → active user → local actor; read only the three signature-captured fields and call no game functions.
    const std::size_t offsets[] = {0, contract.managerOffset, contract.activeUserOffset, contract.actorOffset};
    std::uintptr_t addresses[4]{}, values[4]{};
    auto pointer = baseAddress + contract.slot;
    for (unsigned i = 0; i < 4; ++i) {
        if (pointer > std::numeric_limits<std::uintptr_t>::max() - offsets[i]) return GameSessionState::Unknown;
        addresses[i] = pointer + offsets[i];
        if (!read(addresses[i], values[i])) return GameSessionState::Unknown;
        if (!values[i]) return GameSessionState::Frontend;
        pointer = values[i];
    }
    std::uintptr_t header = 0;
    if (!read(pointer, header) || !header) return GameSessionState::Unknown;
    // 读完后核对链身份，加载和退出期间的竞态不发布为游玩状态。
    // Recheck chain identity after reading so loading and exit races are never published as playing.
    for (unsigned i = 0; i < 4; ++i) {
        std::uintptr_t current = 0;
        if (!read(addresses[i], current) || current != values[i]) return GameSessionState::Unknown;
    }
    return GameSessionState::Playing;
}

GameSessionState ReadGameSession(std::uintptr_t slot, GameSessionReadPointer read) {
    if (!slot) return GameSessionState::Unknown;
    return ReadGameSession(GameSessionContract{slot, 0x30u, 0x58u, 0xd8u}, 0u, read);
}

bool FindGameMenuContract(const std::uint8_t* image, std::size_t size, GameMenuContract& out) {
    out = {};
    const scanner::ImageView view = scanner::OpenMemoryImage(image, size);
    if (!view || view.size != size) return false;

    const auto copy = [&](const std::uint8_t* ptr, auto& value) {
        if (!ptr || ptr < view.base) return false;
        const auto offset = static_cast<std::size_t>(ptr - view.base);
        if (offset > view.size || sizeof(value) > view.size - offset) return false;
        std::memcpy(&value, ptr, sizeof(value));
        return true;
    };

    const std::uint8_t* const regHit = scanner::FindUniqueCodePattern(view, kUiRegistryPatternIda);
    const std::uint8_t* const findViewHit = scanner::FindUniqueCodePattern(view, kFindViewPatternIda);
    if (!regHit || !findViewHit) return false;
    const bool hasPdata = scanner::HasExceptionDirectory(view);
    if (hasPdata && !scanner::FunctionRangeAt(view, findViewHit)) {
        return false;
    }

    const std::uint8_t* const registryPtr = scanner::ResolveRipRelative(regHit + 11, 3, 7);
    if (!registryPtr || registryPtr <= view.base) return false;
    const auto registryRva = static_cast<std::size_t>(registryPtr - view.base);
    if ((registryRva % alignof(void*)) != 0 || registryRva > view.size - sizeof(void*)) return false;
    if (!scanner::IsWritableImageDataRange(view, registryPtr, sizeof(void*))) return false;

    std::uint8_t arrayDisp = 0;
    std::uint32_t viewsDisp = 0;
    std::uint32_t countDisp = 0;
    if (!copy(regHit + 23, arrayDisp) || !copy(findViewHit + 13, viewsDisp) || !copy(findViewHit + 22, countDisp)) {
        return false;
    }
    if (!ValidOffset(arrayDisp) || viewsDisp < 0x100u || countDisp != viewsDisp + sizeof(void*)) {
        return false;
    }

    out.uiRootRegistrySlot = registryRva;
    out.uiManagerArrayOffset = arrayDisp;
    out.viewsOffset = viewsDisp;
    out.viewCountOffset = countDisp;
    return true;
}

namespace {
bool ReadPtr(std::uintptr_t addr, std::uintptr_t& val, GameMemoryReadBytes read) {
    val = 0;
    return addr && read(addr, &val, sizeof(val));
}

bool ReadU32(std::uintptr_t addr, std::uint32_t& val, GameMemoryReadBytes read) {
    val = 0;
    return addr && read(addr, &val, sizeof(val));
}

bool ReadU8(std::uintptr_t addr, std::uint8_t& val, GameMemoryReadBytes read) {
    val = 0;
    return addr && read(addr, &val, sizeof(val));
}

// 视图名读取结果：成功、空名（合法跳过）与读取失败（枚举不完整）。
// View name read result: success, empty name (legitimately skipped), and read failure (incomplete enumeration).
enum class ViewNameRead { Ok, Empty, Failed };

ViewNameRead ReadViewName(std::uintptr_t view, char* out, std::size_t outSize, GameMemoryReadBytes read) {
    if (!view || !out || outSize < 2) return ViewNameRead::Failed;
    std::uintptr_t cur = view;
    for (unsigned hop = 0; hop < 16; ++hop) {
        std::uintptr_t meta = 0;
        if (!ReadPtr(cur + 0xa0u, meta, read)) return ViewNameRead::Failed;
        if (meta) {
            std::uintptr_t metaFlag = 0;
            if (!ReadPtr(meta + 0x08u, metaFlag, read)) return ViewNameRead::Failed;
            if (metaFlag) {
                if (!ReadPtr(cur + 0x38u, cur, read) || !cur) return ViewNameRead::Failed;
                continue;
            }
        }
        break;
    }
    std::uintptr_t namePtr = 0;
    if (!ReadPtr(cur + 0x108u, namePtr, read) || !namePtr) return ViewNameRead::Failed;
    // 分块或逐字节只读视图名，避免跨页边界整块读取失败。
    // Read the view name safely up to NUL so a trailing page boundary does not reject valid strings.
    for (std::size_t i = 0; i + 1 < outSize; ++i) {
        char ch = 0;
        if (!read(namePtr + i, &ch, 1)) return ViewNameRead::Failed;
        out[i] = ch;
        if (ch == '\0') return i > 0 ? ViewNameRead::Ok : ViewNameRead::Empty;
    }
    out[outSize - 1] = '\0';
    return ViewNameRead::Ok;
}

// UI 节点呈现判定结果：确认未呈现、确认已呈现与读取失败。
// UI node presence result: confirmed not presented, confirmed presented, and read failure.
enum class UiPresence { NotPresented, Presented, ReadFailed };

UiPresence IsUiNodePresented(std::uintptr_t rootNode, GameMemoryReadBytes read) {
    if (!rootNode) return UiPresence::NotPresented;
    std::uintptr_t visited[32]{};
    std::uintptr_t cur = rootNode;
    for (std::size_t hop = 0; hop < 32 && cur; ++hop) {
        for (std::size_t i = 0; i < hop; ++i) {
            if (visited[i] == cur) return UiPresence::NotPresented;
        }
        visited[hop] = cur;
        std::uint8_t flags = 0;
        if (!ReadU8(cur + 0xb8u, flags, read)) return UiPresence::ReadFailed;
        if ((flags & 0x20u) != 0 || (flags & 0x40u) == 0) return UiPresence::NotPresented;
        if (hop == 0) {
            std::uintptr_t visState = 0;
            if (!ReadPtr(cur + 0xa0u, visState, read)) return UiPresence::ReadFailed;
            if (visState) {
                std::uintptr_t status = 0;
                if (!ReadPtr(visState + 0x08u, status, read)) return UiPresence::ReadFailed;
                if (status != 0) return UiPresence::NotPresented;
            }
        }
        if (!ReadPtr(cur + 0x38u, cur, read)) return UiPresence::ReadFailed;
    }
    // 循环结束后父链必须已经走到空节点：跳数耗尽仍非空说明链过长或存在环，不能判定为已呈现。
    // After the loop the parent chain must have reached null: exhausting the hop budget while still non-null means the chain is too long or cyclic and cannot count as presented.
    return cur == 0 ? UiPresence::Presented : UiPresence::NotPresented;
}

UiPresence IsUiViewPresented(std::uintptr_t view, GameMemoryReadBytes read) {
    std::uintptr_t holder = 0;
    if (!ReadPtr(view + 0xa0u, holder, read)) return UiPresence::ReadFailed;
    if (holder && !ReadPtr(holder + 0x28u, holder, read)) return UiPresence::ReadFailed;
    if (!holder) return UiPresence::NotPresented;
    std::uintptr_t container = 0;
    if (!ReadPtr(holder + 0x120u, container, read)) return UiPresence::ReadFailed;
    if (!container) return UiPresence::NotPresented;
    std::uintptr_t state = 0;
    if (!ReadPtr(container + 0xa0u, state, read)) return UiPresence::ReadFailed;
    if (state) {
        std::uintptr_t busy = 0;
        if (!ReadPtr(state + 0x08u, busy, read)) return UiPresence::ReadFailed;
        if (busy != 0) return UiPresence::NotPresented;
    }
    std::uint32_t count = 0;
    if (!ReadU32(container + 0x48u, count, read)) return UiPresence::ReadFailed;
    if (count == 0) return UiPresence::NotPresented;
    std::uintptr_t arr = 0;
    if (!ReadPtr(container + 0x40u, arr, read)) return UiPresence::ReadFailed;
    if (!arr) return UiPresence::NotPresented;
    std::uintptr_t rootNode = 0;
    if (state) {
        std::uintptr_t alt = 0;
        if (!ReadPtr(state + 0x70u, alt, read)) return UiPresence::ReadFailed;
        if (alt) {
            if (count == 1) return UiPresence::NotPresented;
            std::uint32_t idx = 0;
            if (!ReadU32(state + 0xa0u, idx, read)) return UiPresence::ReadFailed;
            if (!ReadPtr(arr + (idx > 0 ? 0u : 8u), rootNode, read)) return UiPresence::ReadFailed;
        } else {
            if (!ReadPtr(arr, rootNode, read)) return UiPresence::ReadFailed;
        }
    } else {
        if (!ReadPtr(arr, rootNode, read)) return UiPresence::ReadFailed;
    }
    return IsUiNodePresented(rootNode, read);
}
bool IsGameMenuViewName(const char* name) noexcept {
    if (!name || !name[0]) return false;
    static constexpr const char* kMenuViews[] = {
        "InventoryEquipmentPanel",
        "ItemEquipSlotMenu",
        "ItemGiftInventory",
        "QuestMenuPanel",
        "QuestMenuPanel2",
        "DailyQuestMenuPanel",
        "FactionQuestMenuPanel",
        "ChallengeMenuPanel2",
        "KnowledgePanel2",
        "SkillTreePanel",
        "VisioneLibraryPanel",
        "FactionManagementPanel",
        "MercenaryMoveItemPanel",
        "MercenarySpawnSlotMenu",
        "VehicleMoveItemPanel",
        "MainMenuView2",
        "MainMenuDimmedView",
        "WorldMapView",
        "WorldMapObserverPanel",
        "SettingsView",
        "SubSettingsView",
        "SettingView",
        "GamePauseView",
        "NpcStoreBuyView",
        "NpcStoreSellView",
        "NpcStoreTradeBuyView",
        "NpcStoreTradeSellView",
        "CharacterView",
        "CharacterListView",
        "HorseStableView",
        "ShipInventoryView",
        "VehicleInventoryView",
        "VehicleEquipmentView",
        "KeyMapView",
        "ModalMessageView",
        "PopupView",
        "PlayGuideView",
        "ArtifactListView",
        "PetView",
        "GamePadInputCustomizingView",
        "InputCustomizingView",
        "DownloadContentsView",
        "CrossSaveManagementPanel",
        "ChangeCharacterNoticePanel",
        "PhotoModePanel",
        "SystemView",
        "LicenseView",
        "LogoutView",
    };
    for (const char* candidate : kMenuViews) {
        if (std::strcmp(name, candidate) == 0) return true;
    }
    return false;
}
} // namespace

GameMenuState ReadGameMenuState(const GameMenuContract& contract, std::uintptr_t baseAddress, GameMemoryReadBytes read,
                                char* matchedViewOut = nullptr, std::size_t matchedViewOutSize = 0) {
    if (matchedViewOut && matchedViewOutSize > 0) matchedViewOut[0] = '\0';
    if (!contract.uiRootRegistrySlot || !contract.viewsOffset || !contract.viewCountOffset ||
        !ValidOffset(contract.uiManagerArrayOffset) || !read ||
        contract.uiRootRegistrySlot > std::numeric_limits<std::uintptr_t>::max() - baseAddress) {
        return GameMenuState::Unknown;
    }
    std::uintptr_t registry = 0;
    if (!ReadPtr(baseAddress + contract.uiRootRegistrySlot, registry, read) || !registry) return GameMenuState::Unknown;
    std::uintptr_t managers = 0;
    if (!ReadPtr(registry + contract.uiManagerArrayOffset, managers, read) || !managers) return GameMenuState::Unknown;
    // 索引 0（+0x00）对应主游戏 UIManager（包含所有游戏界面与菜单视图）。
    // Index 0 (+0x00) selects the main GamePlay UIManager containing all gameplay and menu views.
    std::uintptr_t uiManager = 0;
    if (!ReadPtr(managers, uiManager, read) || !uiManager) return GameMenuState::Unknown;
    std::uintptr_t views = 0;
    std::uint32_t count = 0;
    if (!ReadPtr(uiManager + contract.viewsOffset, views, read) ||
        !ReadU32(uiManager + contract.viewCountOffset, count, read) || !views || count == 0) {
        return GameMenuState::Unknown;
    }
    const std::uint32_t limit = std::min<std::uint32_t>(count, 512u);
    // 枚举不完整（读取失败或视图数超过扫描上限）时不能发布为明确的关闭状态，应返回 Unknown。
    // An incomplete enumeration (read failures or more views than the scan cap) must not be published as a definite closed state; Unknown is returned instead.
    bool incomplete = count > limit;
    for (std::uint32_t i = 0; i < limit; ++i) {
        std::uintptr_t view = 0;
        if (!ReadPtr(views + static_cast<std::uintptr_t>(i) * sizeof(void*), view, read)) {
            incomplete = true;
            continue;
        }
        if (!view) continue;
        char name[64]{};
        const ViewNameRead nameRead = ReadViewName(view, name, sizeof(name), read);
        if (nameRead == ViewNameRead::Failed) {
            incomplete = true;
            continue;
        }
        if (nameRead == ViewNameRead::Empty) continue;
        if (!IsGameMenuViewName(name)) continue;
        const UiPresence presence = IsUiViewPresented(view, read);
        if (presence == UiPresence::ReadFailed) {
            incomplete = true;
            continue;
        }
        if (presence == UiPresence::Presented) {
            if (matchedViewOut && matchedViewOutSize > 0) {
                std::snprintf(matchedViewOut, matchedViewOutSize, "%s", name);
            }
            return GameMenuState::Open;
        }
    }
    return incomplete ? GameMenuState::Unknown : GameMenuState::Closed;
}

GameMenuState ReadGameMenuState(const GameMenuContract& contract, std::uintptr_t baseAddress, GameMemoryReadBytes read) {
    return ReadGameMenuState(contract, baseAddress, read, nullptr, 0);
}

void InitializeGameSession() {
    activeContract = {};
    activeMenuContract = {};
    imageBase = 0;
    state.store(GameSessionState::Unknown, std::memory_order_release);
    menuState.store(GameMenuState::Unknown, std::memory_order_release);
    const auto* image = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    SIZE_T copied = 0;
    if (!image || !ReadProcessMemory(GetCurrentProcess(), image, &dos, sizeof(dos), &copied) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < sizeof(dos) || dos.e_lfanew > 1048576 ||
        !ReadProcessMemory(GetCurrentProcess(), image + dos.e_lfanew, &nt, sizeof(nt), &copied)) return;
    // 映像只扫描一次；无法识别的游戏更新保留未知状态，玩家仍能手动选择背景。
    // Scan the image once; unrecognized game updates stay unknown and players can still select a background manually.
    GameSessionContract contract{};
    if (FindLoadedContract(image, nt.OptionalHeader.SizeOfImage, contract)) {
        activeContract = contract;
        imageBase = reinterpret_cast<std::uintptr_t>(image);
        LogInfo("Game session detection: local actor contract verified (slot=0x%zx offsets=0x%zx/0x%zx/0x%zx)",
                contract.slot, contract.managerOffset, contract.activeUserOffset, contract.actorOffset);
    } else {
        LogInfo("Game session detection: unavailable for this image");
    }
    GameMenuContract menuContract{};
    if (FindLoadedMenuContract(image, nt.OptionalHeader.SizeOfImage, menuContract)) {
        activeMenuContract = menuContract;
        if (!imageBase) imageBase = reinterpret_cast<std::uintptr_t>(image);
        LogInfo("Game menu detection: UIManager contract verified (slot=0x%zx array=0x%zx views=0x%zx/0x%zx)",
                menuContract.uiRootRegistrySlot, menuContract.uiManagerArrayOffset,
                menuContract.viewsOffset, menuContract.viewCountOffset);
    } else {
        LogInfo("Game menu detection: unavailable for this image");
    }
    PollGameSession();
}
void PollGameSession() {
    const GameSessionState session =
        (imageBase && activeContract.slot) ? ReadGameSession(activeContract, imageBase, ReadPointer) : GameSessionState::Unknown;
    const GameSessionState prevSession = state.exchange(session, std::memory_order_release);
    if (session != prevSession) {
        LogInfo("Game session state -> %s",
                session == GameSessionState::Playing ? "Playing" :
                session == GameSessionState::Frontend ? "Frontend" : "Unknown");
    }
    char matchedView[64]{};
    const GameMenuState menu =
        (imageBase && activeMenuContract.uiRootRegistrySlot && session == GameSessionState::Playing)
            ? ReadGameMenuState(activeMenuContract, imageBase, ReadBytes, matchedView, sizeof(matchedView))
            : GameMenuState::Unknown;
    const GameMenuState prevMenu = menuState.exchange(menu, std::memory_order_release);
    if (menu != prevMenu) {
        LogInfo("Game menu state -> %s%s%s",
                menu == GameMenuState::Open ? "Open" :
                menu == GameMenuState::Closed ? "Closed" : "Unknown",
                matchedView[0] ? " view=" : "",
                matchedView[0] ? matchedView : "");
    }
}
GameSessionState GetGameSessionState() noexcept { return state.load(std::memory_order_acquire); }
GameMenuState GetGameMenuState() noexcept { return menuState.load(std::memory_order_acquire); }
}
