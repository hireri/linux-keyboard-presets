cmake_minimum_required(VERSION 3.16)
project(lk-driver-bytetech_he LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(lk-driver-bytetech_he
    main.cpp
)
target_include_directories(lk-driver-bytetech_he PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../common)

if(TARGET LK::hidapi)
    target_link_libraries(lk-driver-bytetech_he PRIVATE LK::hidapi)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(HIDAPI REQUIRED IMPORTED_TARGET hidapi-hidraw)
    target_link_libraries(lk-driver-bytetech_he PRIVATE PkgConfig::HIDAPI)
endif()

if(LK_STATIC_STDLIB AND NOT MSVC AND NOT APPLE)
    target_link_options(lk-driver-bytetech_he PRIVATE -static-libgcc -static-libstdc++)
endif()
