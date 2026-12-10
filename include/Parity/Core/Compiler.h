#ifndef PARITY_CORE_COMPILER_H
#define PARITY_CORE_COMPILER_H

namespace Parity
{
    enum class Compiler
    {
        Unknown,
        Msvc,
        Clang,
        Gcc,
    };

#if defined(__clang__)
    inline constexpr Compiler CurrentCompiler = Compiler::Clang;
#elif defined(_MSC_VER)
    inline constexpr Compiler CurrentCompiler = Compiler::Msvc;
#elif defined(__GNUC__)
    inline constexpr Compiler CurrentCompiler = Compiler::Gcc;
#else
    inline constexpr Compiler CurrentCompiler = Compiler::Unknown;
#endif
} // namespace Parity

#endif
