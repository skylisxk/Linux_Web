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

# 链接 pthread 库
target_link_libraries(server PRIVATE pthread)
