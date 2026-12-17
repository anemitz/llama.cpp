cmake_minimum_required(VERSION 3.14)
project(llama-jinja LANGUAGES CXX)

add_library(llama-jinja-objects OBJECT
    ../unicode.cpp
    lexer.cpp
    parser.cpp
    runtime.cpp
    string.cpp
    value.cpp
)
target_compile_features(llama-jinja-objects PRIVATE cxx_std_17)
set_target_properties(llama-jinja-objects PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(llama-jinja-objects PRIVATE ..)

add_library(llama-jinja STATIC $<TARGET_OBJECTS:llama-jinja-objects>)
target_compile_features(llama-jinja PUBLIC cxx_std_17)
target_include_directories(llama-jinja PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/include")

# Keep the jinja/ prefix without exposing the rest of common/ to consumers.
foreach(header lexer parser render runtime string utils value)
    configure_file("${header}.h" "include/jinja/${header}.h" COPYONLY)
endforeach()

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    include(CTest)
    if(BUILD_TESTING)
        add_subdirectory(tests)
    endif()
endif()
