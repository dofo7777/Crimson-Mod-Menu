#include "cmm_native_text.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_SFNT_NAMES_H
#include <windows.h>
#include <hb.h>
#include <hb-ot.h>
#include <SheenBidi/SheenBidi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <type_traits>
#include <utility>

namespace cmm::rendering {
namespace {

template<class T, auto Release>
using Resource = std::unique_ptr<std::remove_pointer_t<T>, decltype(Release)>;

bool ValidSize(float size) {
    return std::isfinite(size) && size >= 1.f && size <= 512.f;
}

// DirectWrite 默认渲染参数（gamma=1.8）对字形覆盖率做 gamma 校正后再混合：
// alpha' = round(255 * (alpha/255)^(1/1.8))。校正让边缘像元比线性面积覆盖率更“实”，
// 文字观感更饱满；gamma 越大边缘越粗。迁移前的 D2D DrawText 路径自带该校正，
// 而 FT_RENDER_MODE_NORMAL 产出线性覆盖率、图集按 UNORM 存储、混合发生在 sRGB 空间，
// 全链路没有任何 gamma 补偿，同字号下整体偏细偏灰。这里在栅格化时套用同一口径的 LUT。
// DirectWrite's default rendering params (gamma = 1.8) gamma-correct glyph coverage before
// blending: alpha' = round(255 * (alpha/255)^(1/1.8)). The correction makes edge pixels
// "fuller" than linear area coverage; a larger gamma bolds edges further. The pre-migration
// D2D DrawText path applied it implicitly, while FT_RENDER_MODE_NORMAL yields linear coverage,
// the atlas is stored as UNORM and blending happens in sRGB space — no gamma compensation
// anywhere, so text renders thinner and greyer at the same size. Apply the same LUT here.
const std::array<std::uint8_t, 256>& CoverageGammaLut() {
    static const auto lut = [] {
        std::array<std::uint8_t, 256> table{};
        for (unsigned i = 0; i < 256; ++i)
            table[i] = static_cast<std::uint8_t>(std::lround(255.0 * std::pow(i / 255.0, 1.0 / 1.8)));
        return table;
    }();
    return lut;
}

// 优先采用英文存储名称，与系统字体选择器现有的名称格式一致。
// Prefer the stored English name, matching the current font picker naming convention.
std::wstring ReadFamily(FT_Face face) {
    std::wstring best;
    int bestScore = 0;
    const auto count = FT_Get_Sfnt_Name_Count(face);
    for (FT_UInt i = 0; i < count; ++i) {
        FT_SfntName name{};
        if (FT_Get_Sfnt_Name(face, i, &name) || (name.name_id != 1 && name.name_id != 16) ||
            (name.platform_id != 0 && name.platform_id != 3) ||
            !name.string || !name.string_len || name.string_len % 2 || name.string_len > 510) continue;
        const bool english = name.platform_id == 3 && (name.language_id & 0x3ff) == 9;
        const int score = (english ? 4 : 0) + (name.name_id == 16 ? 2 : 1);
        if (score <= bestScore) continue;
        std::wstring family;
        family.reserve(name.string_len / 2);
        for (FT_UInt j = 0; j < name.string_len; j += 2)
            family.push_back(wchar_t((unsigned(name.string[j]) << 8) | name.string[j+1]));
        if (family.empty() || family.find(L'\0') != std::wstring::npos) continue;
        best = std::move(family);
        bestScore = score;
    }
    if (best.empty() && face->family_name) {
        const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, face->family_name, -1, nullptr, 0);
        if (count > 1 && count <= 256) {
            best.resize(size_t(count));
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, face->family_name, -1, best.data(), count))
                best.pop_back();
            else best.clear();
        }
    }
    return best;
}

}

struct NativeFont::Impl {
    std::vector<std::uint8_t> bytes;
    FT_Library library = nullptr;
    FT_Face face = nullptr;
    Resource<hb_font_t*, hb_font_destroy> font{nullptr, hb_font_destroy};
    // 保护 face 与 font 的互斥量：字体栈缓存把同一个 NativeFont 共享给排版、度量与渲染线程，
    // FT_Set_Char_Size/FT_Load_Glyph/hb_shape 都会修改共享状态，没有锁会数据竞争。
    // Mutex guarding face and font: the font stack cache shares one NativeFont across the layout, metrics and
    // render threads, and FT_Set_Char_Size/FT_Load_Glyph/hb_shape all mutate shared state — without the lock
    // that is a data race.
    std::mutex mutex;

