/*
 * earthcube - live weather maps from the NOAA GFS model
 *
 * A background thread fetches one field of the latest GFS run (for the
 * hour nearest to now) from the NOMADS server, decodes it and stores it in
 * a small cache file laid out like the Earth map. The main thread then
 * reads that file and colours it into a texture (GL stays on the main
 * thread). The same scheme as the cloud download: see clouddownload.h.
 */

#ifndef EARTHCUBE_WEATHER_H
#define EARTHCUBE_WEATHER_H

#include <atomic>
#include <cstdint>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

/* One or more global fields on an equirectangular grid, like the Earth
 * map: row 0 is the North Pole, the last row the South Pole, column 0 is
 * 180W and the last column 180E again (so the seam needs no wrapping).
 * Values are given at the grid points, i.e. at the texel centres. */
struct WeatherMap
{
    int                width;
    int                height;
    int                channels;    /* fields, in the order asked for */
    time_t             validTime;   /* when the fields are valid, UTC */
    std::vector<float> values;      /* channel after channel, each
                                       width * height, row after row */
};

bool readWeatherMap (const std::string &file, WeatherMap &map, std::string &error);

/* Premultiplied BGRA pixels (as GLTexture::imageBufferToTexture wants them)
 * for a map of the 2 m temperature (one channel, kelvin) ... */
void temperatureColors (const WeatherMap &map, std::vector<uint32_t> &pixels);

/* ... or of the 10 m wind (two channels, U and V, m/s), by its speed. */
void windColors (const WeatherMap &map, std::vector<uint32_t> &pixels);

/* The colour of one temperature (degrees Celsius), as 0xffRRGGBB: the scale
 * of temperatureColors (), for a legend. */
uint32_t temperatureColor (float celsius);

/* The same for a wind speed (m/s). */
uint32_t windColor (float speed);

class WeatherDownloader
{
public:
    WeatherDownloader ();
    ~WeatherDownloader ();   /* aborts a running download and waits for it */

    /* Start fetching GFS fields at one level, named as in the NOMADS
     * filter (variables "UGRD" and "VGRD", level "10_m_above_ground"), into
     * file (through file + ".part"), one channel per variable. Only the
     * variables known to weather.cpp can be asked for. Does nothing if a
     * download is already running. */
    void start (const std::vector<std::string> &variables,
                const std::string &level, const std::string &file);

    bool running () const { return thread.joinable (); }

    /* Call from the main thread. If a download has finished, reaps the
     * thread and returns true; success tells whether file was replaced
     * (on failure, error says why). Returns false while still running. */
    bool poll (bool &success, std::string &error);

private:
    void run (std::vector<std::string> variables, std::string level,
              std::string file);
    bool fetch (const std::string &url, std::string &body, std::string &error);

    std::thread       thread;
    std::atomic<bool> finished;
    std::atomic<bool> abort;
    bool              ok;      /* written by the thread before finished */
    std::string       message; /* idem */
};

#endif
