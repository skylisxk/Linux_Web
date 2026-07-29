# ============================================================
# Tiny Web Server - Dockerfile（多阶段构建）
# ============================================================
# 阶段 1：编译阶段 — 安装构建工具，编译项目
# 阶段 2：运行阶段 — 仅复制可执行文件和必要资源，镜像体积最小
# ============================================================

# --------------------- 编译阶段 ---------------------
FROM ubuntu:24.04 AS builder

# 安装构建依赖：g++ C++17 编译器、cmake、make
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
        g++ \
        cmake \
        make && \
    rm -rf /var/lib/apt/lists/*

# 设置工作目录
WORKDIR /app

# 复制所有源码和构建文件
COPY CMakeLists.txt Makefile config.ini ./
COPY include/ ./include/
COPY src/ ./src/
COPY openssl/ ./openssl/

# 使用 CMake 构建项目
RUN mkdir -p build && \
    cd build && \
    cmake -DCMAKE_BUILD_TYPE=Release .. && \
    make -j$(nproc)

# --------------------- 运行阶段 ---------------------
FROM ubuntu:24.04

# 仅安装 C++ 运行时库（无需编译器）
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
        libstdc++6 && \
    rm -rf /var/lib/apt/lists/*

# 创建非 root 用户运行服务（安全最佳实践）
RUN useradd -m -s /bin/bash webserver

WORKDIR /app

# 从编译阶段复制构建产物
COPY --from=builder /app/build/server /app/server

# 复制静态资源和默认配置
COPY resources/ /app/resources/
COPY config.ini /app/config.ini

# 复制 SSL 证书和私钥（HTTPS 所需）
COPY cert.pem key.pem /app/

# 修改文件所有者为非 root 用户
RUN chown -R webserver:webserver /app

# 切换到非 root 用户
USER webserver

# 暴露服务器端口（HTTP 8080，HTTPS 8443）
EXPOSE 8080 8443

# 启动服务器
CMD ["/app/server"]
