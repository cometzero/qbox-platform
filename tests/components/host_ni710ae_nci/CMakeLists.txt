add_executable(host_ni710ae_nci-tests host_ni710ae_nci-tests.cc)
target_link_libraries(host_ni710ae_nci-tests PRIVATE gtest gmock host_ni710ae_nci ${TARGET_LIBS})
add_test(NAME host_ni710ae_nci-tests COMMAND host_ni710ae_nci-tests)
set_tests_properties(host_ni710ae_nci-tests PROPERTIES TIMEOUT 20)

add_executable(host_ni710ae_cfg2-tests cfg2.cc)
target_link_libraries(host_ni710ae_cfg2-tests PRIVATE gtest host_ni710ae_apu_gate host_ni710ae_nci zena_ni710ae_fmu ${TARGET_LIBS})
add_test(NAME host_ni710ae_cfg2-tests COMMAND host_ni710ae_cfg2-tests)
set_tests_properties(host_ni710ae_cfg2-tests PROPERTIES TIMEOUT 20)
