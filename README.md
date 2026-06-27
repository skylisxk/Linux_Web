# Tiny Web Server

基于 **C++17** 实现的高性能静态 Web 服务器，采用 **Reactor + 线程池** 模型，支持 HTTP/1.1 和 WebSocket 协议。

---

## 架构

```
                    +-------------------------+
                    |      主线程 (Reactor)     |
                    |   - epoll_wait() 事件循环  |
                    |   - accept() 接受新连接    |
                    |   - HTTP 请求解析         |
                    |   - WebSocket 帧处理      |
                    |   - 定时器 tick() 清理超时 |
                    +------------+------------+
                                 |
               +-----------------+-----------------+
               |                                   |
    +----------v-----------+           +-----------v-----------+
    |  eventfd 通知机制     |           |     工作线程池          |
    |  (异步响应队列)       |           |  - 磁盘文件 I/O         |
    |  worker → main 唤醒  |           |  - mmap() 内存映射      |
    |                      |           |  - HTTP 响应构造        |
    +----------+-----------+           +-----------+-----------+
               |                                   |
               +--------- enqueueResponse() -------+
                                 |
                    +------------v------------+
                    |      Linux 内核          |
                    |   epoll / TCP 协议栈     |
                    +------------+------------+
                                 |
                    +------------v------------+
                    |     客户端 (浏览器等)     |
                    +-------------------------+
```

---

## 特性

| 类别 | 特性 | 说明 |
|------|------|------|
| **I/O 模型** | Epoll 多路复用 | 基于 Epoll 的事件驱动架构，单线程处理海量并发连接 |
| **并发模型** | Reactor + 线程池 | 主线程处理网络 I/O，工作线程异步执行磁盘 I/O |
| **HTTP 协议** | HTTP/1.1 Keep-Alive | 长连接复用，减少 TCP 三次握手开销 |
| **文件传输** | 零拷贝 (mmap) | mmap 映射文件到内存，减少内核态到用户态的数据拷贝 |
| **异步响应** | eventfd 通知队列 | 工作线程通过 eventfd 唤醒主线程发送响应 |
| **连接管理** | 小根堆定时器 | O(log n) 高效管理空闲连接自动超时断开 |
| **日志系统** | 异步日志 | 单例模式 + 专用写线程，不阻塞主事件循环 |
| **HTTP 方法** | GET / POST / HEAD | 支持表单数据和 JSON 请求体 |
| **断点续传** | Range 请求 | 支持 HTTP Range 头，实现部分内容传输 |
| **目录浏览** | 自动目录列表 | 无默认首页时自动生成目录浏览 HTML 页面 |
| **错误页面** | 自定义错误页 | 支持 403.html、404.html 等自定义错误页面 |
| **配置驱动** | config.ini | 端口、线程数、根目录等通过配置文件管理 |
| **WebSocket** | RFC 6455 | 支持 WebSocket 协议升级，默认 Echo 服务 |
| **优雅关闭** | SIGINT/SIGTERM | 捕获信号，等待现有连接处理完毕后安全退出 |

---

## 快速开始

### 环境要求

- **编译器**: GCC 7+ 或 Clang 5+（需支持 C++17）
- **CMake**: 3.10+
- **系统**: Linux（依赖 epoll、eventfd、mmap）

### 从源码编译

**方式一：CMake（推荐）**

```bash
cd linux_web
mkdir -p build && cd build
cmake ..
make -j$(nproc)
./server
```

**方式二：Make**

```bash
cd linux_web
make
./server
```

服务器启动后默认监听 `http://localhost:8080`。

### Docker 部署

```bash
# 构建并启动
docker-compose up -d

# 查看日志
docker-compose logs -f

# 停止服务
docker-compose down

# 重新构建
docker-compose up -d --build
```

或者使用 Make 快捷命令：

```bash
make docker-build   # 构建镜像
make docker-up      # 启动容器
make docker-down    # 停止容器
make docker-logs    # 查看日志
```

---

