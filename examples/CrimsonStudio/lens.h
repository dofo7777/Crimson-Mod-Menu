#pragma once
// 游戏照片模式按顺序提交对焦距离、焦距、光圈和散景核大小。默认值取自相机构造函数。
// Photo mode submits distance, focal length, aperture and bokeh kernel in order. Defaults come from the camera constructor.
struct LensValues {
    float distance = 3.f, focal = 45.f, aperture = 8.f, bokeh = 3.f;
};
static_assert(sizeof(LensValues) == 16);
struct LensRequest {
    LensValues values;
    float degrees = 0;
    bool dof = false;
};
static LensRequest lens;
static std::atomic<bool> focusReady, projectionReady;

struct PhotoCall {
    uintptr_t target = 0, resume = 0;
    int flag = 0, data = 0;
    bool resolve() {
        // 使用游戏读取景深开关后复制四个浮点数的调用点推导字段。
        // Find the consumer that checks the camera flag and copies four floats into the game's depth pass.
        const auto site = namedSite("4C 8D 4D 00 4C 8D 45 ?? 48 8D 55 ?? 49 8B CA E8 ?? ?? ?? ?? 4D 85 FF 74 ??");
        if (!site)
            return false;
        resume = site + 20;
        target = resume + field32(resume - 4);
        auto caller = FunctionRange::enclosing(site);
        const auto copy = caller.unique("C5 F8 10 8D ?? ?? ?? ?? C5 F8 11 4C 24 48 48 8B 06");
        const auto check = caller.unique("80 BD ?? ?? ?? ?? 00 74 ?? C7 44 24 40 02 00 00 00");
        if (!isFunctionStart(target) || !copy || !check || check < resume || check >= copy)
            return false;
        flag = field32(check + 2);
        data = field32(copy + 4);
        return flag > 0 && flag < 0x400 && data == flag + 4;
    }
    void apply(uintptr_t object, const LensValues& values) const {
        const unsigned char enabled = 1;
        if (WriteBytes(object + data, &values, sizeof values))
            WriteBytes(object + flag, &enabled, sizeof enabled);
    }
};
static PhotoCall photoCall;
using EvaluateFn = uintptr_t (*)(void*, void*, void*, uintptr_t);
static EvaluateFn evaluateOriginal;
static uintptr_t evaluateCamera(void* self, void* view, void* projection, uintptr_t result) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    auto status = evaluateOriginal(self, view, projection, result);
    // 仅修改景深调用方的栈上临时结果，其他相机、反射和游戏保存的参数均不变。
    // Override only the depth consumer's stack result. Leave other cameras, reflections and saved settings alone.
    if (result && caller == photoCall.resume) {
        std::lock_guard lock(poseLock);
        if (g_on && lens.dof)
            photoCall.apply(result, lens.values);
    }
    return status;
}
// 从相机虚表验证复制两行矩阵块并保存近裁面和视场角的入口。
// Identify the camera method that copies both matrix blocks and stores the near plane and field of view.
static uintptr_t projectionSetter() {
    const auto pointer = child(g_camVt, 11 * sizeof(uintptr_t));
    if (!pointer)
        return 0;
    const auto entry = g_base + (pointer - tableAddress(g_base));
    if (!entry || !isFunctionStart(entry))
        return 0;
    return FunctionRange::enclosing(entry).unique(
               "C5 FC 10 02 C5 FC 11 41 08 C5 FC 10 4A 20 C5 FC 11 49 28 C5 FA 11 91 ?? ?? ?? ?? C5 FA 11 99")
               ? entry
               : 0;
}
using ProjectionFn = void (*)(uintptr_t, const float*, float, float);
static ProjectionFn projectionOriginal;
static bool projectLens(float* m, float degrees, float& radians) {
    if (!(degrees > 0 && degrees < 180) || m[11] != 1.f || m[15] != 0.f || !(m[0] > 0 && m[5] > 0))
        return false;
    const float ratio = m[0] / m[5];
    radians = degrees * 0.01745329252f;
    m[5] = 1.f / std::tan(radians * .5f);
    m[0] = ratio * m[5];
    return true;
}
static void setProjection(uintptr_t camera, const float* matrix, float nearPlane, float radians) {
    float degrees = 0;
    if (matrix && camera == RendererCamera()) {
        std::lock_guard lock(poseLock);
        if (g_on)
            degrees = lens.degrees;
    }
    // 保留原始宽高比、抖动与深度映射，交给游戏同步投影和视锥参数。
    // Preserve aspect, jitter and depth mapping while the game synchronizes the matrix and frustum parameters.
    alignas(32) float adjusted[16];
    if (degrees && ReadBytes(reinterpret_cast<uintptr_t>(matrix), adjusted, sizeof adjusted) &&
        projectLens(adjusted, degrees, radians))
        matrix = adjusted;
    projectionOriginal(camera, matrix, nearPlane, radians);
}
static void installLens() {
    if (photoCall.resolve())
        focusReady = InstallInternalHook(reinterpret_cast<void*>(photoCall.target), (void*)evaluateCamera,
                                         (void**)&evaluateOriginal, "photo");
    if (auto entry = projectionSetter())
        projectionReady = InstallInternalHook(reinterpret_cast<void*>(entry), (void*)setProjection,
                                              (void**)&projectionOriginal, "projection");
    Log("Lens hooks projection=%d depth=%d", int(projectionReady.load()), int(focusReady.load()));
}
