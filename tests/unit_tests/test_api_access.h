// 测试通过生产版本入口取得函数表，避免依赖未公开的内部符号。
// Tests acquire tables through the production version entry rather than private implementation symbols.
#pragma once
#include "crimson_mod_menu_api_v1.h"

inline const CrimsonModMenuApiV1& TestApi() {
    static const auto api = [] {
        CrimsonModMenuApiV1 result{};
        CrimsonModMenu_GetApi(CRIMSON_MOD_MENU_API_VERSION_1, &result, sizeof(result));
        return result;
    }();
    return api;
}
