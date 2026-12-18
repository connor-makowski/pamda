cmake_minimum_required(VERSION 3.15)

# -----------------------------
# Define The Project
# -----------------------------
project(pamda LANGUAGES CXX)

# -----------------------------
# Find Packages
# -----------------------------
find_package(Python 3.11 REQUIRED COMPONENTS Interpreter Development.Module)
find_package(nanobind CONFIG REQUIRED)

# -----------------------------
# Set C++ standard
# -----------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# -----------------------------
# OPTIMIZATION FLAGS
# -----------------------------
set(CMAKE_BUILD_TYPE Release)
if(MSVC)
    set(CMAKE_CXX_FLAGS_RELEASE "/O2 /DNDEBUG")
else()
    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
endif()

# -----------------------------
# pamda C++ extension module
# -----------------------------
nanobind_add_module(cpp
    pamda/cpp/bindings/pamda_bindings.cpp
    pamda/cpp/src/pamda_ops.cpp
    pamda/cpp/src/pamda_io.cpp
    pamda/cpp/src/pamda_curry_cpp.cpp
)

if(MSVC)
    target_compile_options(cpp PRIVATE /O2)
else()
    target_compile_options(cpp PRIVATE -O3)
endif()

if(APPLE)
    # nanobind's darwin-ld-cpython.sym omits these fast CPython API symbols;
    # mark them as dynamically resolved from the host Python interpreter.
    target_link_options(cpp PRIVATE
        "-Wl,-U,_PyObject_CallOneArg"
        "-Wl,-U,__PyDict_GetItem_KnownHash"
        "-Wl,-U,__PyDict_NewPresized"
    )
endif()

install(TARGETS cpp DESTINATION pamda)

# -----------------------------
# Install Python package files
# -----------------------------
install(DIRECTORY pamda DESTINATION . FILES_MATCHING PATTERN "*.py")
