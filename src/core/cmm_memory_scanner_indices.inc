// 通用指针槽、函数入口和跳板索引；运行时与离线扫描共用。
// Generic pointer-slot, function-entry, and detour indices shared by runtime and offline scans.
struct FunctionEntryDetour {
  std::size_t overwrittenBytes = 0;
  const std::uint8_t* destination = nullptr;
  const char* encoding = nullptr;
};
struct PointerSlotIndexEntry {
  std::uintptr_t target = 0;
  void** slot = nullptr;
};

struct PointerSlotDataRange {
  const std::uint8_t* begin = nullptr;
  const std::uint8_t* end = nullptr;
};

struct PointerSlotImageRange {
  std::uintptr_t begin = 0;
  std::uintptr_t end = 0;
};

std::mutex g_pointerSlotIndexMutex;
ImageView g_pointerSlotIndexImage{};
// 缓存映像的身份戳（PE 时间戳），与基址、大小共同防止卸载后新映像复用旧索引。
// Identity stamp (PE timestamp) of the cached image; together with base and size it prevents a new image from reusing a stale index after an unload.
std::uint32_t g_pointerSlotIndexStamp = 0;
bool g_pointerSlotIndexAttempted = false;
std::atomic<bool> g_pointerSlotIndexReady{false};
std::vector<PointerSlotIndexEntry> g_pointerSlotIndex;
std::vector<PointerSlotDataRange> g_pointerSlotDataRanges;

