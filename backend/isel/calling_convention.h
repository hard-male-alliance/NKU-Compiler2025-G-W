#ifndef SYSY_BACKEND_CALLING_CONVENTION_H
#define SYSY_BACKEND_CALLING_CONVENTION_H

#include <backend/mir/m_defs.h>

namespace BE
{
    enum class ABI
    {
        LP64D,
        AAPCS64
    };

    struct ArgLocation
    {
        Register reg;
        int      offset = -1;

        bool onStack() const { return offset >= 0; }
    };

    // Both sides of a call consume the same cursor in source argument order.
    struct ArgCursor
    {
        static constexpr int bankSize = 8;

        ABI abi;
        int gprs  = 0;
        int fprs  = 0;
        int bytes = 0;

        explicit ArgCursor(ABI abi) : abi(abi) {}

        ArgLocation next(DataType* type)
        {
            const bool rv = abi == ABI::LP64D;
            const bool fp = type->dt == DataType::Type::FLOAT;
            if (fp && fprs < bankSize) return {Register((rv ? 42 : 0) + fprs++, type)};
            // LP64D falls back to the integer convention once fa0-fa7 are full.
            if ((!fp || rv) && gprs < bankSize)
                return {Register((rv ? 10 : 0) + gprs++, fp ? (type == F32 ? I32 : I64) : type)};
            bytes += 8;
            return {Register(), bytes - 8};
        }
    };
}  // namespace BE

#endif
