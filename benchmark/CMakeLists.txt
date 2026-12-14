# Copyright (C) 2024 T. Zachary Laine
#
# Distributed under the Boost Software License, Version 1.0. (See
# accompanying file LICENSE_1_0.txt or copy at
# http://www.boost.org/LICENSE_1_0.txt)

# This is a standalone project, so that the benchmark can be built against
# different versions of the Boost.Parser headers:
#
#   cmake -S benchmark -B build_benchmark -DCMAKE_BUILD_TYPE=Release \
#         [-DCXX_STD=20] [-DBOOST_PARSER_INCLUDE_DIR=/path/to/parser/include]
#   cmake --build build_benchmark --config Release
#   build_benchmark/json_benchmark some.json other.json
cmake_minimum_required(VERSION 3.14...3.20)
project(boost_parser_benchmark LANGUAGES CXX)

set(CXX_STD 17 CACHE STRING "Set to 17, 20, etc., to enable C++17, C++20, etc.")
set(BOOST_PARSER_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../include" CACHE PATH
    "The Boost.Parser headers to build the benchmark against.")
message("-- Using -std=c++${CXX_STD}")
message("-- Using Boost.Parser headers from ${BOOST_PARSER_INCLUDE_DIR}")

add_executable(json_benchmark json_benchmark.cpp)
set_property(TARGET json_benchmark PROPERTY CXX_STANDARD ${CXX_STD})
set_property(TARGET json_benchmark PROPERTY CXX_STANDARD_REQUIRED ON)
set_property(TARGET json_benchmark PROPERTY CXX_EXTENSIONS OFF)
# json.hpp, the JSON value type that the parser produces, comes from the
# examples.
target_include_directories(json_benchmark PRIVATE
    ${BOOST_PARSER_INCLUDE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../example)
if (MSVC)
    target_compile_options(json_benchmark PRIVATE /source-charset:utf-8 /bigobj)
endif ()