bool BuildPointerSlotIndexLocked(const ImageView& image) {
  if (g_pointerSlotIndexAttempted &&
      g_pointerSlotIndexImage.base == image.base &&
      g_pointerSlotIndexImage.size == image.size &&
      g_pointerSlotIndexStamp == ImageStamp(image))
    return g_pointerSlotIndexReady;


  g_pointerSlotIndex.clear();
  g_pointerSlotDataRanges.clear();
  g_pointerSlotIndexImage = image;
  g_pointerSlotIndexStamp = ImageStamp(image);
  g_pointerSlotIndexAttempted = true;
  g_pointerSlotIndexReady = false;
  if (!image.base || !image.headers) return false;

  try {
    const std::uint16_t sectionCount =
        image.headers->FileHeader.NumberOfSections;
    if (sectionCount == 0 || sectionCount > 96) return false;
    const auto* sections = IMAGE_FIRST_SECTION(image.headers);
    const std::size_t sectionOffset = static_cast<std::size_t>(
        reinterpret_cast<const std::uint8_t*>(sections) - image.base);
    const std::size_t sectionBytes =
        static_cast<std::size_t>(sectionCount) * sizeof(IMAGE_SECTION_HEADER);
    if (sectionOffset > image.size || sectionBytes > image.size - sectionOffset ||
        !IsReadableMemory(sections, sectionBytes))
      return false;

    std::vector<PointerSlotImageRange> executableRanges;
    std::vector<PointerSlotDataRange>& dataRanges = g_pointerSlotDataRanges;
    executableRanges.reserve(sectionCount);
    dataRanges.reserve(sectionCount);
    for (std::uint16_t index = 0; index < sectionCount; ++index) {
      const IMAGE_SECTION_HEADER& section = sections[index];
      const std::size_t size =
          static_cast<std::size_t>(section.Misc.VirtualSize);
      if (size == 0) continue;
      if (section.VirtualAddress >= image.size ||
          size > image.size - section.VirtualAddress)
        return false;
      const std::uint8_t* const data = image.base + section.VirtualAddress;
      if (!IsReadableMemory(data, size)) return false;
      if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) {
        const std::uintptr_t begin =
            reinterpret_cast<std::uintptr_t>(data);
        if (size > std::numeric_limits<std::uintptr_t>::max() - begin)
          return false;
        executableRanges.push_back({begin, begin + size});
      } else {
        dataRanges.push_back({data, data + size});
      }
    }
    std::sort(dataRanges.begin(), dataRanges.end(),
              [](const PointerSlotDataRange& left,
                 const PointerSlotDataRange& right) {
                return left.begin < right.begin;
              });
    for (std::size_t index = 1; index < dataRanges.size(); ++index) {
      if (dataRanges[index].begin < dataRanges[index - 1].end)
        return false;
    }
    if (executableRanges.empty()) return false;
    std::sort(executableRanges.begin(), executableRanges.end(),
              [](const PointerSlotImageRange& left,
                 const PointerSlotImageRange& right) {
                return left.begin < right.begin;
              });
    for (std::size_t index = 1; index < executableRanges.size(); ++index) {
      if (executableRanges[index].begin < executableRanges[index - 1].end)
        return false;
    }

    for (const PointerSlotDataRange& range : dataRanges) {
      const std::size_t size =
          static_cast<std::size_t>(range.end - range.begin);
      if (size < sizeof(void*)) continue;
      for (std::size_t offset = 0;
           offset <= size - sizeof(void*);
           offset += alignof(void*)) {
        const void* value = nullptr;
        std::memcpy(&value, range.begin + offset, sizeof(value));
        const std::uintptr_t address =
            reinterpret_cast<std::uintptr_t>(value);
        const auto executable = std::upper_bound(
            executableRanges.begin(), executableRanges.end(), address,
            [](std::uintptr_t needle, const PointerSlotImageRange& candidate) {
              return needle < candidate.begin;
            });
        if (executable == executableRanges.begin()) continue;
        const PointerSlotImageRange& candidate = *(executable - 1);
        if (address < candidate.begin || address >= candidate.end) continue;
        g_pointerSlotIndex.push_back({
            address, reinterpret_cast<void**>(
                         const_cast<std::uint8_t*>(range.begin + offset))});
      }
    }
    std::sort(g_pointerSlotIndex.begin(), g_pointerSlotIndex.end(),
              [](const PointerSlotIndexEntry& left,
                 const PointerSlotIndexEntry& right) {
                return left.target < right.target;
              });
    g_pointerSlotIndexReady = true;
  } catch (...) {
    g_pointerSlotIndex.clear();
    g_pointerSlotDataRanges.clear();
    g_pointerSlotIndexReady = false;
  }


  return g_pointerSlotIndexReady;
}
bool IsReadableImageDataRange(const ImageView& image, const void* pointer,
                              std::size_t size) {
  if (!pointer || size == 0 ||
      !g_pointerSlotIndexReady.load(std::memory_order_acquire) ||
      g_pointerSlotIndexImage.base != image.base ||
      g_pointerSlotIndexImage.size != image.size ||
      g_pointerSlotIndexStamp != ImageStamp(image))
    return false;
  const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(pointer);
  if (size > std::numeric_limits<std::uintptr_t>::max() - address)
    return false;
  const auto range = std::upper_bound(
      g_pointerSlotDataRanges.begin(), g_pointerSlotDataRanges.end(), address,
      [](std::uintptr_t needle, const PointerSlotDataRange& candidate) {
        return needle < reinterpret_cast<std::uintptr_t>(candidate.begin);
      });
  if (range == g_pointerSlotDataRanges.begin()) return false;
  const PointerSlotDataRange& candidate = *(range - 1);
  const std::uintptr_t begin =
      reinterpret_cast<std::uintptr_t>(candidate.begin);
  const std::uintptr_t end =
      reinterpret_cast<std::uintptr_t>(candidate.end);
  return address >= begin && address < end && size <= end - address;
}

