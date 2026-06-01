CXX = g++
CXXFLAGS = -std=c++17 -I./include -Wall
LDFLAGS = -lpthread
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

.PHONY: clean
