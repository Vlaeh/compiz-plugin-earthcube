/*
 * earthcube - live weather maps from the NOAA GFS model (see weather.h)
 */

#include "weather.h"
#include "grib2.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <curl/curl.h>

/* GFS runs every 6 hours (00, 06, 12, 18 UTC). The 0.25 degree output
 * appears on NOMADS about 3.5 to 5 hours after the nominal time, with an
 * hourly step up to 120 hours ahead. */
static const time_t GFS_CYCLE         = 6 * 3600;
static const time_t GFS_DELAY         = 3 * 3600;
static const int    GFS_CANDIDATES    = 4;
static const int    GFS_MAX_HOUR      = 120;
static const size_t MAX_DOWNLOAD_SIZE = 32 * 1024 * 1024;

/* The GFS variables that can be asked for, and how GRIB2 names them
 * (discipline, parameter category, parameter number). */
static const struct
{
    const char *name;
    int         discipline, category, number;
} gfsVariables[] = {
    { "TMP",  0, 0, 0 },
    { "UGRD", 0, 2, 2 },
    { "VGRD", 0, 2, 3 },
};

/* Version 1 held a single field and had no channel count. */
static const char WEATHER_MAGIC_V1[8] = { 'E', 'C', 'W', 'M', 'A', 'P', '1', '\n' };
static const char WEATHER_MAGIC[8]    = { 'E', 'C', 'W', 'M', 'A', 'P', '2', '\n' };

/* ---- Cache file ------------------------------------------------------- */

/* Header: magic, width, height, channels (int32), valid time (int64), then
 * the values as float32. Host byte order: the file never leaves this
 * machine. */
static bool
writeWeatherMap (const std::string &file, const WeatherMap &map, std::string &error)
{
    std::string part = file + ".part";
    std::error_code ec;
    std::filesystem::create_directories (
        std::filesystem::path (file).parent_path (), ec);

    FILE *out = fopen (part.c_str (), "wb");
    if (!out)
    {
        error = "cannot write " + part;
        return false;
    }

    int32_t w = map.width, h = map.height, c = map.channels;
    int64_t t = map.validTime;
    bool ok = fwrite (WEATHER_MAGIC, sizeof (WEATHER_MAGIC), 1, out) == 1 &&
              fwrite (&w, sizeof (w), 1, out) == 1 &&
              fwrite (&h, sizeof (h), 1, out) == 1 &&
              fwrite (&c, sizeof (c), 1, out) == 1 &&
              fwrite (&t, sizeof (t), 1, out) == 1 &&
              fwrite (map.values.data (), sizeof (float), map.values.size (), out) ==
                  map.values.size ();
    ok = (fclose (out) == 0) && ok;

    /* Replace the map in one step, so the main thread never reads a
     * half-written file. */
    if (ok)
    {
        std::filesystem::rename (part, file, ec);
        ok = !ec;
    }
    if (!ok)
    {
        error = "cannot write " + file;
        std::filesystem::remove (part, ec);
    }
    return ok;
}

bool
readWeatherMap (const std::string &file, WeatherMap &map, std::string &error)
{
    FILE *in = fopen (file.c_str (), "rb");
    if (!in)
    {
        error = "cannot read " + file;
        return false;
    }

    char    magic[sizeof (WEATHER_MAGIC)];
    int32_t w = 0, h = 0, c = 1;
    int64_t t = 0;
    bool ok = fread (magic, sizeof (magic), 1, in) == 1;
    bool v1 = ok && memcmp (magic, WEATHER_MAGIC_V1, sizeof (magic)) == 0;
    ok = ok && (v1 || memcmp (magic, WEATHER_MAGIC, sizeof (magic)) == 0) &&
         fread (&w, sizeof (w), 1, in) == 1 &&
         fread (&h, sizeof (h), 1, in) == 1 &&
         (v1 || fread (&c, sizeof (c), 1, in) == 1) &&
         fread (&t, sizeof (t), 1, in) == 1 &&
         w > 1 && h > 1 && w <= 16384 && h <= 16384 && c >= 1 && c <= 4;
    if (ok)
    {
        map.width     = w;
        map.height    = h;
        map.channels  = c;
        map.validTime = (time_t) t;
        map.values.resize ((size_t) w * h * c);
        ok = fread (map.values.data (), sizeof (float), map.values.size (), in) ==
             map.values.size ();
    }
    fclose (in);

    if (!ok)
        error = file + " is not a valid weather map";
    return ok;
}

