/*
 * earthcube - colour legends of the weather layers
 *
 * A legend is drawn with cairo and pango into an image (premultiplied ARGB,
 * as GLTexture::imageBufferToTexture wants it), which the plugin shows
 * beside the Earth.
 */

#ifndef EARTHCUBE_LEGEND_H
#define EARTHCUBE_LEGEND_H

#include <cstdint>
#include <vector>

struct LegendImage
{
    int                   width  = 0;
    int                   height = 0;
    std::vector<uint32_t> pixels;   /* width * height, top row first */
};

/* The temperature legend, height pixels tall (its width follows): a colour
 * bar from -50 C at the bottom to +50 C at the top, labelled in degrees
 * Celsius (unit 0) or Fahrenheit (unit 1). */
void drawTemperatureLegend (int height, int unit, LegendImage &image);

/* The wind legend: a colour bar from calm at the bottom to 35 m/s at the
 * top, labelled in m/s (unit 0), km/h (1), mph (2) or knots (3). */
void drawWindLegend (int height, int unit, LegendImage &image);

#endif
