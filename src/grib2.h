/*
 * earthcube - minimal GRIB2 decoder
 *
 * Just enough of GRIB2 (WMO FM 92) to read one field of the NOAA GFS model
 * as served by NOMADS: a regular latitude/longitude grid (template 3.0),
 * no bitmap, and grid point data packed with simple packing (5.0) or with
 * complex packing, with or without spatial differencing (5.2, 5.3).
 * Anything else is reported as unsupported rather than misread.
 */

#ifndef EARTHCUBE_GRIB2_H
#define EARTHCUBE_GRIB2_H

#include <string>
#include <vector>

struct Grib2Field
{
    /* What the field is (WMO code tables 0.0 and 4.2): for instance
     * 0, 0, 0 is temperature and 0, 2, 2 / 0, 2, 3 the wind components. */
    int    discipline, category, number;

    int    ni, nj;      /* points along a parallel, along a meridian */
    double lat1, lon1;  /* first grid point, degrees */
    double dlat, dlon;  /* signed steps between points, degrees */
    std::vector<float> values;   /* ni * nj, row after row, as scanned */
};

/* Decodes the first field of the GRIB2 message at the start of data.
 * Returns false and says why in error if it cannot. */
bool decodeGrib2 (const std::string &data, Grib2Field &field, std::string &error);

/* Decodes the first field of every message in data, such as a file of
 * several fields from the NOMADS filter. */
bool decodeGrib2All (const std::string &data, std::vector<Grib2Field> &fields,
                     std::string &error);

#endif
