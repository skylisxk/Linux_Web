#pragma once

#include <string>

//const int PORT = 8080;
const int BUFFER_SIZE = 4096;
extern std::string WEB_ROOT;

void setNonBlocking(int fd);

void sendError(int fd, int code, const std::string& message);

bool sendAll(int fd, const char* data, size_t len);