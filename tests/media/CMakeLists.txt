# sr_media tests (added from src/media/CMakeLists.txt).
add_executable(sr_media_tests media_tests.cpp)
target_link_libraries(sr_media_tests PRIVATE sr_media)
sr_media_warnings(sr_media_tests)
add_test(NAME sr_media_tests COMMAND sr_media_tests)

# Optional check against the user's own extracted disc; exits 77 (skipped) without it.
add_executable(sr_media_game_tests media_game_tests.cpp)
target_link_libraries(sr_media_game_tests PRIVATE sr_media)
sr_media_warnings(sr_media_game_tests)
add_test(NAME sr_media_game_tests COMMAND sr_media_game_tests "${SR_MEDIA_REPO_ROOT}/game")
set_tests_properties(sr_media_game_tests PROPERTIES SKIP_RETURN_CODE 77)
