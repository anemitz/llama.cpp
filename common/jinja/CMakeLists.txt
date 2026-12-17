cmake_minimum_required(VERSION 3.14)
project(llama-jinja LANGUAGES CXX)

add_library(llama-jinja STATIC
    ../unicode.cpp
    lexer.cpp
    parser.cpp
    runtime.cpp
    string.cpp
    value.cpp
)
target_compile_features(llama-jinja PUBLIC cxx_std_17)
target_include_directories(llama-jinja PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    include(CTest)
    if(BUILD_TESTING)
        add_executable(test-jinja-standalone tests/test-standalone.cpp)
        target_link_libraries(test-jinja-standalone PRIVATE llama-jinja)
        add_test(NAME test-jinja-standalone COMMAND test-jinja-standalone)
    endif()
endif()
