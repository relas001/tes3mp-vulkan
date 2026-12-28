#include "scenechange.hpp"
#include "scenegeneration.hpp"

#include <atomic>
#include <thread>

namespace vsgUtil
{
    namespace
    {
        std::function<void(const char*)> sHandler;
        std::thread::id sHandlerThread;
        std::atomic<uint64_t> sGeneration{ 1 };
    }

    void setSceneChangeHandler(std::function<void(const char* site)> handler)
    {
        sHandler = std::move(handler);
        sHandlerThread = std::this_thread::get_id();
    }

    void beforeSceneChange(const char* site)
    {
        sGeneration.fetch_add(1, std::memory_order_relaxed);
        if (sHandler && std::this_thread::get_id() == sHandlerThread)
            sHandler(site);
    }

    uint64_t sceneGeneration()
    {
        return sGeneration.load(std::memory_order_relaxed);
    }
}
