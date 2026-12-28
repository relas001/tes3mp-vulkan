#include "panorama.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <thread>
#include <vector>

#include <vsg/maths/common.h>

#include <components/debug/debuglog.hpp>
#include <components/misc/stringops.hpp>

namespace MWRender
{
    namespace
    {
        constexpr int sMaxSize = 10000;
        constexpr int sMaxSideSize = 5000;

        // The side that covers this direction
        size_t pickSide(const vsg::dvec3& direction)
        {
            const double x = std::abs(direction.x);
            const double y = std::abs(direction.y);
            const double z = std::abs(direction.z);
            if (x >= y && x >= z)
                return direction.x < 0 ? 0 : 2;
            if (y >= z)
                return direction.y > 0 ? 1 : 3;
            return direction.z < 0 ? 4 : 5;
        }

        // Bilinear, x and y are in pixels
        vsg::dvec3 sample(const vsg::ubvec4Array2D& picture, double x, double y)
        {
            const int size = static_cast<int>(picture.width());
            x = std::clamp(x - 0.5, 0.0, size - 1.001);
            y = std::clamp(y - 0.5, 0.0, size - 1.001);
            const int column = static_cast<int>(x);
            const int row = static_cast<int>(y);
            const vsg::ubvec4* pixel = picture.data() + static_cast<size_t>(row) * size + column;
            auto color = [](const vsg::ubvec4& c) { return vsg::dvec3(c.z, c.y, c.x); };
            const double right = x - column;
            const double down = y - row;
            return (color(pixel[0]) * (1.0 - right) + color(pixel[1]) * right) * (1.0 - down)
                + (color(pixel[size]) * (1.0 - right) + color(pixel[size + 1]) * right) * down;
        }
    }

    const std::array<Panorama::Side, 6> Panorama::sSides = { {
        { { -1, 0, 0 }, { 0, 0, 1 } }, // left
        { { 0, 1, 0 }, { 0, 0, 1 } }, // forward
        { { 1, 0, 0 }, { 0, 0, 1 } }, // right
        { { 0, -1, 0 }, { 0, 0, 1 } }, // back
        { { 0, 0, -1 }, { 0, 1, 0 } }, // down
        { { 0, 0, 1 }, { 0, -1, 0 } }, // up
    } };

    std::optional<Panorama> Panorama::parse(const std::string& setting, int windowWidth, int windowHeight)
    {
        std::istringstream stream(setting);
        std::string name;
        int width = 0;
        int height = 0;
        int sideSize = 0;
        stream >> name >> width >> height >> sideSize;

        Panorama result;
        Misc::StringUtils::lowerCaseInPlace(name);
        if (name == "spherical")
            result.type = Type::Spherical;
        else if (name == "cylindrical")
            result.type = Type::Cylindrical;
        else if (name == "planet")
            result.type = Type::Planet;
        else if (name == "cubemap")
            result.type = Type::Cubemap;
        else
        {
            Log(Debug::Warning) << "Wrong screenshot type: " << name << ".";
            return {};
        }

        result.width = std::min(width > 0 ? width : windowWidth, sMaxSize);
        result.height = std::min(height > 0 ? height : windowHeight, sMaxSize);
        if (result.type == Type::Planet)
            result.height = result.width;
        else if (result.type == Type::Cubemap)
        {
            result.height = std::min(sideSize > 0 ? sideSize : std::max(1, windowWidth / 2), sMaxSideSize);
            result.width = result.height * static_cast<int>(sSides.size());
        }
        return result;
    }

    vsg::dvec3 Panorama::direction(double x, double y) const
    {
        constexpr double pi = vsg::PI;
        if (type == Type::Cubemap)
        {
            x *= sSides.size();
            const Side& side = sSides[std::min<size_t>(static_cast<size_t>(x), sSides.size() - 1)];
            return side.forward + vsg::cross(side.forward, side.up) * (2.0 * (x - std::floor(x)) - 1.0)
                + side.up * (1.0 - 2.0 * y);
        }
        if (type == Type::Planet)
        {
            // The ground is in the middle and the sky all around it
            const double right = x - 0.5;
            const double down = y - 0.5;
            x = 0.5 + std::atan2(right, -down) / (2.0 * pi);
            y = std::max(0.0, 1.0 - std::sqrt(2.0 * std::hypot(right, down)));
        }
        const double longitude = (x - 0.5) * 2.0 * pi;
        if (type == Type::Cylindrical)
            return { std::sin(longitude), std::cos(longitude), 1.0 - 2.0 * y };
        const double latitude = (0.5 - y) * pi;
        return { std::sin(longitude) * std::cos(latitude), std::cos(longitude) * std::cos(latitude), std::sin(latitude) };
    }

    // More than one if the picture is smaller than the views
    int Panorama::samplesPerPixel(int size) const
    {
        double step = 0.0;
        switch (type)
        {
            case Type::Spherical:
                step = std::max(2.0 * vsg::PI / width, vsg::PI / height);
                break;
            case Type::Cylindrical:
                step = std::max(2.0 * vsg::PI / width, 2.0 / height);
                break;
            case Type::Planet:
                step = 2.0 * vsg::PI / width;
                break;
            case Type::Cubemap:
                step = 2.0 / height;
                break;
        }
        return std::clamp(static_cast<int>(std::ceil(step * size / 2.0 - 0.01)), 1, 4);
    }

    vsg::ref_ptr<vsg::ubvec4Array2D> Panorama::combine(const Pictures& sides) const
    {
        const int size = static_cast<int>(sides[0]->width());
        const int samples = samplesPerPixel(size);
        auto result = vsg::ubvec4Array2D::create(width, height, vsg::Data::Properties(VK_FORMAT_R8G8B8A8_UNORM));

        auto drawRow = [&](int row) {
            vsg::ubvec4* out = result->data() + static_cast<size_t>(row) * width;
            for (int column = 0; column < width; ++column)
            {
                vsg::dvec3 sum;
                for (int i = 0; i < samples * samples; ++i)
                {
                    const vsg::dvec3 dir = direction((column + (i % samples + 0.5) / samples) / width,
                        (row + (i / samples + 0.5) / samples) / height);
                    const size_t index = pickSide(dir);
                    const Side& side = sSides[index];
                    const double scale = size / (2.0 * tangent(size) * vsg::dot(dir, side.forward));
                    sum += sample(*sides[index], size / 2.0 + vsg::dot(dir, vsg::cross(side.forward, side.up)) * scale,
                        size / 2.0 - vsg::dot(dir, side.up) * scale);
                }
                sum = sum * (1.0 / (samples * samples));
                out[column] = vsg::ubvec4(static_cast<uint8_t>(std::lround(sum.x)),
                    static_cast<uint8_t>(std::lround(sum.y)), static_cast<uint8_t>(std::lround(sum.z)), 255);
            }
        };

        std::atomic<int> nextRow{ 0 };
        auto work = [&] {
            for (int row = nextRow++; row < height; row = nextRow++)
                drawRow(row);
        };
        std::vector<std::thread> threads(std::max(1u, std::thread::hardware_concurrency()) - 1);
        for (std::thread& thread : threads)
            thread = std::thread(work);
        work();
        for (std::thread& thread : threads)
            thread.join();
        return result;
    }
}