void** FindUniquePointerSlot(const ImageView& image,
                             const std::uint8_t* target,
                             std::uint32_t* matchCount) {
  if (matchCount) *matchCount = 0;
  if (!image.base || !target) return nullptr;
  const std::uintptr_t targetAddress =
      reinterpret_cast<std::uintptr_t>(target);
  std::lock_guard<std::mutex> indexLock(g_pointerSlotIndexMutex);
  if (!BuildPointerSlotIndexLocked(image)) return nullptr;

  const auto first = std::lower_bound(
      g_pointerSlotIndex.begin(), g_pointerSlotIndex.end(), targetAddress,
      [](const PointerSlotIndexEntry& entry, std::uintptr_t address) {
        return entry.target < address;
      });
  const auto last = std::upper_bound(
      first, g_pointerSlotIndex.end(), targetAddress,
      [](std::uintptr_t address, const PointerSlotIndexEntry& entry) {
        return address < entry.target;
      });
  const std::size_t matches =
      static_cast<std::size_t>(last - first);
  if (matchCount)
    *matchCount = static_cast<std::uint32_t>(std::min<std::size_t>(
        matches, std::numeric_limits<std::uint32_t>::max()));
  return matches == 1 ? first->slot : nullptr;
}
bool ResolveSignedRelativeAddress(const std::uint8_t* instruction,
                                  std::size_t instructionSize,
                                  std::int32_t displacement,
                                  const std::uint8_t** destination) {
  if (!instruction || !destination) return false;
  const std::uintptr_t address =
      reinterpret_cast<std::uintptr_t>(instruction);
  if (instructionSize >
      std::numeric_limits<std::uintptr_t>::max() - address)
    return false;
  const std::uintptr_t next = address + instructionSize;
  if (displacement < 0) {
    const std::uintptr_t magnitude = static_cast<std::uintptr_t>(
        -static_cast<std::int64_t>(displacement));
    if (magnitude > next) return false;
    *destination = reinterpret_cast<const std::uint8_t*>(next - magnitude);
    return true;
  }
  const std::uintptr_t positive = static_cast<std::uintptr_t>(displacement);
  if (positive > std::numeric_limits<std::uintptr_t>::max() - next)
    return false;
  *destination = reinterpret_cast<const std::uint8_t*>(next + positive);
  return true;
}
bool DecodeFunctionEntryDetour(const std::uint8_t* entry,
                              FunctionEntryDetour* detour) {
  if (detour) *detour = {};
  if (!entry || !detour || !IsReadableMemory(entry, 2)) return false;

  const std::uint8_t* destination = nullptr;
  std::size_t overwrittenBytes = 0;
  const char* encoding = nullptr;
  if (entry[0] == 0xe9) {
    std::int32_t displacement = 0;
    if (!IsReadableMemory(entry, 5)) return false;
    std::memcpy(&displacement, entry + 1, sizeof(displacement));
    if (!ResolveSignedRelativeAddress(entry, 5, displacement, &destination))
      return false;
    overwrittenBytes = 5;
    encoding = "rel32_jump";
  } else if (entry[0] == 0xeb) {
    if (!IsReadableMemory(entry, 2) ||
        !ResolveSignedRelativeAddress(
            entry, 2, static_cast<std::int8_t>(entry[1]), &destination))
      return false;
    overwrittenBytes = 2;
    encoding = "rel8_jump";
  } else if (entry[0] == 0xff && entry[1] == 0x25) {
    std::int32_t displacement = 0;
    if (!IsReadableMemory(entry, 6)) return false;
    std::memcpy(&displacement, entry + 2, sizeof(displacement));
    const std::uint8_t* pointerSlot = nullptr;
    if (!ResolveSignedRelativeAddress(entry, 6, displacement, &pointerSlot) ||
        !IsReadableMemory(pointerSlot, sizeof(destination)))
      return false;
    std::memcpy(&destination, pointerSlot, sizeof(destination));
    overwrittenBytes = displacement == 0 ? 14 : 6;
    encoding = displacement == 0 ? "rip_indirect_jump_inline"
                                 : "rip_indirect_jump";
    if (displacement == 0 && !IsReadableMemory(entry, overwrittenBytes))
      return false;
  } else if (entry[0] == 0x48 && entry[1] == 0xb8) {
    if (!IsReadableMemory(entry, 12) ||
        entry[10] != 0xff || entry[11] != 0xe0)
      return false;
    std::memcpy(&destination, entry + 2, sizeof(destination));
    overwrittenBytes = 12;
    encoding = "mov_rax_jump_rax";
  } else if (entry[0] == 0x49 &&
             (entry[1] == 0xbb || entry[1] == 0xba)) {
    if (!IsReadableMemory(entry, 13) ||
        entry[10] != 0x41 || entry[11] != 0xff ||
        entry[12] != (entry[1] == 0xbb ? 0xe3 : 0xe2))
      return false;
    std::memcpy(&destination, entry + 2, sizeof(destination));
    overwrittenBytes = 13;
    encoding = entry[1] == 0xbb ? "mov_r11_jump_r11"
                                : "mov_r10_jump_r10";
  }
  if (!destination || destination == entry ||
      !IsExecutableMemory(destination))
    return false;
  detour->overwrittenBytes = overwrittenBytes;
  detour->destination = destination;
  detour->encoding = encoding;
  return true;
}

