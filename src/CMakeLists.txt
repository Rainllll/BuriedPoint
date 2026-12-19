include_guard(GLOBAL)

include_directories(. third_party third_party/spdlog/include third_party/boost third_party/mbedtls/include)

# 平台特定的预处理器定义
if(WIN32)
    add_definitions(-D_WIN32_WINNT=0x0601)
    set(SPDLOG_WCHAR_FILENAMES ON CACHE BOOL "Use native Windows log paths")
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_definitions(-DBOOST_JSON_NO_LIB -DBOOST_LOCALE_NO_LIB)
add_subdirectory(third_party/spdlog)
add_subdirectory(third_party/mbedtls/library)

# Windows uses the system HTTP/TLS stack by default. Other platforms use libcurl.
option(BURIED_USE_CURL "Use libcurl instead of WinHTTP on Windows" OFF)
if(WIN32 AND NOT BURIED_USE_CURL)
    list(APPEND LIBS winhttp)
    set(HTTP_TRANSPORT report/http_win.cc)
else()
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(BURIED_CURL QUIET IMPORTED_TARGET libcurl>=7.32)
    endif()
    if(TARGET PkgConfig::BURIED_CURL)
        list(APPEND LIBS PkgConfig::BURIED_CURL)
    else()
        find_package(CURL 7.32 REQUIRED)
        list(APPEND LIBS CURL::libcurl)
    endif()
    set(HTTP_TRANSPORT report/http_curl.cc)
endif()

configure_file(${CMAKE_CURRENT_SOURCE_DIR}/buried_config.h.in ${CMAKE_CURRENT_SOURCE_DIR}/buried_config.h)

set(DB_SRCS third_party/sqlite/sqlite3.c database/database.cc)

set(BURIED_SRCS
    ${DB_SRCS}
    crypt/crypt.cc
    report/buried_report.cc
    report/http_report.cc
    ${HTTP_TRANSPORT}
    common/common_service.cc
    context/context.cc
    buried.cc
    buried_core.cc
)

set(MODULE_NAME "Buried")

message(STATUS "libs ${LIBS}")

if(BUILD_BURIED_STATIC_LIBS)
    add_library(${MODULE_NAME}_static STATIC ${BURIED_SRCS})
    target_include_directories(${MODULE_NAME}_static PUBLIC "${PROJECT_SOURCE_DIR}/include")
    target_compile_definitions(${MODULE_NAME}_static PUBLIC BURIED_STATIC)
    target_link_libraries(${MODULE_NAME}_static PRIVATE ${LIBS} spdlog mbedtls_static)
    
    # 添加C++17/20标准支持和filesystem库
    target_compile_features(${MODULE_NAME}_static PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "9.0")
        target_link_libraries(${MODULE_NAME}_static PRIVATE stdc++fs)
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "9.0")
        target_link_libraries(${MODULE_NAME}_static PRIVATE c++fs)
    endif()
endif()

if(BUILD_BURIED_SHARED_LIBS)
    add_library(${MODULE_NAME}_shared SHARED ${BURIED_SRCS})
    target_include_directories(${MODULE_NAME}_shared PUBLIC "${PROJECT_SOURCE_DIR}/include")
    target_link_libraries(${MODULE_NAME}_shared PRIVATE ${LIBS} spdlog mbedtls_static)
    
    # 定义导出宏
    target_compile_definitions(${MODULE_NAME}_shared PRIVATE BURIED_EXPORTS)
    
    # 添加C++17/20标准支持和filesystem库
    target_compile_features(${MODULE_NAME}_shared PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "9.0")
        target_link_libraries(${MODULE_NAME}_shared PRIVATE stdc++fs)
    elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS "9.0")
        target_link_libraries(${MODULE_NAME}_shared PRIVATE c++fs)
    endif()
endif()