    ~Impl() {
        font.reset();
        if (face) FT_Done_Face(face);
        if (library) FT_Done_FreeType(library);
    }
};

NativeFont::NativeFont(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {
    // A glyph atlas can outlive the layout and a new face can reuse its address.
    static std::atomic<std::uint64_t> nextId{1};
    cacheId_ = nextId.fetch_add(1, std::memory_order_relaxed);
}
NativeFont::~NativeFont() = default;

std::vector<NativeFaceInfo> NativeFont::Describe(const std::vector<std::uint8_t>& bytes) {
    std::vector<NativeFaceInfo> faces;
    if (bytes.empty() || bytes.size() > std::numeric_limits<FT_Long>::max()) return faces;
    FT_Library raw = nullptr;
    if (FT_Init_FreeType(&raw)) return faces;
    Resource<FT_Library, FT_Done_FreeType> library{raw, FT_Done_FreeType};
    FT_Long count = 1;
    for (FT_Long index = 0; index < count; ++index) {
        FT_Face face = nullptr;
        if (FT_New_Memory_Face(library.get(), bytes.data(), static_cast<FT_Long>(bytes.size()), index, &face)) continue;
        Resource<FT_Face, FT_Done_Face> owned{face, FT_Done_Face};
        if (index == 0) count = (std::min)(face->num_faces, FT_Long(256));
        if (!FT_IS_SCALABLE(face)) continue;
        auto family = ReadFamily(face);
        if (family.empty()) continue;
        const bool regular = !(face->style_flags & (FT_STYLE_FLAG_BOLD | FT_STYLE_FLAG_ITALIC));
        faces.push_back({std::move(family), static_cast<unsigned>(index), regular});
    }
    return faces;
}

std::unique_ptr<NativeFont> NativeFont::Open(std::vector<std::uint8_t> bytes, unsigned faceIndex) {
    if (bytes.empty() || bytes.size() > std::numeric_limits<FT_Long>::max() ||
        faceIndex > unsigned(std::numeric_limits<FT_Long>::max())) return {};
    auto impl = std::make_unique<Impl>();
    impl->bytes = std::move(bytes);
    if (FT_Init_FreeType(&impl->library) ||
        FT_New_Memory_Face(impl->library, impl->bytes.data(), static_cast<FT_Long>(impl->bytes.size()),
                           faceIndex, &impl->face)) return {};

    Resource<hb_blob_t*, hb_blob_destroy> blob{
        hb_blob_create(reinterpret_cast<const char*>(impl->bytes.data()),
                       static_cast<unsigned>(impl->bytes.size()), HB_MEMORY_MODE_READONLY, nullptr, nullptr),
        hb_blob_destroy};
    Resource<hb_face_t*, hb_face_destroy> face{hb_face_create(blob.get(), faceIndex), hb_face_destroy};
    if (hb_face_get_glyph_count(face.get()) == 0) return {};
    impl->font.reset(hb_font_create(face.get()));
    hb_ot_font_set_funcs(impl->font.get());
    return std::unique_ptr<NativeFont>(new NativeFont(std::move(impl)));
}

bool NativeFont::ShapeLine(std::string_view utf8, float pixelSize, std::vector<PositionedGlyph>& result) {
    result.clear();
    // hb_font_set_scale 与 hb_shape 会修改共享的 hb_font_t，持锁串行化。
    // hb_font_set_scale and hb_shape mutate the shared hb_font_t; serialize under the lock.
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!ValidSize(pixelSize) || utf8.size() > 65536 ||
        utf8.find_first_of("\r\n") != std::string_view::npos) return false;
    if (utf8.empty()) return true;
    const SBCodepointSequence sequence{SBStringEncodingUTF8, utf8.data(), utf8.size()};
    Resource<SBAlgorithmRef, SBAlgorithmRelease> bidi{SBAlgorithmCreate(&sequence), SBAlgorithmRelease};
    if (!bidi) return false;
    Resource<SBParagraphRef, SBParagraphRelease> paragraph{
        SBAlgorithmCreateParagraph(bidi.get(), 0, utf8.size(), SBLevelDefaultLTR), SBParagraphRelease};
    if (!paragraph || SBParagraphGetLength(paragraph.get()) != utf8.size()) return false;
    Resource<SBLineRef, SBLineRelease> line{
        SBParagraphCreateLine(paragraph.get(), 0, utf8.size()), SBLineRelease};
    Resource<hb_buffer_t*, hb_buffer_destroy> buffer{hb_buffer_create(), hb_buffer_destroy};
    Resource<SBScriptLocatorRef, SBScriptLocatorRelease> script{
        SBScriptLocatorCreate(), SBScriptLocatorRelease};
    if (!line || !script || !hb_buffer_allocation_successful(buffer.get())) return false;
    const int scale = static_cast<int>(std::lround(pixelSize * 64));
    hb_font_set_scale(impl_->font.get(), scale, scale);

    // 在视觉双向段内按书写系统分段；从右向左的段按相反次序绘制。
    // Split visual bidi runs by script and reverse the script order within right-to-left runs.
    struct Span { unsigned offset; int length; };
    std::vector<Span> spans;
    const auto* runs = SBLineGetRunsPtr(line.get());
    float cursor = 0.f;
    for (SBUInteger n = 0; n < SBLineGetRunCount(line.get()); ++n) {
        const auto& run = runs[n];
        const bool rightToLeft = (run.level & 1) != 0;
        const SBCodepointSequence runText{SBStringEncodingUTF8, utf8.data() + run.offset, run.length};
        spans.clear();
        SBScriptLocatorLoadCodepoints(script.get(), &runText);
        while (SBScriptLocatorMoveNext(script.get())) {
            const auto* span = SBScriptLocatorGetAgent(script.get());
            spans.push_back({static_cast<unsigned>(run.offset + span->offset), static_cast<int>(span->length)});
        }
        if (rightToLeft) std::reverse(spans.begin(), spans.end());
        for (const auto& span : spans) {
            hb_buffer_reset(buffer.get());
            hb_buffer_add_utf8(buffer.get(), utf8.data(), static_cast<int>(utf8.size()), span.offset, span.length);
            hb_buffer_set_direction(buffer.get(), rightToLeft ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
            hb_buffer_guess_segment_properties(buffer.get());
            hb_shape(impl_->font.get(), buffer.get(), nullptr, 0);
            if (!hb_buffer_allocation_successful(buffer.get())) { result.clear(); return false; }
            unsigned count = 0;
            const auto* glyphs = hb_buffer_get_glyph_infos(buffer.get(), &count);
            const auto* positions = hb_buffer_get_glyph_positions(buffer.get(), nullptr);
            for (unsigned i = 0; i < count; ++i) {
                const auto& pos = positions[i];
                result.push_back({glyphs[i].codepoint, glyphs[i].cluster, cursor + pos.x_offset / 64.f,
                                  -pos.y_offset / 64.f, pos.x_advance / 64.f});
                cursor += pos.x_advance / 64.f;
            }
        }
    }
    return true;
}

bool NativeFont::Rasterize(std::uint32_t index, float pixelSize, GlyphMask& result, bool bold) {
    result = {};
    // FT_Set_Char_Size/FT_Load_Glyph/FT_Render_Glyph 都改写共享的 FT_Face 状态，持锁串行化。
    // FT_Set_Char_Size/FT_Load_Glyph/FT_Render_Glyph all rewrite shared FT_Face state; serialize under the lock.
    std::lock_guard<std::mutex> lock(impl_->mutex);
    // 启用 hinting（网格拟合）：迁移前的 DirectWrite 默认渲染模式在小字号下把轮廓吸附到像素网格
    // （竖笔画对齐像素列、笔画宽度均匀）。FT_LOAD_NO_HINTING 让 15-24px 的 UI 字形笔画落在半像素
    // 位置上，平滑栅格化器被迫把每条竖笔画摊到相邻两列、权重不一 —— 字形四边形像素对齐（61fe9f3）
    // 修的是摆放模糊，字形位图内部的软边与粗细不均由此残留，全局观感“很尖但质量差”。
    // TARGET_LIGHT 只做竖笔画的网格拟合（与 DirectWrite/ClearType 口径一致），横向形状不失真；
    // 带字节码的 TrueType 走解释器，CFF/OTF 走 Adobe hint 引擎，无指令的字体保持原样不退化。
    // Enable hinting (grid fitting): the pre-migration DirectWrite default rendering mode snapped
    // outlines to the pixel grid at small sizes (vertical stems aligned to pixel columns, even stem
    // widths). FT_LOAD_NO_HINTING left 15-24px UI glyph stems on half-pixel positions, so the smooth
    // rasterizer spread every stem across two adjacent columns with unequal weights — the pixel
    // alignment fix (61fe9f3) cured placement blur, but the soft edges and uneven stem widths inside
    // the glyph bitmaps remained, which reads as "sharp but poor quality" globally. TARGET_LIGHT
    // grid-fits vertical stems only (same convention as DirectWrite/ClearType) without distorting
    // horizontal shapes; TrueType fonts with bytecode use the interpreter, CFF/OTF fonts use the
    // Adobe hint engine, and instruction-less fonts render exactly as before (no regression).
    if (!ValidSize(pixelSize) ||
        FT_Set_Char_Size(impl_->face, 0, static_cast<FT_F26Dot6>(std::lround(pixelSize * 64)), 72, 72) ||
        FT_Load_Glyph(impl_->face, index, FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT)) return false;
    // 合成加粗：渲染前沿轮廓法线外扩，强度约 1/24 em（26.6 定点像素）；失败时保留原轮廓照常渲染。
    // 位图字形没有轮廓可扩，保持原样。advance 与度量不受影响，排版无需重建。
    // Synthetic bold: expand the outline along its normals before rendering, strength about 1/24 em in 26.6
    // fixed-point pixels; on failure the original outline renders as usual. Bitmap glyphs have no outline to
    // expand and stay as they are. Advances and metrics are untouched, so layouts need no rebuild.
    if (bold && impl_->face->glyph->format == FT_GLYPH_FORMAT_OUTLINE) {
        const FT_Pos strength = static_cast<FT_Pos>(std::lround(pixelSize * 64.0 / 24.0));
        if (strength > 0) FT_Outline_Embolden(&impl_->face->glyph->outline, strength);
    }
    if (FT_Render_Glyph(impl_->face->glyph, FT_RENDER_MODE_NORMAL)) return false;

    const auto& glyph = *impl_->face->glyph;
    const auto& bitmap = glyph.bitmap;
    result.left = glyph.bitmap_left;
    result.top = glyph.bitmap_top;
    if (!bitmap.width || !bitmap.rows) return true;
    if (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY || bitmap.num_grays != 256 ||
        bitmap.width > 4096 || bitmap.rows > 4096) return false;
    result.width = bitmap.width;
    result.height = bitmap.rows;
    result.coverage.resize(size_t(bitmap.width) * bitmap.rows);
    const auto stride = std::abs(bitmap.pitch);
    for (unsigned y = 0; y < bitmap.rows; ++y) {
        const unsigned row = bitmap.pitch < 0 ? bitmap.rows - 1 - y : y;
        std::memcpy(result.coverage.data() + size_t(y) * bitmap.width,
                    bitmap.buffer + size_t(row) * stride, bitmap.width);
    }
    // 套用 DirectWrite 口径的 gamma 校正表（见 CoverageGammaLut 说明）。在栅格化出口统一处理，
    // 正文、合成加粗、阴影模糊与描边膨胀变体以及整行阴影合成（读取图集 CPU 镜像）口径全部一致。
    // Apply the DirectWrite-convention gamma LUT (see CoverageGammaLut). Done once at the
    // rasterization exit so the body, synthetic bold, shadow-blur and stroke-dilate variants and
    // the whole-line shadow composite (which reads the atlas CPU mirror) all share one convention.
    const auto& lut = CoverageGammaLut();
    for (auto& value : result.coverage) value = lut[value];
    return true;
}

bool NativeFont::Metrics(float pixelSize, FaceMetrics& result) {
    result = {};
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!ValidSize(pixelSize) ||
        FT_Set_Char_Size(impl_->face, 0, static_cast<FT_F26Dot6>(std::lround(pixelSize * 64)), 72, 72) ||
        !impl_->face->size) return false;
    const auto& metrics = impl_->face->size->metrics;
    result.ascent = static_cast<float>(metrics.ascender) / 64.0f;
    result.descent = static_cast<float>(-metrics.descender) / 64.0f;
    result.lineHeight = static_cast<float>(metrics.height) / 64.0f;
    if (!std::isfinite(result.ascent) || !std::isfinite(result.descent) || !std::isfinite(result.lineHeight) ||
        result.ascent <= 0.0f || result.descent < 0.0f) return false;
    if (result.lineHeight < result.ascent + result.descent) result.lineHeight = result.ascent + result.descent;
    return true;
}

unsigned NativeFont::GlyphIndex(std::uint32_t codepoint) const {
    if (codepoint > 0x10FFFFu) return 0;
    // FT_Get_Char_Index 读取面状态，与栅格化同一把锁，避免与 FT_Set_Char_Size 并发。
    // FT_Get_Char_Index reads face state; take the same lock as rasterization so it cannot race FT_Set_Char_Size.
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return FT_Get_Char_Index(impl_->face, codepoint);
}

}