## 配置参考

配置文件 `config.ini` 使用 INI 格式（`key=value`）。支持 `#` 和 `;` 开头的注释行。

| 配置项 | 类型 | 默认值 | 说明 |
|--------|------|--------|------|
| `port` | int | `8080` | 服务器监听端口 |
| `threads` | int | `4` | 线程池工作线程数量 |
| `web_root` | string | `./resources` | 静态文件根目录 |
| `timeout` | int | `10` | 连接空闲超时（秒） |
| `poll_queueLength` | int | `1024` | `listen()` 的 backlog 队列长度 |
| `poll_waitTime` | int | `10` | `epoll_wait` 超时时间（毫秒） |
| `ws_enabled` | int | `1` | WebSocket 支持（0=关闭, 1=开启） |

**示例配置：**

```ini
port=8080
threads=8
web_root=./resources
timeout=15
poll_queueLength=2048
poll_waitTime=10
ws_enabled=1
```

---

## 使用示例

### HTTP 请求

```bash
# GET 请求 - 获取静态文件
curl http://localhost:8080/index.html

# GET 请求 - 目录浏览（无 index.html 时自动展示）
curl http://localhost:8080/testdir/

# HEAD 请求 - 仅获取响应头
curl -I http://localhost:8080/index.html

# POST 请求 - 提交数据（服务器回显 JSON）
curl -X POST -d "hello world" http://localhost:8080/api

# Range 请求 - 断点续传（获取前 100 字节）
curl -H "Range: bytes=0-99" http://localhost:8080/bigfile.bin

# 压力测试（使用 Apache Bench）
ab -n 10000 -c 100 http://localhost:8080/index.html
```

### WebSocket 连接

**浏览器控制台：**

```javascript
// 建立 WebSocket 连接
const ws = new WebSocket('ws://localhost:8080/');

ws.onopen = () => console.log('连接已建立');
ws.onmessage = (e) => console.log('收到回显:', e.data);
ws.onclose = () => console.log('连接已关闭');

// 发送消息，服务器会原样回显（Echo）
ws.send('Hello WebSocket!');
```

**命令行（使用 websocat）：**

```bash
# 安装: sudo apt install websocat
websocat ws://localhost:8080/
```

---

## API 端点

| 方法 | 路径 | 说明 |
|------|------|------|
| `GET` | `/{path}` | 返回静态文件内容或目录列表 |
| `GET` | `/` | 返回 `index.html`，或升级为 WebSocket 连接 |
| `POST` | `/{path}` | 回显请求体，返回 `{"status":"ok","url":"...","received":"..."}` |
| `HEAD` | `/{path}` | 与 GET 相同但仅返回响应头（无正文） |
| `GET` | `/favicon.ico` | 返回网站图标（存在则 200，不存在则 204） |
| `GET` | `Upgrade: websocket` | 升级为 WebSocket 连接，返回 101 |

### HTTP 状态码

| 状态码 | 场景 |
|--------|------|
| `200 OK` | 请求成功 |
| `204 No Content` | favicon.ico 不存在 |
| `206 Partial Content` | 成功的 Range 请求 |
| `400 Bad Request` | 请求格式错误或 Body 不完整 |
| `403 Forbidden` | 路径包含 `..` 目录遍历攻击 |
| `404 Not Found` | 请求的文件不存在 |
| `405 Method Not Allowed` | 不支持的 HTTP 方法 |
| `416 Range Not Satisfiable` | Range 请求范围无效 |
| `500 Internal Server Error` | 服务器内部错误 |

---

## 目录结构

