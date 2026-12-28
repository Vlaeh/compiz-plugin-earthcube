/*
 * earthcube - a rotating Earth inside the Compiz desktop cube
 * Target: Compiz 0.9.14.x (C++ API)
 */

#include <cmath>
#include <algorithm>
#include <vector>
#include <ctime>
#include <cstdlib>
#include <sys/stat.h>
#include <core/core.h>
#include <core/pluginclasshandler.h>
#include <composite/composite.h>
#include <opengl/opengl.h>
#include <cube/cube.h>

#include "earthcube_options.h"
#include "clouddownload.h"
#include "weather.h"
#include "windparticles.h"
#include "legend.h"

#include <filesystem>
#include <functional>
#include <fstream>
#include <iostream>


/* Parameters of the sun-lit shaders. */
struct Lighting
{
    float sun[3];     /* direction of the Sun, in the unit sphere's frame */
    float ambient;    /* brightness of the night side, 0..1 */
    float eye[3];     /* position of the viewer, in the same frame */
    float specular;   /* strength of the Sun's reflection, 0 = none */
    bool  invert;     /* colour inversion */
    bool  night;      /* night lights texture bound to unit 1 */
    bool  brightness; /* clouds: brightness of the map is the opacity */
};

/* How often to check whether the live cloud and weather maps are due
 * for an update (and whether a download has finished), and how long to wait
 * after a failed download before trying again, in ms and s. */
static const int    DOWNLOAD_CHECK_INTERVAL = 60000;
static const time_t DOWNLOAD_RETRY_DELAY    = 30 * 60;

/* While a download runs, how often to look whether it has finished, in ms,
 * so that a new map shows up at once rather than at the next check. */
static const int    DOWNLOAD_POLL_INTERVAL  = 1000;

/* Animation pacing: repaint often enough that the surface never jumps by
 * more than ANIM_STEP_PX pixels between two frames, within these bounds
 * (in ms: 60 frames per second at most, 1 at least). */
static const float        ANIM_STEP_PX      = 2.0f;
static const unsigned int ANIM_MIN_INTERVAL = 8;
static const unsigned int ANIM_MAX_INTERVAL = 1000;

/* The wind animation advances by fixed steps (WindAnimation::STEP); a slow
 * frame catches up by at most this many, so a long pause makes no jump. */
static const int PARTICLE_MAX_STEPS = 3;

/* Sun lighting repaint interval, in ms: the terminator moves by about 0.25
 * degree a minute, so once a minute is plenty when the Earth is still. */
static const int SUN_INTERVAL = 60000;

/* A live weather layer: GFS fields downloaded in the background, coloured
 * into a texture and drawn as a sphere over the Earth, at its own height.
 * Its options are read through the functions, set by the EarthScreen
 * constructor. */
struct WeatherLayer
{
    const char               *name;       /* for the log and the file name */
    std::vector<std::string>  variables;  /* GFS fields, level: see */
    std::string               level;      /* WeatherDownloader::start () */
    void                    (*colors) (const WeatherMap &, std::vector<uint32_t> &);

    std::function<bool ()>    enabled;   /* downloaded and loaded */
    std::function<bool ()>    shown;     /* its colours drawn */
    std::function<float ()>   opacity;
    std::function<float ()>   altitude;          /* fraction of the radius */
    std::function<float ()>   nightBrightness;
    std::function<int ()>     updateInterval;    /* hours */

    /* Its colour legend: how to draw it (see legend.h) and its options. */
    void                    (*drawLegendImage) (int height, int unit, LegendImage &);
    std::function<bool ()>    legendShown;
    std::function<int ()>     legendPosition;    /* 0: left side, 1: right */
    std::function<float ()>   legendSize;        /* fraction of the height */
    std::function<float ()>   legendOffsetX;     /* fraction of the width */
    std::function<float ()>   legendOffsetY;     /* fraction of the height */
    std::function<int ()>     unit;

    /* The legend's image, drawn for the tallest output. */
    GLTexture::List           legendTexture;
    int                       legendHeight   = 0;   /* asked for; 0: redo */
    int                       legendPxWidth  = 0;   /* of the image */
    int                       legendPxHeight = 0;

    WeatherDownloader         downloader;
    time_t                    lastAttempt = 0;
    GLTexture::List           texture;
    std::vector<GLfloat>      verts, tex;        /* its sphere */

    std::string file () const
    {
        const char *home = getenv ("HOME");
        return std::string (home ? home : "") +
               "/.compiz-1/earthcube/data/" + name + "-live.bin";
    }
};

class EarthScreen :
    public PluginClassHandler<EarthScreen, CompScreen>,
    public CompositeScreenInterface,
    public CubeScreenInterface,
    public EarthcubeOptions
{
public:
    EarthScreen (CompScreen *s);
    ~EarthScreen ();

    CompositeScreen *cScreen;
    GLScreen        *gScreen;
    CubeScreen      *cubeScreen;
    GLTexture::List  texture;
    GLTexture::List  cloudTexture;
    GLTexture::List  nightTexture;
    float            rotation;

    /* Animation pacing: rather than damaging the screen after every frame
     * (which repaints at the full refresh rate), a timer asks for a repaint
     * only when nothing else has painted the Earth since its last tick. */
    CompTimer        animTimer;
    bool             earthPainted;      /* drawn in the frame being painted */
    bool             earthVisible;      /* drawn in the last complete frame */
    bool             paintedSinceTick;  /* drawn since the last timer tick */
    int              outputHeight;      /* tallest output painted on so far */
    CompTimer        sunTimer;

    /* Live cloud map download. */
    CloudDownloader  downloader;
    std::string      cloudDownloadUrl;   /* of the running download */
    CompTimer        downloadTimer;
    time_t           lastDownloadAttempt;

    /* Live weather layers (downloads on the same timer). */
    WeatherLayer      temperature;
    WeatherLayer      wind;
    WeatherLayer     *weatherLayers[2];

    /* Wind animation: particles over the wind layer. */
    WindAnimation     windParticles;
    int               particleMs;        /* time not yet simulated */
    bool              particlesStepped;  /* already in this frame */
    std::vector<GLfloat> particleVerts;
    std::vector<GLfloat> particleTex;

    /* Runs only while a download does. */
    CompTimer         pollTimer;
    bool              inPollTimeout;

    /* Optional shaders, built lazily (they need a current GL context). */
    GLProgram       *invertProgram;
    bool             invertUnavailable;
    GLProgram       *cloudProgram;
    bool             cloudUnavailable;
    GLProgram       *cloudInvProgram;
    bool             cloudInvUnavailable;
    GLProgram       *litEarthProgram;
    bool             litEarthUnavailable;
    GLProgram       *litCloudProgram;
    bool             litCloudUnavailable;

    /* Unit spheres, built once per texture (GL_TRIANGLES). */
    std::vector<GLfloat> sphereVerts;
    std::vector<GLfloat> sphereTex;
    std::vector<GLfloat> cloudVerts;
    std::vector<GLfloat> cloudTex;
    /* Night map tex coords on the Earth mesh (vertices are discarded). */
    std::vector<GLfloat> nightTex;

    void loadTexture ();
    void loadCloudTexture ();
    void loadNightTexture ();
    void loadWeatherTexture (WeatherLayer &layer);
    GLProgram *getProgram (GLProgram *&program, bool &unavailable,
                           const char *fragment, const char *what,
                           const char *vertex = NULL);
    void drawMesh (const GLMatrix             &modelview,
                   const std::vector<GLfloat> &verts,
                   const std::vector<GLfloat> &tex,
                   GLProgram                  *program,
                   float                       opacity,
                   const struct Lighting      *light = NULL);
    void optionChanged ();

    void preparePaint (int ms);
    void donePaint ();
    bool animTimeout ();
    void updateAnimInterval ();
    void animOptionChanged ();
    bool animating ();
    bool particlesActive ();
    void windParticlesChanged ();
    void legendChanged (WeatherLayer &layer);
    void updateLegend (WeatherLayer &layer);
    void drawLegend (WeatherLayer              &layer,
                     const GLScreenPaintAttrib &sAttrib,
                     const GLMatrix            &transform,
                     CompOutput                *output,
                     const GLMatrix            &aspect,
                     float                      k);
    bool sunTimeout ();
    bool downloadTimeout ();
    bool pollTimeout ();
    void downloadStarted ();
    void cloudDownloadChanged ();
    static std::string liveCloudFile ();
    static std::string liveCloudUrlFile ();
    void checkCloudDownload ();
    void checkWeatherDownload (WeatherLayer &layer);
    void weatherChanged (WeatherLayer &layer);

    void cubePaintInside (const GLScreenPaintAttrib &sAttrib,
                          const GLMatrix            &transform,
                          CompOutput                *output,
                          int                        size,
                          const GLVector            &normal);
};

