# Added by src/input/CMakeLists.txt. Links only the SDL-free core: no hardware needed.
add_executable(sr_input_tests input_tests.cpp)
target_link_libraries(sr_input_tests PRIVATE sr_input_core)
if(MSVC)
    target_compile_options(sr_input_tests PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(sr_input_tests PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
add_test(NAME sr_input_tests COMMAND sr_input_tests)
