#ifndef INTERPRETER_INTERPRETER_H_INCLUDED
#define INTERPRETER_INTERPRETER_H_INCLUDED

#include <map>
#include <stack>
#include <vector>

#include "runtime.hpp"
#include "types.hpp"

namespace Interpreter
{
    class Opcode0;
    class Opcode1;

    class Interpreter
    {
            std::stack<Runtime> mCallstack;
            bool mRunning;
            Runtime mRuntime;
            std::map<int, Opcode1 *> mSegment0;
            std::map<int, Opcode1 *> mSegment2;
            std::map<int, Opcode1 *> mSegment3;
            std::map<int, Opcode0 *> mSegment5;

            // Opcode lookup by index instead of a map search. The numbers come in groups (common opcodes, extensions), and
            // each group gets an array. Rebuilt from the maps before a run if something was installed.
            template <class Op>
            struct Table
            {
                struct Range
                {
                    int mFirst = 0;
                    std::vector<Op *> mOps;
                };
                std::vector<Range> mRanges;
                bool mUseMap = false; // the numbers are too scattered for arrays

                void rebuild (const std::map<int, Op *>& segment);
                Op *find (const std::map<int, Op *>& segment, int opcode) const;
            };
            Table<Opcode1> mTable0;
            Table<Opcode1> mTable2;
            Table<Opcode1> mTable3;
            Table<Opcode0> mTable5;
            bool mTablesDirty = true;

            // not implemented
            Interpreter (const Interpreter&);
            Interpreter& operator= (const Interpreter&);

            void execute (Type_Code code);

            void abortUnknownCode (int segment, int opcode);

            void abortUnknownSegment (Type_Code code);

            void begin();

            void end();

        public:

            Interpreter();

            ~Interpreter();

            void installSegment0 (int code, Opcode1 *opcode);
            ///< ownership of \a opcode is transferred to *this.

            void installSegment2 (int code, Opcode1 *opcode);
            ///< ownership of \a opcode is transferred to *this.

            void installSegment3 (int code, Opcode1 *opcode);
            ///< ownership of \a opcode is transferred to *this.

            void installSegment5 (int code, Opcode0 *opcode);
            ///< ownership of \a opcode is transferred to *this.

            void run (const Type_Code *code, int codeSize, Context& context);
    };
}

#endif
