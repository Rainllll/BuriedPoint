cmake_minimum_required(VERSION 3.20)
project(BuriedExample)

if(WIN32)
    add_definitions(-D_WIN32_WINNT=0x0601)
endif()

include_directories(. .. ../src ../src/third_party ../src/third_party/spdlog/include ../src/third_party/boost)

function(buried_example_program name source library)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE ${library})
    target_compile_features(${name} PRIVATE cxx_std_20)
    if(WIN32 AND library STREQUAL "Buried_shared")
        add_custom_command(TARGET ${name} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:Buried_shared>"
                    "$<TARGET_FILE_DIR:${name}>")
    endif()
endfunction()

if(TARGET Buried_static)
    set(example_library Buried_static)
    foreach(example IN ITEMS buried_example context_example reporter_example)
        buried_example_program(${example} ${example}.cc Buried_static)
    endforeach()
else()
    set(example_library Buried_shared)
endif()

if(TARGET Buried_shared)
    buried_example_program(buried_example_shared buried_example.cc Buried_shared)
endif()

foreach(example IN ITEMS 01_basic_usage 02_multithreaded_usage 03_performance_test
                         04_error_handling 05_priority_demo 06_dynamic_config_demo)
    buried_example_program(${example} ${example}.cc ${example_library})
endforeach()
