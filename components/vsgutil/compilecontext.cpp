#include "compilecontext.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <typeinfo>

#include <vsg/app/CompileManager.h>
#include <vsg/app/View.h>
#include <vsg/core/Array.h>
#include <vsg/core/Objects.h>
#include <vsg/core/Visitor.h>
#include <vsg/nodes/Group.h>
#include <vsg/nodes/MatrixTransform.h>
#include <vsg/state/ViewDependentState.h>
#include <vsg/vk/Device.h>

#include "compilepriority.hpp"
#include "cullnode.hpp"

namespace vsgUtil
{
    CompileContext::CompileContext() {}

    CompileContext::~CompileContext() {}

    vsg::ref_ptr<CompileContext> CompileContext::clone(vsg::Mask viewMask) const
    {
        auto ret = vsg::ref_ptr{ new CompileContext(*this) };
        ret->setViewMask(viewMask);
        return ret;
    }

    namespace
    {
        // We don't use VSG's own lighting. Its ViewDependentState would bring in a PBR shader set that fails to
        // compile here.
        class ClearViewDependentState : public vsg::Visitor
        {
        public:
            // Include disabled switch children, VSG compiles them as well
            ClearViewDependentState() { overrideMask = vsg::MASK_ALL; }
            void apply(vsg::Object& object) override { object.traverse(*this); }
            void apply(vsg::View& view) override
            {
                view.viewDependentState = {};
                view.traverse(*this);
            }
        };

        using Clock = std::chrono::steady_clock;

        // There is one compile queue for all threads. Background threads compile large batches in small parts and
        // let the main thread go first, otherwise it would have to wait for the whole batch.
        std::recursive_mutex sCompileMutex;
        std::atomic<std::thread::id> sMainThread{};
        std::atomic<int> sMainCompiling{ 0 };
        // The main thread has found the queue busy and comes back before this time
        std::atomic<Clock::rep> sMainReturns{ 0 };
        constexpr size_t sBackgroundChunk = 4;

        bool mainThreadWants()
        {
            return sMainCompiling.load(std::memory_order_acquire) > 0
                || Clock::now().time_since_epoch().count() < sMainReturns.load(std::memory_order_acquire);
        }

        void yieldToMain()
        {
            while (mainThreadWants())
                std::this_thread::sleep_for(std::chrono::microseconds(100));
        }

        // Finds the parts of an object that can be compiled one by one
        void collectParts(vsg::Object& object, std::vector<vsg::ref_ptr<vsg::Object>>& parts)
        {
            const auto& type = typeid(object);
            if (type == typeid(vsg::Objects))
            {
                for (auto& child : static_cast<vsg::Objects&>(object).children)
                    if (child)
                        collectParts(*child, parts);
            }
            else if (type == typeid(vsg::Group) || type == typeid(vsg::MatrixTransform) || type == typeid(ScopedCullGroup))
            {
                for (auto& child : static_cast<vsg::Group&>(object).children)
                    if (child)
                        collectParts(*child, parts);
            }
            else
                parts.emplace_back(&object);
        }

        bool compileNow(const CompileContext& context, vsg::ref_ptr<vsg::Object> obj)
        {
            vsg::CompileResult res;
            {
                std::lock_guard lock(sCompileMutex);
                res = context.compileManager->compile(obj, context.contextSelectionFunction);
            }
            if (res.result == VK_SUCCESS)
            {
                context.onCompiled(res);
                return true;
            }
            std::cerr << "!compile(VkResult=" << res.result << ", message=\"" << res.message << "\")" << std::endl;
            return false;
        }
    }

    void setCompileMainThread(std::thread::id id)
    {
        sMainThread.store(id);
    }

    bool CompileContext::compile(vsg::ref_ptr<vsg::Object> obj) const
    {
        ClearViewDependentState clear;
        obj->accept(clear);

        const std::thread::id mainThread = sMainThread.load();
        if (mainThread == std::thread::id())
            return compileNow(*this, obj);
        if (std::this_thread::get_id() == mainThread)
        {
            struct MainCompiling
            {
                MainCompiling() { sMainCompiling.fetch_add(1, std::memory_order_acq_rel); }
                ~MainCompiling() { sMainCompiling.fetch_sub(1, std::memory_order_acq_rel); }
            } mainCompiling;
            return compileNow(*this, obj);
        }

        std::vector<vsg::ref_ptr<vsg::Object>> parts;
        collectParts(*obj, parts);
        if (parts.size() <= sBackgroundChunk)
        {
            yieldToMain();
            return compileNow(*this, obj);
        }
        bool compiled = true;
        for (size_t first = 0; first < parts.size(); first += sBackgroundChunk)
        {
            auto chunk = vsg::Objects::create();
            chunk->children.assign(
                parts.begin() + first, parts.begin() + std::min(parts.size(), first + sBackgroundChunk));
            yieldToMain();
            compiled = compileNow(*this, chunk) && compiled;
        }
        return compiled;
    }

    std::unique_lock<std::recursive_mutex> CompileContext::tryLock() const
    {
        std::unique_lock<std::recursive_mutex> lock(sCompileMutex, std::try_to_lock);
        // The other threads stop after their current part and leave the queue free until then
        const auto returns = Clock::now() + std::chrono::milliseconds(50);
        sMainReturns.store(lock ? 0 : returns.time_since_epoch().count(), std::memory_order_release);
        return lock;
    }

    void CompileContext::setViewMask(vsg::Mask mask)
    {
        contextSelectionFunction = [mask](vsg::Context& ctx) -> bool {
            if (vsg::ref_ptr<vsg::View> view = ctx.view)
                return (view->mask & mask) != 0;
            return false;
        };
    }
}
