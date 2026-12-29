#include "triangleorder.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace
{
    constexpr uint32_t sNone = ~0u;
    constexpr uint32_t sCacheSize = 16;
    constexpr uint32_t sMaxValence = 32;

    // Vertices that were just used are free. Those with only a few triangles left come first, or they would be left
    // over and needed once more later.
    struct Scores
    {
        std::array<float, sCacheSize + 1> cache;
        std::array<float, sMaxValence + 1> valence;

        Scores()
        {
            for (uint32_t i = 0; i < sCacheSize; ++i)
                cache[i] = i < 3 ? 0.75f : std::pow(1.f - float(i - 3) / float(sCacheSize - 3), 1.5f);
            cache[sCacheSize] = 0.f;
            valence[0] = 0.f;
            for (uint32_t i = 1; i <= sMaxValence; ++i)
                valence[i] = 2.f / std::sqrt(float(i));
        }
    };
}

namespace vsgUtil
{
    void sortTriangles(std::vector<uint32_t>& indices, uint32_t vertexCount)
    {
        static const Scores scores;
        const uint32_t triangleCount = static_cast<uint32_t>(indices.size() / 3);
        if (triangleCount < 2 || indices.size() % 3 != 0)
            return;

        // The triangles that are left of each vertex
        std::vector<uint32_t> left(vertexCount, 0);
        for (uint32_t index : indices)
            ++left[index];
        std::vector<uint32_t> first(vertexCount, 0);
        for (uint32_t i = 1; i < vertexCount; ++i)
            first[i] = first[i - 1] + left[i - 1];
        std::vector<uint32_t> triangles(indices.size());
        {
            std::vector<uint32_t> next = first;
            for (size_t i = 0; i < indices.size(); ++i)
                triangles[next[indices[i]]++] = static_cast<uint32_t>(i / 3);
        }

        std::vector<float> vertexScores(vertexCount);
        const auto vertexScore = [&](uint32_t vertex, uint32_t position) {
            const uint32_t count = left[vertex];
            return count == 0 ? 0.f : scores.cache[position] + scores.valence[std::min(count, sMaxValence)];
        };
        for (uint32_t i = 0; i < vertexCount; ++i)
            vertexScores[i] = vertexScore(i, sCacheSize);
        std::vector<float> triangleScores(triangleCount);
        for (uint32_t i = 0; i < triangleCount; ++i)
            triangleScores[i] = vertexScores[indices[i * 3]] + vertexScores[indices[i * 3 + 1]]
                + vertexScores[indices[i * 3 + 2]];

        std::vector<uint32_t> result;
        result.reserve(indices.size());
        std::vector<uint8_t> done(triangleCount, 0);
        std::array<uint32_t, sCacheSize + 3> cache;
        std::array<uint32_t, sCacheSize + 3> newCache;
        uint32_t cached = 0;
        uint32_t nextUnused = 0;
        for (uint32_t best = 0; best != sNone;)
        {
            done[best] = 1;
            const uint32_t* corner = &indices[best * 3];
            uint32_t count = 0;
            for (uint32_t i = 0; i < 3; ++i)
            {
                const uint32_t vertex = corner[i];
                result.push_back(vertex);
                if (std::find(newCache.begin(), newCache.begin() + count, vertex) == newCache.begin() + count)
                    newCache[count++] = vertex;
                uint32_t* begin = &triangles[first[vertex]];
                uint32_t* end = begin + left[vertex];
                *std::find(begin, end, best) = *(end - 1);
                --left[vertex];
            }
            for (uint32_t i = 0; i < cached; ++i)
                if (cache[i] != corner[0] && cache[i] != corner[1] && cache[i] != corner[2])
                    newCache[count++] = cache[i];
            cache = newCache;

            best = sNone;
            float bestScore = 0.f;
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t vertex = cache[i];
                const float score = vertexScore(vertex, std::min(i, sCacheSize));
                const float change = score - vertexScores[vertex];
                vertexScores[vertex] = score;
                for (uint32_t j = first[vertex]; j < first[vertex] + left[vertex]; ++j)
                    triangleScores[triangles[j]] += change;
            }
            cached = std::min(count, sCacheSize);
            for (uint32_t i = 0; i < cached; ++i)
                for (uint32_t j = first[cache[i]]; j < first[cache[i]] + left[cache[i]]; ++j)
                    if (triangleScores[triangles[j]] > bestScore)
                    {
                        best = triangles[j];
                        bestScore = triangleScores[best];
                    }
            // Nothing near is left, go on with the first triangle that wasn't used yet
            while (best == sNone && nextUnused < triangleCount)
            {
                if (!done[nextUnused])
                    best = nextUnused;
                ++nextUnused;
            }
        }
        indices.swap(result);
    }

    void sortTriangles(vsg::ushortArray& indices, const vsg::vec3Array& vertices)
    {
        const std::vector<uint32_t> original(indices.begin(), indices.end());
        const uint32_t vertexCount = static_cast<uint32_t>(vertices.size());
        if (std::any_of(original.begin(), original.end(), [vertexCount](uint32_t index) { return index >= vertexCount; }))
            return;

        std::vector<std::array<vsg::vec3, 3>> places(original.size() / 3);
        for (size_t i = 0; i < places.size(); ++i)
        {
            for (size_t j = 0; j < 3; ++j)
                places[i][j] = vertices[original[i * 3 + j]];
            std::sort(places[i].begin(), places[i].end());
        }
        std::sort(places.begin(), places.end());
        if (std::adjacent_find(places.begin(), places.end()) != places.end())
            return;

        std::vector<uint32_t> sorted = original;
        sortTriangles(sorted, vertexCount);
        std::copy(sorted.begin(), sorted.end(), indices.begin());
    }
}
