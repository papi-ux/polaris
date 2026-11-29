# common packaging

# common cpack options
set(CPACK_PACKAGE_NAME ${CMAKE_PROJECT_NAME})
set(CPACK_PACKAGE_VENDOR "SudoMaker")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(CPACK_PACKAGE_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(CPACK_PACKAGE_VERSION_PATCH ${PROJECT_VERSION_PATCH})
set(CPACK_PACKAGE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/cpack_artifacts)
set(CPACK_PACKAGE_CONTACT "https://www.sudomaker.com")
set(CPACK_PACKAGE_DESCRIPTION ${CMAKE_PROJECT_DESCRIPTION})
set(CPACK_PACKAGE_HOMEPAGE_URL ${CMAKE_PROJECT_HOMEPAGE_URL})
set(CPACK_RESOURCE_FILE_LICENSE ${PROJECT_SOURCE_DIR}/LICENSE)
set(CPACK_PACKAGE_ICON ${PROJECT_SOURCE_DIR}/polaris.png)
set(CPACK_PACKAGE_FILE_NAME "${CMAKE_PROJECT_NAME}")
set(CPACK_STRIP_FILES YES)

# The optional Polaris catalog currently targets the Linux host.
set(common_asset_exclusions PATTERN "web" EXCLUDE)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    list(APPEND common_asset_exclusions PATTERN "marketplace" EXCLUDE)
endif()
install(DIRECTORY "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/"
        DESTINATION "${POLARIS_ASSETS_DIR}"
        ${common_asset_exclusions})
# Keep the offline Marketplace bytes current in an existing development build as well.
file(GLOB marketplace_packages "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/marketplace/packages/*.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/marketplace/index.json"
        ${marketplace_packages}
        "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/catalog-library-summary.json")
# Preserve the export's content-addressed subdirectories when running without install.
file(COPY "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/"
        DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/assets" ${common_asset_exclusions})

# install built vite assets
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/assets/web"
        DESTINATION "${POLARIS_ASSETS_DIR}")

# platform specific packaging
if(WIN32)
    include(${CMAKE_MODULE_PATH}/packaging/windows.cmake)
elseif(UNIX)
    include(${CMAKE_MODULE_PATH}/packaging/unix.cmake)

    if(APPLE)
        include(${CMAKE_MODULE_PATH}/packaging/macos.cmake)
    else()
        include(${CMAKE_MODULE_PATH}/packaging/linux.cmake)
    endif()
endif()

include(CPack)
