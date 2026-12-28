#ifndef OPENMW_MWRENDER_PANORAMA_H
#define OPENMW_MWRENDER_PANORAMA_H

#include <array>
#include <optional>
#include <string>

#include <vsg/core/Array2D.h>
#include <vsg/core/ref_ptr.h>
#include <vsg/maths/vec3.h>

namespace MWRender
{
    // A picture of everything around the camera, put together from six views. See [Video] screenshot type.
    struct Panorama
    {
        enum class Type
        {
            Spherical,
            Cylindrical,
            Planet,
            Cubemap
        };

        // Relative to the camera: x is right, y is forward, z is up
        struct Side
        {
            vsg::dvec3 forward;
            vsg::dvec3 up;
        };
        // In the order of the cubemap picture
        static const std::array<Side, 6> sSides;
        using Pictures = std::array<vsg::ref_ptr<vsg::ubvec4Array2D>, 6>;

        Type type = Type::Spherical;
        int width = 0;
        int height = 0;

        // The size of the window is used for everything the setting leaves out. Returns nothing if the type is unknown.
        static std::optional<Panorama> parse(const std::string& setting, int windowWidth, int windowHeight);

        // The tangent of half the field of view that combine() expects. It's a bit more than 90 degrees: every side
        // overlaps the next one by a pixel.
        static double tangent(int size) { return static_cast<double>(size) / (size - 2); }

        // The pictures of the sides are squares of the same size in BGRA, the result is RGBA
        vsg::ref_ptr<vsg::ubvec4Array2D> combine(const Pictures& sides) const;

    private:
        // The direction that is shown at this place of the picture. Both go from 0 to 1, y goes down.
        vsg::dvec3 direction(double x, double y) const;
        int samplesPerPixel(int size) const;
    };
}

#endif
