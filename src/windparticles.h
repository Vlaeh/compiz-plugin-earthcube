/*
 * earthcube - animated wind particles
 *
 * Particles are carried by the wind field (on the CPU) and leave fading
 * trails, drawn on the GPU into an equirectangular texture laid out like
 * the Earth map. That texture is then drawn as one more layer over the
 * Earth, so it turns, tilts and is lit with the rest.
 *
 * The trails live in two framebuffer objects used in turn: each step copies
 * the previous trails, a little faded, into the other one and draws the
 * particles' last moves over them.
 */

#ifndef EARTHCUBE_WINDPARTICLES_H
#define EARTHCUBE_WINDPARTICLES_H

#include <core/core.h>
#include <composite/composite.h>
#include <opengl/opengl.h>

#include <random>
#include <vector>

#include "weather.h"

class GLFramebufferObject;

class WindAnimation
{
public:
    WindAnimation ();
    ~WindAnimation ();

    /* The wind to follow: a map of two channels, U and V in m/s. An empty
     * map (or one with fewer channels) stops the particles. */
    void setField (const WeatherMap &map);
    bool hasField () const { return width > 0; }

    /* Forget the trails (for instance when the animation is turned on
     * again, so that old trails do not reappear). */
    void clear () { clearPending = true; }

    /* Advance by steps time steps of STEP seconds and draw the new trails.
     * speed scales the motion (1: a 10 m/s wind moves 3 degrees a second),
     * count is the number of particles, trailSeconds how long a trail
     * takes to fade out. Needs the GL context, and leaves
     * the GL state as it found it. Returns false if it cannot work here (no
     * framebuffer objects or shaders), which is logged once. */
    bool update (int steps, float speed, int count, float trailSeconds);

    bool available () const { return !unavailable; }

    /* The trails (premultiplied white on transparent), to draw on the
     * sphere with the tex coords of texMatrix (). NULL before the first
     * update. */
    GLTexture *texture ();
    GLTexture::Matrix texMatrix () const;
    int texWidth () const;
    int texHeight () const;

    static const float STEP;   /* seconds */

private:
    struct Particle
    {
        float lon, lat;   /* degrees */
        int   age, life;  /* steps */
    };

    bool initGL ();
    void spawn (Particle &p, bool randomAge);
    void sample (float lon, float lat, float &u, float &v) const;
    void simulate (float speed, std::vector<GLfloat> &lines);
    void draw (const std::vector<GLfloat> &lines, float fade);

    /* Wind field, laid out as in WeatherMap. */
    int                   width, height;
    std::vector<float>    u, v;

    std::vector<Particle> particles;
    std::mt19937          random;

    GLFramebufferObject  *fbo[2];
    int                   current;   /* fbo holding the latest trails */
    GLProgram            *fadeProgram;
    GLProgram            *lineProgram;
    bool                  unavailable;
    bool                  clearPending;
};

#endif
