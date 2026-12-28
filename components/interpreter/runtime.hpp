#ifndef INTERPRETER_RUNTIME_H_INCLUDED
#define INTERPRETER_RUNTIME_H_INCLUDED

#include <cassert>
#include <vector>
#include <string>

#include "types.hpp"

namespace Interpreter
{
    class Context;

    /// Runtime data and engine interface

    class Runtime
    {
            Context *mContext;
            const Type_Code *mCode;
            int mCodeSize;
            int mPC;
            std::vector<Data> mStack;

            [[noreturn]] static void stackUnderflow();
            [[noreturn]] static void stackIndexOutOfRange();

        public:

            Runtime ();

            int getPC() const { return mPC; }
            ///< return program counter.

            int getIntegerLiteral (int index) const;

            float getFloatLiteral (int index) const;

            std::string getStringLiteral (int index) const;

            void configure (const Type_Code *code, int codeSize, Context& context);
            ///< \a context and \a code must exist as least until either configure, clear or
            /// the destructor is called. \a codeSize is given in 32-bit words.

            void clear();

            void setPC (int PC) { mPC = PC; }
            ///< set program counter.

            void push (const Data& data) { mStack.push_back (data); }
            ///< push data on stack

            void push (Type_Integer value)
            {
                Data data;
                data.mInteger = value;
                push (data);
            }
            ///< push integer data on stack.

            void push (Type_Float value)
            {
                Data data;
                data.mFloat = value;
                push (data);
            }
            ///< push float data on stack.

            void pop()
            {
                if (mStack.empty())
                    stackUnderflow();
                mStack.pop_back();
            }
            ///< pop stack

            Data& operator[] (int Index)
            {
                if (Index<0 || Index>=static_cast<int> (mStack.size()))
                    stackIndexOutOfRange();
                return mStack[mStack.size()-Index-1];
            }
            ///< Access stack member, counted from the top.

            Context& getContext()
            {
                assert (mContext);
                return *mContext;
            }
    };
}

#endif
