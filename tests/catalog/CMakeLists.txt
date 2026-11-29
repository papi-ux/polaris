cmake_minimum_required(VERSION 3.20)
project(polaris_library_catalog_tests LANGUAGES CXX)

find_package(GTest REQUIRED)
find_package(OpenSSL REQUIRED)
find_path(JSON_INCLUDE nlohmann/json.hpp REQUIRED)

set(root "${CMAKE_CURRENT_SOURCE_DIR}/../..")
add_library(catalog_fixture_core STATIC
  "${root}/src/game_library_scanner.cpp"
  "${root}/src/epic_library.cpp"
  "${root}/src/game_artwork.cpp"
  "${root}/src/game_artwork_override.cpp")
target_compile_features(catalog_fixture_core PUBLIC cxx_std_23)
target_include_directories(catalog_fixture_core PUBLIC "${root}/src" "${JSON_INCLUDE}")
target_compile_definitions(catalog_fixture_core PUBLIC CATALOG_ASSETS="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/packages")
target_link_libraries(catalog_fixture_core PUBLIC OpenSSL::Crypto)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(CATALOG_GIO QUIET IMPORTED_TARGET gio-unix-2.0)
    if(CATALOG_GIO_FOUND)
      target_compile_definitions(catalog_fixture_core PUBLIC POLARIS_BUILD_GIO)
      target_link_libraries(catalog_fixture_core PUBLIC PkgConfig::CATALOG_GIO)
    endif()
  endif()
endif()
# Legacy parser vectors are compiled only for tests of previously saved data.
add_executable(catalog_tests test_library_catalog.cpp "${root}/src/game_library_scanner.cpp" "${root}/src/epic_library.cpp")
target_compile_definitions(catalog_tests PRIVATE POLARIS_TESTS)
target_link_libraries(catalog_tests PRIVATE catalog_fixture_core GTest::gtest_main)
# The standalone fixture can also exercise the host's linked image/ID implementation.
set(CATALOG_HOST_IDENTITY_LIBRARIES "" CACHE STRING "Host process_app_identity library or objects and their link dependencies")
add_executable(catalog_fixture catalog_fixture.cpp)
find_package(CURL REQUIRED)
target_link_libraries(catalog_fixture PRIVATE catalog_fixture_core CURL::libcurl)
if(CATALOG_HOST_IDENTITY_LIBRARIES)
  foreach(target catalog_fixture catalog_tests)
    target_compile_definitions(${target} PRIVATE CATALOG_HOST_IDENTITY=1)
    target_link_libraries(${target} PRIVATE ${CATALOG_HOST_IDENTITY_LIBRARIES})
  endforeach()
endif()

enable_testing()
add_test(NAME library_catalog COMMAND catalog_tests)

# Optional offline integration replay against a separately pinned private mirror.
add_executable(catalog_online_artwork_fixture online_artwork_fixture.cpp
  "${root}/src/game_artwork_manual.cpp" "${root}/src/game_artwork_provider.cpp")
target_compile_definitions(catalog_online_artwork_fixture PRIVATE POLARIS_CATALOG_SGDB_FIXTURE=1)
target_link_libraries(catalog_online_artwork_fixture PRIVATE catalog_fixture_core)
set(CATALOG_ARTWORK_TEST_REFERENCE "" CACHE FILEPATH "Private catalog mirror reference with an independently obtained index pin")
if(CATALOG_ARTWORK_TEST_REFERENCE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME catalog_online_artwork COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_online_artwork.py"
    $<TARGET_FILE:catalog_online_artwork_fixture> "${CATALOG_ARTWORK_TEST_REFERENCE}")
  add_test(NAME catalog_online_artwork_set COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_online_artwork_set.py"
    $<TARGET_FILE:catalog_online_artwork_fixture> "${CATALOG_ARTWORK_TEST_REFERENCE}")
  add_test(NAME catalog_online_artwork_review COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_online_artwork_review.py"
    $<TARGET_FILE:catalog_online_artwork_fixture> "${CATALOG_ARTWORK_TEST_REFERENCE}")
