add_executable(r82ae_ras-tests r82ae_ras-tests.cc)
target_link_libraries(r82ae_ras-tests PRIVATE gtest r82ae_ras zena_fmu ${TARGET_LIBS})
add_test(NAME r82ae_ras-tests COMMAND r82ae_ras-tests)
set_tests_properties(r82ae_ras-tests PROPERTIES TIMEOUT 20)
