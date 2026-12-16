import Core;

// EASTL's formatting calls this; EAStdC (its normal source) is not vendored.
namespace EA
{
namespace StdC
{
int Vsnprintf(char* __restrict destination, size_t count, const char* __restrict format, va_list arguments)
{
    return vsnprintf(destination, count, format, arguments);
}
}
}
