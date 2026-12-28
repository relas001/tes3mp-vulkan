#ifndef VSGOPENMW_VSGUTIL_DELETIONQUEUE_H
#define VSGOPENMW_VSGUTIL_DELETIONQUEUE_H

#include <condition_variable>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

#include <vsg/core/Object.h>

#include <components/misc/threadname.hpp>

namespace vsgUtil
{
    /*
     * Prevents Vulkan objects from being deleted while still in use by a queued frame.
     */
    class DeletionQueue
    {
        using Queue = std::vector<vsg::ref_ptr<vsg::Object>>;
        std::vector<Queue> _queues;
        // add() is called by the main thread and by the threads that record a frame. Released objects are destroyed
        // without the lock, because destructors may call add() again.
        std::mutex _mutex;
        // Destroying the objects of a few cells takes milliseconds, so another thread can do it
        std::thread _thread;
        std::condition_variable _wake;
        Queue _released;
        bool _quit = false;

        void run()
        {
            Misc::setCurrentThreadName("release");
            Queue released;
            while (true)
            {
                {
                    std::unique_lock lock(_mutex);
                    _wake.wait(lock, [this] { return _quit || !_released.empty(); });
                    if (_released.empty())
                        return;
                    released.swap(_released);
                }
                released.clear();
            }
        }

    public:
        DeletionQueue(size_t numFrames, bool useThread = false)
        {
            _queues.resize(numFrames);
            if (useThread)
                _thread = std::thread([this] { run(); });
        }
        ~DeletionQueue()
        {
            if (!_thread.joinable())
                return;
            {
                std::lock_guard lock(_mutex);
                _quit = true;
            }
            _wake.notify_all();
            _thread.join();
        }
        void resize(size_t numFrames)
        {
            std::vector<Queue> released;
            std::lock_guard lock(_mutex);
            if (numFrames < _queues.size())
                released.assign(std::make_move_iterator(_queues.begin() + numFrames),
                    std::make_move_iterator(_queues.end()));
            _queues.resize(numFrames);
        }
        void add(vsg::ref_ptr<vsg::Object> object)
        {
            std::lock_guard lock(_mutex);
            _queues[0].push_back(std::move(object));
        }
        void advanceFrame()
        {
            Queue released;
            {
                std::lock_guard lock(_mutex);
                released.swap(_queues.back());
                for (size_t i = _queues.size()-1; i > 0; --i)
                    _queues[i].swap(_queues[i-1]);
                if (released.empty() || !_thread.joinable())
                    return;
                if (_released.empty())
                    _released.swap(released);
                else
                    _released.insert(_released.end(), std::make_move_iterator(released.begin()),
                        std::make_move_iterator(released.end()));
            }
            _wake.notify_one();
        }
    };
}

#endif