```
linux_web/
├── include/               # 头文件
│   ├── async_response.h   #   异步响应队列（eventfd 通知机制）
│   ├── config.h           #   配置文件解析器
│   ├── http.h             #   HTTP 协议处理与连接状态机
│   ├── logger.h           #   异步日志单例
│   ├── tcp_server.h       #   TCP 服务器（Reactor 主循环）
│   ├── threadpool.h       #   固定大小线程池
│   ├── timer.h            #   小根堆连接超时管理器
│   ├── utils.h            #   工具函数（sendAll、sendError 等）
│   └── websocket.h        #   WebSocket 协议支持（RFC 6455）
├── src/                   # 源文件
│   ├── main.cpp           #   程序入口（初始化、信号处理）
│   ├── http.cpp           #   HTTP/WebSocket 协议实现（核心）
│   ├── tcp_server.cpp     #   epoll 事件循环实现
│   ├── config.cpp         #   配置文件加载实现
│   ├── threadpool.cpp     #   线程池实现
│   ├── timer.cpp          #   定时器实现
│   ├── logger.cpp         #   异步日志实现
│   ├── async_response.cpp #   响应队列实现
│   ├── utils.cpp          #   工具函数实现
│   └── websocket.cpp      #   WebSocket 帧解析/构建、SHA-1、Base64
├── test/                  # 单元测试（Google Test）
│   ├── test_config.cpp
│   ├── test_http_parse.cpp
│   ├── test_mime.cpp
│   ├── test_filepath.cpp
│   ├── test_directory_listing.cpp
│   └── test_timer.cpp
├── resources/             # 静态资源文件
│   ├── index.html         #   默认首页
│   ├── 404.html           #   自定义 404 页面
│   ├── 403.html           #   自定义 403 页面
│   └── ...
├── client/                # HTTP 测试客户端
├── config.ini             # 服务器配置文件
├── CMakeLists.txt         # CMake 构建定义
├── Makefile               # GNU Make 构建定义
├── Dockerfile             # Docker 多阶段构建文件
├── docker-compose.yml     # Docker Compose 编排文件
├── .dockerignore          # Docker 构建排除文件
└── README.md
```

---

## 运行单元测试

```bash
# 使用 Make
make test

# 或手动
cd build && cmake .. && make && ./test_server
```

测试覆盖：
- 配置文件解析（含多键值对负载测试）
- HTTP 请求行解析
- MIME 类型检测
- URL → 文件路径映射（含目录遍历防护）
- 目录列表 HTML 生成
- 定时器管理

---

## 性能特性

| 特性 | 实现方式 | 收益 |
|------|----------|------|
| **零拷贝** | `mmap()` 映射文件，`send()` 直接发送 | 消除 read() 系统调用，CPU 缓存友好 |
| **Epoll 边缘触发** | `epoll_wait()` 批量获取就绪事件 | O(1) 事件分发，不受连接数影响 |
| **线程池隔离** | 磁盘 I/O 在工作线程执行 | 主事件循环永不阻塞 |
| **异步日志** | 专用写线程 + 队列缓冲 | `LOG()` 调用仅加锁入队，延迟 <1μs |
| **连接复用** | Keep-Alive + 定时器管理 | 减少 50%+ 的 TCP 握手 |

**已知限制**：网络 I/O 为单线程模型，适合 1~10K 并发连接场景。如需更高并发可考虑多 Reactor 模式。

---

## HTTP 客户端

项目附带一个简单的 HTTP 测试客户端：

```bash
cd client
mkdir -p build && cd build
cmake .. && make
./client
# 输入请求路径，如：/index.html、/test.txt
# 输入 quit 退出
```

---

## 贡献指南

1. 遵循 **C++17** 标准，使用项目现有代码风格
2. 注释使用中文，代码标识符使用英文
3. 提交前运行 `make test` 确保所有单元测试通过
4. 新增功能请同步添加对应的单元测试
5. 关键协议实现（如 WebSocket）请参考 RFC 标准文档

---

## 参考

- [RFC 2616 - HTTP/1.1](https://tools.ietf.org/html/rfc2616)
- [RFC 6455 - The WebSocket Protocol](https://tools.ietf.org/html/rfc6455)
- [Linux epoll 手册](https://man7.org/linux/man-pages/man7/epoll.7.html)
- [mmap 手册](https://man7.org/linux/man-pages/man2/mmap.2.html)
