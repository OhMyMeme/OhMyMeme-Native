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

set(ONNXRUNTIME_ROOT
    "${CMAKE_SOURCE_DIR}/.deps/onnxruntime-1.26.0"
    CACHE PATH "Path to the hash-locked ONNX Runtime package"
)
set(ONNXRUNTIME_GENAI_ROOT
    "${CMAKE_SOURCE_DIR}/.deps/onnxruntime-genai-0.15.2"
    CACHE PATH "Path to the hash-locked ONNX Runtime GenAI package"
)
set(CUDA_RUNTIME_ROOT
    "${CMAKE_SOURCE_DIR}/.deps/cuda-runtime-12.8"
    CACHE PATH "Path to the hash-locked CUDA and cuDNN runtime"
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

    set(ONNXRUNTIME_INCLUDE_DIR "${ONNXRUNTIME_ROOT}/include")
    set(ONNXRUNTIME_IMPORT_LIBRARY
        "${ONNXRUNTIME_ROOT}/lib/onnxruntime.lib"
    )
    set(ONNXRUNTIME_RUNTIME "${ONNXRUNTIME_ROOT}/bin/onnxruntime.dll")
    set(ONNXRUNTIME_PROVIDERS_RUNTIME
        "${ONNXRUNTIME_ROOT}/bin/onnxruntime_providers_shared.dll"
    )
    set(ONNXRUNTIME_CUDA_PROVIDER_RUNTIME
        "${ONNXRUNTIME_ROOT}/bin/onnxruntime_providers_cuda.dll")
    if(NOT EXISTS "${ONNXRUNTIME_INCLUDE_DIR}/onnxruntime_cxx_api.h" OR
       NOT EXISTS "${ONNXRUNTIME_IMPORT_LIBRARY}" OR
       NOT EXISTS "${ONNXRUNTIME_RUNTIME}" OR
       NOT EXISTS "${ONNXRUNTIME_PROVIDERS_RUNTIME}" OR
       NOT EXISTS "${ONNXRUNTIME_CUDA_PROVIDER_RUNTIME}" OR
       NOT EXISTS "${ONNXRUNTIME_ROOT}/LICENSE" OR
       NOT EXISTS "${ONNXRUNTIME_ROOT}/ThirdPartyNotices.txt")
        message(FATAL_ERROR
            "ONNX Runtime is missing. Run tools/bootstrap_onnxruntime.ps1."
        )
    endif()
    add_library(onnxruntime SHARED IMPORTED GLOBAL)
    set_target_properties(onnxruntime PROPERTIES
        IMPORTED_IMPLIB "${ONNXRUNTIME_IMPORT_LIBRARY}"
        IMPORTED_LOCATION "${ONNXRUNTIME_RUNTIME}"
        INTERFACE_INCLUDE_DIRECTORIES "${ONNXRUNTIME_INCLUDE_DIR}"
    )
    configure_file("${ONNXRUNTIME_RUNTIME}"
                   "${CMAKE_BINARY_DIR}/onnxruntime.dll" COPYONLY)
    configure_file("${ONNXRUNTIME_PROVIDERS_RUNTIME}"
                   "${CMAKE_BINARY_DIR}/onnxruntime_providers_shared.dll"
                   COPYONLY)
    configure_file("${ONNXRUNTIME_CUDA_PROVIDER_RUNTIME}"
                   "${CMAKE_BINARY_DIR}/onnxruntime_providers_cuda.dll" COPYONLY)
    set(ONNXRUNTIME_GENAI_INCLUDE_DIR "${ONNXRUNTIME_GENAI_ROOT}/include")
    set(ONNXRUNTIME_GENAI_IMPORT_LIBRARY
        "${ONNXRUNTIME_GENAI_ROOT}/lib/onnxruntime-genai.lib")
    set(ONNXRUNTIME_GENAI_RUNTIME
        "${ONNXRUNTIME_GENAI_ROOT}/bin/onnxruntime-genai.dll")
    set(ONNXRUNTIME_GENAI_CUDA_RUNTIME
        "${ONNXRUNTIME_GENAI_ROOT}/bin/onnxruntime-genai-cuda.dll")
    if(NOT EXISTS "${ONNXRUNTIME_GENAI_INCLUDE_DIR}/ort_genai.h" OR
       NOT EXISTS "${ONNXRUNTIME_GENAI_IMPORT_LIBRARY}" OR
       NOT EXISTS "${ONNXRUNTIME_GENAI_RUNTIME}" OR
       NOT EXISTS "${ONNXRUNTIME_GENAI_CUDA_RUNTIME}" OR
       NOT EXISTS "${ONNXRUNTIME_GENAI_ROOT}/LICENSE" OR
       NOT EXISTS "${ONNXRUNTIME_GENAI_ROOT}/ThirdPartyNotices.txt")
        message(FATAL_ERROR
            "ONNX Runtime GenAI is missing. Run tools/bootstrap_onnxruntime_genai.ps1."
        )
    endif()
    add_library(onnxruntime_genai SHARED IMPORTED GLOBAL)
    set_target_properties(onnxruntime_genai PROPERTIES
        IMPORTED_IMPLIB "${ONNXRUNTIME_GENAI_IMPORT_LIBRARY}"
        IMPORTED_LOCATION "${ONNXRUNTIME_GENAI_RUNTIME}"
        INTERFACE_INCLUDE_DIRECTORIES "${ONNXRUNTIME_GENAI_INCLUDE_DIR}"
    )
    configure_file("${ONNXRUNTIME_GENAI_RUNTIME}"
                   "${CMAKE_BINARY_DIR}/onnxruntime-genai.dll" COPYONLY)
    configure_file("${ONNXRUNTIME_GENAI_CUDA_RUNTIME}"
                   "${CMAKE_BINARY_DIR}/onnxruntime-genai-cuda.dll" COPYONLY)
    set(CUDA_RUNTIME_DLLS
        cudart64_12.dll cublas64_12.dll cublasLt64_12.dll cufft64_11.dll
        cudnn64_9.dll cudnn_adv64_9.dll cudnn_cnn64_9.dll
        cudnn_engines_precompiled64_9.dll cudnn_engines_runtime_compiled64_9.dll
        cudnn_graph64_9.dll cudnn_heuristic64_9.dll cudnn_ops64_9.dll)
    foreach(CUDA_DLL IN LISTS CUDA_RUNTIME_DLLS)
        if(NOT EXISTS "${CUDA_RUNTIME_ROOT}/bin/${CUDA_DLL}")
            message(FATAL_ERROR "CUDA runtime is missing ${CUDA_DLL}. Run tools/bootstrap_cuda_runtime.ps1.")
        endif()
        configure_file("${CUDA_RUNTIME_ROOT}/bin/${CUDA_DLL}"
                       "${CMAKE_BINARY_DIR}/${CUDA_DLL}" COPYONLY)
    endforeach()
    set(CUDA_LICENSE_FILES
        nvidia_cuda_runtime_cu12-12.8.90-py3-none-win_amd64.whl.License.txt
        nvidia_cublas_cu12-12.8.5.5-py3-none-win_amd64.whl.License.txt
        nvidia_cufft_cu12-11.3.3.83-py3-none-win_amd64.whl.License.txt
        nvidia_cudnn_cu12-9.8.0.87-py3-none-win_amd64.whl.License.txt)
    foreach(CUDA_LICENSE IN LISTS CUDA_LICENSE_FILES)
        if(NOT EXISTS "${CUDA_RUNTIME_ROOT}/licenses/${CUDA_LICENSE}")
            message(FATAL_ERROR "CUDA license is missing ${CUDA_LICENSE}. Run tools/bootstrap_cuda_runtime.ps1.")
        endif()
    endforeach()
endif()

add_library(ohmymeme_core
    src/adb_import.cpp
    src/application_api.cpp
    src/async_bridge.cpp
    src/bridge_dispatcher.cpp
    src/bridge_script.cpp
    src/bge_m3_runtime.cpp
    src/clipboard_output.cpp
    src/data_api.cpp
    src/database.cpp
    src/diagnostic_log.cpp
    src/embedding_index.cpp
    src/embedding_runtime.cpp
    src/default_suggestion_dictionary.cpp
    src/suggestion_dictionary_update.cpp
    src/suggestion_diagnostics.cpp
    src/suggestion_build_scheduler.cpp
    src/suggestion_quality_gate.cpp
    src/meme_understanding_pipeline.cpp
    src/model_asset_registry.cpp
    src/multimodal_runtime.cpp
    src/external_drag.cpp
    src/import_service.cpp
    src/input_context.cpp
    src/input_api.cpp
    src/legacy_crypto.cpp
    src/manifest.cpp
    src/media_transform.cpp
    src/migration.cpp
    src/navigation_policy.cpp
    src/network_api.cpp
    src/platform_util.cpp
    src/qqnt_import.cpp
    src/recommendation_service.cpp
    src/runtime_paths.cpp
    src/settings_api.cpp
    src/shell_integration.cpp
    src/sync_service.cpp
    src/sync_transport.cpp
    src/suggestion_controller.cpp
    src/suggestion_activity_monitor.cpp
    src/suggestion_window.cpp
    src/suggestion_vocabulary.cpp
    src/text_observer.cpp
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
        advapi32 bcrypt crypt32 dwmapi dxgi ole32 onnxruntime psapi shell32 uiautomationcore version windowscodecs winhttp
        wintrust ws2_32 onnxruntime_genai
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
            "${CMAKE_SOURCE_DIR}/resources/models"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/models"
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
            "${ONNXRUNTIME_ROOT}/LICENSE"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/ONNX-Runtime-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ONNXRUNTIME_ROOT}/ThirdPartyNotices.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/ONNX-Runtime-ThirdPartyNotices.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ONNXRUNTIME_GENAI_ROOT}/LICENSE"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/ONNX-Runtime-GenAI-LICENSE.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ONNXRUNTIME_GENAI_ROOT}/ThirdPartyNotices.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/ONNX-Runtime-GenAI-ThirdPartyNotices.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CUDA_RUNTIME_ROOT}/licenses/nvidia_cuda_runtime_cu12-12.8.90-py3-none-win_amd64.whl.License.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/NVIDIA-CUDA-Runtime.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CUDA_RUNTIME_ROOT}/licenses/nvidia_cublas_cu12-12.8.5.5-py3-none-win_amd64.whl.License.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/NVIDIA-cuBLAS.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CUDA_RUNTIME_ROOT}/licenses/nvidia_cufft_cu12-11.3.3.83-py3-none-win_amd64.whl.License.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/NVIDIA-cuFFT.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CUDA_RUNTIME_ROOT}/licenses/nvidia_cudnn_cu12-9.8.0.87-py3-none-win_amd64.whl.License.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/NVIDIA-cuDNN.txt"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/resources/model-licenses/BGE-small-zh-v1.5.txt"
            "$<TARGET_FILE_DIR:ohmymeme_native>/resources/licenses/BGE-small-zh-v1.5.txt"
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
            "${ONNXRUNTIME_RUNTIME}"
            "$<TARGET_FILE_DIR:ohmymeme_native>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ONNXRUNTIME_PROVIDERS_RUNTIME}"
            "$<TARGET_FILE_DIR:ohmymeme_native>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ONNXRUNTIME_GENAI_RUNTIME}"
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

