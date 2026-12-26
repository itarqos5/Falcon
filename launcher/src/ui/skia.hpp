#pragma once

// The few parts of Skia's and HarfBuzz's C interfaces the native UI uses, taken at run time from libSkiaSharp.dll and libHarfBuzzSharp.dll
// (SkiaSharp's builds of Skia milestone 159, the same Skia the Chromium of today's WebView2 draws with, which is why the native UI can match
// the web one to the pixel). Declared here rather than taken from their headers: these are all of them.

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace launcher::ui::sk {

struct Canvas;
struct Surface;
struct SurfaceProps;
struct Paint;
struct RRect;
struct Path;
struct PathBuilder;
struct Font;
struct FontMgr;
struct FontStyle;
struct Typeface;
struct TextBlob;
struct BlobBuilder;
struct Data;
struct Image;
struct MaskFilter;
struct ColorFilter;

struct Rect {
    float left, top, right, bottom;
};
struct Point {
    float x, y;
};
struct ImageInfo {
    void* colorspace;
    std::int32_t width, height;
    int colorType, alphaType;
};
struct Sampling {
    int maxAniso;
    bool useCubic;
    float b, c;
    int filter, mipmap;
};
struct RunBuffer {
    void* glyphs;
    void* pos;
    void* utf8text;
    void* clusters;
};
struct FontMetrics {
    std::uint32_t flags;
    float top, ascent, descent, bottom, leading, avgCharWidth, maxCharWidth, xMin, xMax, xHeight, capHeight, underlineThickness, underlinePosition, strikeoutThickness, strikeoutPosition;
};

// HarfBuzz
struct HbBlob;
struct HbFace;
struct HbFont;
struct HbBuffer;
struct GlyphInfo {
    std::uint32_t codepoint, mask, cluster, var1, var2;
};
struct GlyphPosition {
    std::int32_t xAdvance, yAdvance, xOffset, yOffset;
    std::uint32_t var;
};

#define FALCON_SKIA(X)                                                                                                       \
    X(Surface*, sk_surface_new_raster_direct, (const ImageInfo*, void*, std::size_t, void*, void*, const SurfaceProps*))     \
    X(void, sk_surface_unref, (Surface*))                                                                                    \
    X(Canvas*, sk_surface_get_canvas, (Surface*))                                                                            \
    X(SurfaceProps*, sk_surfaceprops_new, (std::uint32_t, int))                                                              \
    X(void, sk_surfaceprops_delete, (SurfaceProps*))                                                                         \
    X(void, sk_canvas_clear, (Canvas*, std::uint32_t))                                                                       \
    X(int, sk_canvas_save, (Canvas*))                                                                                        \
    X(int, sk_canvas_save_layer, (Canvas*, const Rect*, const Paint*))                                                       \
    X(void, sk_canvas_restore, (Canvas*))                                                                                    \
    X(void, sk_canvas_translate, (Canvas*, float, float))                                                                    \
    X(void, sk_canvas_scale, (Canvas*, float, float))                                                                        \
    X(void, sk_canvas_rotate_degrees, (Canvas*, float))                                                                      \
    X(void, sk_canvas_clip_rect_with_operation, (Canvas*, const Rect*, int, bool))                                           \
    X(void, sk_canvas_clip_rrect_with_operation, (Canvas*, const RRect*, int, bool))                                         \
    X(void, sk_canvas_draw_rect, (Canvas*, const Rect*, const Paint*))                                                       \
    X(void, sk_canvas_draw_rrect, (Canvas*, const RRect*, const Paint*))                                                     \
    X(void, sk_canvas_draw_drrect, (Canvas*, const RRect*, const RRect*, const Paint*))                                      \
    X(void, sk_canvas_draw_path, (Canvas*, const Path*, const Paint*))                                                       \
    X(void, sk_canvas_draw_text_blob, (Canvas*, TextBlob*, float, float, const Paint*))                                      \
    X(void, sk_canvas_draw_image_rect, (Canvas*, const Image*, const Rect*, const Rect*, const Sampling*, const Paint*))     \
    X(Paint*, sk_paint_new, ())                                                                                              \
    X(void, sk_paint_delete, (Paint*))                                                                                       \
    X(void, sk_paint_set_antialias, (Paint*, bool))                                                                          \
    X(void*, sk_shader_new_color4f, (const float*, void*))                                                                   \
    X(void*, sk_shader_new_blend, (int, void*, void*))                                                                       \
    X(void, sk_shader_unref, (void*))                                                                                        \
    X(void, sk_paint_set_shader, (Paint*, void*))                                                                            \
    X(void, sk_paint_set_color, (Paint*, std::uint32_t))                                                                     \
    X(void, sk_paint_set_style, (Paint*, int))                                                                               \
    X(void, sk_paint_set_stroke_width, (Paint*, float))                                                                      \
    X(void, sk_paint_set_stroke_cap, (Paint*, int))                                                                          \
    X(void, sk_paint_set_stroke_join, (Paint*, int))                                                                         \
    X(void*, sk_path_effect_create_dash, (const float*, int, float))                                                          \
    X(void, sk_path_effect_unref, (void*))                                                                                   \
    X(void, sk_paint_set_path_effect, (Paint*, void*))                                                                       \
    X(void, sk_paint_set_maskfilter, (Paint*, MaskFilter*))                                                                  \
    X(void, sk_paint_set_colorfilter, (Paint*, ColorFilter*))                                                                \
    X(RRect*, sk_rrect_new, ())                                                                                              \
    X(void, sk_rrect_delete, (const RRect*))                                                                                 \
    X(void, sk_rrect_set_rect_xy, (RRect*, const Rect*, float, float))                                                       \
    X(Path*, sk_path_new, ())                                                                                                \
    X(PathBuilder*, sk_pathbuilder_new, ())                                                                                  \
    X(void, sk_pathbuilder_add_rrect_start, (PathBuilder*, const RRect*, int, std::uint32_t))                                \
    X(Path*, sk_pathbuilder_detach_path, (PathBuilder*))                                                                     \
    X(void, sk_pathbuilder_delete, (PathBuilder*))                                                                           \
    X(void, sk_path_delete, (Path*))                                                                                         \
    X(bool, sk_path_parse_svg_string, (Path*, const char*))                                                                  \
    X(FontMgr*, sk_fontmgr_create_default, ())                                                                               \
    X(Typeface*, sk_fontmgr_match_family_style, (FontMgr*, const char*, FontStyle*))                                         \
    X(FontStyle*, sk_fontstyle_new, (int, int, int))                                                                         \
    X(void, sk_fontstyle_delete, (FontStyle*))                                                                               \
    X(int, sk_typeface_get_units_per_em, (const Typeface*))                                                                  \
    X(Data*, sk_typeface_copy_table_data, (const Typeface*, std::uint32_t))                                                  \
    X(Font*, sk_font_new_with_values, (Typeface*, float, float, float))                                                      \
    X(void, sk_font_set_subpixel, (Font*, bool))                                                                             \
    X(void, sk_font_set_edging, (Font*, int))                                                                                \
    X(void, sk_font_set_hinting, (Font*, int))                                                                               \
    X(void, sk_font_set_linear_metrics, (Font*, bool))                                                                       \
    X(void, sk_font_set_embedded_bitmaps, (Font*, bool))                                                                     \
    X(float, sk_font_get_metrics, (const Font*, FontMetrics*))                                                               \
    X(BlobBuilder*, sk_textblob_builder_new, ())                                                                             \
    X(void, sk_textblob_builder_delete, (BlobBuilder*))                                                                      \
    X(TextBlob*, sk_textblob_builder_make, (BlobBuilder*))                                                                   \
    X(void, sk_textblob_builder_alloc_run_pos, (BlobBuilder*, const Font*, int, const Rect*, RunBuffer*))                    \
    X(void, sk_textblob_unref, (const TextBlob*))                                                                            \
    X(Data*, sk_data_new_with_copy, (const void*, std::size_t))                                                              \
    X(void, sk_data_unref, (const Data*))                                                                                    \
    X(std::size_t, sk_data_get_size, (const Data*))                                                                          \
    X(const void*, sk_data_get_data, (const Data*))                                                                          \
    X(Image*, sk_image_new_from_encoded, (const Data*))                                                                      \
    X(void, sk_image_unref, (const Image*))                                                                                  \
    X(int, sk_image_get_width, (const Image*))                                                                               \
    X(int, sk_image_get_height, (const Image*))                                                                              \
    X(MaskFilter*, sk_maskfilter_new_blur, (int, float))                                                                     \
    X(void, sk_maskfilter_unref, (MaskFilter*))                                                                              \
    X(ColorFilter*, sk_colorfilter_new_color_matrix, (const float*))                                                         \
    X(void, sk_colorfilter_unref, (ColorFilter*))

#define FALCON_HARFBUZZ(X)                                                                              \
    X(HbBlob*, hb_blob_create, (const char*, unsigned, int, void*, void (*)(void*)))                     \
    X(HbFace*, hb_face_create_for_tables, (HbBlob * (*)(HbFace*, std::uint32_t, void*), void*, void (*)(void*))) \
    X(void, hb_face_set_upem, (HbFace*, unsigned))                                                       \
    X(HbFont*, hb_font_create, (HbFace*))                                                                \
    X(void, hb_font_set_scale, (HbFont*, int, int))                                                      \
    X(void, hb_ot_font_set_funcs, (HbFont*))                                                             \
    X(HbBuffer*, hb_buffer_create, ())                                                                   \
    X(void, hb_buffer_destroy, (HbBuffer*))                                                              \
    X(void, hb_buffer_add_utf8, (HbBuffer*, const char*, int, unsigned, int))                            \
    X(void, hb_buffer_guess_segment_properties, (HbBuffer*))                                             \
    X(void, hb_shape, (HbFont*, HbBuffer*, const void*, unsigned))                                       \
    X(GlyphInfo*, hb_buffer_get_glyph_infos, (HbBuffer*, unsigned*))                                     \
    X(GlyphPosition*, hb_buffer_get_glyph_positions, (HbBuffer*, unsigned*))

#define FALCON_DECLARE(result, name, args) inline result(*name) args = nullptr;
FALCON_SKIA(FALCON_DECLARE)
FALCON_HARFBUZZ(FALCON_DECLARE)
#undef FALCON_DECLARE

// Loads both libraries (once). False, with a line in the log, when one is missing or does not have what is asked of it.
bool load(const std::filesystem::path& skia, const std::filesystem::path& harfbuzz);

}  // namespace launcher::ui::sk
