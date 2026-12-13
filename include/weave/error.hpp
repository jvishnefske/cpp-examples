// The exceptions weave itself throws.
#pragma once

#include <stdexcept>

namespace weave {

/// Thrown when a message is sent to, or a call is made on, something that has
/// already stopped (an actor whose last Address is gone, a closed channel).
class Stopped : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

/// Thrown when the framework is used in a way it does not allow, such as
/// awaiting an empty Task or calling Runtime::block_on from inside the runtime.
class UsageError : public std::logic_error {
  public:
    using std::logic_error::logic_error;
};

} // namespace weave
