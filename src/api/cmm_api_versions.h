// 内部版本适配器仅向分派器暴露复制入口，分派器不依赖任何版本的数据结构。
// Version adapters expose only copy entry points internally; dispatch does not depend on version-specific data layouts.
#pragma once
#include <cstdint>

namespace cmm::api {
int CopyV1(void* out_api, std::uint32_t out_size);
}