template <typename Callback>
void ForEachImageFunction(const ImageView& image, Callback callback) {
  if (!image.base || !image.headers ||
      image.headers->OptionalHeader.NumberOfRvaAndSizes <=
          IMAGE_DIRECTORY_ENTRY_EXCEPTION)
    return;
  const IMAGE_DATA_DIRECTORY& directory =
      image.headers->OptionalHeader.DataDirectory[
          IMAGE_DIRECTORY_ENTRY_EXCEPTION];
  if (directory.VirtualAddress == 0 ||
      directory.VirtualAddress >= image.size ||
      directory.Size < sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) ||
      directory.Size % sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) != 0 ||
      directory.Size > image.size - directory.VirtualAddress)
    return;
  const auto* entries = reinterpret_cast<const IMAGE_RUNTIME_FUNCTION_ENTRY*>(
      image.base + directory.VirtualAddress);
  const std::size_t count = directory.Size / sizeof(*entries);
  if (count > std::numeric_limits<std::size_t>::max() / sizeof(*entries) ||
      !IsReadableMemory(entries, count * sizeof(*entries)))
    return;

  const auto* sections = IMAGE_FIRST_SECTION(image.headers);
  const std::size_t sectionCount = image.headers->FileHeader.NumberOfSections;
  const std::uintptr_t sectionAddress =
      reinterpret_cast<std::uintptr_t>(sections);
  const std::uintptr_t imageAddress =
      reinterpret_cast<std::uintptr_t>(image.base);
  if (sectionCount == 0 || sectionCount > 96 || sectionAddress < imageAddress ||
      sectionCount > std::numeric_limits<std::size_t>::max() /
                         sizeof(IMAGE_SECTION_HEADER))
    return;
  const std::size_t sectionOffset =
      static_cast<std::size_t>(sectionAddress - imageAddress);
  const std::size_t sectionTableSize =
      sectionCount * sizeof(IMAGE_SECTION_HEADER);
  if (sectionOffset > image.size ||
      sectionTableSize > image.size - sectionOffset ||
      !IsReadableMemory(sections, sectionTableSize))
    return;

  struct ExecutableRange {
    DWORD begin = 0;
    DWORD end = 0;
  };
  std::array<ExecutableRange, 96> executableRanges{};
  std::size_t executableRangeCount = 0;
  for (std::size_t sectionIndex = 0; sectionIndex < sectionCount;
       ++sectionIndex) {
    const IMAGE_SECTION_HEADER& section = sections[sectionIndex];
    const std::size_t sectionSize = section.Misc.VirtualSize;
    if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 ||
        sectionSize == 0 || section.VirtualAddress >= image.size ||
        sectionSize > image.size - section.VirtualAddress ||
        sectionSize > std::numeric_limits<DWORD>::max() -
                          section.VirtualAddress)
      continue;
    if (!IsReadableMemory(image.base + section.VirtualAddress, sectionSize))
      continue;
    executableRanges[executableRangeCount++] = {
        section.VirtualAddress,
        static_cast<DWORD>(section.VirtualAddress + sectionSize)};
  }
  if (executableRangeCount == 0) return;

  for (std::size_t index = 0; index < count; ++index) {
    const IMAGE_RUNTIME_FUNCTION_ENTRY& entry = entries[index];
    if (entry.BeginAddress >= entry.EndAddress || entry.EndAddress > image.size)
      continue;
    bool executableSection = false;
    for (std::size_t rangeIndex = 0; rangeIndex < executableRangeCount;
         ++rangeIndex) {
      const ExecutableRange& range = executableRanges[rangeIndex];
      if (entry.BeginAddress >= range.begin && entry.EndAddress <= range.end) {
        executableSection = true;
        break;
      }
    }
    if (!executableSection) continue;
    callback(image.base + entry.BeginAddress, image.base + entry.EndAddress);
  }
}

