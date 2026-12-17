add_executable(test-jinja-standalone test-standalone.cpp)
target_link_libraries(test-jinja-standalone PRIVATE llama-jinja)
add_test(NAME test-jinja-standalone COMMAND test-jinja-standalone)
set_tests_properties(test-jinja-standalone PROPERTIES LABELS "main;behavior")