EarthScreen::EarthScreen (CompScreen *s) :
    PluginClassHandler<EarthScreen, CompScreen> (s),
    cScreen (CompositeScreen::get (s)),
    gScreen (GLScreen::get (s)),
    cubeScreen (CubeScreen::get (s)),
    rotation (0.0f),
    earthPainted (false),
    earthVisible (false),
    paintedSinceTick (false),
    outputHeight (0),
    lastDownloadAttempt (0),
    particleMs (0),
    particlesStepped (false),
    inPollTimeout (false),
    invertProgram (NULL),
    invertUnavailable (false),
    cloudProgram (NULL),
    cloudUnavailable (false),
    cloudInvProgram (NULL),
    cloudInvUnavailable (false),
    litEarthProgram (NULL),
    litEarthUnavailable (false),
    litCloudProgram (NULL),
    litCloudUnavailable (false)
{
    CompositeScreenInterface::setHandler (cScreen);
    CubeScreenInterface::setHandler (cubeScreen);

    /* The air temperature 2 m above the ground, in kelvin ... */
    temperature.name            = "temperature";
    temperature.variables       = { "TMP" };
    temperature.level           = "2_m_above_ground";
    temperature.colors          = temperatureColors;
    temperature.enabled         = [this] { return optionGetTemperature (); };
    temperature.shown           = temperature.enabled;
    temperature.opacity         = [this] { return optionGetTemperatureOpacity (); };
    temperature.altitude        = [this] { return optionGetTemperatureAltitude (); };
    temperature.nightBrightness = [this] { return optionGetTemperatureNightBrightness (); };
    temperature.updateInterval  = [this] { return optionGetTemperatureUpdateInterval (); };
    temperature.drawLegendImage = drawTemperatureLegend;
    temperature.legendShown     = [this] { return optionGetTemperatureLegend (); };
    temperature.legendPosition  = [this] { return optionGetTemperatureLegendPosition (); };
    temperature.legendSize      = [this] { return optionGetTemperatureLegendSize (); };
    temperature.legendOffsetX   = [this] { return optionGetTemperatureLegendOffsetX (); };
    temperature.legendOffsetY   = [this] { return optionGetTemperatureLegendOffsetY (); };
    temperature.unit            = [this] { return optionGetTemperatureUnit (); };

    /* ... and the wind 10 m above it, as its two components (m/s). */
    wind.name                   = "wind";
    wind.variables              = { "UGRD", "VGRD" };
    wind.level                  = "10_m_above_ground";
    wind.colors                 = windColors;
    /* The animation needs the wind data even without its colours. */
    wind.enabled                = [this] { return optionGetWind () ||
                                                  optionGetWindParticles (); };
    wind.shown                  = [this] { return optionGetWind (); };
    wind.opacity                = [this] { return optionGetWindOpacity (); };
    wind.altitude               = [this] { return optionGetWindAltitude (); };
    wind.nightBrightness        = [this] { return optionGetWindNightBrightness (); };
    wind.updateInterval         = [this] { return optionGetWindUpdateInterval (); };
    wind.drawLegendImage        = drawWindLegend;
    wind.legendShown            = [this] { return optionGetWindLegend (); };
    wind.legendPosition         = [this] { return optionGetWindLegendPosition (); };
    wind.legendSize             = [this] { return optionGetWindLegendSize (); };
    wind.legendOffsetX          = [this] { return optionGetWindLegendOffsetX (); };
    wind.legendOffsetY          = [this] { return optionGetWindLegendOffsetY (); };
    wind.unit                   = [this] { return optionGetWindUnit (); };

    weatherLayers[0] = &temperature;
    weatherLayers[1] = &wind;

    optionSetTextureNotify      (boost::bind (&EarthScreen::loadTexture, this));
    optionSetCloudsNotify       (boost::bind (&EarthScreen::loadCloudTexture, this));
    optionSetCloudTextureNotify (boost::bind (&EarthScreen::loadCloudTexture, this));
    optionSetNightLightsNotify  (boost::bind (&EarthScreen::loadNightTexture, this));
    optionSetNightTextureNotify (boost::bind (&EarthScreen::loadNightTexture, this));

    /* Repaint when a setting changes, even if nothing is animating. */
    optionSetSpeedNotify              (boost::bind (&EarthScreen::animOptionChanged, this));
    optionSetRadiusNotify             (boost::bind (&EarthScreen::animOptionChanged, this));
    optionSetTiltNotify               (boost::bind (&EarthScreen::optionChanged, this));
    optionSetLongitudeNotify          (boost::bind (&EarthScreen::optionChanged, this));
    optionSetOffsetXNotify            (boost::bind (&EarthScreen::optionChanged, this));
    optionSetOffsetYNotify            (boost::bind (&EarthScreen::optionChanged, this));
    optionSetOffsetZNotify            (boost::bind (&EarthScreen::optionChanged, this));
    optionSetScaleYNotify             (boost::bind (&EarthScreen::optionChanged, this));
    optionSetInvertColorsNotify       (boost::bind (&EarthScreen::optionChanged, this));
    optionSetFollowCameraNotify       (boost::bind (&EarthScreen::optionChanged, this));
    optionSetCloudAltitudeNotify      (boost::bind (&EarthScreen::optionChanged, this));
    optionSetCloudOpacityNotify       (boost::bind (&EarthScreen::optionChanged, this));
    optionSetCloudUseBrightnessNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetTemperatureOpacityNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetTemperatureAltitudeNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetTemperatureNightBrightnessNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindOpacityNotify        (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindAltitudeNotify       (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindNightBrightnessNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetSunLightingNotify        (boost::bind (&EarthScreen::optionChanged, this));
    optionSetAmbientLightNotify       (boost::bind (&EarthScreen::optionChanged, this));
    optionSetSunReflectionNotify      (boost::bind (&EarthScreen::optionChanged, this));
    optionSetReflectionStrengthNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetDebugHourShiftNotify     (boost::bind (&EarthScreen::optionChanged, this));
    optionSetDebugDayShiftNotify      (boost::bind (&EarthScreen::optionChanged, this));

    loadTexture ();
    loadCloudTexture ();
    for (WeatherLayer *layer : weatherLayers)
        loadWeatherTexture (*layer);

    updateAnimInterval ();
    animTimer.setCallback (boost::bind (&EarthScreen::animTimeout, this));
    sunTimer.setTimes (SUN_INTERVAL, SUN_INTERVAL + 1000);
    sunTimer.setCallback (boost::bind (&EarthScreen::sunTimeout, this));

    optionSetCloudDownloadNotify       (boost::bind (&EarthScreen::cloudDownloadChanged, this));
    optionSetCloudUrlNotify            (boost::bind (&EarthScreen::cloudDownloadChanged, this));
    optionSetCloudUpdateIntervalNotify (boost::bind (&EarthScreen::downloadTimeout, this));
    optionSetTemperatureNotify         (boost::bind (&EarthScreen::weatherChanged, this,
                                                     boost::ref (temperature)));
    optionSetTemperatureUpdateIntervalNotify (boost::bind (&EarthScreen::downloadTimeout, this));
    optionSetWindNotify                (boost::bind (&EarthScreen::weatherChanged, this,
                                                     boost::ref (wind)));
    optionSetWindUpdateIntervalNotify  (boost::bind (&EarthScreen::downloadTimeout, this));
    optionSetWindParticlesNotify       (boost::bind (&EarthScreen::windParticlesChanged, this));
    optionSetWindParticleCountNotify   (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindParticleSpeedNotify   (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindParticleOpacityNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindTrailLengthNotify     (boost::bind (&EarthScreen::optionChanged, this));
    optionSetTemperatureLegendNotify   (boost::bind (&EarthScreen::optionChanged, this));
    optionSetTemperatureLegendPositionNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetTemperatureLegendSizeNotify (boost::bind (&EarthScreen::legendChanged, this,
                                                       boost::ref (temperature)));
    optionSetTemperatureLegendOffsetXNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetTemperatureLegendOffsetYNotify (boost::bind (&EarthScreen::optionChanged, this));
    optionSetTemperatureUnitNotify     (boost::bind (&EarthScreen::legendChanged, this,
                                                     boost::ref (temperature)));
    optionSetWindLegendNotify          (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindLegendPositionNotify  (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindLegendSizeNotify      (boost::bind (&EarthScreen::legendChanged, this,
                                                     boost::ref (wind)));
    optionSetWindLegendOffsetXNotify   (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindLegendOffsetYNotify   (boost::bind (&EarthScreen::optionChanged, this));
    optionSetWindUnitNotify            (boost::bind (&EarthScreen::legendChanged, this,
                                                     boost::ref (wind)));

    downloadTimer.setTimes (DOWNLOAD_CHECK_INTERVAL, DOWNLOAD_CHECK_INTERVAL + 5000);
    downloadTimer.setCallback (boost::bind (&EarthScreen::downloadTimeout, this));
    downloadTimer.start ();
    pollTimer.setTimes (DOWNLOAD_POLL_INTERVAL, DOWNLOAD_POLL_INTERVAL + 200);
    pollTimer.setCallback (boost::bind (&EarthScreen::pollTimeout, this));
    downloadTimeout ();   /* first downloads right away if needed */
}

EarthScreen::~EarthScreen ()
{
    delete invertProgram;
    delete cloudProgram;
    delete cloudInvProgram;
    delete litEarthProgram;
    delete litCloudProgram;
}

void
EarthScreen::optionChanged ()
{
    cScreen->damageScreen ();
}

static void
spherePoint (int stacks, int slices, int i, int j,
             const GLTexture::Matrix &m, float w, float h,
             std::vector<GLfloat> &verts, std::vector<GLfloat> &tex)
{
    float lat = M_PI * (-0.5 + (float) i / stacks);
    float lon = 2.0 * M_PI * j / slices;

    verts.push_back (cos (lat) * cos (lon));
    verts.push_back (sin (lat));
    verts.push_back (cos (lat) * sin (lon));

    /* Longitude increases towards +z here, which is clockwise when seen from
     * outside with north up, so u must run backwards to keep east on the
     * right (otherwise the map is mirrored). */
    float u = 1.0f - (float) j / slices;
    float v = 1.0f - (float) i / stacks;

    /* Stay half a texel inside the image so linear filtering never samples
     * the border (this is what produces white lines at the seam/poles). */
    tex.push_back (COMP_TEX_COORD_X (m, 0.5f + u * (w - 1.0f)));
    tex.push_back (COMP_TEX_COORD_Y (m, 0.5f + v * (h - 1.0f)));
}

/* Unit sphere for one texture. Both the Earth and the cloud layer use it,
 * each with the tex coords of its own texture. */
static void
buildSphereMesh (const GLTexture::Matrix &m, float w, float h,
                 std::vector<GLfloat>    &verts,
                 std::vector<GLfloat>    &tex)
{
    const int stacks = 32, slices = 64;

    verts.clear ();
    tex.clear ();
    verts.reserve (stacks * slices * 6 * 3);
    tex.reserve (stacks * slices * 6 * 2);

    for (int i = 0; i < stacks; i++)
        for (int j = 0; j < slices; j++)
        {
            spherePoint (stacks, slices, i,     j,     m, w, h, verts, tex);
            spherePoint (stacks, slices, i + 1, j,     m, w, h, verts, tex);
            spherePoint (stacks, slices, i,     j + 1, m, w, h, verts, tex);

            spherePoint (stacks, slices, i,     j + 1, m, w, h, verts, tex);
            spherePoint (stacks, slices, i + 1, j,     m, w, h, verts, tex);
            spherePoint (stacks, slices, i + 1, j + 1, m, w, h, verts, tex);
        }
}

static void
buildSphereMesh (GLTexture            *t,
                 std::vector<GLfloat> &verts,
                 std::vector<GLfloat> &tex)
{
    buildSphereMesh (t->matrix (), t->width (), t->height (), verts, tex);
}

void
EarthScreen::loadTexture ()
{
    CompString file   = optionGetTexture ();
    CompString plugin = "earthcube";
    CompSize   size;

    texture = GLTexture::readImageToTexture (file, plugin, size);

    if (texture.empty ())
    {
        sphereVerts.clear ();
        sphereTex.clear ();
        compLogMessage ("earthcube", CompLogLevelWarn,
                        "Could not load texture %s", file.c_str ());
        return;
    }

    buildSphereMesh (texture[0], sphereVerts, sphereTex);
    loadNightTexture ();
}

void
EarthScreen::loadNightTexture ()
{
    nightTexture.clear ();
    nightTex.clear ();

    if (optionGetNightLights () && !sphereVerts.empty ())
    {
        CompString file   = optionGetNightTexture ();
        CompString plugin = "earthcube";
        CompSize   size;

        nightTexture = GLTexture::readImageToTexture (file, plugin, size);

        if (nightTexture.empty ())
            compLogMessage ("earthcube", CompLogLevelWarn,
                            "Could not load night texture %s", file.c_str ());
        else
        {
            /* Same mesh as the Earth, only the tex coords differ. */
            std::vector<GLfloat> verts;
            buildSphereMesh (nightTexture[0], verts, nightTex);
        }
    }

    cScreen->damageScreen ();
}

void
EarthScreen::loadCloudTexture ()
{
    cloudTexture.clear ();
    cloudVerts.clear ();
    cloudTex.clear ();

    if (optionGetClouds ())
    {
        /* The downloaded map, once there is one; until then (and when the
         * download is off) the configured texture. */
        CompString file = optionGetCloudTexture ();
        struct stat st;
        if (optionGetCloudDownload () &&
            stat (liveCloudFile ().c_str (), &st) == 0)
            file = liveCloudFile ();

        CompString plugin = "earthcube";
        CompSize   size;

        cloudTexture = GLTexture::readImageToTexture (file, plugin, size);

        if (cloudTexture.empty ())
            compLogMessage ("earthcube", CompLogLevelWarn,
                            "Could not load cloud texture %s", file.c_str ());
        else
            buildSphereMesh (cloudTexture[0], cloudVerts, cloudTex);
    }

    cScreen->damageScreen ();
}

void
EarthScreen::loadWeatherTexture (WeatherLayer &layer)
{
    layer.texture.clear ();
    layer.verts.clear ();
    layer.tex.clear ();
    if (&layer == &wind)
        windParticles.setField (WeatherMap ());

    struct stat st;
    if (layer.enabled () && stat (layer.file ().c_str (), &st) == 0)
    {
        WeatherMap  map;
        std::string error;

        if (!readWeatherMap (layer.file (), map, error))
            compLogMessage ("earthcube", CompLogLevelWarn,
                            "Could not load the %s map: %s",
                            layer.name, error.c_str ());
        else
        {
            if (&layer == &wind)
                windParticles.setField (map);

            std::vector<uint32_t> pixels;
            layer.colors (map, pixels);

            layer.texture = GLTexture::imageBufferToTexture (
                (const char *) pixels.data (), CompSize (map.width, map.height));

            if (layer.texture.empty ())
                compLogMessage ("earthcube", CompLogLevelWarn,
                                "Could not create the %s texture", layer.name);
            else
                buildSphereMesh (layer.texture[0], layer.verts, layer.tex);
        }
    }

    /* The wind animation may start or stop with the data. */
    updateAnimInterval ();
    cScreen->damageScreen ();
}
void
EarthScreen::preparePaint (int ms)
{
    rotation = fmodf (rotation + optionGetSpeed () * ms / 1000.0f, 360.0f);

    if (particlesActive ())
        particleMs = std::min (particleMs + ms,
                               (int) (PARTICLE_MAX_STEPS * WindAnimation::STEP * 1000));

    cScreen->preparePaint (ms);
}

void
EarthScreen::donePaint ()
{
    /* Every frame (with or without the cube) tells whether the Earth is
     * on screen. Run the animation timer only while it is, and moving. */
    earthVisible = earthPainted;
    if (earthPainted)
    {
        paintedSinceTick = true;
        if (animating () && !animTimer.active ())
            animTimer.start ();
        if (optionGetSunLighting () && !sunTimer.active ())
            sunTimer.start ();
    }
    earthPainted     = false;
    particlesStepped = false;

    cScreen->donePaint ();
}

/* Pick the animation timer's interval from how fast the Earth's surface
 * moves on screen: at the centre of the disc a point on the equator moves at
 * radius * angular speed. The cube space is one output height tall, and the
 * Earth sits behind the front face so it looks a little smaller than that:
 * this overestimates the speed slightly, which only errs on the smooth side.
 * Called on the main thread when an input changes, never from the timer's
 * own callback, so changing the times is safe. */
void
EarthScreen::updateAnimInterval ()
{
    float pxPerSecond = optionGetRadius () * outputHeight *
                        optionGetSpeed () * (float) M_PI / 180.0f;

    unsigned int interval = ANIM_MAX_INTERVAL;
    if (pxPerSecond > 0.0f)
        interval = (unsigned int) std::max ((float) ANIM_MIN_INTERVAL,
                   std::min ((float) ANIM_MAX_INTERVAL,
                             1000.0f * ANIM_STEP_PX / pxPerSecond));

    /* The wind animation needs a frame per step. */
    if (particlesActive ())
        interval = std::min (interval,
                             (unsigned int) (WindAnimation::STEP * 1000.0f));

    if (interval != animTimer.minTime ())
        animTimer.setTimes (interval, interval);
}

void
EarthScreen::animOptionChanged ()
{
    updateAnimInterval ();
    cScreen->damageScreen ();
}

/* Whether the wind animation runs: wanted, with data, and possible here. */
bool
EarthScreen::particlesActive ()
{
    return optionGetWindParticles () && windParticles.hasField () &&
           windParticles.available ();
}

/* Whether anything moves without being asked: the Earth turns or the wind
 * blows. */
bool
EarthScreen::animating ()
{
    return optionGetSpeed () > 0.0f || particlesActive ();
}

void
EarthScreen::windParticlesChanged ()
{
    /* Start from clean trails, not from those left when it was stopped. */
    windParticles.clear ();
    particleMs = 0;

    /* Downloads (or drops) the wind data, and sets the pacing. */
    weatherChanged (wind);
}

bool
EarthScreen::animTimeout ()
{
    /* Stop when the Earth went away (cube closed, seen from inside, ...)
     * or stopped moving; the next frame that draws it starts us again. */
    if (!earthVisible || !animating ())
        return false;

    /* Something else (cube rotation, window updates, ...) is already
     * repainting often enough: no need to add our own repaints. */
    if (!paintedSinceTick)
        cScreen->damageScreen ();

    paintedSinceTick = false;
    return true;
}

std::string
EarthScreen::liveCloudFile ()
{
    const char *home = getenv ("HOME");
    return std::string (home ? home : "") +
           "/.compiz-1/earthcube/data/clouds-live.png";
}

std::string
EarthScreen::liveCloudUrlFile ()
{
    return liveCloudFile () + ".url";
}

/* The URL the downloaded map came from, empty if not known. */
static std::string
liveCloudUrl ()
{
    std::string   url;
    std::ifstream in (EarthScreen::liveCloudUrlFile ());
    std::getline (in, url);
    return url;
}

void
EarthScreen::cloudDownloadChanged ()
{
    /* Also called when Compiz starts, for every setting that is not the
     * default: so download only when the map is missing, old or from
     * another URL, as checkCloudDownload () decides. A new URL is
     * wanted now, even soon after a failure. Turning the download on or
     * off switches between the live and the configured map. */
    if (optionGetCloudDownload () && liveCloudUrl () != optionGetCloudUrl ())
        lastDownloadAttempt = 0;

    checkCloudDownload ();
    loadCloudTexture ();
}

void
EarthScreen::weatherChanged (WeatherLayer &layer)
{
    /* Show the map we have at once, and fetch a new one if it is old. */
    loadWeatherTexture (layer);
    checkWeatherDownload (layer);
}
bool
EarthScreen::downloadTimeout ()
{
    checkCloudDownload ();
    for (WeatherLayer *layer : weatherLayers)
        checkWeatherDownload (*layer);
    return true;
}

void
EarthScreen::downloadStarted ()
{
    /* From the poll timer's own callback, its return value keeps it going:
     * starting it there again is not safe. */
    if (!inPollTimeout && !pollTimer.active ())
        pollTimer.start ();
}

bool
EarthScreen::pollTimeout ()
{
    inPollTimeout = true;
    checkCloudDownload ();
    for (WeatherLayer *layer : weatherLayers)
        checkWeatherDownload (*layer);
    inPollTimeout = false;

    bool running = downloader.running ();
    for (WeatherLayer *layer : weatherLayers)
        running = running || layer->downloader.running ();
    return running;
}

void
EarthScreen::checkCloudDownload ()
{
    bool        success;
    std::string error;

    if (downloader.poll (success, error))
    {
        if (success)
        {
            compLogMessage ("earthcube", CompLogLevelInfo,
                            "Downloaded a new cloud map to %s",
                            liveCloudFile ().c_str ());

            /* Remember where it came from, for when the URL changes. */
            std::ofstream (liveCloudUrlFile ()) << cloudDownloadUrl << "\n";
            if (optionGetCloudDownload ())
                loadCloudTexture ();
        }
        else
            compLogMessage ("earthcube", CompLogLevelWarn,
                            "Could not download the cloud map from %s: %s",
                            cloudDownloadUrl.c_str (), error.c_str ());
    }

    if (!optionGetClouds () || !optionGetCloudDownload () ||
        downloader.running ())
        return;

    /* Due when the map is older than the update interval (or missing, or
     * from another URL), but not again soon after a failure. */
    time_t      now = time (NULL);
    time_t      interval = (time_t) optionGetCloudUpdateInterval () * 3600;
    struct stat st;
    bool        due = stat (liveCloudFile ().c_str (), &st) != 0 ||
                      now - st.st_mtime >= interval ||
                      liveCloudUrl () != optionGetCloudUrl ();

    if (due && now - lastDownloadAttempt >= std::min (interval, DOWNLOAD_RETRY_DELAY))
    {
        lastDownloadAttempt = now;
        cloudDownloadUrl    = optionGetCloudUrl ();
        downloader.start (cloudDownloadUrl, liveCloudFile ());
        downloadStarted ();
    }
}

void
EarthScreen::checkWeatherDownload (WeatherLayer &layer)
{
    bool        success;
    std::string error;

    if (layer.downloader.poll (success, error))
    {
        if (success)
        {
            compLogMessage ("earthcube", CompLogLevelInfo,
                            "Downloaded a new %s map to %s",
                            layer.name, layer.file ().c_str ());
            if (layer.enabled ())
                loadWeatherTexture (layer);
        }
        else
            compLogMessage ("earthcube", CompLogLevelWarn,
                            "Could not download the %s map: %s",
                            layer.name, error.c_str ());
    }

    if (!layer.enabled () || layer.downloader.running ())
        return;

    /* Same rule as for the clouds. */
    time_t      now = time (NULL);
    time_t      interval = (time_t) layer.updateInterval () * 3600;
    struct stat st;
    bool        due = stat (layer.file ().c_str (), &st) != 0 ||
                      now - st.st_mtime >= interval;

    if (due && now - layer.lastAttempt >= std::min (interval, DOWNLOAD_RETRY_DELAY))
    {
        layer.lastAttempt = now;
        layer.downloader.start (layer.variables, layer.level, layer.file ());
        downloadStarted ();
    }
}
bool
EarthScreen::sunTimeout ()
{
    /* Same lifetime rule as the animation timer. */
    if (!earthVisible || !optionGetSunLighting ())
        return false;

    /* A turning Earth is repainted by the animation timer anyway. */
    if (optionGetSpeed () <= 0.0f)
        cScreen->damageScreen ();

    return true;
}

static const char *passVertexShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform mat4 modelview;\n"
    "uniform mat4 projection;\n"
    "attribute vec3 position;\n"
    "attribute vec2 texCoord0;\n"
    "varying vec2 vTexCoord0;\n"
    "void main () {\n"
    "    vTexCoord0 = texCoord0;\n"
    "    gl_Position = projection * modelview * vec4 (position, 1.0);\n"
    "}\n";

/* Compiz textures are premultiplied: invert against alpha. */
static const char *invertFragmentShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 singleColor;\n"
    "varying vec2 vTexCoord0;\n"
    "void main () {\n"
    "    vec4 c = texture2D (texture0, vTexCoord0);\n"
    "    gl_FragColor = vec4 (vec3 (c.a) - c.rgb, c.a) * singleColor;\n"
    "}\n";

/* White clouds whose opacity is the brightness of the map. Works for plain
 * black-and-white maps (opaque, brightness = cloud density) such as the one
 * from the old compiz-earth plugin. */
static const char *cloudFragmentShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 singleColor;\n"
    "varying vec2 vTexCoord0;\n"
    "void main () {\n"
    "    vec4 c = texture2D (texture0, vTexCoord0);\n"
    "    float l = dot (c.rgb, vec3 (0.299, 0.587, 0.114));\n"
    "    gl_FragColor = vec4 (vec3 (l), l) * singleColor;\n"
    "}\n";

/* Same as above, inverted: white clouds become black, with the same opacity
 * (premultiplied black is simply rgb = 0). */
static const char *cloudInvertFragmentShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 singleColor;\n"
    "varying vec2 vTexCoord0;\n"
    "void main () {\n"
    "    vec4 c = texture2D (texture0, vTexCoord0);\n"
    "    float l = dot (c.rgb, vec3 (0.299, 0.587, 0.114));\n"
    "    gl_FragColor = vec4 (0.0, 0.0, 0.0, l) * singleColor;\n"
    "}\n";

/* Sun lighting. The spheres are unit spheres centred on the origin, so the
 * object-space position is also the surface normal: lighting is computed
 * there, against the Sun direction given in the same frame. */
static const char *litVertexShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform mat4 modelview;\n"
    "uniform mat4 projection;\n"
    "attribute vec3 position;\n"
    "attribute vec2 texCoord0;\n"
    "attribute vec2 texCoord1;\n"
    "varying vec2 vTexCoord0;\n"
    "varying vec2 vTexCoord1;\n"
    "varying vec3 vNormal;\n"
    "void main () {\n"
    "    vTexCoord0 = texCoord0;\n"
    "    vTexCoord1 = texCoord1;\n"
    "    vNormal = position;\n"
    "    gl_Position = projection * modelview * vec4 (position, 1.0);\n"
    "}\n";

/* How much a point is lit: like the old compiz-earth plugin, the day is a
 * bit brighter and extends a little past the terminator (a rough stand-in
 * for atmospheric scattering), with a soft edge. */
#define DAYLIGHT_GLSL \
    "uniform vec3 sunDir;\n" \
    "uniform float ambient;\n" \
    "varying vec3 vNormal;\n" \
    "float daylight () {\n" \
    "    return clamp (dot (normalize (vNormal), sunDir) * 2.0 + 0.2, 0.0, 1.0);\n" \
    "}\n"

/* Earth: the day map darkened on the night side, plus the night lights
 * (texture1) where it is dark, plus the Sun's reflection (Blinn-Phong, as in
 * the old compiz-earth plugin). Like there, the map colour tells sea and ice
 * from land. Sea is any colour where blue clearly leads (a fixed brightness
 * threshold, as in the old plugin, misses the near-black oceans of dark
 * maps), ice is near white: they get a sharp glint, and
 * everything gets a wide, faint halo around it. Inversion is applied last, to the lit result
 * including the night lights: the day side turns dark, the night side light
 * and the city lights dark. Premultiplied alpha throughout. */
static const char *litEarthFragmentShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform sampler2D texture0;\n"
    "uniform sampler2D texture1;\n"
    "uniform vec4 singleColor;\n"
    "uniform float invert;\n"
    "uniform float nightLights;\n"
    "uniform vec3 eyePos;\n"
    "uniform float specular;\n"
    "varying vec2 vTexCoord0;\n"
    "varying vec2 vTexCoord1;\n"
    DAYLIGHT_GLSL
    "void main () {\n"
    "    vec4 c = texture2D (texture0, vTexCoord0);\n"
    "    vec3 map = c.rgb / max (c.a, 0.001);\n"
    "    float d = daylight ();\n"
    "    c.rgb *= ambient + (1.0 - ambient) * d;\n"
    "    if (nightLights > 0.5) {\n"
    "        vec4 n = texture2D (texture1, vTexCoord1);\n"
    "        c.rgb += n.rgb * c.a * clamp ((0.1 - d) * 10.0, 0.0, 1.0);\n"
    "        c.rgb = min (c.rgb, vec3 (c.a));\n"
    "    }\n"
    "    if (specular > 0.0) {\n"
    "        vec3 n = normalize (vNormal);\n"
    "        vec3 h = normalize (sunDir + normalize (eyePos - vNormal));\n"
    "        float nh = max (dot (n, h), 0.0);\n"
    "        bool water = (map.b > map.r * 1.5 + 0.02 && map.b > map.g && map.r < 0.3) ||\n"
    "                     (map.r > 0.8 && map.g > 0.9 && map.b > 0.9);\n"
    "        float s = 0.3 * pow (nh, 12.5);\n"
    "        if (water)\n"
    "            s += pow (nh, 50.0);\n"
    "        s *= clamp (dot (n, sunDir) * 10.0, 0.0, 1.0);\n"
    "        c.rgb += specular * s * vec3 (1.0, 1.0, 0.8) * c.a;\n"
    "        c.rgb = min (c.rgb, vec3 (c.a));\n"
    "    }\n"
    "    if (invert > 0.5)\n"
    "        c.rgb = vec3 (c.a) - c.rgb;\n"
    "    gl_FragColor = c * singleColor;\n"
    "}\n";

/* Clouds: same light as the Earth (dark clouds at night), for either kind
 * of cloud map. Inversion is applied to the lit clouds, like the Earth. */
static const char *litCloudFragmentShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform sampler2D texture0;\n"
    "uniform vec4 singleColor;\n"
    "uniform float invert;\n"
    "uniform float brightness;\n"
    "varying vec2 vTexCoord0;\n"
    DAYLIGHT_GLSL
    "void main () {\n"
    "    vec4 c = texture2D (texture0, vTexCoord0);\n"
    "    if (brightness > 0.5) {\n"
    "        float l = dot (c.rgb, vec3 (0.299, 0.587, 0.114));\n"
    "        c = vec4 (vec3 (l), l);\n"
    "    }\n"
    "    c.rgb *= ambient + (1.0 - ambient) * daylight ();\n"
    "    if (invert > 0.5)\n"
    "        c.rgb = vec3 (c.a) - c.rgb;\n"
    "    gl_FragColor = c * singleColor;\n"
    "}\n";

/* Direction of the Sun in the unit sphere's frame, for the current time
 * moved forward by shift seconds (debug options).
 * In that frame a point at latitude lat and longitude lon (east positive)
 * is (-cos lat cos lon, sin lat, cos lat sin lon): see spherePoint (). */
static void
sunDirection (float dir[3], time_t shift)
{
    time_t     now = time (NULL) + shift;
    struct tm  utc;
    gmtime_r (&now, &utc);

    const double day = utc.tm_yday + 1;   /* 1..366 */
    const double hours = utc.tm_hour + utc.tm_min / 60.0 + utc.tm_sec / 3600.0;

    /* Declination (latitude of the subsolar point), and the equation of
     * time, which shifts solar noon by up to about a quarter of an hour. */
    double decl = -23.44 * M_PI / 180.0 *
                  cos (2.0 * M_PI / 365.0 * (day + 10.0));
    double b    = 2.0 * M_PI * (day - 81.0) / 365.0;
    double eot  = 9.87 * sin (2.0 * b) - 7.53 * cos (b) - 1.5 * sin (b);

    /* The Sun is over longitude 0 at 12:00 solar time, and moves west by
     * 15 degrees an hour. */
    double lon = -15.0 * (hours - 12.0 + eot / 60.0) * M_PI / 180.0;

    dir[0] = -cos (decl) * cos (lon);
    dir[1] =  sin (decl);
    dir[2] =  cos (decl) * sin (lon);
}

GLProgram *
EarthScreen::getProgram (GLProgram *&program, bool &unavailable,
                         const char *fragment, const char *what,
                         const char *vertex)
{
    if (program || unavailable)
        return program;

    if (!GLVertexBuffer::enabled ())
    {
        unavailable = true;
        compLogMessage ("earthcube", CompLogLevelWarn,
                        "%s needs shader support; disabled", what);
        return NULL;
    }

    program = new GLProgram (vertex ? vertex : passVertexShader, fragment);

    if (!program->valid ())
    {
        delete program;
        program     = NULL;
        unavailable = true;
        compLogMessage ("earthcube", CompLogLevelWarn,
                        "Could not build the %s shader", what);
    }

    return program;
}

void
EarthScreen::drawMesh (const GLMatrix             &modelview,
                       const std::vector<GLfloat> &verts,
                       const std::vector<GLfloat> &tex,
                       GLProgram                  *program,
                       float                       opacity,
                       const Lighting             *light)
{
    GLVertexBuffer *vb = GLVertexBuffer::streamingBuffer ();

    /* Premultiplied alpha: scale every channel to fade the layer. */
    GLushort c = (GLushort) (0xffff * std::max (0.0f, std::min (1.0f, opacity)));
    GLushort color[4] = { c, c, c, c };

    vb->begin (GL_TRIANGLES);
    vb->addVertices (verts.size () / 3, &verts[0]);
    vb->addTexCoords (0, tex.size () / 2, &tex[0]);
    vb->addColors (1, color);

    if (program && light)
    {
        if (light->night)
            vb->addTexCoords (1, nightTex.size () / 2, &nightTex[0]);

        vb->addUniform3f ("sunDir", light->sun[0], light->sun[1], light->sun[2]);
        vb->addUniform ("ambient",     (GLfloat) light->ambient);
        vb->addUniform ("invert",      (GLfloat) (light->invert ? 1.0f : 0.0f));
        vb->addUniform ("nightLights", (GLfloat) (light->night ? 1.0f : 0.0f));
        vb->addUniform ("brightness",  (GLfloat) (light->brightness ? 1.0f : 0.0f));
        vb->addUniform3f ("eyePos", light->eye[0], light->eye[1], light->eye[2]);
        vb->addUniform ("specular",    (GLfloat) light->specular);
    }

    vb->end ();

    if (program)
    {
        const GLWindowPaintAttrib attrib = { OPAQUE, BRIGHT, COLOR, 0, 0, 0, 0 };

        /* The streaming buffer is shared: put it back as we found it. */
        vb->setProgram (program);
        vb->render (*gScreen->projectionMatrix (), modelview, attrib);
        vb->setProgram (NULL);
    }
    else
        vb->render (modelview);
}

void
EarthScreen::legendChanged (WeatherLayer &layer)
{
    layer.legendHeight = 0;   /* redrawn at the next paint */
    cScreen->damageScreen ();
}

/* (Re)draws the legend image when its size or unit changed. Its pixels
 * match the screen's when the legend is shown at the depth of the Earth's
 * centre, so the text stays sharp. */
void
EarthScreen::updateLegend (WeatherLayer &layer)
{
    int height = (int) lroundf (layer.legendSize () * outputHeight);
    if (height <= 0 ||
        (height == layer.legendHeight && !layer.legendTexture.empty ()))
        return;

    LegendImage image;
    layer.drawLegendImage (height, layer.unit (), image);

    layer.legendTexture = GLTexture::imageBufferToTexture (
        (const char *) image.pixels.data (), CompSize (image.width, image.height));
    layer.legendHeight   = height;
    layer.legendPxWidth  = image.width;
    layer.legendPxHeight = image.height;

    if (layer.legendTexture.empty ())
        compLogMessage ("earthcube", CompLogLevelWarn,
                        "Could not create the %s legend texture", layer.name);
}

/* A flat panel near a side of the screen, at the depth of the Earth's
 * centre. It ignores the cube's rotation (like "Keep the same view when the
 * camera moves") so it always faces the viewer. */
void
EarthScreen::drawLegend (WeatherLayer              &layer,
                         const GLScreenPaintAttrib &sAttrib,
                         const GLMatrix            &transform,
                         CompOutput                *output,
                         const GLMatrix            &aspect,
                         float                      k)
{
    GLScreenPaintAttrib sa = sAttrib;
    GLMatrix            lTransform (transform);

    sa.xRotate = 0.0f;
    sa.yRotate = 0.0f;
    sa.vRotate = 0.0f;

    gScreen->glApplyTransform (sa, output, &lTransform);
    lTransform.translate (cubeScreen->outputXOffset (),
                          -cubeScreen->outputYOffset (), 0.0f);
    lTransform.scale (cubeScreen->outputXScale (),
                      cubeScreen->outputYScale (), 1.0f);
    lTransform.translate (0.0f, 0.0f, optionGetOffsetZ ());
    GLMatrix legendView = aspect * lTransform;

    /* The panel is placed on the screen, in normalised device coordinates
     * (-1..1 across the output), then brought back to its plane. Behind
     * the cube's front face, perspective shrinks it and pulls it towards
     * the centre; but the plane faces the screen, so the mapping is linear
     * and exact: ndc = origin + coordinate * scale, along each axis. */
    GLMatrix pm = *gScreen->projectionMatrix () * legendView;
    GLVector o  = pm * GLVector (0.0f, 0.0f, 0.0f, 1.0f);
    GLVector ex = pm * GLVector (1.0f, 0.0f, 0.0f, 1.0f);
    GLVector ey = pm * GLVector (0.0f, 1.0f, 0.0f, 1.0f);
    if (o[3] <= 0.0f || ex[3] <= 0.0f || ey[3] <= 0.0f)
        return;   /* behind the viewer: cannot happen with the cube */

    float ox = o[0] / o[3], oy = o[1] / o[3];
    float sx = ex[0] / ex[3] - ox;
    float sy = ey[1] / ey[3] - oy;
    if (fabsf (sx) < 1e-6f || fabsf (sy) < 1e-6f)
        return;

    /* Size on the screen: the option's fraction of the height (the image
     * may have been made taller than asked, to fit its text), so that one
     * texel is one pixel; the width keeps the image's proportions. */
    float hN = 2.0f * layer.legendSize () *
               layer.legendPxHeight / layer.legendHeight;
    float wN = hN * layer.legendPxWidth / layer.legendPxHeight * k;

    /* Against the chosen side, a margin of 3% of the height away from it,
     * then moved by the offsets (fractions of the screen width and
     * height, positive to the right and up). */
    const float margin = 2.0f * 0.03f * k;
    float nx0 = layer.legendPosition () == 0 ?
                -1.0f + margin : 1.0f - margin - wN;
    nx0 += 2.0f * layer.legendOffsetX ();
    float ny0 = 2.0f * layer.legendOffsetY () - hN / 2.0f;

    float x0 = (nx0 - ox) / sx,       x1 = (nx0 + wN - ox) / sx;
    float y0 = (ny0 - oy) / sy,       y1 = (ny0 + hN - oy) / sy;

    GLTexture        *t = layer.legendTexture[0];
    GLTexture::Matrix m = t->matrix ();
    float tx0 = COMP_TEX_COORD_X (m, 0.0f),
          tx1 = COMP_TEX_COORD_X (m, (float) layer.legendPxWidth);
    float ty0 = COMP_TEX_COORD_Y (m, 0.0f),   /* top row of the image */
          ty1 = COMP_TEX_COORD_Y (m, (float) layer.legendPxHeight);

    std::vector<GLfloat> verts = { x0, y1, 0,   x0, y0, 0,   x1, y1, 0,
                                   x1, y1, 0,   x0, y0, 0,   x1, y0, 0 };
    std::vector<GLfloat> tex   = { tx0, ty0,    tx0, ty1,    tx1, ty0,
                                   tx1, ty0,    tx0, ty1,    tx1, ty1 };

    /* Inverted with the rest, so it still matches the colours shown. */
    GLProgram *program = NULL;
    if (optionGetInvertColors ())
        program = getProgram (invertProgram, invertUnavailable,
                              invertFragmentShader, "Colour inversion");

    /* Over everything, whatever the depth of the Earth beside it. */
    GLboolean depthWasOn = glIsEnabled (GL_DEPTH_TEST);
    glDisable (GL_DEPTH_TEST);

    t->enable (GLTexture::Good);
    drawMesh (legendView, verts, tex, program, 1.0f);
    t->disable ();

    if (depthWasOn)
        glEnable (GL_DEPTH_TEST);
}

void
EarthScreen::cubePaintInside (const GLScreenPaintAttrib &sAttrib,
                              const GLMatrix            &transform,
                              CompOutput                *output,
                              int                        size,
                              const GLVector            &normal)
{
    /* Nothing at all when the cube is viewed from the inside. */
    if (!texture.empty () && !sphereVerts.empty () &&
        cubeScreen->invert () == 1)
    {
        earthPainted = true;

        /* With several outputs, pace for the tallest one (where the
         * Earth moves fastest), and never flip between them. */
        if (output->height () > outputHeight)
        {
            outputHeight = output->height ();
            updateAnimInterval ();
        }

        /* cubePaintInside receives the *plain* output transform plus the
         * cube's paint attributes (rotation, zTranslate = -invert*distance).
         * Like cubePaintTop/Bottom we must apply them ourselves. Afterwards
         * the cube is centred on the origin: x/y span -0.5..0.5 and the
         * faces are cubeScreen->distance () away from the origin. */
        GLScreenPaintAttrib sa = sAttrib;
        GLMatrix            sTransform (transform);

        if (optionGetFollowCamera ())
        {
            /* Glued to the screen: ignore the cube's rotation entirely. */
            sa.xRotate = 0.0f;
            sa.yRotate = 0.0f;
            sa.vRotate = 0.0f;
        }
        else
        {
            /* Fixed in the cube, like the cube's own contents. The rotate
             * plugin reports the angle relative to the current viewport (it
             * resets to 0 when a face switch ends) and the cube strips whole
             * faces from sAttrib.xRotate, so on its own the Earth would
             * always stick to the face you are looking at. Rebuild the
             * absolute rotation: relative angle - viewport index * face
             * angle. The minus matters: when a switch ends the rotate plugin
             * calls moveViewport (tx), which sets vp.x to vp.x - tx, and
             * resets the relative angle (tx faces) to 0, so only this sign
             * keeps the total continuous. Vertical tilt (sAttrib.vRotate) is
             * already final. */
            float x, v, progress;
            cubeScreen->cubeGetRotation (x, v, progress);
            x -= screen->vp ().x () * 360.0f / screen->vpSize ().width ();

            sa.xRotate = cubeScreen->invert () * x;
            sa.yRotate = 0.0f;
        }

        gScreen->glApplyTransform (sa, output, &sTransform);
        sTransform.translate (cubeScreen->outputXOffset (),
                              -cubeScreen->outputYOffset (), 0.0f);
        sTransform.scale (cubeScreen->outputXScale (),
                          cubeScreen->outputYScale (), 1.0f);

        float radius = optionGetRadius ();

        sTransform.translate (optionGetOffsetX (), optionGetOffsetY (),
                              optionGetOffsetZ ());

        /* Fine-tuning only: stretch along the cube's own y axis. */
        sTransform.scale (1.0f, optionGetScaleY (), 1.0f);

        sTransform.rotate (-optionGetTilt (), 0.0f, 0.0f, 1.0f);
        /* Rotation angle 0 shows longitude 90E at the centre of the disc;
         * turning by theta shows 90E - theta. Offset so that the chosen
         * longitude (east positive) is the one in the middle at the start.
         * The clouds share this transform, so they turn with the Earth. */
        sTransform.rotate (rotation + 90.0f - optionGetLongitude (),
                           0.0f, 1.0f, 0.0f);

        /* The cube lives in a unit space (x and y both -0.5..0.5) that is
         * then stretched to the screen. Compensate in eye space, i.e. as the
         * outermost transform, so the Earth stays round from every angle:
         * modelview = Scale(k,1,1) * sTransform. */
        float    k = (float) output->height () / (float) output->width ();
        GLMatrix aspect;
        aspect.scale (k, 1.0f, 1.0f);

        GLMatrix earthTransform (sTransform);
        earthTransform.scale (radius, radius, radius);   /* unit sphere -> radius */
        GLMatrix earthView = aspect * earthTransform;

        /* The cloud shell is a little bigger than the Earth. */
        float    cloudRadius = radius * (1.0f + optionGetCloudAltitude ());
        GLMatrix cloudTransform (sTransform);
        cloudTransform.scale (cloudRadius, cloudRadius, cloudRadius);
        GLMatrix cloudView = aspect * cloudTransform;

        /* Advance the wind animation, once a frame (this is called for
         * each output), into its own textures. */
        if (particlesActive () && !particlesStepped)
        {
            particlesStepped = true;

            int stepMs = (int) (WindAnimation::STEP * 1000.0f);
            int steps  = particleMs / stepMs;
            particleMs -= steps * stepMs;

            if (windParticles.update (steps, optionGetWindParticleSpeed (),
                                      optionGetWindParticleCount (),
                                      optionGetWindTrailLength ()))
            {
                if (particleVerts.empty ())
                    buildSphereMesh (windParticles.texMatrix (),
                                     windParticles.texWidth (),
                                     windParticles.texHeight (),
                                     particleVerts, particleTex);
            }
            else
                updateAnimInterval ();   /* not possible here: stop */
        }

        /* Save the GL state we touch. */
        GLboolean depthWasOn = glIsEnabled (GL_DEPTH_TEST);
        GLboolean depthMask;
        glGetBooleanv (GL_DEPTH_WRITEMASK, &depthMask);

        gScreen->setLighting (false);
        /* Compiz does not clear the depth buffer every frame, so stale
         * values would reject parts of the sphere. Clear it ourselves. */
        glDepthMask (GL_TRUE);
        glClear (GL_DEPTH_BUFFER_BIT);
        glEnable (GL_DEPTH_TEST);
        glDepthFunc (GL_LESS);

        /* Honour the textures' alpha channels. Compiz keeps GL_BLEND off
         * during the cube paint; its image loader premultiplies PNG alpha,
         * hence the premultiplied blend function. Back faces are culled
         * and each sphere is convex, so front faces never overlap and no
         * sorting is needed; the layers are drawn after (over) the Earth. */
        GLboolean blendWasOn = glIsEnabled (GL_BLEND);
        GLint     blendSrc, blendDst;
        glGetIntegerv (GL_BLEND_SRC, &blendSrc);
        glGetIntegerv (GL_BLEND_DST, &blendDst);

        glEnable (GL_BLEND);
        glBlendFunc (GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

        /* Sun lighting, if wanted and shaders work. Without it (or when
         * its shader cannot be built) the plain paths below are used. */
        Lighting   light;
        Lighting  *lightp = NULL;
        GLProgram *earthProgram = NULL;

        if (optionGetSunLighting ())
        {
            earthProgram = getProgram (litEarthProgram, litEarthUnavailable,
                                       litEarthFragmentShader, "Sun lighting",
                                       litVertexShader);
            if (earthProgram)
            {
                sunDirection (light.sun,
                              (time_t) optionGetDebugHourShift () * 3600 +
                              (time_t) optionGetDebugDayShift () * 86400);
                light.ambient    = optionGetAmbientLight ();
                light.invert     = optionGetInvertColors ();
                light.night      = !nightTexture.empty () && !nightTex.empty ();
                light.brightness = false;
                light.specular   = optionGetSunReflection () ?
                                   optionGetReflectionStrength () : 0.0f;

                /* The viewer (the eye-space origin) in the sphere's frame,
                 * for the reflection. */
                light.eye[0] = light.eye[1] = 0.0f;
                light.eye[2] = 1e4f;
                GLMatrix inverse (earthView);
                if (inverse.invert ())
                {
                    GLVector e = inverse * GLVector (0.0f, 0.0f, 0.0f, 1.0f);
                    e.homogenize ();
                    light.eye[0] = e[0];
                    light.eye[1] = e[1];
                    light.eye[2] = e[2];
                }
                lightp = &light;
            }
        }

        if (!lightp && optionGetInvertColors ())
            earthProgram = getProgram (invertProgram, invertUnavailable,
                                       invertFragmentShader,
                                       "Colour inversion");

        texture[0]->enable (GLTexture::Good);
        if (lightp && light.night)
        {
            GL::activeTexture (GL_TEXTURE1);
            nightTexture[0]->enable (GLTexture::Good);
            GL::activeTexture (GL_TEXTURE0);
        }

        drawMesh (earthView, sphereVerts, sphereTex, earthProgram, 1.0f, lightp);

        if (lightp && light.night)
        {
            GL::activeTexture (GL_TEXTURE1);
            nightTexture[0]->disable ();
            GL::activeTexture (GL_TEXTURE0);
        }
        texture[0]->disable ();

        /* The layers over the Earth, each a function so that they can be
         * drawn from the lowest to the highest. */
        auto drawLayer = [&] (GLTexture                  *layerTexture,
                              const std::vector<GLfloat> &verts,
                              const std::vector<GLfloat> &tex,
                              float altitude, float opacity, float night)
        {
            /* So is each weather layer, at its own height. */
            float    layerRadius = radius * (1.0f + altitude);
            GLMatrix layerTransform (sTransform);
            layerTransform.scale (layerRadius, layerRadius, layerRadius);
            GLMatrix layerView = aspect * layerTransform;

            /* Lit (and inverted) like the clouds, but with its own night
             * side brightness, to stay readable. */
            GLProgram *layerProg  = NULL;
            Lighting  *layerLight = NULL;
            Lighting   layerLighting;

            if (lightp)
            {
                layerProg = getProgram (litCloudProgram, litCloudUnavailable,
                                        litCloudFragmentShader,
                                        "Sun lighting (clouds)",
                                        litVertexShader);
                if (layerProg)
                {
                    layerLighting            = light;
                    layerLighting.ambient    = night;
                    layerLighting.night      = false;
                    layerLighting.specular   = 0.0f;
                    layerLighting.brightness = false;
                    layerLight = &layerLighting;
                }
            }
            if (!layerLight && optionGetInvertColors ())
                layerProg = getProgram (invertProgram, invertUnavailable,
                                        invertFragmentShader,
                                        "Colour inversion");

            layerTexture->enable (GLTexture::Good);
            drawMesh (layerView, verts, tex, layerProg, opacity, layerLight);
            layerTexture->disable ();
        };

        /* A colour map. */
        auto drawWeather = [&] (WeatherLayer &layer)
        {
            if (!layer.shown () || layer.texture.empty () || layer.verts.empty ())
                return;

            drawLayer (layer.texture[0], layer.verts, layer.tex,
                       layer.altitude (), layer.opacity (),
                       layer.nightBrightness ());
        };

        /* The wind trails: on the wind sphere, over its colours. */
        auto drawParticles = [&] ()
        {
            GLTexture *trails = windParticles.texture ();
            if (!particlesActive () || !trails || particleVerts.empty ())
                return;

            drawLayer (trails, particleVerts, particleTex, wind.altitude (),
                       optionGetWindParticleOpacity (),
                       wind.nightBrightness ());
        };

        auto drawClouds = [&] ()
        {
            if (!optionGetClouds () || cloudTexture.empty () || cloudVerts.empty ())
                return;

            /* The clouds follow the Earth's colour inversion. */
            bool      invert    = optionGetInvertColors ();
            GLProgram *cloudProg = NULL;
            Lighting  *cloudLight = NULL;

            if (lightp)
            {
                cloudProg = getProgram (litCloudProgram, litCloudUnavailable,
                                        litCloudFragmentShader,
                                        "Sun lighting (clouds)",
                                        litVertexShader);
                if (cloudProg)
                {
                    light.night      = false;
                    light.specular   = 0.0f;   /* clouds do not shine */
                    light.brightness = optionGetCloudUseBrightness ();
                    cloudLight = &light;
                }
            }

            if (cloudLight)
                ; /* handled by the lit cloud shader */
            else if (optionGetCloudUseBrightness ())
            {
                if (invert)
                    cloudProg = getProgram (cloudInvProgram,
                                            cloudInvUnavailable,
                                            cloudInvertFragmentShader,
                                            "Inverted cloud transparency");
                else
                    cloudProg = getProgram (cloudProgram, cloudUnavailable,
                                            cloudFragmentShader,
                                            "Cloud transparency");
            }
            else if (invert)
                /* Map with its own alpha channel: plain colour inversion. */
                cloudProg = getProgram (invertProgram, invertUnavailable,
                                        invertFragmentShader,
                                        "Colour inversion");

            cloudTexture[0]->enable (GLTexture::Good);
            drawMesh (cloudView, cloudVerts, cloudTex, cloudProg,
                      optionGetCloudOpacity (), cloudLight);
            cloudTexture[0]->disable ();
        };

        /* From the lowest layer to the highest, so each is blended over the
         * ones below and is never hidden by their depth. At the same height
         * the order is clouds, temperature, wind, wind trails (the last on
         * top): the
         * shells are then the very same triangles, hence LEQUAL. */
        struct
        {
            float                 altitude;
            std::function<void ()> draw;
        } layers[] = {
            { optionGetCloudAltitude (), drawClouds },
            { temperature.altitude (),   [&] { drawWeather (temperature); } },
            { wind.altitude (),          [&] { drawWeather (wind); } },
            { wind.altitude (),          drawParticles },
        };
        std::stable_sort (std::begin (layers), std::end (layers),
                          [] (const auto &a, const auto &b)
                          { return a.altitude < b.altitude; });

        glDepthFunc (GL_LEQUAL);
        for (const auto &layer : layers)
            layer.draw ();
        glDepthFunc (GL_LESS);

        /* The legends of the colour layers shown, near the sides of the
         * screen. */
        for (WeatherLayer *layer : weatherLayers)
        {
            if (!layer->legendShown () || !layer->shown () ||
                layer->texture.empty ())
                continue;

            updateLegend (*layer);
            if (!layer->legendTexture.empty ())
                drawLegend (*layer, sAttrib, transform, output, aspect, k);
        }

        glBlendFunc (blendSrc, blendDst);
        if (!blendWasOn)
            glDisable (GL_BLEND);

        /* Leave a clean depth buffer and restore the state. */
        glClear (GL_DEPTH_BUFFER_BIT);
        glDepthMask (depthMask);
        if (!depthWasOn)
            glDisable (GL_DEPTH_TEST);
    }

    cubeScreen->cubePaintInside (sAttrib, transform, output, size, normal);
}

class EarthVTable :
    public CompPlugin::VTableForScreen<EarthScreen>
{
public:
    bool init ()
    {
        return CompPlugin::checkPluginABI ("core",      CORE_ABIVERSION)      &&
               CompPlugin::checkPluginABI ("composite", COMPIZ_COMPOSITE_ABI) &&
               CompPlugin::checkPluginABI ("opengl",    COMPIZ_OPENGL_ABI)    &&
               CompPlugin::checkPluginABI ("cube",      COMPIZ_CUBE_ABI);
    }
};

COMPIZ_PLUGIN_20090315 (earthcube, EarthVTable)
