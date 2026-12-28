/*
 * earthcube - minimal GRIB2 decoder (see grib2.h)
 *
 * Octet positions in the comments are those of the WMO tables (counted from
 * 1); the code counts from 0.
 */

#include "grib2.h"

#include <cmath>
#include <cstdint>
#include <cstring>

namespace
{

/* Unsigned big-endian integer of n octets. */
uint64_t
readU (const unsigned char *p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; i++)
        v = (v << 8) | p[i];
    return v;
}

/* GRIB2 signed integers are sign and magnitude, not two's complement. */
int64_t
readS (const unsigned char *p, int n)
{
    uint64_t v    = readU (p, n);
    uint64_t sign = (uint64_t) 1 << (8 * n - 1);
    return (v & sign) ? -(int64_t) (v & ~sign) : (int64_t) v;
}

float
readF (const unsigned char *p)
{
    uint32_t u = (uint32_t) readU (p, 4);
    float    f;
    memcpy (&f, &u, sizeof (f));
    return f;
}

/* Reads unsigned integers of any width up to 32 bits, most significant bit
 * first, without going past the end of the section. */
class BitReader
{
public:
    BitReader (const unsigned char *data, size_t size) :
        data (data), size (size), bit (0), overrun (false) {}

    uint32_t get (int nbits)
    {
        uint64_t v = 0;
        for (int i = 0; i < nbits; i++, bit++)
        {
            size_t byte = bit >> 3;
            if (byte >= size)
            {
                overrun = true;
                return 0;
            }
            v = (v << 1) | ((data[byte] >> (7 - (bit & 7))) & 1);
        }
        return (uint32_t) v;
    }

    /* Groups of a complex packing each start on an octet boundary. */
    void align () { bit = (bit + 7) & ~(size_t) 7; }

    bool ok () const { return !overrun; }

private:
    const unsigned char *data;
    size_t               size;
    size_t               bit;
    bool                 overrun;
};

struct Section
{
    const unsigned char *p;     /* start of the section (its length field) */
    size_t               size;
};

/* Unpacks the integers of a complex packing (templates 5.2 and 5.3) into
 * x. For 5.3 the spatial differencing is undone as well. */