/* Puts a global latitude/longitude field into the layout of the Earth map
 * (see WeatherMap), as its channel number channel; the map's width and
 * height are set from the first one. With the GFS grid every texel is
 * exactly a grid point: the field is only shifted by half a turn (GFS
 * starts at Greenwich) and its first column repeated at the end. */
static bool
toWeatherMap (const Grib2Field &f, WeatherMap &map, int channel, std::string &error)
{
    if (fabs (f.ni * fabs (f.dlon) - 360.0) > 1e-3 ||
        fabs ((f.nj - 1) * fabs (f.dlat) - 180.0) > 1e-3)
    {
        error = "the field does not cover the whole globe";
        return false;
    }

    if (channel == 0)
    {
        map.width  = f.ni + 1;
        map.height = f.nj;
    }
    else if (map.width != f.ni + 1 || map.height != f.nj)
    {
        error = "the fields are on different grids";
        return false;
    }

    size_t size = (size_t) map.width * map.height;
    map.values.resize (size * (channel + 1));
    float *out = &map.values[size * channel];

    for (int r = 0; r < map.height; r++)
    {
        double lat = 90.0 - r * 180.0 / (map.height - 1);
        long   j   = lround ((lat - f.lat1) / f.dlat);
        if (j < 0 || j >= f.nj)
        {
            error = "the field does not cover the whole globe";
            return false;
        }

        for (int c = 0; c < map.width; c++)
        {
            double lon = -180.0 + c * 360.0 / (map.width - 1);
            long   i   = lround ((lon - f.lon1) / f.dlon) % f.ni;
            if (i < 0)
                i += f.ni;
            out[(size_t) r * map.width + c] = f.values[(size_t) j * f.ni + i];
        }
    }
    return true;
}

/* The fields asked for (ids into gfsVariables), one channel each. */
static bool
toWeatherMap (const std::vector<Grib2Field> &fields, const std::vector<int> &ids,
              WeatherMap &map, std::string &error)
{
    map.channels = (int) ids.size ();

    for (size_t c = 0; c < ids.size (); c++)
    {
        const Grib2Field *found = NULL;
        for (const Grib2Field &f : fields)
            if (f.discipline == gfsVariables[ids[c]].discipline &&
                f.category   == gfsVariables[ids[c]].category &&
                f.number     == gfsVariables[ids[c]].number)
                found = &f;

        if (!found)
        {
            error = std::string ("no ") + gfsVariables[ids[c]].name +
                    " field in the answer";
            return false;
        }
        if (!toWeatherMap (*found, map, (int) c, error))
            return false;
    }
    return true;
}

/* ---- Colours ---------------------------------------------------------- */

/* Colour scales: colours at given values, linear in between, flat beyond
 * the ends. */
struct ColorStop
{
    float v;
    float r, g, b;
};

/* In the spirit of windy.com: purples for the deep cold, blues below
 * freezing, a clear step to greens at 0 C, then yellow, orange and dark
 * red. Degrees Celsius. */
static const ColorStop temperatureScale[] = {
    { -70.0f, 115,  70, 105 },
    { -55.0f, 202, 172, 195 },
    { -40.0f, 162,  70, 145 },
    { -25.0f, 143,  89, 169 },
    { -15.0f, 157, 219, 217 },
    {  -8.0f, 106, 191, 181 },
    {  -4.0f, 100, 166, 189 },
    {   0.0f,  93, 133, 198 },
    {   1.0f,  68, 125,  99 },
    {  10.0f, 128, 147,  24 },
    {  21.0f, 243, 183,   4 },
    {  30.0f, 232,  83,  25 },
    {  47.0f,  71,  14,   0 },
};

/* Wind speed, m/s: calm in deep blue, breezes in teal and green, strong
 * winds in yellow and orange, gales in red, storms in purple, the worst
 * near white. */
