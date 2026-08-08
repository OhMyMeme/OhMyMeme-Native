cmake_minimum_required(VERSION 3.25)

file(STRINGS "${CMAKE_SOURCE_DIR}/VERSION" OHMYMEME_PRODUCT_VERSION
     LIMIT_COUNT 1)
if(NOT OHMYMEME_PRODUCT_VERSION MATCHES
   "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)(-([0-9A-Za-z-]+(\\.[0-9A-Za-z-]+)*))?$")
    message(FATAL_ERROR "VERSION must contain one valid semantic version")
endif()
set(OHMYMEME_VERSION_MAJOR "${CMAKE_MATCH_1}")
set(OHMYMEME_VERSION_MINOR "${CMAKE_MATCH_2}")
set(OHMYMEME_VERSION_PATCH "${CMAKE_MATCH_3}")
set(OHMYMEME_VERSION_REVISION 0)
if(OHMYMEME_PRODUCT_VERSION MATCHES "-.*[.]([0-9]+)$")
    set(OHMYMEME_VERSION_REVISION "${CMAKE_MATCH_1}")
endif()

project(OhMyMemeNative
    VERSION
        "${OHMYMEME_VERSION_MAJOR}.${OHMYMEME_VERSION_MINOR}.${OHMYMEME_VERSION_PATCH}"
    LANGUAGES CXX
)

set(OHMYMEME_DISPLAY_NAME "OhMyMeme Native")
set(OHMYMEME_INTERNAL_NAME "OhMyMemeNative")
set(OHMYMEME_PUBLISHER "OhMyMeme")
set(OHMYMEME_INSTALLER_APP_ID
    "{B22C04BC-5301-45C1-9236-E509F3B92081}"
)
set(OHMYMEME_INNO_APP_ID
    "{{B22C04BC-5301-45C1-9236-E509F3B92081}"
)
set(OHMYMEME_UPDATE_PUBLISHER "" CACHE STRING
    "Exact Authenticode signer display name trusted for Native updates"
)
set(OHMYMEME_FILE_VERSION_COMMAS
    "${OHMYMEME_VERSION_MAJOR},${OHMYMEME_VERSION_MINOR},${OHMYMEME_VERSION_PATCH},${OHMYMEME_VERSION_REVISION}"
)
set(OHMYMEME_FILE_VERSION_DOTS
    "${OHMYMEME_VERSION_MAJOR}.${OHMYMEME_VERSION_MINOR}.${OHMYMEME_VERSION_PATCH}.${OHMYMEME_VERSION_REVISION}"
)
file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}/resources/icons/icon.ico"
     OHMYMEME_ICON_PATH)
file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}/resources/ohmymeme_native.manifest"
     OHMYMEME_MANIFEST_PATH)

file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated/ohmymeme")
file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/build/generated")
configure_file(
    "${CMAKE_SOURCE_DIR}/include/ohmymeme/product_metadata.h.in"
    "${CMAKE_BINARY_DIR}/generated/ohmymeme/product_metadata.h"
    @ONLY
)
configure_file(
    "${CMAKE_SOURCE_DIR}/src/app.rc.in"
    "${CMAKE_BINARY_DIR}/generated/app.rc"
    @ONLY
)
configure_file(
    "${CMAKE_SOURCE_DIR}/installer/ProductVersion.iss.in"
    "${CMAKE_SOURCE_DIR}/build/generated/ProductVersion.iss"
    @ONLY
)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /WX /permissive- /utf-8)
endif()

add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE third_party)

