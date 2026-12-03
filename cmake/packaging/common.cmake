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

# install common assets
install(DIRECTORY "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/"
        DESTINATION "${POLARIS_ASSETS_DIR}"
        PATTERN "web" EXCLUDE)
# copy assets to build directory, for running without install
file(GLOB_RECURSE ALL_ASSETS
        RELATIVE "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/" "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/*")
list(FILTER ALL_ASSETS EXCLUDE REGEX "^web/.*$")  # Filter out the web directory
foreach(asset ${ALL_ASSETS})  # Copy assets to build directory, excluding the web directory
    file(COPY "${POLARIS_SOURCE_ASSETS_DIR}/common/assets/${asset}"
            DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/assets")
endforeach()

# install built vite assets
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/assets/web"
        DESTINATION "${POLARIS_ASSETS_DIR}")

# THIRD-PARTY-NOTICES names the third-party material in the launcher art every package installs.
# Each Linux format keeps such notices in its own place: /usr/share/licenses/polaris for the RPM
# (marked %license) and for Arch and SteamOS, /usr/share/doc/polaris for the DEB. One build feeds
# every format, so Linux installs both.
set(POLARIS_THIRD_PARTY_NOTICES "${CMAKE_SOURCE_DIR}/THIRD-PARTY-NOTICES")
if(WIN32)
    install(FILES "${POLARIS_THIRD_PARTY_NOTICES}" DESTINATION "." COMPONENT application)
elseif(APPLE)
    install(FILES "${POLARIS_THIRD_PARTY_NOTICES}" DESTINATION "${POLARIS_ASSETS_DIR}")
else()
    install(FILES "${POLARIS_THIRD_PARTY_NOTICES}" DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/licenses/polaris")
    install(FILES "${POLARIS_THIRD_PARTY_NOTICES}" DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/doc/polaris")
endif()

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
