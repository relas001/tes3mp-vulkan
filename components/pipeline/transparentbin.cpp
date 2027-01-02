#include "transparentbin.hpp"

#include <algorithm>

#include <vsg/app/RecordTraversal.h>
#include <vsg/nodes/StateGroup.h>
#include <vsg/vk/State.h>

#include <components/vsgutil/transparentrecording.hpp>

#include "graphics.hpp"

namespace Pipeline
{
    namespace
    {
        // Returns null if the model has no soft part. The pipeline is its first state, see the NIF loader.
        const vsg::BindGraphicsPipeline* softPart(const vsg::Node& node)
        {
            const auto* group = node.cast<vsg::StateGroup>();
            if (!group || group->stateCommands.empty())
                return nullptr;
            const auto* bind = dynamic_cast<const BindGraphicsPipeline*>(group->stateCommands.front().get());
            return bind ? bind->softPart.get() : nullptr;
        }
    }

    void TransparentBin::traverse(vsg::RecordTraversal& record) const
    {
        if (!separateSoftParts)
        {
            vsg::Bin::traverse(record);
            return;
        }

        if (sortOrder == DESCENDING)
            std::sort(_binElements.begin(), _binElements.end(),
                [](const KeyIndex& lhs, const KeyIndex& rhs) { return rhs.first < lhs.first; });
        else if (sortOrder == ASCENDING)
            std::sort(_binElements.begin(), _binElements.end(),
                [](const KeyIndex& lhs, const KeyIndex& rhs) { return lhs.first < rhs.first; });

        auto& state = *record.getState();
        state.pushFrustum();
        state.dirty = true;

        size_t matrix = _matrices.size();
        auto draw = [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i)
            {
                const Element& element = _elements[_binElements[i].second];
                if (element.matrixIndex != matrix)
                {
                    matrix = element.matrixIndex;
                    state.modelviewMatrixStack.push(_matrices[matrix]);
                    state.applyFrustum();
                    state.dirty = true;
                }
                const auto begin = _stateCommands.begin() + element.stateCommandIndex;
                const auto end = begin + element.stateCommandCount;
                state.push(begin, end);
                element.child->accept(record);
                state.pop(begin, end);
            }
        };

        // Switching between the pipelines takes the graphics card longer than drawing a tree. So first all solid parts of
        // neighbours with the same pipeline, then all soft ones.
        for (size_t first = 0, last; first < _binElements.size(); first = last)
        {
            const auto* part = softPart(*_elements[_binElements[first].second].child);
            last = first + 1;
            while (part && last < _binElements.size()
                && softPart(*_elements[_binElements[last].second].child) == part)
                ++last;
            draw(first, last);
            if (part)
            {
                vsgUtil::SoftPartRecording soft(state);
                draw(first, last);
            }
        }

        state.popFrustum();
        state.dirty = true;
    }
}
