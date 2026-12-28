#include "interpreter.hpp"

#include <cassert>
#include <iterator>
#include <stdexcept>

#include "opcodes.hpp"

namespace Interpreter
{
    template <class Op>
    void Interpreter::Table<Op>::rebuild (const std::map<int, Op *>& segment)
    {
        // A larger gap starts a new range. With too many ranges or cells the maps are used instead.
        constexpr long long maxGap = 4096;
        constexpr std::size_t maxRanges = 8;
        constexpr long long maxSize = 1 << 20;

        mRanges.clear();
        mUseMap = false;
        long long size = 0;
        for (auto begin = segment.begin(); begin != segment.end();)
        {
            auto last = begin;
            auto end = std::next (begin);
            while (end != segment.end() && static_cast<long long> (end->first) - last->first <= maxGap)
                last = end++;
            const long long span = static_cast<long long> (last->first) - begin->first + 1;
            size += span;
            if (mRanges.size() == maxRanges || size > maxSize)
            {
                mRanges.clear();
                mUseMap = true;
                return;
            }
            Range& range = mRanges.emplace_back();
            range.mFirst = begin->first;
            range.mOps.assign (static_cast<std::size_t> (span), nullptr);
            for (auto iter = begin; iter != end; ++iter)
                range.mOps[static_cast<std::size_t> (static_cast<long long> (iter->first) - begin->first)]
                    = iter->second;
            begin = end;
        }
    }

    template <class Op>
    Op *Interpreter::Table<Op>::find (const std::map<int, Op *>& segment, int opcode) const
    {
        if (mUseMap)
        {
            auto iter = segment.find (opcode);
            return iter == segment.end() ? nullptr : iter->second;
        }
        for (const Range& range : mRanges)
        {
            const long long index = static_cast<long long> (opcode) - range.mFirst;
            if (index >= 0 && index < static_cast<long long> (range.mOps.size()))
                return range.mOps[static_cast<std::size_t> (index)];
        }
        return nullptr;
    }

    void Interpreter::execute (Type_Code code)
    {
        unsigned int segSpec = code>>30;

        switch (segSpec)
        {
            case 0:
            {
                int opcode = code>>24;
                unsigned int arg0 = code & 0xffffff;

                Opcode1 *op = mTable0.find (mSegment0, opcode);

                if (!op)
                    abortUnknownCode (0, opcode);

                op->execute (mRuntime, arg0);

                return;
            }

            case 2:
            {
                int opcode = (code>>20) & 0x3ff;
                unsigned int arg0 = code & 0xfffff;

                Opcode1 *op = mTable2.find (mSegment2, opcode);

                if (!op)
                    abortUnknownCode (2, opcode);

                op->execute (mRuntime, arg0);

                return;
            }
        }

        segSpec = code>>26;

        switch (segSpec)
        {
            case 0x30:
            {
                int opcode = (code>>8) & 0x3ffff;
                unsigned int arg0 = code & 0xff;

                Opcode1 *op = mTable3.find (mSegment3, opcode);

                if (!op)
                    abortUnknownCode (3, opcode);

                op->execute (mRuntime, arg0);

                return;
            }

            case 0x32:
            {
                int opcode = code & 0x3ffffff;

                Opcode0 *op = mTable5.find (mSegment5, opcode);

                if (!op)
                    abortUnknownCode (5, opcode);

                op->execute (mRuntime);

                return;
            }
        }

        abortUnknownSegment (code);
    }

    void Interpreter::abortUnknownCode (int segment, int opcode)
    {
        const std::string error = "unknown opcode " + std::to_string(opcode) + " in segment " + std::to_string(segment);
        throw std::runtime_error (error);
    }

    void Interpreter::abortUnknownSegment (Type_Code code)
    {
        const std::string error = "opcode outside of the allocated segment range: " + std::to_string(code);
        throw std::runtime_error (error);
    }

    void Interpreter::begin()
    {
        if (mRunning)
        {
            mCallstack.push (mRuntime);
            mRuntime.clear();
        }
        else
        {
            mRunning = true;
        }
    }

    void Interpreter::end()
    {
        if (mCallstack.empty())
        {
            mRuntime.clear();
            mRunning = false;
        }
        else
        {
            mRuntime = mCallstack.top();
            mCallstack.pop();
        }
    }

    Interpreter::Interpreter() : mRunning (false)
    {}

    Interpreter::~Interpreter()
    {
        for (std::map<int, Opcode1 *>::iterator iter (mSegment0.begin());
            iter!=mSegment0.end(); ++iter)
            delete iter->second;

        for (std::map<int, Opcode1 *>::iterator iter (mSegment2.begin());
            iter!=mSegment2.end(); ++iter)
            delete iter->second;

        for (std::map<int, Opcode1 *>::iterator iter (mSegment3.begin());
            iter!=mSegment3.end(); ++iter)
            delete iter->second;

        for (std::map<int, Opcode0 *>::iterator iter (mSegment5.begin());
            iter!=mSegment5.end(); ++iter)
            delete iter->second;
    }

    void Interpreter::installSegment0 (int code, Opcode1 *opcode)
    {
        assert(mSegment0.find(code) == mSegment0.end());
        mSegment0.insert (std::make_pair (code, opcode));
        mTablesDirty = true;
    }

    void Interpreter::installSegment2 (int code, Opcode1 *opcode)
    {
        assert(mSegment2.find(code) == mSegment2.end());
        mSegment2.insert (std::make_pair (code, opcode));
        mTablesDirty = true;
    }

    void Interpreter::installSegment3 (int code, Opcode1 *opcode)
    {
        assert(mSegment3.find(code) == mSegment3.end());
        mSegment3.insert (std::make_pair (code, opcode));
        mTablesDirty = true;
    }

    void Interpreter::installSegment5 (int code, Opcode0 *opcode)
    {
        assert(mSegment5.find(code) == mSegment5.end());
        mSegment5.insert (std::make_pair (code, opcode));
        mTablesDirty = true;
    }

    void Interpreter::run (const Type_Code *code, int codeSize, Context& context)
    {
        assert (codeSize>=4);

        if (mTablesDirty)
        {
            mTable0.rebuild (mSegment0);
            mTable2.rebuild (mSegment2);
            mTable3.rebuild (mSegment3);
            mTable5.rebuild (mSegment5);
            mTablesDirty = false;
        }

        begin();

        try
        {
            mRuntime.configure (code, codeSize, context);

            int opcodes = static_cast<int> (code[0]);

            const Type_Code *codeBlock = code + 4;

            while (mRuntime.getPC()>=0 && mRuntime.getPC()<opcodes)
            {
                Type_Code runCode = codeBlock[mRuntime.getPC()];
                mRuntime.setPC (mRuntime.getPC()+1);
                execute (runCode);
            }
        }
        catch (...)
        {
            end();
            throw;
        }

        end();
    }
}
