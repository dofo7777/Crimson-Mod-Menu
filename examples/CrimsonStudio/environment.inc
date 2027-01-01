// 在新布局中，雨雪共享节点容器，读取开关前额外解引用一次。通过各自的空节点默认值区分雨雪。
// The indirect layout reads a second pointer before testing the switch. Distinguish rain and snow by their null defaults.
static constexpr auto indirectRain =
    "48 8B 51 38 4C 8B D1 48 85 D2 B9 48 00 00 00 48 8D 42 20 48 0F 44 C1 4C 8B 08 49 8B 42 30 "
    "4D 8D 81 70 01 00 00 80 78 29 00 74 12 4D 85 C9 B8 98 01 00 00";
static constexpr auto indirectSnow =
    "48 8B 51 38 4C 8B D1 48 85 D2 B9 48 00 00 00 48 8D 42 20 48 0F 44 C1 4C 8B 08 49 8B 42 30 "
    "4D 8D 81 6C 01 00 00 80 78 29 00 74 12 4D 85 C9 B8 94 01 00 00";

static bool resolveIndirectRain() {
    auto candidates = ScanAll(indirectRain, 2);
    if (candidates.size() != 1)
        return false;
    g_rainGetter = candidates.front();
    g_weatherNodeContainer = 0x38;
    g_weatherChildSlot = 0x20;
    g_fieldOff[FRain] = 0x170;
    return true;
}