add_executable(tmex_am-tests tmex_am-tests.cc)
target_link_libraries(tmex_am-tests PRIVATE gtest tmex_am tmex_csf_mcu ${TARGET_LIBS})
add_test(NAME tmex_am-tests COMMAND tmex_am-tests)
set_tests_properties(tmex_am-tests PROPERTIES TIMEOUT 20)
