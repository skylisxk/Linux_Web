CXX = g++
# 使用本地捆绑的 OpenSSL 头文件和库（openssl/ 目录）
# 如果系统安装了 libssl-dev，可改用 pkg-config: `pkg-config --cflags --libs openssl`
CXXFLAGS = -std=c++17 -I./include -I./openssl/include -Wall
LDFLAGS = -lpthread -L./openssl/lib -lssl -lcrypto
TARGET = server
SRCS = $(wildcard src/*.cpp)
OBJS = $(patsubst src/%.cpp, obj/%.o, $(SRCS))

$(shell mkdir -p obj)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

obj/%.o: src/%.cpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

clean:
	rm -f $(TARGET)
	rm -rf obj

# ---------- 单元测试 ----------
.PHONY: test
test:
	@echo "=== 使用 CMake 构建并运行单元测试 ==="
	@mkdir -p build
	cd build && cmake .. && make && ./test_server

# ---------- Docker 命令 ----------
.PHONY: docker-build docker-up docker-down docker-logs

docker-build:
	docker build -t tiny-web-server .

docker-up:
	docker compose up -d

docker-down:
	docker compose down

docker-logs:
	docker compose logs -f

.PHONY: clean test docker-build docker-up docker-down docker-logs