endif()

set(CATALOG_STEAM_FOLDERS_REFERENCE "" CACHE FILEPATH "Private API 4 Steam repository reference")
if(CATALOG_ARTWORK_TEST_REFERENCE AND CATALOG_STEAM_FOLDERS_REFERENCE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME catalog_steam_folders COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_steam_folders.py"
    $<TARGET_FILE:catalog_fixture> "${CATALOG_ARTWORK_TEST_REFERENCE}" "${CATALOG_STEAM_FOLDERS_REFERENCE}")
  add_test(NAME catalog_heroic_reviewed_platform COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_heroic_reviewed_platform.py"
    $<TARGET_FILE:catalog_fixture> "${CATALOG_STEAM_FOLDERS_REFERENCE}")
endif()

set(CATALOG_HEROIC_REFERENCE "" CACHE FILEPATH "Private API 5 Heroic repository reference")
set(CATALOG_HEROIC_PREVIOUS_REFERENCE "" CACHE FILEPATH "Previous seven-offer repository with the original MAME source")
if(CATALOG_HEROIC_PREVIOUS_REFERENCE AND CATALOG_HEROIC_REFERENCE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME catalog_heroic_stores COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_heroic_stores.py" $<TARGET_FILE:catalog_fixture>
    "${CATALOG_HEROIC_PREVIOUS_REFERENCE}" "${CATALOG_HEROIC_REFERENCE}")
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  if(CATALOG_GIO_FOUND)
    add_test(NAME catalog_local_game_sources COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/test_local_games.py" $<TARGET_FILE:catalog_fixture>)
    add_executable(catalog_activation_service shortcut_activation_service.cpp)
    target_link_libraries(catalog_activation_service PRIVATE PkgConfig::CATALOG_GIO)
    add_test(NAME catalog_shortcut_activation COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/test_shortcut_activation.py"
      $<TARGET_FILE:catalog_fixture> $<TARGET_FILE:catalog_activation_service>)
  endif()
  add_test(NAME catalog_community_repositories COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_community_repositories.py" $<TARGET_FILE:catalog_fixture> "${root}/src_assets/common/assets")
  foreach(mode IN ITEMS starters folder)
    add_test(NAME catalog_included_${mode} COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_CURRENT_SOURCE_DIR}/test_included_folders.py" $<TARGET_FILE:catalog_fixture>
      "${root}/src_assets/common/assets" ${mode})
  endforeach()
  add_test(NAME catalog_steam_account_art COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_steam_account_art.py" $<TARGET_FILE:catalog_fixture>)
  add_test(NAME catalog_native_source_art COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_native_source_art.py" $<TARGET_FILE:catalog_fixture>)
  add_test(NAME catalog_linux_game_sources COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/test_linux_sources.py" $<TARGET_FILE:catalog_fixture>)
endif()

# Saved-game artwork and metadata import uses the same registry, media writer and credits as the host.
add_executable(catalog_art_import_tests test_art_import.cpp test_libretro_art_import.cpp)
target_link_libraries(catalog_art_import_tests PRIVATE catalog_fixture_core GTest::gtest_main)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CATALOG_GIO_FOUND)
  target_sources(catalog_art_import_tests PRIVATE test_launchbox.cpp "${root}/src/library_catalog_launchbox.cpp")
endif()
add_test(NAME catalog_art_import COMMAND catalog_art_import_tests)

# Game Save Backups: package gates, saved decisions and fixed Ludusavi arguments. With
# LUDUSAVI_TEST_EXE set to a verified Ludusavi binary, the same suite also runs it end to end
# against disposable saves in the test's own temporary home. It never downloads save-location data;
# with LUDUSAVI_TEST_OFFLINE=1 in a sandbox without network it also checks that a download fails cleanly.
add_executable(catalog_save_backups_tests test_save_backups.cpp)
target_link_libraries(catalog_save_backups_tests PRIVATE catalog_fixture_core GTest::gtest_main)
add_test(NAME catalog_save_backups COMMAND catalog_save_backups_tests)
