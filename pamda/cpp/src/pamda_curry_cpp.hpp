#pragma once

#include <nanobind/nanobind.h>

namespace nb = nanobind;

namespace pamda_cpp {

void init_fast_curry(nb::module_& m);

} // namespace pamda_cpp
