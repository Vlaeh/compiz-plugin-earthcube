/*
 * earthcube - animated wind particles (see windparticles.h)
 */

#include "windparticles.h"

#include <opengl/framebufferobject.h>

#include <algorithm>
#include <cmath>

const float WindAnimation::STEP = 1.0f / 30.0f;

/* Size of the trail textures: about one texel per screen pixel at the
 * centre of a large Earth. */
static const int TRAIL_WIDTH  = 2048;
static const int TRAIL_HEIGHT = 1024;

/* What is left of a trail when it has lasted its length: at each step it
 * is kept by the factor that leads there, then lowered by one level of 255
 * so that it always fades out completely (8-bit values multiplied alone get
 * stuck at faint levels: ghost trails). */
static const float TRAIL_END = 0.05f;

/* Degrees moved per second for each m/s of wind, at speed 1: a 10 m/s wind
 * moves 3 degrees a second (real wind would move 0.00009). */
static const float DEGREES_PER_MS = 0.3f;

/* Lifetime of a particle, in steps (2 to 5 s). Particles are reborn at a
 * random place, so they never pile up where the winds converge. */
static const int MIN_LIFE = 60;
static const int MAX_LIFE = 150;

/* Brightness of the trails, before the layer opacity. */
static const float LINE_ALPHA = 0.9f;

static const char *fadeVertexShader =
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

static const char *fadeFragmentShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform sampler2D texture0;\n"
    "uniform float fade;\n"
    "varying vec2 vTexCoord0;\n"
    "void main () {\n"
    "    vec4 c = texture2D (texture0, vTexCoord0);\n"
    "    gl_FragColor = max (c * fade - vec4 (1.0 / 255.0), 0.0);\n"
    "}\n";

static const char *lineVertexShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform mat4 modelview;\n"
    "uniform mat4 projection;\n"
    "attribute vec3 position;\n"
    "void main () {\n"
    "    gl_Position = projection * modelview * vec4 (position, 1.0);\n"
    "}\n";

static const char *lineFragmentShader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "uniform vec4 lineColor;\n"
    "void main () {\n"
    "    gl_FragColor = lineColor;\n"
    "}\n";

WindAnimation::WindAnimation () :
    width (0),
    height (0),
    random (std::random_device () ()),
    current (0),
    fadeProgram (NULL),
    lineProgram (NULL),
    unavailable (false),
    clearPending (true)
{
    fbo[0] = fbo[1] = NULL;
}

WindAnimation::~WindAnimation ()
{
    delete fbo[0];
    delete fbo[1];
    delete fadeProgram;
    delete lineProgram;
}

void
WindAnimation::setField (const WeatherMap &map)
{
    if (map.channels < 2 || map.width < 2 || map.height < 2)
    {
        width = height = 0;
        u.clear ();
        v.clear ();
        return;
    }

    size_t size = (size_t) map.width * map.height;
    width  = map.width;
    height = map.height;
    u.assign (map.values.begin (), map.values.begin () + size);
    v.assign (map.values.begin () + size, map.values.begin () + 2 * size);
}

GLTexture *
WindAnimation::texture ()
{
    return fbo[current] ? fbo[current]->tex () : NULL;
}

/* Plain normalised tex coords: texel row 0 is the first row drawn into,
 * at the bottom of clip space, where draw () puts the North Pole. */
GLTexture::Matrix
WindAnimation::texMatrix () const
{
    GLTexture::Matrix m = { 1.0f / TRAIL_WIDTH, 0.0f,
                            0.0f, 1.0f / TRAIL_HEIGHT,
                            0.0f, 0.0f };
    return m;
}

int WindAnimation::texWidth () const  { return TRAIL_WIDTH; }
int WindAnimation::texHeight () const { return TRAIL_HEIGHT; }

bool
WindAnimation::initGL ()
{
    if (fbo[0])
        return true;

    if (!GL::fboSupported || !GL::fboEnabled || !GLVertexBuffer::enabled ())
    {
        compLogMessage ("earthcube", CompLogLevelWarn,
                        "Wind animation needs framebuffer objects and "
                        "shaders; disabled");
        return false;
    }

    fadeProgram = new GLProgram (fadeVertexShader, fadeFragmentShader);
    lineProgram = new GLProgram (lineVertexShader, lineFragmentShader);
    if (!fadeProgram->valid () || !lineProgram->valid ())
    {
        compLogMessage ("earthcube", CompLogLevelWarn,
                        "Could not build the wind animation shaders; disabled");
        return false;
    }

    for (int i = 0; i < 2; i++)
    {
        fbo[i] = new GLFramebufferObject ();
        if (!fbo[i]->allocate (CompSize (TRAIL_WIDTH, TRAIL_HEIGHT)) ||
            !fbo[i]->tex () || fbo[i]->tex ()->target () != GL_TEXTURE_2D)
        {
            compLogMessage ("earthcube", CompLogLevelWarn,
                            "Could not create the wind animation textures; "
                            "disabled");
            return false;
        }
    }

    return true;
}

