cmake_minimum_required(VERSION 3.16)
project(linux-keyboard-drivers LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(LK_STATIC_STDLIB "Statically link libstdc++ and libgcc for portable releases" OFF)
option(LK_STATIC_HIDAPI "Statically link libhidapi-hidraw.a if available" OFF)

add_library(LK::hidapi INTERFACE IMPORTED)

find_package(hidapi QUIET)
if(TARGET hidapi::hidapi)
    set_target_properties(LK::hidapi PROPERTIES INTERFACE_LINK_LIBRARIES hidapi::hidapi)
elseif(UNIX AND NOT APPLE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(HIDAPI REQUIRED IMPORTED_TARGET hidapi-hidraw)
    if(LK_STATIC_HIDAPI)
        find_library(HIDAPI_STATIC_LIB NAMES libhidapi-hidraw.a)
        if(HIDAPI_STATIC_LIB)
            pkg_check_modules(UDEV REQUIRED IMPORTED_TARGET libudev)
            set_target_properties(LK::hidapi PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "${HIDAPI_INCLUDE_DIRS}"
                INTERFACE_LINK_LIBRARIES "${HIDAPI_STATIC_LIB};PkgConfig::UDEV"
            )
        else()
            set_target_properties(LK::hidapi PROPERTIES INTERFACE_LINK_LIBRARIES PkgConfig::HIDAPI)
        endif()
    else()
        set_target_properties(LK::hidapi PROPERTIES INTERFACE_LINK_LIBRARIES PkgConfig::HIDAPI)
    endif()
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(HIDAPI REQUIRED IMPORTED_TARGET hidapi)
    set_target_properties(LK::hidapi PROPERTIES INTERFACE_LINK_LIBRARIES PkgConfig::HIDAPI)
endif()

# Automatically discover every driver subdirectory containing a CMakeLists.txt
file(GLOB DRIVER_DIRS LIST_DIRECTORIES true "${CMAKE_CURRENT_SOURCE_DIR}/*")
foreach(dir ${DRIVER_DIRS})
    if(IS_DIRECTORY "${dir}" AND EXISTS "${dir}/CMakeLists.txt")
        add_subdirectory("${dir}")
    endif()
endforeach()
