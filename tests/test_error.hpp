// The error the tests throw on purpose, so that what reaches a test's
// assertion is known to be the test's own error and not one of the library's.
#pragma once

#include <stdexcept>

namespace weave_test {

class TestError : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

} // namespace weave_test
