#include <nanobind/nanobind.h>
#include "../src/pamda_ops.hpp"
#include "../src/pamda_io.hpp"
#include "../src/pamda_curry_cpp.hpp"

namespace nb = nanobind;

NB_MODULE(cpp, m) {
    m.doc() = "C++ accelerated PyObject* operations, I/O, and vectorcall currying for pamda";
    pamda_cpp::register_ops(m);
    pamda_cpp::register_io(m);
    pamda_cpp::init_fast_curry(m);
}
