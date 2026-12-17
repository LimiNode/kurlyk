cmake_minimum_required(VERSION 3.21)
project(kurlyk_flat_dependencies LANGUAGES CXX)

set(KURLYK_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH "Kurlyk source checkout")
set(KURLYK_TEST_ASIO_INCLUDE_DIR "" CACHE PATH "Parent-provided Asio include directory")
set(KURLYK_TEST_SWS_SOURCE_DIR "" CACHE PATH "Parent-provided Simple-WebSocket-Server source")
set(KURLYK_TEST_JSON_INCLUDE_DIR "" CACHE PATH "Parent-provided JSON include directory")
option(KURLYK_TEST_LOCAL_HTTP_PROVIDER "Resolve HTTP server through its local-source option" OFF)
option(KURLYK_TEST_INSTALLED "Consume installed Kurlyk instead of its source tree" OFF)

set(KURLYK_TEST_CURL_ROOT "" CACHE PATH "Windows x64 parent curl snapshot")
set(KURLYK_TEST_OPENSSL_ROOT "" CACHE PATH "Windows x64 parent OpenSSL snapshot")

if(KURLYK_TEST_CURL_ROOT)
    add_library(CURL::libcurl SHARED IMPORTED GLOBAL)
    set_target_properties(CURL::libcurl PROPERTIES
        IMPORTED_IMPLIB "${KURLYK_TEST_CURL_ROOT}/lib/libcurl.dll.a"
        IMPORTED_LOCATION "${KURLYK_TEST_CURL_ROOT}/bin/libcurl-x64.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${KURLYK_TEST_CURL_ROOT}/include")
else()
    find_package(CURL REQUIRED)
endif()
if(KURLYK_TEST_OPENSSL_ROOT)
    add_library(OpenSSL::SSL SHARED IMPORTED GLOBAL)
    add_library(OpenSSL::Crypto SHARED IMPORTED GLOBAL)
    set_target_properties(OpenSSL::SSL PROPERTIES
        IMPORTED_IMPLIB "${KURLYK_TEST_OPENSSL_ROOT}/lib/VC/x64/MD/libssl.lib"
        IMPORTED_LOCATION "${KURLYK_TEST_OPENSSL_ROOT}/bin/libssl-3-x64.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${KURLYK_TEST_OPENSSL_ROOT}/include")
    set_target_properties(OpenSSL::Crypto PROPERTIES
        IMPORTED_IMPLIB "${KURLYK_TEST_OPENSSL_ROOT}/lib/VC/x64/MD/libcrypto.lib"
        IMPORTED_LOCATION "${KURLYK_TEST_OPENSSL_ROOT}/bin/libcrypto-3-x64.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${KURLYK_TEST_OPENSSL_ROOT}/include")
else()
    find_package(OpenSSL REQUIRED)
endif()

add_library(parent_asio INTERFACE)
target_include_directories(parent_asio INTERFACE "${KURLYK_TEST_ASIO_INCLUDE_DIR}")
target_compile_definitions(parent_asio INTERFACE ASIO_STANDALONE)
add_library(asio::asio ALIAS parent_asio)
add_library(simple_ws_server INTERFACE)
target_include_directories(simple_ws_server INTERFACE "${KURLYK_TEST_SWS_SOURCE_DIR}")
target_link_libraries(simple_ws_server INTERFACE asio::asio OpenSSL::SSL OpenSSL::Crypto)

add_library(parent_json INTERFACE)
target_include_directories(parent_json INTERFACE "${KURLYK_TEST_JSON_INCLUDE_DIR}")
add_library(nlohmann_json::nlohmann_json ALIAS parent_json)

# Any dependency acquisition is a test failure, even with an available network.
include(FetchContent)
function(FetchContent_Populate)
    message(FATAL_ERROR "Flat dependency regression attempted FetchContent_Populate")
endfunction()
set(KURLYK_ALLOW_DOWNLOADS OFF CACHE BOOL "" FORCE)

if(NOT KURLYK_TEST_LOCAL_HTTP_PROVIDER AND KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR)
    add_library(simple_web_server INTERFACE)
    target_include_directories(simple_web_server INTERFACE
        "${KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR}")
    target_link_libraries(simple_web_server INTERFACE asio::asio OpenSSL::SSL OpenSSL::Crypto)
    # An existing target must win even over an invalid explicit source path.
    set(KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR "${CMAKE_CURRENT_BINARY_DIR}/absent")
endif()

if(KURLYK_TEST_INSTALLED)
    find_package(kurlyk 1.2 CONFIG REQUIRED)
    enable_testing()
    add_executable(flat_installed_consumer ../package/consumer/main.cpp)
    set_target_properties(flat_installed_consumer PROPERTIES OUTPUT_NAME flat_package_consumer)
    target_compile_definitions(flat_installed_consumer PRIVATE KURLYK_AUTO_INIT=0)
    target_link_libraries(flat_installed_consumer PRIVATE kurlyk::kurlyk)
    add_test(NAME flat_installed_consumer COMMAND flat_installed_consumer)
    add_executable(flat_cancellation ../../examples/cancel_http_requests.cpp)
    target_compile_features(flat_cancellation PRIVATE cxx_std_11)
    target_link_libraries(flat_cancellation PRIVATE kurlyk::kurlyk)
    add_test(NAME flat_cancellation COMMAND flat_cancellation)
    set_tests_properties(flat_cancellation PROPERTIES TIMEOUT 20)
    if(KURLYK_TEST_CURL_ROOT)
        include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/copy_runtime_dlls.cmake")
        copy_runtime_dlls(flat_installed_consumer)
        copy_runtime_dlls(flat_cancellation)
    endif()
    if(NOT KURLYK_TEST_LOCAL_HTTP_PROVIDER AND KURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR)
        add_executable(flat_installed_http ../integration/http_local_main.cpp)
        # Avoid Windows installer detection on the MinGW test executable.
        set_target_properties(flat_installed_http PROPERTIES OUTPUT_NAME flat_http_consumer)
        target_link_libraries(flat_installed_http PRIVATE kurlyk::kurlyk simple_web_server)
        if(KURLYK_TEST_CURL_ROOT)
            target_compile_definitions(flat_installed_http PRIVATE KURLYK_TEST_PROVE_PINNED_CURL=1)
            copy_runtime_dlls(flat_installed_http)
        endif()
        add_test(NAME flat_installed_http COMMAND flat_installed_http)
        add_test(NAME flat_installed_http_direct_connection COMMAND flat_installed_http direct-connection)
        set_tests_properties(flat_installed_http flat_installed_http_direct_connection PROPERTIES TIMEOUT 30)
    endif()
    include(../isolate_loopback_tests.cmake)
else()
    enable_testing()
    add_subdirectory("${KURLYK_SOURCE_DIR}/tests/integration" integration)
endif()