add_executable(suggestion_input_context_test
    tests/suggestion_input_context_test.cpp
)
target_link_libraries(suggestion_input_context_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_input_context COMMAND suggestion_input_context_test)

add_executable(suggestion_activity_monitor_test
    tests/suggestion_activity_monitor_test.cpp
)
target_link_libraries(suggestion_activity_monitor_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_activity_monitor COMMAND suggestion_activity_monitor_test)

add_executable(suggestion_diagnostics_test
    tests/suggestion_diagnostics_test.cpp
)
target_link_libraries(suggestion_diagnostics_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_diagnostics COMMAND suggestion_diagnostics_test)

add_executable(suggestion_text_observer_test
    tests/suggestion_text_observer_test.cpp
)
target_link_libraries(suggestion_text_observer_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_text_observer COMMAND suggestion_text_observer_test)

add_executable(suggestion_recommendation_test
    tests/suggestion_recommendation_test.cpp
)
target_link_libraries(suggestion_recommendation_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_recommendation COMMAND suggestion_recommendation_test)

add_executable(suggestion_window_test
    tests/suggestion_window_test.cpp
)
target_link_libraries(suggestion_window_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_window COMMAND suggestion_window_test)

add_executable(suggestion_controller_test
    tests/suggestion_controller_test.cpp
)
target_compile_definitions(suggestion_controller_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(suggestion_controller_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_controller COMMAND suggestion_controller_test)

add_executable(suggestion_vocabulary_test
    tests/suggestion_vocabulary_test.cpp
)
target_link_libraries(suggestion_vocabulary_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_vocabulary COMMAND suggestion_vocabulary_test)

add_executable(suggestion_settings_test
    tests/suggestion_settings_test.cpp
)
target_compile_definitions(suggestion_settings_test PRIVATE
    TEST_WEBUI_ROOT=L"${CMAKE_SOURCE_DIR}/resources/webui"
    TEST_SOURCE_ROOT=L"${CMAKE_SOURCE_DIR}/src"
)
target_link_libraries(suggestion_settings_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_settings COMMAND suggestion_settings_test)

add_executable(embedding_index_test
    tests/embedding_index_test.cpp
)
target_link_libraries(embedding_index_test PRIVATE ohmymeme_core)
add_test(NAME embedding_index COMMAND embedding_index_test)

add_executable(embedding_runtime_provider_test
    tests/embedding_runtime_provider_test.cpp
)
target_link_libraries(embedding_runtime_provider_test PRIVATE ohmymeme_core)
add_test(NAME embedding_runtime_provider COMMAND embedding_runtime_provider_test)

add_executable(meme_understanding_pipeline_test
    tests/meme_understanding_pipeline_test.cpp
)
target_link_libraries(meme_understanding_pipeline_test PRIVATE ohmymeme_core)
target_compile_definitions(meme_understanding_pipeline_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
add_test(NAME meme_understanding_pipeline COMMAND meme_understanding_pipeline_test)

add_executable(multimodal_runtime_test
    tests/multimodal_runtime_test.cpp
)
target_compile_definitions(multimodal_runtime_test PRIVATE
    TEST_FIXTURE_ROOT=L"${CMAKE_SOURCE_DIR}/contracts/fixtures/python-oracle"
)
target_link_libraries(multimodal_runtime_test PRIVATE ohmymeme_core)
add_test(NAME multimodal_runtime COMMAND multimodal_runtime_test)

add_executable(bge_m3_runtime_test
    tests/bge_m3_runtime_test.cpp
)
target_link_libraries(bge_m3_runtime_test PRIVATE ohmymeme_core)
add_test(NAME bge_m3_runtime COMMAND bge_m3_runtime_test)

add_executable(model_asset_registry_test
    tests/model_asset_registry_test.cpp
)
target_compile_definitions(model_asset_registry_test PRIVATE
    TEST_MODEL_RESOURCE_ROOT=L"${CMAKE_SOURCE_DIR}/resources/models"
)
target_link_libraries(model_asset_registry_test PRIVATE ohmymeme_core)
add_test(NAME model_asset_registry COMMAND model_asset_registry_test)

add_executable(suggestion_dictionary_update_test
    tests/suggestion_dictionary_update_test.cpp
)
target_link_libraries(suggestion_dictionary_update_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_dictionary_update COMMAND suggestion_dictionary_update_test)

add_executable(suggestion_build_scheduler_test
    tests/suggestion_build_scheduler_test.cpp
)
target_link_libraries(suggestion_build_scheduler_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_build_scheduler COMMAND suggestion_build_scheduler_test)

add_executable(suggestion_quality_gate_test
    tests/suggestion_quality_gate_test.cpp
)
target_link_libraries(suggestion_quality_gate_test PRIVATE ohmymeme_core)
add_test(NAME suggestion_quality_gate COMMAND suggestion_quality_gate_test)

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
