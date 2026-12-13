// Forward declarations shared by the public headers.
#pragma once

#include "weave/value.hpp"

namespace weave {

template <Value T> class Flow;
template <Value T> class Topic;
template <Value Msg, class Res = void> class Address;
template <Value State, Value Input> class Machine;

} // namespace weave