void
WindAnimation::spawn (Particle &p, bool randomAge)
{
    std::uniform_real_distribution<float> unit (0.0f, 1.0f);
    std::uniform_int_distribution<int>    life (MIN_LIFE, MAX_LIFE);

    /* Evenly over the sphere, not over the map (which would crowd the
     * poles). */
    p.lon  = unit (random) * 360.0f - 180.0f;
    p.lat  = asinf (unit (random) * 2.0f - 1.0f) * (float) (180.0 / M_PI);
    p.life = life (random);
    /* At start, particles are at every stage of their lives, so that they
     * do not all die together. */
    p.age  = randomAge ? (int) (unit (random) * p.life) : 0;
}

/* Bilinear interpolation of the wind at a point. */
void
WindAnimation::sample (float lon, float lat, float &uu, float &vv) const
{
    float x = (lon + 180.0f) / 360.0f * (width - 1);
    float y = (90.0f - lat) / 180.0f * (height - 1);

    x = std::max (0.0f, std::min (x, (float) (width - 1)));
    y = std::max (0.0f, std::min (y, (float) (height - 1)));

    int   x0 = std::min ((int) x, width - 2);
    int   y0 = std::min ((int) y, height - 2);
    float fx = x - x0, fy = y - y0;

    size_t k00 = (size_t) y0 * width + x0, k01 = k00 + 1;
    size_t k10 = k00 + width,              k11 = k10 + 1;

    uu = (u[k00] * (1 - fx) + u[k01] * fx) * (1 - fy) +
         (u[k10] * (1 - fx) + u[k11] * fx) * fy;
    vv = (v[k00] * (1 - fx) + v[k01] * fx) * (1 - fy) +
         (v[k10] * (1 - fx) + v[k11] * fx) * fy;
}

/* Where a point goes in the trail texture, in clip space: the same texel
 * centres as the Earth's sphere mesh expects (see spherePoint ()), with the
 * North Pole on texel row 0. */
static inline void
toClip (float lon, float lat, std::vector<GLfloat> &out)
{
    float px = 0.5f + (lon + 180.0f) / 360.0f * (TRAIL_WIDTH - 1);
    float py = 0.5f + (90.0f - lat) / 180.0f * (TRAIL_HEIGHT - 1);

    out.push_back (2.0f * px / TRAIL_WIDTH - 1.0f);
    out.push_back (2.0f * py / TRAIL_HEIGHT - 1.0f);
    out.push_back (0.0f);
}

void
WindAnimation::simulate (float speed, std::vector<GLfloat> &lines)
{
    const float k = DEGREES_PER_MS * speed * STEP;

    for (Particle &p : particles)
    {
        if (++p.age >= p.life)
        {
            spawn (p, false);
            continue;
        }

        float uu, vv;
        sample (p.lon, p.lat, uu, vv);

        /* East-west degrees get shorter towards the poles. */
        float coslat = std::max (cosf (p.lat * (float) (M_PI / 180.0)), 0.05f);
        float lat    = p.lat + vv * k;
        float lon    = p.lon + uu * k / coslat;

        if (fabsf (lat) > 89.5f)
        {
            spawn (p, false);
            continue;
        }

        bool wrapped = false;
        if (lon >= 180.0f)
        {
            lon -= 360.0f;
            wrapped = true;
        }
        else if (lon < -180.0f)
        {
            lon += 360.0f;
            wrapped = true;
        }

        /* A move across the 180th meridian would be a line across the
         * whole map: skip it. */
        if (!wrapped)
        {
            toClip (p.lon, p.lat, lines);
            toClip (lon, lat, lines);
        }

        p.lon = lon;
        p.lat = lat;
    }
}

/* One step: copy the trails into the other framebuffer, faded, and draw the
 * new moves over them. The framebuffer, viewport and blending are set by
 * update (). */
