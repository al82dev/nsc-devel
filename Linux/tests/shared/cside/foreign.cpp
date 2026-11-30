// A C++ program that calls a NativeSharp shared library whose callback throws a C++ exception.
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>

typedef void (*Raise)(int32_t value);
typedef void (*Note)(int32_t step);

extern "C" int32_t ns_guarded(Raise raise, Note note, int32_t value);
extern "C" int32_t ns_native(Note note);

static std::string steps;

static void raise(int32_t value)
{
    if (value != 0)
    {
        throw std::runtime_error("foreign");
    }
}

static void note(int32_t step)
{
    steps += std::to_string(step);
}

static int check(const char* label, const std::string& expected)
{
    if (steps == expected)
    {
        return 0;
    }
    std::printf("FAIL %s: steps %s, expected %s\n", label, steps.c_str(), expected.c_str());
    return 1;
}

int main()
{
    int failures = 0;
    steps.clear();
    try
    {
        ns_guarded(raise, note, 1);
        std::printf("FAIL the foreign exception was taken by NativeSharp code\n");
        failures++;
    }
    catch (const std::runtime_error& error)
    {
        steps += "c";
    }
    failures += check("foreign", "35c");
    steps.clear();
    if (ns_guarded(raise, note, 0) != 0)
    {
        failures++;
    }
    failures += check("no exception", "135");
    steps.clear();
    ns_native(note);
    failures += check("native", "67");
    std::printf("failures %d\n", failures);
    return failures;
}
