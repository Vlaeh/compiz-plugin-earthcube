/*
 * earthcube - colour legends of the weather layers (see legend.h)
 */

#include "legend.h"
#include "weather.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

#include <cairo.h>
#include <pango/pangocairo.h>

namespace
{

struct Label
{
    double      value;   /* where it goes on the bar, in the bar's unit */
    std::string text;
};

/* What a legend shows: a colour bar from barMin (bottom) to barMax (top),
 * in the unit of the colour function, with labels and a title. */
struct Scale
{
    std::string           title;
    double                barMin, barMax;
    std::vector<Label>    labels;
    uint32_t            (*color) (float);
};

/* A number with a real minus sign, which is as wide as a plus. */
std::string
number (int value)
{
    return value < 0 ? "\u2212" + std::to_string (-value) : std::to_string (value);
}

/* Grey antialiasing whatever the desktop's font settings: subpixel (RGB)
 * smoothing only suits text shown pixel for pixel on an LCD, not a texture
 * that is scaled and blended, where it leaves coloured fringes. */
void
setFontOptions (cairo_t *cr)
{
    cairo_font_options_t *options = cairo_font_options_create ();
    cairo_font_options_set_antialias (options, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_subpixel_order (options, CAIRO_SUBPIXEL_ORDER_DEFAULT);
    cairo_set_font_options (cr, options);
    cairo_font_options_destroy (options);
}

PangoLayout *
makeLayout (cairo_t *cr, const PangoFontDescription *font, const std::string &text)
{
    PangoLayout *layout = pango_cairo_create_layout (cr);
    pango_layout_set_font_description (layout, font);
    pango_layout_set_text (layout, text.c_str (), -1);
    return layout;
}

/* Text in white over a soft dark shadow, readable over any background. */
void
drawText (cairo_t *cr, PangoLayout *layout, double x, double y, double shadow)
{
    cairo_set_source_rgba (cr, 0.0, 0.0, 0.0, 0.6);
    cairo_move_to (cr, x + shadow, y + shadow);
    pango_cairo_show_layout (cr, layout);

    cairo_set_source_rgba (cr, 1.0, 1.0, 1.0, 1.0);
    cairo_move_to (cr, x, y);
    pango_cairo_show_layout (cr, layout);
}

void
roundedRectangle (cairo_t *cr, double x, double y, double w, double h, double r)
{
    cairo_new_sub_path (cr);
    cairo_arc (cr, x + w - r, y + r,     r, -M_PI / 2, 0);
    cairo_arc (cr, x + w - r, y + h - r, r, 0,         M_PI / 2);
    cairo_arc (cr, x + r,     y + h - r, r, M_PI / 2,  M_PI);
    cairo_arc (cr, x + r,     y + r,     r, M_PI,      3 * M_PI / 2);
    cairo_close_path (cr);
}

void
drawLegend (int height, const Scale &scale, LegendImage &image)
{
    const std::vector<Label> &labels = scale.labels;
    const std::string        &title  = scale.title;
    const double              BAR_MIN = scale.barMin, BAR_MAX = scale.barMax;

    const int H = std::max (height, 80);

    /* Everything is proportional to the font size, itself to the height. */
    const double fontPx = std::max (10.0, H / 26.0);
    const double pad    = fontPx * 0.7;
    const double barW   = fontPx * 1.1;
    const double tick   = fontPx * 0.35;
    const double gap    = fontPx * 0.35;
    const double shadow = std::max (1.0, fontPx / 14.0);

    PangoFontDescription *font = pango_font_description_from_string ("Sans Bold");
    pango_font_description_set_absolute_size (font, fontPx * PANGO_SCALE);
    PangoFontDescription *titleFont = pango_font_description_copy (font);
    pango_font_description_set_absolute_size (titleFont, fontPx * 1.25 * PANGO_SCALE);

    /* Measure the text first, to size the image. */
    int labelW = 0, titleW = 0, titleH = 0;
    {
        cairo_surface_t *scratch = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, 1, 1);
        cairo_t         *cr      = cairo_create (scratch);
        setFontOptions (cr);
        for (const Label &l : labels)
        {
            PangoLayout *layout = makeLayout (cr, font, l.text);
            int w, h;
            pango_layout_get_pixel_size (layout, &w, &h);
            labelW = std::max (labelW, w);
            g_object_unref (layout);
        }
        PangoLayout *layout = makeLayout (cr, titleFont, title);
        pango_layout_get_pixel_size (layout, &titleW, &titleH);
        g_object_unref (layout);
        cairo_destroy (cr);
        cairo_surface_destroy (scratch);
    }

    const int W = (int) ceil (std::max (pad + barW + tick + gap + labelW + pad,
                                        pad + titleW + pad));

    /* The bar, under the title; half a label of room at each end. */
    const double barX      = pad;
    const double barTop    = pad + titleH + fontPx * 0.6;
    const double barBottom = H - pad - fontPx * 0.6;
    auto yOf = [&] (double value)
    {
        return barTop + (BAR_MAX - value) / (BAR_MAX - BAR_MIN) * (barBottom - barTop);
    };

    cairo_surface_t *surface = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, W, H);
    cairo_t         *cr      = cairo_create (surface);
    setFontOptions (cr);