bool
unpackComplex (const Section &s5, const Section &s7, int tmpl, size_t npts,
               std::vector<int64_t> &x, std::string &error)
{
    const unsigned char *p = s5.p;

    if (s5.size < (tmpl == 3 ? 49u : 47u))
    {
        error = "data representation section too short";
        return false;
    }

    int      refBits    = p[19];                /* octet 20 */
    int      splitting  = p[21];                /* octet 22 */
    int      missing    = p[22];                /* octet 23 */
    uint32_t ng         = (uint32_t) readU (p + 31, 4);  /* octets 32-35 */
    int      widthRef   = p[35];                /* octet 36 */
    int      widthBits  = p[36];                /* octet 37 */
    uint32_t lengthRef  = (uint32_t) readU (p + 37, 4);  /* octets 38-41 */
    int      lengthInc  = p[41];                /* octet 42 */
    uint32_t lastLength = (uint32_t) readU (p + 42, 4);  /* octets 43-46 */
    int      lengthBits = p[46];                /* octet 47 */
    int      order      = tmpl == 3 ? p[47] : 0;  /* octet 48 */
    int      extraBytes = tmpl == 3 ? p[48] : 0;  /* octet 49 */

    if (splitting != 1 || missing != 0)
    {
        error = "complex packing with missing values is not supported";
        return false;
    }
    if (order < 0 || order > 2 || (order > 0 && (extraBytes < 1 || extraBytes > 4)))
    {
        error = "unsupported spatial differencing";
        return false;
    }
    if (ng == 0 || ng > npts || refBits > 32 || widthBits > 32 ||
        lengthBits > 32)
    {
        error = "inconsistent complex packing";
        return false;
    }

    const unsigned char *d    = s7.p + 5;
    size_t               size = s7.size - 5;

    /* Spatial differencing: the first values, then the minimum that was
     * subtracted from every difference. */
    int64_t first[2] = { 0, 0 }, minimum = 0;
    if (order > 0)
    {
        size_t extra = (size_t) (order + 1) * extraBytes;
        if (size < extra)
        {
            error = "data section too short";
            return false;
        }
        for (int i = 0; i < order; i++)
            first[i] = readS (d + i * extraBytes, extraBytes);
        minimum = readS (d + order * extraBytes, extraBytes);
        d    += extra;
        size -= extra;
    }

    /* Per group: reference, width and length, each list on its own. */
    std::vector<uint32_t> refs (ng), widths (ng), lengths (ng);
    BitReader bits (d, size);

    for (uint32_t g = 0; g < ng; g++)
        refs[g] = bits.get (refBits);
    bits.align ();
    for (uint32_t g = 0; g < ng; g++)
        widths[g] = widthRef + bits.get (widthBits);
    bits.align ();
    for (uint32_t g = 0; g < ng; g++)
        lengths[g] = lengthRef + lengthInc * bits.get (lengthBits);
    lengths[ng - 1] = lastLength;
    bits.align ();

    size_t total = 0;
    for (uint32_t g = 0; g < ng; g++)
    {
        if (widths[g] > 32)
        {
            error = "inconsistent complex packing";
            return false;
        }
        total += lengths[g];
    }
    if (total != npts)
    {
        error = "group lengths do not add up to the number of points";
        return false;
    }

    x.resize (npts);
    size_t k = 0;
    for (uint32_t g = 0; g < ng; g++)
        for (uint32_t i = 0; i < lengths[g]; i++)
            x[k++] = (int64_t) refs[g] + bits.get (widths[g]);

    if (!bits.ok ())
    {
        error = "data section too short";
        return false;
    }

    /* Undo the differencing. The first order values of the stream only
     * hold places: the real ones are those of the extra descriptors. */
    if (order == 1 && npts >= 1)
    {
        x[0] = first[0];
        for (size_t i = 1; i < npts; i++)
            x[i] = x[i] + minimum + x[i - 1];
    }
    else if (order == 2 && npts >= 2)
    {
        x[0] = first[0];
        x[1] = first[1];
        for (size_t i = 2; i < npts; i++)
            x[i] = x[i] + minimum + 2 * x[i - 1] - x[i - 2];
    }

    return true;
}

} /* namespace */

/* Decodes the first field of the message at msg, of which size octets are
 * available; length gets the length of the whole message. */
