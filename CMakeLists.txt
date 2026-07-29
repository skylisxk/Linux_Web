# CMake 最低版本要求
cmake_minimum_required(VERSION 3.10)

# 项目名称和 C++ 标准
project(mywebserver VERSION 1.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 头文件目录
include_directories(${PROJECT_SOURCE_DIR}/include)

# 收集所有源文件
file(GLOB SOURCES src/*.cpp)

# 生成可执行文件
add_executable(server ${SOURCES})

# 链接 pthread 和 OpenSSL 库
# 使用本地捆绑的 OpenSSL（头文件/库文件在 openssl/ 目录）
# 如果系统安装了 libssl-dev，可改用 find_package(OpenSSL REQUIRED)
set(OPENSSL_ROOT_DIR ${PROJECT_SOURCE_DIR}/openssl)
target_include_directories(server PRIVATE ${OPENSSL_ROOT_DIR}/include)
target_link_directories(server PRIVATE ${OPENSSL_ROOT_DIR}/lib)
target_link_libraries(server PRIVATE pthread ssl crypto)

# ===== Unit Tests（仅在 test/ 目录存在时构建）=====
if(EXISTS "${CMAKE_SOURCE_DIR}/test")
  file(GLOB TEST_SOURCES test/*.cpp)
  list(LENGTH TEST_SOURCES TEST_COUNT)
  if(TEST_COUNT GREATER 0)
    enable_testing()

    # 收集服务器源文件（排除 main.cpp，因为它有自己的 main 函数）
    file(GLOB TEST_SRCS src/*.cpp)
    list(REMOVE_ITEM TEST_SRCS "${CMAKE_SOURCE_DIR}/src/main.cpp")

    # 构建测试可执行文件
    add_executable(test_server ${TEST_SOURCES} ${TEST_SRCS})
    target_include_directories(test_server PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/test)
    target_include_directories(test_server PRIVATE ${OPENSSL_ROOT_DIR}/include)
    target_link_directories(test_server PRIVATE ${OPENSSL_ROOT_DIR}/lib)
    target_link_libraries(test_server PRIVATE pthread ssl crypto)
  endif()
endif()