void
WindAnimation::draw (const std::vector<GLfloat> &lines, float fade)
{
    static const GLfloat quad[] = { -1, -1, 0,   1, -1, 0,   1,  1, 0,
                                    -1, -1, 0,   1,  1, 0,  -1,  1, 0 };
    static const GLfloat quadTex[] = { 0, 0,   1, 0,   1, 1,
                                       0, 0,   1, 1,   0, 1 };

    const GLWindowPaintAttrib attrib = { OPAQUE, BRIGHT, COLOR, 0, 0, 0, 0 };
    const GLMatrix            identity;

    int next = 1 - current;
    fbo[next]->bind ();

    GLVertexBuffer *vb = GLVertexBuffer::streamingBuffer ();

    /* The fade: a straight copy, no blending. */
    glDisable (GL_BLEND);
    fbo[current]->tex ()->enable (GLTexture::Fast);
    vb->begin (GL_TRIANGLES);
    vb->addVertices (6, quad);
    vb->addTexCoords (0, 6, quadTex);
    vb->addUniform ("fade", (GLfloat) fade);
    if (vb->end ())
    {
        vb->setProgram (fadeProgram);
        vb->render (identity, identity, attrib);
        vb->setProgram (NULL);
    }
    fbo[current]->tex ()->disable ();

    /* The new moves, over it (premultiplied alpha). */
    if (!lines.empty ())
    {
        glEnable (GL_BLEND);
        glBlendFunc (GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        vb->begin (GL_LINES);
        vb->addVertices (lines.size () / 3, &lines[0]);
        vb->addUniform4f ("lineColor", LINE_ALPHA, LINE_ALPHA, LINE_ALPHA, LINE_ALPHA);
        if (vb->end ())
        {
            vb->setProgram (lineProgram);
            vb->render (identity, identity, attrib);
            vb->setProgram (NULL);
        }
    }

    current = next;
}

bool
WindAnimation::update (int steps, float speed, int count, float trailSeconds)
{
    if (unavailable)
        return false;
    if (!initGL ())
    {
        unavailable = true;
        return false;
    }
    if (!hasField () || (steps <= 0 && !clearPending))
        return true;

    /* As many particles as asked for; new ones at random ages. */
    count = std::max (0, count);
    if ((int) particles.size () > count)
        particles.resize (count);
    while ((int) particles.size () < count)
    {
        Particle p;
        spawn (p, true);
        particles.push_back (p);
    }

    /* Save the GL state we touch. The framebuffer is put back by
     * rebind (), from what the first bind () returns. */
    GLint     viewport[4];
    GLfloat   clearColor[4];
    GLint     blendSrc, blendDst;
    glGetIntegerv (GL_VIEWPORT, viewport);
    glGetFloatv (GL_COLOR_CLEAR_VALUE, clearColor);
    glGetIntegerv (GL_BLEND_SRC, &blendSrc);
    glGetIntegerv (GL_BLEND_DST, &blendDst);
    GLboolean blendWasOn   = glIsEnabled (GL_BLEND);
    GLboolean scissorWasOn = glIsEnabled (GL_SCISSOR_TEST);
    GLboolean depthWasOn   = glIsEnabled (GL_DEPTH_TEST);
    GLfloat   lineWidth;
    glGetFloatv (GL_LINE_WIDTH, &lineWidth);

    GLFramebufferObject *previous = fbo[current]->bind ();

    glViewport (0, 0, TRAIL_WIDTH, TRAIL_HEIGHT);
    glDisable (GL_SCISSOR_TEST);
    glDisable (GL_DEPTH_TEST);
    /* Other plugins (showmouse, resize, ...) leave their own line width
     * behind, which would turn the particles into wide bars. */
    glLineWidth (1.0f);

    if (clearPending)
    {
        glClearColor (0.0f, 0.0f, 0.0f, 0.0f);
        for (int i = 0; i < 2; i++)
        {
            fbo[i]->bind ();
            glClear (GL_COLOR_BUFFER_BIT);
        }
        glClearColor (clearColor[0], clearColor[1], clearColor[2], clearColor[3]);
        clearPending = false;
    }

    /* At 1.5 s, 0.94 a step. */
    float fade = powf (TRAIL_END, STEP / std::max (trailSeconds, STEP));

    std::vector<GLfloat> lines;
    lines.reserve (particles.size () * 6);
    for (int s = 0; s < steps; s++)
    {
        lines.clear ();
        simulate (speed, lines);
        draw (lines, fade);
    }

    GLFramebufferObject::rebind (previous);

    glViewport (viewport[0], viewport[1], viewport[2], viewport[3]);
    glBlendFunc (blendSrc, blendDst);
    glLineWidth (lineWidth);
    if (blendWasOn)
        glEnable (GL_BLEND);
    else
        glDisable (GL_BLEND);
    if (scissorWasOn)
        glEnable (GL_SCISSOR_TEST);
    if (depthWasOn)
        glEnable (GL_DEPTH_TEST);

    return true;
}
