enum class Kind { a, b };

constexpr const char* name_of(Kind kind) noexcept
{
    switch (kind) {
    case Kind::a: return "a";
    case Kind::b: return "b";
    }
    return "";
}

constexpr const char* code_of(Kind kind) noexcept
{
    switch (kind) {
    case Kind::a: return "a";
    case Kind::b: return "b";
    }
    std::unreachable();
}