static bool
decodeMessage (const unsigned char *msg, size_t size, Grib2Field &field,
               uint64_t &length, std::string &error)
{
    /* Section 0: "GRIB", discipline, edition 2, total length. */
    if (size < 16 || memcmp (msg, "GRIB", 4) != 0)
    {
        error = "not a GRIB file";
        return false;
    }
    if (msg[7] != 2)
    {
        error = "not GRIB edition 2";
        return false;
    }
    length = readU (msg + 8, 8);
    if (length < 16 || length > size)
    {
        error = "truncated GRIB message";
        return false;
    }
    field.discipline = msg[6];

    /* Find the sections of the first field: 3 (grid), 4 (product),
     * 5 (packing), 6 (bitmap) and 7 (data). Sections 1 and 2 are not
     * needed. */
    Section s3 = { NULL, 0 }, s4 = { NULL, 0 }, s5 = { NULL, 0 },
            s6 = { NULL, 0 }, s7 = { NULL, 0 };
    size_t  pos = 16;

    while (pos + 4 <= length && !s7.p)
    {
        if (memcmp (msg + pos, "7777", 4) == 0)
            break;
        if (pos + 5 > length)
            break;

        size_t size = (size_t) readU (msg + pos, 4);
        int    num  = msg[pos + 4];
        if (size < 5 || pos + size > length)
        {
            error = "corrupt GRIB section";
            return false;
        }

        Section s = { msg + pos, size };
        switch (num)
        {
            case 3: s3 = s; break;
            case 4: s4 = s; break;
            case 5: s5 = s; break;
            case 6: s6 = s; break;
            case 7: s7 = s; break;
        }
        pos += size;
    }

    if (!s3.p || !s4.p || !s5.p || !s6.p || !s7.p || s4.size < 11)
    {
        error = "incomplete GRIB message";
        return false;
    }

    /* Parameter category and number: octets 10 and 11 of section 4,
     * whatever its template. */
    field.category = s4.p[9];
    field.number   = s4.p[10];

    /* Grid: template 3.0, regular latitude/longitude. */
    if (s3.size < 72 || readU (s3.p + 12, 2) != 0)
    {
        error = "unsupported grid (not a regular latitude/longitude grid)";
        return false;
    }

    uint32_t ni   = (uint32_t) readU (s3.p + 30, 4);   /* octets 31-34 */
    uint32_t nj   = (uint32_t) readU (s3.p + 34, 4);   /* octets 35-38 */
    uint32_t angle = (uint32_t) readU (s3.p + 38, 4);  /* octets 39-42 */
    int      scan = s3.p[71];                          /* octet 72 */

    if (angle != 0 && angle != 0xffffffff)
    {
        error = "unsupported grid units";
        return false;
    }
    /* Only rows of points along parallels, all in the same direction. */
    if (scan & 0x30)
    {
        error = "unsupported grid scanning mode";
        return false;
    }
    if (ni == 0 || nj == 0 || (uint64_t) ni * nj > 50000000)
    {
        error = "unsupported grid size";
        return false;
    }

    const double micro = 1e-6;
    field.ni   = (int) ni;
    field.nj   = (int) nj;
    field.lat1 = readS (s3.p + 46, 4) * micro;           /* octets 47-50 */
    field.lon1 = readS (s3.p + 50, 4) * micro;           /* octets 51-54 */
    double di  = readU (s3.p + 63, 4) * micro;           /* octets 64-67 */
    double dj  = readU (s3.p + 67, 4) * micro;           /* octets 68-71 */
    field.dlon = (scan & 0x80) ? -di : di;
    field.dlat = (scan & 0x40) ? dj : -dj;

    size_t npts = (size_t) ni * nj;

    /* No bitmap: every grid point has a value. */
    if (s6.p[5] != 255)
    {
        error = "fields with a bitmap are not supported";
        return false;
    }
    if (s5.size < 21 || readU (s5.p + 5, 4) != npts)
    {
        error = "number of values does not match the grid";
        return false;
    }

    /* Y = (R + X * 2^E) / 10^D */
    int     tmpl = (int) readU (s5.p + 9, 2);            /* octets 10-11 */
    double  r    = readF (s5.p + 11);                    /* octets 12-15 */
    int     e    = (int) readS (s5.p + 15, 2);           /* octets 16-17 */
    int     dd   = (int) readS (s5.p + 17, 2);           /* octets 18-19 */
    int     nbits = s5.p[19];                            /* octet 20 */

    std::vector<int64_t> x;

    if (tmpl == 0)
    {
        if (nbits > 32)
        {
            error = "inconsistent simple packing";
            return false;
        }
        BitReader bits (s7.p + 5, s7.size - 5);
        x.resize (npts);
        for (size_t i = 0; i < npts; i++)
            x[i] = bits.get (nbits);
        if (!bits.ok ())
        {
            error = "data section too short";
            return false;
        }
    }
    else if (tmpl == 2 || tmpl == 3)
    {
        if (!unpackComplex (s5, s7, tmpl, npts, x, error))
            return false;
    }
    else
    {
        error = "unsupported packing (data representation template 5." +
                std::to_string (tmpl) + ")";
        return false;
    }

    double binScale = ldexp (1.0, e);
    double decScale = pow (10.0, -dd);

    field.values.resize (npts);
    for (size_t i = 0; i < npts; i++)
        field.values[i] = (float) ((r + x[i] * binScale) * decScale);

    return true;
}

bool
decodeGrib2 (const std::string &data, Grib2Field &field, std::string &error)
{
    uint64_t length;
    return decodeMessage ((const unsigned char *) data.data (), data.size (),
                          field, length, error);
}

bool
decodeGrib2All (const std::string &data, std::vector<Grib2Field> &fields,
                std::string &error)
{
    const unsigned char *p    = (const unsigned char *) data.data ();
    size_t               left = data.size ();

    fields.clear ();
    while (left > 0)
    {
        Grib2Field field;
        uint64_t   length;

        if (!decodeMessage (p, left, field, length, error))
            return false;
        fields.push_back (std::move (field));
        p    += length;
        left -= length;
    }

    if (fields.empty ())
        error = "not a GRIB file";
    return !fields.empty ();
}
