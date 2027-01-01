#pragma once

// 沿用 World Builder 的左右手系与翻滚。升降始终沿世界 Y 轴。
// Follow World Builder's handedness and camera roll. Vertical travel always follows world Y.
static void moveAlongCamera(Pose& p, float forward, float right, float vertical) {
    float r[3], u[3], f[3];
    std::lock_guard lock(poseLock);
    cameraAxes(p.yaw, p.pitch, p.roll, r, u, f);
    p.x += f[0] * forward + r[0] * right;
    p.y += f[1] * forward + r[1] * right + vertical;
    p.z += f[2] * forward + r[2] * right;
}

// 工作线程在两次游戏回调之间仍可移动。渲染和剔除只使用同一份场景快照。
// The worker can move between game callbacks. Rendering and culling share one scene snapshot.
struct ScenePose {
    float world[3], right[3], up[3], forward[3];
    uint64_t revision;

    void capture(float* xf) {
        if (!g_init) {
            int16_t tile[2];
            memcpy(tile, xf + 10, sizeof tile);
            g_pos[0] = xf[7] + tile[0] * 1000.f;
            g_pos[1] = xf[8];
            g_pos[2] = xf[9] + tile[1] * 1000.f;
            float m[9];
            QToM(xf + 3, m);
            g_yaw = atan2f(m[6], m[8]) * 57.2957795f;
            g_pitch = asinf(std::clamp(m[7], -1.f, 1.f)) * 57.2957795f;
            auto sign = [](const float* a, const float* b) {
                return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] >= 0 ? 1.f : -1.f;
            };
            g_rightSign = g_upSign = 1;
            BaseAxes(g_yaw, g_pitch, right, up, forward);
            g_rightSign = sign(right, m);
            g_upSign = g_rightSign * sign(up, m + 3);
            g_init = true;
        }
        revision = poseRevision;
        memcpy(world, g_pos, sizeof world);
        cameraAxes(g_yaw, g_pitch, bank, right, up, forward);
        float m[9];
        memcpy(m, right, sizeof right);
        memcpy(m + 3, up, sizeof up);
        memcpy(m + 6, forward, sizeof forward);
        MToQ(m, xf + 3);
        // X 和 Z 按千米向零截断分块，负坐标保留负余量。Y 不分块。
        // Partition X and Z by truncating kilometres toward zero. Keep signed remainders and absolute Y.
        int16_t tile[2] = {int16_t(world[0] * .001), int16_t(world[2] * .001)};
        xf[7] = world[0] - tile[0] * 1000.f;
        xf[8] = world[1];
        xf[9] = world[2] - tile[1] * 1000.f;
        memcpy(xf + 10, tile, sizeof tile);
    }
    void render(float* m, float* pos, float* relative) const {
        for (int i = 0; i < 3; ++i) {
            m[4 * i] = right[i];
            m[4 * i + 1] = up[i];
            m[4 * i + 2] = forward[i];
            // 渲染器的局部原点可能不同于场景对象的分块，保留游戏传入的偏移。
            // Preserve the renderer's origin, which can differ from the scene object's tile.
            relative[i] = world[i] - (pos[i] - relative[i]);
            pos[i] = world[i];
        }
    }
};
static ScenePose scenePose{};
static void(__fastcall* g_origSetXf)(void*, const float*, uint8_t, uint8_t);
static void __fastcall HookSetXf(void* obj, const float* xf, uint8_t a, uint8_t b) {
    alignas(16) float local[12]{};
    if ((uintptr_t)_ReturnAddress() == g_camSyncRet && xf) {
        std::lock_guard lock(poseLock);
        if (g_on && ReadBytes((uintptr_t)xf, local, 44)) {
            scenePose.capture(local);
            xf = local;
        }
    }
    g_origSetXf(obj, xf, a, b);
}

static void*(__fastcall* g_origSetCamPose)(void*, const float*, const float*, const float*, const float*,
                                           const float*, void*);
static void* __fastcall HookSetCamPose(void* cam, const float* rot, const float* pos, const float* a,
                                       const float* tp, const float* eye, void* c) {
    alignas(16) float m[16], world[4]{}, relative[4]{};
    uint64_t revision = 0;
    {
        std::lock_guard lock(poseLock);
        if (g_on && g_init && rot && pos && tp && (uintptr_t)cam == RendererCamera() &&
            ReadBytes((uintptr_t)rot, m, sizeof m) && ReadBytes((uintptr_t)pos, world, 12) &&
            ReadBytes((uintptr_t)tp, relative, 12)) {
            scenePose.render(m, world, relative);
            revision = scenePose.revision;
            rot = m;
            pos = world;
            tp = relative;
        }
    }
    auto result = g_origSetCamPose(cam, rot, pos, a, tp, eye, c);
    acknowledgePose(revision);
    return result;
}