static const ColorStop windScale[] = {
    {  0.0f,  58,  76, 160 },
    {  2.0f,  60, 125, 190 },
    {  4.0f,  70, 170, 175 },
    {  6.0f,  80, 180, 105 },
    {  8.0f, 150, 190,  60 },
    { 10.0f, 230, 200,  50 },
    { 13.0f, 240, 140,  40 },
    { 17.0f, 215,  55,  50 },
    { 21.0f, 170,  40, 110 },
    { 26.0f, 120,  50, 160 },
    { 33.0f, 235, 220, 235 },
};

/* Opaque, so premultiplying changes nothing. */
template <size_t N>
static uint32_t
scaleColor (const ColorStop (&s)[N], float v)
{
    float r, g, b;

    if (!(v > s[0].v))   /* also NaN */
    {
        r = s[0].r; g = s[0].g; b = s[0].b;
    }
    else if (v >= s[N - 1].v)
    {
        r = s[N - 1].r; g = s[N - 1].g; b = s[N - 1].b;
    }
    else
    {
        size_t i = 1;
        while (v > s[i].v)
            i++;
        float a = (v - s[i - 1].v) / (s[i].v - s[i - 1].v);
        r = s[i - 1].r + a * (s[i].r - s[i - 1].r);
        g = s[i - 1].g + a * (s[i].g - s[i - 1].g);
        b = s[i - 1].b + a * (s[i].b - s[i - 1].b);
    }

    return 0xff000000u |
           ((uint32_t) lroundf (r) << 16) |
           ((uint32_t) lroundf (g) << 8) |
            (uint32_t) lroundf (b);
}

uint32_t
temperatureColor (float celsius)
{
    return scaleColor (temperatureScale, celsius);
}

uint32_t
windColor (float speed)
{
    return scaleColor (windScale, speed);
}

void
temperatureColors (const WeatherMap &map, std::vector<uint32_t> &pixels)
{
    size_t size = (size_t) map.width * map.height;

    pixels.resize (size);
    for (size_t k = 0; k < size; k++)
        pixels[k] = scaleColor (temperatureScale, map.values[k] - 273.15f);
}

void
windColors (const WeatherMap &map, std::vector<uint32_t> &pixels)
{
    size_t size = (size_t) map.width * map.height;

    pixels.resize (size);
    if (map.channels < 2)
    {
        pixels.assign (size, scaleColor (windScale, 0.0f));
        return;
    }

    const float *u = &map.values[0];
    const float *v = &map.values[size];
    for (size_t k = 0; k < size; k++)
        pixels[k] = scaleColor (windScale, hypotf (u[k], v[k]));
}

/* ---- Download --------------------------------------------------------- */

WeatherDownloader::WeatherDownloader () :
    finished (false),
    abort (false),
    ok (false)
{
    curl_global_init (CURL_GLOBAL_DEFAULT);
}

WeatherDownloader::~WeatherDownloader ()
{
    if (thread.joinable ())
    {
        abort = true;   /* makes libcurl give up at its next progress call */
        thread.join ();
    }

    curl_global_cleanup ();
}

void
WeatherDownloader::start (const std::vector<std::string> &variables,
                          const std::string &level, const std::string &file)
{
    if (thread.joinable ())
        return;

    finished = false;
    abort    = false;
    thread   = std::thread (&WeatherDownloader::run, this, variables, level, file);
}

bool
WeatherDownloader::poll (bool &success, std::string &error)
{
    if (!thread.joinable () || !finished)
        return false;

    thread.join ();
    success = ok;
    error   = message;
    return true;
}

static size_t
writeCallback (char *data, size_t size, size_t count, void *user)
{
    std::string *body = static_cast<std::string *> (user);
    size_t       n    = size * count;

    if (body->size () + n > MAX_DOWNLOAD_SIZE)
        return 0;   /* makes libcurl fail the transfer */
    body->append (data, n);
    return n;
}

static int
progressCallback (void *data, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    /* Non-zero aborts the transfer. */
    return *static_cast<std::atomic<bool> *> (data) ? 1 : 0;
}

