find_program(CARGO_EXECUTABLE cargo REQUIRED)

# Keep separate CMake build trees and plain Cargo invocations independent.
set(cargo_target "${CMAKE_CURRENT_BINARY_DIR}/cargo")
set(cargo_options --locked --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/Cargo.toml"
    --target-dir "${cargo_target}" --profile "$<IF:$<CONFIG:Debug>,dev,release>")
set(cargo_profile "$<IF:$<CONFIG:Debug>,debug,release>")
set(shared_name "${CMAKE_SHARED_LIBRARY_PREFIX}buried${CMAKE_SHARED_LIBRARY_SUFFIX}")
set(static_name "${CMAKE_STATIC_LIBRARY_PREFIX}buried${CMAKE_STATIC_LIBRARY_SUFFIX}")
if(WIN32)
    set(shared_name "buried.dll")
    if(MSVC)
        set(import_name "buried.dll.lib")
    else()
        set(import_name "libburied.dll.a")
    endif()
endif()

set(artifacts "${cargo_target}/${cargo_profile}/${shared_name}"
              "${cargo_target}/${cargo_profile}/${static_name}")
if(WIN32)
    list(APPEND artifacts "${cargo_target}/${cargo_profile}/${import_name}")
endif()
add_custom_target(buried_cargo ALL
    COMMAND "${CARGO_EXECUTABLE}" build ${cargo_options}
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    BYPRODUCTS ${artifacts}
    COMMAND_EXPAND_LISTS VERBATIM)

function(buried_import target kind filename)
    add_library(${target} ${kind} IMPORTED GLOBAL)
    add_dependencies(${target} buried_cargo)
    set_target_properties(${target} PROPERTIES
        IMPORTED_LOCATION "${cargo_target}/release/${filename}"
        IMPORTED_LOCATION_DEBUG "${cargo_target}/debug/${filename}"
        INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/../include"
        INTERFACE_COMPILE_DEFINITIONS BURIED_RUST_SDK)
endfunction()

if(BUILD_BURIED_STATIC_LIBS)
    buried_import(Buried_static STATIC "${static_name}")
    target_compile_definitions(Buried_static INTERFACE BURIED_STATIC)
    if(WIN32)
        target_link_libraries(Buried_static INTERFACE
            ntdll advapi32 cfgmgr32 credui kernel32 secur32 user32 bcrypt userenv ws2_32
            dbghelp pdh propsys psapi shell32 ole32 oleaut32 powrprof runtimeobject)
        if(MSVC)
            target_link_libraries(Buried_static INTERFACE legacy_stdio_definitions)
        endif()
    elseif(APPLE)
        target_link_libraries(Buried_static INTERFACE "-framework CoreFoundation" "-framework IOKit"
            "-framework Security" "-framework SystemConfiguration")
    else()
        target_link_libraries(Buried_static INTERFACE pthread dl m rt)
    endif()
    set(sdk_target Buried_static)
endif()
if(BUILD_BURIED_SHARED_LIBS)
    buried_import(Buried_shared SHARED "${shared_name}")
    if(WIN32)
        set_target_properties(Buried_shared PROPERTIES
            IMPORTED_IMPLIB "${cargo_target}/release/${import_name}"
            IMPORTED_IMPLIB_DEBUG "${cargo_target}/debug/${import_name}")
    endif()
    set(sdk_target Buried_shared)
endif()

function(buried_program name source library)
    add_executable(${name} "${source}")
    target_link_libraries(${name} PRIVATE ${library})
    set_target_properties(${name} PROPERTIES C_STANDARD 11 CXX_STANDARD 20)
    if(MSVC)
        target_compile_options(${name} PRIVATE /utf-8)
        if(library STREQUAL "Buried_static")
            # rustc's MSVC target links the release CRT even in a dev build.
            set_property(TARGET ${name} PROPERTY MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
        endif()
    endif()
    if(WIN32 AND library STREQUAL "Buried_shared")
        add_custom_command(TARGET ${name} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:Buried_shared>"
                    "$<TARGET_FILE_DIR:${name}>")
    endif()
endfunction()

if(BUILD_BURIED_TEST)
    buried_add_delivery_test()
    add_test(NAME RustTests COMMAND "${CARGO_EXECUTABLE}" test ${cargo_options})
    buried_program(abi_cpp tests/abi.cc ${sdk_target})
    add_test(NAME abi_cpp COMMAND abi_cpp "${CMAKE_CURRENT_BINARY_DIR}/data_cpp")
    foreach(kind IN ITEMS shared static)
        if(TARGET Buried_${kind})
            buried_program(abi_${kind} tests/abi.c Buried_${kind})
            add_test(NAME abi_${kind} COMMAND abi_${kind} "${CMAKE_CURRENT_BINARY_DIR}/data_${kind}")
        endif()
    endforeach()
endif()

if(BUILD_BURIED_EXAMPLES)
    foreach(example IN ITEMS 01_basic_usage 02_multithreaded_usage 03_performance_test
                             04_error_handling 05_priority_demo 06_dynamic_config_demo)
        buried_program(${example} "../examples/${example}.cc" ${sdk_target})
    endforeach()
endif()
