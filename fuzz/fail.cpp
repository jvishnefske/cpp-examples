#include "schema.hpp"

#include <cstdlib>
#include <iostream>

[[noreturn]] void fuzz::fail(const char *what) {
    std::cerr << what << '\n';
    std::abort();
}