bool
WeatherDownloader::fetch (const std::string &url, std::string &body, std::string &error)
{
    CURL *curl = curl_easy_init ();
    if (!curl)
    {
        error = "cannot initialise libcurl";
        return false;
    }

    char errbuf[CURL_ERROR_SIZE] = "";
    body.clear ();

    curl_easy_setopt (curl, CURLOPT_URL, url.c_str ());
    curl_easy_setopt (curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt (curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt (curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt (curl, CURLOPT_FAILONERROR, 1L);  /* HTTP >= 400 is an error */
    /* The NOMADS HTTP/2 server sends a Content-Length header that libcurl
     * rejects as malformed; HTTP/1.1 works. */
    curl_easy_setopt (curl, CURLOPT_HTTP_VERSION, (long) CURL_HTTP_VERSION_1_1);
    curl_easy_setopt (curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt (curl, CURLOPT_TIMEOUT, 300L);
    curl_easy_setopt (curl, CURLOPT_NOSIGNAL, 1L);     /* we are in a thread */
    curl_easy_setopt (curl, CURLOPT_USERAGENT, "earthcube-compiz-plugin");
    curl_easy_setopt (curl, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt (curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt (curl, CURLOPT_XFERINFOFUNCTION, progressCallback);
    curl_easy_setopt (curl, CURLOPT_XFERINFODATA, &abort);

    CURLcode res = curl_easy_perform (curl);
    curl_easy_cleanup (curl);

    if (res != CURLE_OK)
    {
        error = errbuf[0] ? errbuf : curl_easy_strerror (res);
        return false;
    }
    return true;
}

void
WeatherDownloader::run (std::vector<std::string> variables, std::string level,
                        std::string file)
{
    ok = false;
    message.clear ();

    /* Each variable, as GRIB2 names it, to find its field in the answer
     * (the filter keeps the order of the GFS file, not of the request). */
    std::vector<int> ids;
    std::string      query;
    for (const std::string &name : variables)
    {
        int id = -1;
        for (size_t i = 0; i < sizeof (gfsVariables) / sizeof (gfsVariables[0]); i++)
            if (name == gfsVariables[i].name)
                id = (int) i;
        if (id < 0)
        {
            message  = "unknown GFS variable " + name;
            finished = true;
            return;
        }
        ids.push_back (id);
        query += "&var_" + name + "=on";
    }

    /* The newest run that should be out, then older ones in case it is
     * late; from each, the forecast for the hour nearest to now. */
    time_t now   = time (NULL);
    time_t cycle = now - now % GFS_CYCLE;
    std::string firstError;

    for (int k = 0; k < GFS_CANDIDATES && !abort; k++, cycle -= GFS_CYCLE)
    {
        if (now - cycle < GFS_DELAY)
            continue;

        int hour = (int) ((now - cycle + 1800) / 3600);
        if (hour > GFS_MAX_HOUR)
            break;

        struct tm utc;
        gmtime_r (&cycle, &utc);

        char date[16], url[512];
        strftime (date, sizeof (date), "%Y%m%d", &utc);
        snprintf (url, sizeof (url),
                  "https://nomads.ncep.noaa.gov/cgi-bin/filter_gfs_0p25.pl"
                  "?dir=%%2Fgfs.%s%%2F%02d%%2Fatmos"
                  "&file=gfs.t%02dz.pgrb2.0p25.f%03d"
                  "%s&lev_%s=on",
                  date, utc.tm_hour, utc.tm_hour, hour,
                  query.c_str (), level.c_str ());

        std::string             body, error;
        std::vector<Grib2Field> fields;
        WeatherMap              map;

        bool got = fetch (url, body, error);

        /* NOMADS answers a file that is not out yet with an HTML page. */
        if (got && body.compare (0, 4, "GRIB") != 0)
        {
            got   = false;
            error = "no data for the run of " + std::string (date) + " " +
                    std::to_string (utc.tm_hour) + "Z yet";
        }

        if (got && decodeGrib2All (body, fields, error) &&
            toWeatherMap (fields, ids, map, error))
        {
            map.validTime = cycle + (time_t) hour * 3600;
            ok = writeWeatherMap (file, map, message);
            break;
        }

        if (firstError.empty ())
            firstError = error;
    }

    if (!ok && message.empty ())
        message = abort ? "aborted" :
                  firstError.empty () ? "no GFS run available" : firstError;

    finished = true;
}
