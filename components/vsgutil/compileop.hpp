#ifndef VSGOPENMW_VSGUTIL_COMPILEOP_H
#define VSGOPENMW_VSGUTIL_COMPILEOP_H

#include <functional>

#include "operation.hpp"
#include "compilecontext.hpp"

namespace vsgUtil
{
    // Compiles an object, usually in another thread
    struct CompileOp : public vsgUtil::Operation
    {
        vsg::ref_ptr<vsgUtil::CompileContext> context;
        vsg::ref_ptr<vsg::Object> object;
        std::function<void()> onError;

        CompileOp(vsg::ref_ptr<vsg::Object> in_obj, vsg::ref_ptr<vsgUtil::CompileContext> in_context, std::function<void()> in_onError = {}) : object(in_obj), context(in_context), onError(in_onError) {}

        bool compile()
        {
            auto success = context->compile(object);
            if (!success && onError)
                onError();
            return success;
        }
        void operate() override
        {
            if (!compile())
                throw std::runtime_error("!CompileOp");
        }
    };
}

#endif
