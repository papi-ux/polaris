#include "moonlight_poster.h"

#include <cairo.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace moonlight_poster {
  namespace {
    constexpr int width = 400, height = 600, inset = 40, text_width = width - 2 * inset;
    constexpr int baseline_y = 465, first_ink_y = 194;
    using surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
    using context = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;
    template<class T> using object = std::unique_ptr<T, decltype(&g_object_unref)>;

    // Fontconfig's application font is private to this map. System fonts supply native
    // scripts that are outside the shipped Inter font, including CJK and Arabic.
    struct fonts {
      std::filesystem::path path;
      object<PangoFontMap> map {nullptr, g_object_unref};

      PangoFontMap *for_file(const std::filesystem::path &file) {
        if (!map || path != file) {
          map.reset(pango_cairo_font_map_new_for_font_type(CAIRO_FONT_TYPE_FT));
          if (!map) throw std::runtime_error("Could not create poster font map");
          std::unique_ptr<FcConfig, decltype(&FcConfigDestroy)> config {FcInitLoadConfigAndFonts(), FcConfigDestroy};
          if (config) {
            FcConfigAppFontAddFile(config.get(), reinterpret_cast<const FcChar8 *>(file.c_str()));
            pango_fc_font_map_set_config(PANGO_FC_FONT_MAP(map.get()), config.get());
          }
          path = file;
        }
        return map.get();
      }
    };

    struct measurement {
      PangoRectangle ink {};
      double last_baseline = 0;
    };

    measurement measure(PangoLayout *layout, PangoFontDescription *desc, int size) {
      pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
      pango_layout_set_font_description(layout, desc);
      std::unique_ptr<PangoAttrList, decltype(&pango_attr_list_unref)> attrs {pango_attr_list_new(), pango_attr_list_unref};
      pango_attr_list_insert(attrs.get(), pango_attr_letter_spacing_new(-size * PANGO_SCALE / 40));
      // Native fallback fonts can reserve nearly two ems of line space. A shelf
      // title uses the same compact line height in each script.
      pango_attr_list_insert(attrs.get(), pango_attr_line_height_new_absolute(size * PANGO_SCALE * 11 / 10));
      pango_layout_set_attributes(layout, attrs.get());
      measurement result;
      pango_layout_get_pixel_extents(layout, &result.ink, nullptr);
      std::unique_ptr<PangoLayoutIter, decltype(&pango_layout_iter_free)> iter {pango_layout_get_iter(layout), pango_layout_iter_free};
      do {
        result.last_baseline = pango_layout_iter_get_baseline(iter.get()) / static_cast<double>(PANGO_SCALE);
      } while (pango_layout_iter_next_line(iter.get()));
      return result;
    }

    cairo_status_t append_png(void *closure, const unsigned char *bytes, unsigned int count) noexcept {
      try {
        static_cast<std::string *>(closure)->append(reinterpret_cast<const char *>(bytes), count);
        return CAIRO_STATUS_SUCCESS;
      } catch (...) {
        return CAIRO_STATUS_WRITE_ERROR;
      }
    }
  }

  std::string title_png(std::string_view title, const std::filesystem::path &mark, const std::filesystem::path &font) {
    surface image {cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height), cairo_surface_destroy};
    context pen {cairo_create(image.get()), cairo_destroy};
    cairo_set_source_rgb(pen.get(), 42 / 255., 40 / 255., 64 / 255.);
    cairo_paint(pen.get());
    surface logo {cairo_image_surface_create_from_png(mark.c_str()), cairo_surface_destroy};
    if (cairo_surface_status(logo.get()) != CAIRO_STATUS_SUCCESS)
      throw std::runtime_error("Could not read the bundled Polaris mark");
    cairo_set_source_surface(pen.get(), logo.get(), 40, 56);
    cairo_paint(pen.get());

    static thread_local fonts faces;
    object<PangoContext> font_context {pango_font_map_create_context(faces.for_file(font)), g_object_unref};
    pango_cairo_update_context(pen.get(), font_context.get());
    object<PangoLayout> layout {pango_layout_new(font_context.get()), g_object_unref};
    pango_layout_set_width(layout.get(), text_width * PANGO_SCALE);
    pango_layout_set_wrap(layout.get(), PANGO_WRAP_WORD);
    pango_layout_set_auto_dir(layout.get(), true);
    if (title.empty()) title = "Untitled App";
    std::unique_ptr<gchar, decltype(&g_free)> valid {g_utf8_make_valid(title.data(), title.size()), g_free};
    pango_layout_set_text(layout.get(), valid.get(), -1);
    std::unique_ptr<PangoFontDescription, decltype(&pango_font_description_free)> desc {
      pango_font_description_from_string("Inter Variable, sans-serif Bold"), pango_font_description_free};

    // Start at shelf size. Only unusually long titles need a smaller fit. Never
    // drop a suffix, split a grapheme by hand, or accidentally treat a title as markup.
    int size = 52;
    auto metrics = measure(layout.get(), desc.get(), size);
    // Preserve whole ordinary words (including possessives and editions) before
    // resorting to grapheme boundaries for an unusually long single token.
    while (size > 44 && metrics.ink.width > text_width) {
      size -= 2;
      metrics = measure(layout.get(), desc.get(), size);
    }
    if (metrics.ink.width > text_width) {
      pango_layout_set_wrap(layout.get(), PANGO_WRAP_WORD_CHAR);
      size = 52;
      metrics = measure(layout.get(), desc.get(), size);
    }
    while (size > 1 && (metrics.last_baseline - metrics.ink.y > baseline_y - first_ink_y || metrics.ink.width > text_width)) {
      size = std::max(1, size - std::max(1, size / 8));
      metrics = measure(layout.get(), desc.get(), size);
    }
    const double scale = std::min({1., (baseline_y - first_ink_y) / std::max(1., metrics.last_baseline - metrics.ink.y),
                                  static_cast<double>(text_width) / std::max(1, metrics.ink.width)});
    const bool rtl = pango_layout_get_direction(layout.get(), 0) == PANGO_DIRECTION_RTL;
    double x = rtl ? width - inset - text_width * scale : inset;
    const double rightmost = width - inset - (metrics.ink.x + metrics.ink.width) * scale;
    x = std::max(inset - metrics.ink.x * scale, std::min(x, rightmost));
    const double y = baseline_y - metrics.last_baseline * scale;
    const int rule_y = static_cast<int>(y + metrics.ink.y * scale) - 25;
    cairo_set_source_rgb(pen.get(), 124 / 255., 115 / 255., 1.);
    cairo_rectangle(pen.get(), rtl ? width - inset - 36 : inset, rule_y, 36, 3);
    cairo_fill(pen.get());

    cairo_translate(pen.get(), x, y);
    cairo_scale(pen.get(), scale, scale);
    cairo_set_source_rgb(pen.get(), 200 / 255., 214 / 255., 229 / 255.);
    cairo_move_to(pen.get(), 0, 0);
    pango_cairo_show_layout(pen.get(), layout.get());
    std::string png;
    if (cairo_status(pen.get()) != CAIRO_STATUS_SUCCESS ||
        cairo_surface_write_to_png_stream(image.get(), append_png, &png) != CAIRO_STATUS_SUCCESS)
      throw std::runtime_error("Could not render the Moonlight poster");
    return png;
  }
}