struct CachedImageFunctionEntry {
  const std::uint8_t* begin = nullptr;
  const std::uint8_t* end = nullptr;
  std::size_t detourBytes = 0;
};

std::mutex g_functionEntryIndexMutex;
ImageView g_functionEntryIndexImage{};
// 缓存映像的身份戳（PE 时间戳），与基址、大小共同防止卸载后新映像复用旧索引。
// Identity stamp (PE timestamp) of the cached image; together with base and size it prevents a new image from reusing a stale index after an unload.
std::uint32_t g_functionEntryIndexStamp = 0;
bool g_functionEntryIndexAttempted = false;
std::vector<CachedImageFunctionEntry> g_functionEntryIndex;


bool HasPossibleFunctionEntryDetour(const std::uint8_t* entry) {
  return entry && (entry[0] == 0xe9 || entry[0] == 0xeb ||
      (entry[0] == 0xff && entry[1] == 0x25) ||
      (entry[0] == 0x48 && entry[1] == 0xb8) ||
      (entry[0] == 0x49 &&
       (entry[1] == 0xbb || entry[1] == 0xba)));
}
bool EnsureFunctionEntryIndex(const ImageView& image) {
  if (g_functionEntryIndexAttempted &&
      g_functionEntryIndexImage.base == image.base &&
      g_functionEntryIndexImage.size == image.size &&
      g_functionEntryIndexStamp == ImageStamp(image))
    return !g_functionEntryIndex.empty();


  g_functionEntryIndex.clear();
  g_functionEntryIndexImage = image;
  g_functionEntryIndexStamp = ImageStamp(image);
  g_functionEntryIndexAttempted = true;
  if (!image.base || !image.headers ||
      image.headers->OptionalHeader.NumberOfRvaAndSizes <=
          IMAGE_DIRECTORY_ENTRY_EXCEPTION)
    return false;
  const IMAGE_DATA_DIRECTORY& directory =
      image.headers->OptionalHeader.DataDirectory[
          IMAGE_DIRECTORY_ENTRY_EXCEPTION];
  if (directory.VirtualAddress == 0 ||
      directory.VirtualAddress >= image.size ||
      directory.Size < sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) ||
      directory.Size % sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) != 0 ||
      directory.Size > image.size - directory.VirtualAddress)
    return false;
  try {
    const std::size_t entryCount =
        directory.Size / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY);
    g_functionEntryIndex.reserve(entryCount);
    ForEachImageFunction(image, [&](const std::uint8_t* begin,
                                    const std::uint8_t* end) {
      std::size_t detourBytes = 0;
      if (end - begin >= 2 && HasPossibleFunctionEntryDetour(begin)) {
        FunctionEntryDetour detour{};
        if (DecodeFunctionEntryDetour(begin, &detour) &&
            detour.overwrittenBytes <=
                static_cast<std::size_t>(end - begin)) {
          detourBytes = detour.overwrittenBytes;
        }
      }
      g_functionEntryIndex.push_back({begin, end, detourBytes});
    });


  } catch (...) {
    g_functionEntryIndex.clear();
  }


  return !g_functionEntryIndex.empty();
}