    /* Translucent background. */
    roundedRectangle (cr, 0.5, 0.5, W - 1.0, H - 1.0, fontPx * 0.6);
    cairo_set_source_rgba (cr, 0.0, 0.0, 0.0, 0.45);
    cairo_fill (cr);

    /* The colours, one pixel row at a time, exactly as on the map. */
    for (int y = (int) floor (barTop); y < (int) ceil (barBottom); y++)
    {
        double   mid = std::max (barTop, std::min (barBottom, y + 0.5));
        double   c   = BAR_MAX - (mid - barTop) / (barBottom - barTop) * (BAR_MAX - BAR_MIN);
        uint32_t rgb = scale.color ((float) c);
        double   top = std::max (barTop, (double) y);
        double   bottom = std::min (barBottom, (double) y + 1);

        cairo_set_source_rgb (cr, ((rgb >> 16) & 0xff) / 255.0,
                                  ((rgb >> 8) & 0xff) / 255.0,
                                  (rgb & 0xff) / 255.0);
        cairo_rectangle (cr, barX, top, barW, bottom - top);
        cairo_fill (cr);
    }
    cairo_rectangle (cr, barX + 0.5, barTop + 0.5, barW - 1.0, barBottom - barTop - 1.0);
    cairo_set_source_rgba (cr, 1.0, 1.0, 1.0, 0.5);
    cairo_set_line_width (cr, 1.0);
    cairo_stroke (cr);

    /* Ticks and labels. */
    cairo_set_line_width (cr, std::max (1.0, fontPx / 12.0));
    for (const Label &l : labels)
    {
        double y = yOf (l.value);

        cairo_set_source_rgba (cr, 1.0, 1.0, 1.0, 0.9);
        cairo_move_to (cr, barX + barW, y);
        cairo_line_to (cr, barX + barW + tick, y);
        cairo_stroke (cr);

        PangoLayout *layout = makeLayout (cr, font, l.text);
        int w, h;
        pango_layout_get_pixel_size (layout, &w, &h);
        drawText (cr, layout, barX + barW + tick + gap, y - h / 2.0, shadow);
        g_object_unref (layout);
    }

    PangoLayout *layout = makeLayout (cr, titleFont, title);
    drawText (cr, layout, pad, pad, shadow);
    g_object_unref (layout);

    cairo_destroy (cr);
    cairo_surface_flush (surface);

    /* Cairo's ARGB32 is premultiplied, native-endian 0xAARRGGBB: the BGRA
     * bytes Compiz uploads. Rows may be padded. */
    image.width  = W;
    image.height = H;
    image.pixels.resize ((size_t) W * H);
    const unsigned char *data   = cairo_image_surface_get_data (surface);
    int                  stride = cairo_image_surface_get_stride (surface);
    for (int y = 0; y < H; y++)
        memcpy (&image.pixels[(size_t) y * W], data + (size_t) y * stride,
                (size_t) W * 4);

    cairo_surface_destroy (surface);
    pango_font_description_free (titleFont);
    pango_font_description_free (font);
}

} /* namespace */

void
drawTemperatureLegend (int height, int unit, LegendImage &image)
{
    /* Past this range the colours no longer change much (the scale is flat
     * beyond -70 and +47 C). */
    Scale scale = { "", -50.0, 50.0, {}, temperatureColor };

    /* Labels: every 10 C, or every 20 F (which also hits 0 F and 32 F,
     * near 0 C, where the colours change most). */
    if (unit == 1)
    {
        scale.title = "\u00b0F";
        for (int f = -40; f <= 120; f += 20)
            scale.labels.push_back ({ (f - 32) * 5.0 / 9.0, number (f) });
    }
    else
    {
        scale.title = "\u00b0C";
        for (int c = -50; c <= 50; c += 10)
            scale.labels.push_back ({ (double) c, number (c) });
    }

    drawLegend (height, scale, image);
}

void
drawWindLegend (int height, int unit, LegendImage &image)
{
    /* Up to where the colour scale ends (33 m/s, near white). */
    Scale scale = { "", 0.0, 35.0, {}, windColor };

    static const struct
    {
        const char *title;
        double      perMs;   /* units in one m/s */
        int         step;    /* between labels */
    } units[] = {
        { "m/s",  1.0,      5 },
        { "km/h", 3.6,     20 },
        { "mph",  2.236936, 10 },
        { "kn",   1.943844, 10 },
    };
    const auto &u = units[(unit >= 0 && unit < 4) ? unit : 0];

    scale.title = u.title;
    for (int v = 0; v / u.perMs <= scale.barMax + 1e-9; v += u.step)
        scale.labels.push_back ({ v / u.perMs, number (v) });

    drawLegend (height, scale, image);
}
