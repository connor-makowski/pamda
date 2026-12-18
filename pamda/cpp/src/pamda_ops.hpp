#pragma once

#include <nanobind/nanobind.h>

namespace nb = nanobind;

namespace pamda_cpp {

void register_ops(nb::module_& m);

} // namespace pamda_cpp
