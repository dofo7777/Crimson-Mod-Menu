#include "cmm_native_text.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include <windows.h>
#include <hb.h>
#include <hb-ot.h>
#include <SheenBidi/SheenBidi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

namespace cmm::rendering {
namespace {

template<class T, auto Release>
using Resource = std::unique_ptr<std::remove_pointer_t<T>, decltype(Release)>;

bool ValidSize(float size) {
    return std::isfinite(size) && size >= 1.f && size <= 512.f;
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

    ~Impl() {
        font.reset();
        if (face) FT_Done_Face(face);
        if (library) FT_Done_FreeType(library);
    }
};

NativeFont::NativeFont(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {
    static std::atomic<std::uint64_t> nextId{1};
    id_ = nextId.fetch_add(1, std::memory_order_relaxed);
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

bool NativeFont::Rasterize(std::uint32_t index, float pixelSize, GlyphMask& result) {
    result = {};
    if (!ValidSize(pixelSize) ||
        FT_Set_Char_Size(impl_->face, 0, static_cast<FT_F26Dot6>(std::lround(pixelSize * 64)), 72, 72) ||
        FT_Load_Glyph(impl_->face, index, FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING) ||
        FT_Render_Glyph(impl_->face->glyph, FT_RENDER_MODE_NORMAL)) return false;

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
    return true;
}

bool NativeFont::Metrics(float pixelSize, FaceMetrics& result) {
    result = {};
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
    return FT_Get_Char_Index(impl_->face, codepoint);
}

}
