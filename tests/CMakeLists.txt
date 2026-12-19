cmake_minimum_required(VERSION 3.20)
project(BuriedTest)

if(WIN32)
    add_definitions(-D_WIN32_WINNT=0x0601)
endif()
include_directories(. .. ../src ../src/third_party)

function(buried_test_program name library)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE ${library})
    set_target_properties(${name} PROPERTIES C_STANDARD 11 CXX_STANDARD 20)
    if(WIN32 AND library STREQUAL "Buried_shared")
        add_custom_command(TARGET ${name} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:Buried_shared>"
                    "$<TARGET_FILE_DIR:${name}>")
    endif()
endfunction()

function(buried_gtest name suite)
    buried_test_program(${name} ${test_library} ${ARGN})
    target_link_libraries(${name} PRIVATE gtest)
    add_test(NAME ${suite} COMMAND ${name})
    set_tests_properties(${suite} PROPERTIES TIMEOUT 90)
endfunction()

# Tests that access the private C++ implementation require the static target.
if(TARGET Buried_static)
    set(test_library Buried_static)
    buried_gtest(buried_test LegacyTests test_crypt.cc test_common_service.cc test_http.cc
                 test_executor.cc test_db.cc test.cc)
else()
    set(test_library Buried_shared)
endif()

buried_gtest(buried_comprehensive_test ComprehensiveTests test_comprehensive.cc)
buried_gtest(buried_thread_safety_test ThreadSafetyTests test_thread_safety.cc)
buried_gtest(buried_functional_test FunctionalTests test_functional.cc)

# Exercise the same public C and C++ contracts against both SDK implementations.
foreach(kind IN ITEMS static shared)
    if(TARGET Buried_${kind})
        buried_test_program(abi_${kind} Buried_${kind} ../sdk/tests/abi.c)
        set_property(TARGET abi_${kind} PROPERTY LINKER_LANGUAGE CXX)
        add_test(NAME abi_${kind} COMMAND abi_${kind} "${CMAKE_CURRENT_BINARY_DIR}/data_${kind}")
    endif()
endforeach()
buried_test_program(abi_cpp ${test_library} ../sdk/tests/abi.cc)
add_test(NAME abi_cpp COMMAND abi_cpp "${CMAKE_CURRENT_BINARY_DIR}/data_cpp")

buried_add_delivery_test()