find_package(OpenSSL CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(WebP CONFIG REQUIRED)
find_package(liblzma CONFIG REQUIRED)
find_package(CURL CONFIG REQUIRED)
find_package(pugixml CONFIG REQUIRED)
find_package(minizip-ng CONFIG REQUIRED)

if(WIN32)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(OPENSSL_RUNTIME_DIR
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/debug/bin"
        )
    else()
        set(OPENSSL_RUNTIME_DIR
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/bin"
        )
    endif()
    file(GLOB OPENSSL_CRYPTO_RUNTIME
        CONFIGURE_DEPENDS
        "${OPENSSL_RUNTIME_DIR}/libcrypto-*.dll"
    )
    list(LENGTH OPENSSL_CRYPTO_RUNTIME OPENSSL_CRYPTO_RUNTIME_COUNT)
    if(NOT OPENSSL_CRYPTO_RUNTIME_COUNT EQUAL 1)
        message(FATAL_ERROR
            "Expected one OpenSSL crypto runtime in ${OPENSSL_RUNTIME_DIR}"
        )
    endif()
endif()

set(WEBVIEW2_SDK_ROOT
    "${CMAKE_SOURCE_DIR}/.deps/webview2-1.0.4129.50"
    CACHE PATH "Path to the hash-locked WebView2 SDK"
)

if(WIN32)
    set(WEBVIEW2_INCLUDE_DIR "${WEBVIEW2_SDK_ROOT}/build/native/include")
    set(WEBVIEW2_STATIC_LIBRARY
        "${WEBVIEW2_SDK_ROOT}/build/native/x64/WebView2LoaderStatic.lib"
    )
    if(NOT EXISTS "${WEBVIEW2_INCLUDE_DIR}/WebView2.h" OR
       NOT EXISTS "${WEBVIEW2_STATIC_LIBRARY}")
        message(FATAL_ERROR
            "WebView2 SDK is missing. Run tools/bootstrap_webview2.ps1."
        )
    endif()
    add_library(webview2_loader STATIC IMPORTED GLOBAL)
    set_target_properties(webview2_loader PROPERTIES
        IMPORTED_LOCATION "${WEBVIEW2_STATIC_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${WEBVIEW2_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES version
    )
endif()

add_library(ohmymeme_core
    src/adb_import.cpp
    src/application_api.cpp
    src/async_bridge.cpp
    src/bridge_dispatcher.cpp
    src/bridge_script.cpp
    src/clipboard_output.cpp
    src/data_api.cpp
    src/database.cpp
    src/diagnostic_log.cpp
    src/external_drag.cpp
    src/import_service.cpp
    src/input_api.cpp
    src/legacy_crypto.cpp
    src/manifest.cpp
    src/media_transform.cpp
    src/migration.cpp
    src/navigation_policy.cpp
    src/network_api.cpp
    src/platform_util.cpp
    src/qqnt_import.cpp
    src/runtime_paths.cpp
    src/settings_api.cpp
    src/shell_integration.cpp
    src/sync_service.cpp
    src/sync_transport.cpp
    src/thumbnail.cpp
    src/update_service.cpp
    src/window_api.cpp
    src/window_spec.cpp
    src/wechat_probe.cpp
)

target_include_directories(ohmymeme_core PUBLIC
    "${CMAKE_BINARY_DIR}/generated"
    include
)
target_link_libraries(ohmymeme_core PUBLIC
    nlohmann_json
    OpenSSL::Crypto
    WebP::webp
    liblzma::liblzma
    unofficial::sqlite3::sqlite3
    CURL::libcurl
    pugixml::pugixml
    MINIZIP::minizip-ng
)

if(WIN32)
    target_sources(ohmymeme_core PRIVATE src/loopback_http_server.cpp)
    target_link_libraries(ohmymeme_core PUBLIC
        advapi32 bcrypt crypt32 dwmapi ole32 shell32 uiautomationcore version windowscodecs winhttp
        wintrust ws2_32
    )

    add_executable(ohmymeme_native WIN32
        "${CMAKE_BINARY_DIR}/generated/app.rc"
        src/main.cpp
    )
    target_compile_definitions(ohmymeme_native PRIVATE UNICODE _UNICODE)
    target_link_options(ohmymeme_native PRIVATE "/MANIFEST:NO")
    target_link_libraries(ohmymeme_native PRIVATE
        ohmymeme_core
        webview2_loader
        ole32
        user32
    )
    add_custom_command(TARGET ohmymeme_native POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/resources/webui"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/webui"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/resources/adb-help.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/adb-help.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/LICENSE"
            "$<TARGET_FILE_DIR:ohmymeme_native>/LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
            "$<TARGET_FILE_DIR:ohmymeme_native>/THIRD_PARTY_NOTICES.md"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${WEBVIEW2_SDK_ROOT}/LICENSE.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/WebView2-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${WEBVIEW2_SDK_ROOT}/NOTICE.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/WebView2-NOTICE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/openssl/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/OpenSSL.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/sqlite3/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/SQLite.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/libwebp/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/libwebp.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/liblzma/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/liblzma.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/curl/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/curl.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/pugixml/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/pugixml.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/minizip-ng/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/minizip-ng.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/nlohmann-json/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/nlohmann-json.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/zlib/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/zlib.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/bzip2/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/bzip2.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/share/zstd/copyright"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/zstd.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${OPENSSL_CRYPTO_RUNTIME}"
            "$<TARGET_FILE_DIR:ohmymeme_native>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
            "$<TARGET_FILE_DIR:ohmymeme_native>"
    )
    add_custom_target(ohmymeme_webui_assets ALL
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/resources/webui"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/webui"
    )
    add_dependencies(ohmymeme_webui_assets ohmymeme_native)
endif()

if(WIN32)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        set(MEDIA_RUNTIME_DIR
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/debug/bin"
        )
    else()
        set(MEDIA_RUNTIME_DIR
            "${CMAKE_SOURCE_DIR}/vcpkg_installed/x64-windows/bin"
        )
    endif()
    configure_file("${MEDIA_RUNTIME_DIR}/libwebp.dll"
                   "${CMAKE_BINARY_DIR}/libwebp.dll" COPYONLY)
    configure_file("${MEDIA_RUNTIME_DIR}/libsharpyuv.dll"
                   "${CMAKE_BINARY_DIR}/libsharpyuv.dll" COPYONLY)
    configure_file("${MEDIA_RUNTIME_DIR}/liblzma.dll"
                   "${CMAKE_BINARY_DIR}/liblzma.dll" COPYONLY)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        configure_file("${MEDIA_RUNTIME_DIR}/libcurl-d.dll"
                       "${CMAKE_BINARY_DIR}/libcurl-d.dll" COPYONLY)
        configure_file("${MEDIA_RUNTIME_DIR}/zd.dll"
                       "${CMAKE_BINARY_DIR}/zd.dll" COPYONLY)
    else()
        configure_file("${MEDIA_RUNTIME_DIR}/libcurl.dll"
                       "${CMAKE_BINARY_DIR}/libcurl.dll" COPYONLY)
        configure_file("${MEDIA_RUNTIME_DIR}/z.dll"
                       "${CMAKE_BINARY_DIR}/z.dll" COPYONLY)
    endif()
    configure_file("${MEDIA_RUNTIME_DIR}/pugixml.dll"
                   "${CMAKE_BINARY_DIR}/pugixml.dll" COPYONLY)
    configure_file("${MEDIA_RUNTIME_DIR}/zstd.dll"
                   "${CMAKE_BINARY_DIR}/zstd.dll" COPYONLY)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        configure_file("${MEDIA_RUNTIME_DIR}/bz2d.dll"
                       "${CMAKE_BINARY_DIR}/bz2d.dll" COPYONLY)
    else()
        configure_file("${MEDIA_RUNTIME_DIR}/bz2.dll"
                       "${CMAKE_BINARY_DIR}/bz2.dll" COPYONLY)
    endif()
endif()

add_executable(product_metadata_test
    tests/product_metadata_test.cpp
)

target_include_directories(product_metadata_test PRIVATE
    "${CMAKE_BINARY_DIR}/generated"
    include
)

add_test(NAME product_metadata COMMAND product_metadata_test)

add_executable(bridge_dispatcher_test
    tests/bridge_dispatcher_test.cpp
)

target_link_libraries(bridge_dispatcher_test PRIVATE ohmymeme_core)

add_test(NAME bridge_dispatcher COMMAND bridge_dispatcher_test)

add_executable(async_bridge_test
    tests/async_bridge_test.cpp
)

target_link_libraries(async_bridge_test PRIVATE ohmymeme_core)

add_test(NAME async_bridge COMMAND async_bridge_test)

add_executable(bridge_script_test
    tests/bridge_script_test.cpp
)

target_link_libraries(bridge_script_test PRIVATE ohmymeme_core)

add_test(NAME bridge_script COMMAND bridge_script_test)

add_executable(window_spec_test
    tests/window_spec_test.cpp
)

target_link_libraries(window_spec_test PRIVATE ohmymeme_core)

add_test(NAME window_spec COMMAND window_spec_test)

add_executable(startup_api_test
    tests/startup_api_test.cpp
)

target_link_libraries(startup_api_test PRIVATE ohmymeme_core)

add_test(NAME startup_api COMMAND startup_api_test)

add_executable(window_api_test
    tests/window_api_test.cpp
)

target_link_libraries(window_api_test PRIVATE ohmymeme_core)

add_test(NAME window_api COMMAND window_api_test)

add_executable(settings_api_test
    tests/settings_api_test.cpp
)

target_compile_definitions(settings_api_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(settings_api_test PRIVATE ohmymeme_core)

add_test(NAME settings_api COMMAND settings_api_test)

add_executable(adb_import_test
    tests/adb_import_test.cpp
)

target_link_libraries(adb_import_test PRIVATE ohmymeme_core)

add_test(NAME adb_import COMMAND adb_import_test)

add_executable(legacy_crypto_test
    tests/legacy_crypto_test.cpp
)

target_link_libraries(legacy_crypto_test PRIVATE ohmymeme_core)

add_custom_command(TARGET legacy_crypto_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${OPENSSL_CRYPTO_RUNTIME}"
        "$<TARGET_FILE_DIR:legacy_crypto_test>"
)

add_test(NAME legacy_crypto COMMAND legacy_crypto_test)

add_executable(database_test
    tests/database_test.cpp
)

target_link_libraries(database_test PRIVATE ohmymeme_core)

add_custom_command(TARGET database_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:database_test>"
)

add_test(NAME database COMMAND database_test)

add_executable(database_performance_benchmark
    tests/database_performance_benchmark.cpp
)

target_link_libraries(database_performance_benchmark PRIVATE
    ohmymeme_core
    psapi
)

add_custom_command(TARGET database_performance_benchmark POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:database_performance_benchmark>"
)

add_executable(database_behavior_test
    tests/database_behavior_test.cpp
)

target_link_libraries(database_behavior_test PRIVATE ohmymeme_core)

add_custom_command(TARGET database_behavior_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:database_behavior_test>"
)

add_test(NAME database_behavior COMMAND database_behavior_test)

add_executable(manifest_test
    tests/manifest_test.cpp
)

target_compile_definitions(manifest_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(manifest_test PRIVATE ohmymeme_core)

add_custom_command(TARGET manifest_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:manifest_test>"
)

add_test(NAME manifest COMMAND manifest_test)

add_executable(migration_test
    tests/migration_test.cpp
)

target_compile_definitions(migration_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(migration_test PRIVATE ohmymeme_core)

add_custom_command(TARGET migration_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:migration_test>"
)

add_test(NAME migration COMMAND migration_test)

add_executable(navigation_policy_test
    tests/navigation_policy_test.cpp
)

target_link_libraries(navigation_policy_test PRIVATE ohmymeme_core)

add_test(NAME navigation_policy COMMAND navigation_policy_test)

add_executable(data_api_test
    tests/data_api_test.cpp
)

target_link_libraries(data_api_test PRIVATE ohmymeme_core)

add_custom_command(TARGET data_api_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:data_api_test>"
)

add_test(NAME data_api COMMAND data_api_test)

add_executable(collection_management_test
    tests/collection_management_test.cpp
)

target_link_libraries(collection_management_test PRIVATE ohmymeme_core)

add_custom_command(TARGET collection_management_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:collection_management_test>"
)

add_test(NAME collection_management COMMAND collection_management_test)

add_executable(import_service_test
    tests/import_service_test.cpp
)

target_compile_definitions(import_service_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(import_service_test PRIVATE ohmymeme_core)

add_custom_command(TARGET import_service_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:import_service_test>"
)

add_test(NAME import_service COMMAND import_service_test)

add_executable(input_api_test
    tests/input_api_test.cpp
)

target_compile_definitions(input_api_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(input_api_test PRIVATE ohmymeme_core)

add_custom_command(TARGET input_api_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:unofficial::sqlite3::sqlite3>"
        "$<TARGET_FILE_DIR:input_api_test>"
)

add_test(NAME input_api COMMAND input_api_test)

add_executable(clipboard_output_test
    tests/clipboard_output_test.cpp
)

target_compile_definitions(clipboard_output_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(clipboard_output_test PRIVATE ohmymeme_core)

add_test(NAME clipboard_output COMMAND clipboard_output_test)

add_executable(media_transform_test
    tests/media_transform_test.cpp
)

target_compile_definitions(media_transform_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(media_transform_test PRIVATE ohmymeme_core)

add_test(NAME media_transform COMMAND media_transform_test)

add_executable(external_drag_test
    tests/external_drag_test.cpp
)
target_link_libraries(external_drag_test PRIVATE ohmymeme_core)
add_test(NAME external_drag COMMAND external_drag_test)

add_executable(shell_integration_test
    tests/shell_integration_test.cpp
)
target_link_libraries(shell_integration_test PRIVATE ohmymeme_core)
add_test(NAME shell_integration COMMAND shell_integration_test)

add_executable(update_service_test
    tests/update_service_test.cpp
)
target_link_libraries(update_service_test PRIVATE ohmymeme_core)
add_test(NAME update_service COMMAND update_service_test)

add_executable(network_api_test
    tests/network_api_test.cpp
)
target_compile_definitions(network_api_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(network_api_test PRIVATE ohmymeme_core)
add_test(NAME network_api COMMAND network_api_test)

add_executable(sync_service_test
    tests/sync_service_test.cpp
)
target_compile_definitions(sync_service_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(sync_service_test PRIVATE ohmymeme_core)
add_test(NAME sync_service COMMAND sync_service_test)

add_executable(sync_transport_test
    tests/sync_transport_test.cpp
)
target_link_libraries(sync_transport_test PRIVATE ohmymeme_core)
add_test(NAME sync_transport COMMAND sync_transport_test)

add_executable(qqnt_import_test
    tests/qqnt_import_test.cpp
)
target_compile_definitions(qqnt_import_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(qqnt_import_test PRIVATE ohmymeme_core)
add_test(NAME qqnt_import COMMAND qqnt_import_test)

add_executable(wechat_probe_test
    tests/wechat_probe_test.cpp
)
target_link_libraries(wechat_probe_test PRIVATE ohmymeme_core)
add_test(NAME wechat_probe COMMAND wechat_probe_test)

add_executable(runtime_paths_test
    tests/runtime_paths_test.cpp
)

target_link_libraries(runtime_paths_test PRIVATE ohmymeme_core)
add_test(NAME runtime_paths COMMAND runtime_paths_test)

if(WIN32)
    add_executable(loopback_http_server_test
        tests/loopback_http_server_test.cpp
    )
    target_compile_definitions(loopback_http_server_test PRIVATE
        UNICODE
        _UNICODE
        TEST_WEBUI_ROOT=L"${CMAKE_SOURCE_DIR}/resources/webui"
        TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
    )
    target_link_libraries(loopback_http_server_test PRIVATE
        ohmymeme_core
        ws2_32
    )
    add_test(NAME loopback_http_server COMMAND loopback_http_server_test)
endif()
