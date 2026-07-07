cmake_minimum_required(VERSION 3.10.0)

project(CppDownloader VERSION 1.0.0 LANGUAGES CXX)

include(CMakePackageConfigHelpers)
find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ThreadPoolLib STATIC
    src/thread_pool.cpp
)

add_library(ThreadPool::ThreadPool ALIAS ThreadPoolLib)

set_target_properties(ThreadPoolLib
    PROPERTIES
        EXPORT_NAME ThreadPool
)

target_include_directories(ThreadPoolLib
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(ThreadPoolLib
    PUBLIC
        cxx_std_17
)

target_link_libraries(ThreadPoolLib
    PUBLIC
        Threads::Threads
)

add_executable(ThreadPool
    src/main.cpp
)

target_link_libraries(ThreadPool
    PRIVATE
        ThreadPoolLib
)

add_executable(ThreadPoolTest
    test/test_thread_pool.cpp
)

target_link_libraries(ThreadPoolTest
    PRIVATE
        ThreadPoolLib
)

if(UNIX)
    find_package(OpenSSL REQUIRED)

    add_executable(downloader
        src/downloader_main.cpp
        src/UrlParser.cpp
        src/HttpClient.cpp
        src/Connection.cpp
        src/DownloadTask.cpp
        src/DownloadManager.cpp
        src/DownloadMeta.cpp
        src/FileDescriptor.cpp
        src/Socket.cpp
        src/Utils.cpp
    )

    target_link_libraries(downloader
        PRIVATE
            ThreadPoolLib
            Threads::Threads
            OpenSSL::SSL
            OpenSSL::Crypto
    )

    target_compile_options(downloader
        PRIVATE
            -Wall
            -Wextra
            -pedantic
    )
else()
    message(STATUS "The downloader target uses POSIX sockets and is built on Unix/Linux only.")
endif()

if(MSVC)
    target_compile_options(ThreadPoolLib PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(ThreadPoolLib PRIVATE _CRT_SECURE_NO_WARNINGS)

    target_compile_options(ThreadPool PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(ThreadPool PRIVATE _CRT_SECURE_NO_WARNINGS)

    target_compile_options(ThreadPoolTest PRIVATE /W4 /permissive- /utf-8)
    target_compile_definitions(ThreadPoolTest PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

install(TARGETS ThreadPoolLib
    EXPORT ThreadPoolTargets
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin
    INCLUDES DESTINATION include
)

install(DIRECTORY include/
    DESTINATION include
)

install(EXPORT ThreadPoolTargets
    FILE ThreadPoolTargets.cmake
    NAMESPACE ThreadPool::
    DESTINATION lib/cmake/ThreadPool
)

configure_package_config_file(
    cmake/ThreadPoolConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/ThreadPoolConfig.cmake
    INSTALL_DESTINATION lib/cmake/ThreadPool
)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/ThreadPoolConfigVersion.cmake
    VERSION 2.1.0
    COMPATIBILITY SameMajorVersion
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/ThreadPoolConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/ThreadPoolConfigVersion.cmake
    DESTINATION lib/cmake/ThreadPool
)
