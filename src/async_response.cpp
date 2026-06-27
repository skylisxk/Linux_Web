/**
 * @file    async_response.cpp
 * @brief   异步响应队列实现
 *
 * 本文件实现了异步响应系统的两个核心类：
 *   - ResponseTask：封装单个待发送的 HTTP 响应
 *   - ResponseQueue：线程安全的响应队列，使用 eventfd 跨线程通知
 *
 * 此外定义了全局的 g_responseQueue 实例。
 *
 * 工作流程：
 *   工作线程（ThreadPool）          主线程（epoll 事件循环）
 *   ─────────────────────          ──────────────────────────
 *   1. 构造完整 HTTP 响应              5. epoll_wait 检测到 eventfd 可读
 *   2. g_responseQueue.enqueue()      6. g_responseQueue.process()
 *   3. write(eventfd, 1)              7. read(eventfd) 清空计数
 *   4. (epoll 被唤醒)                 8. swap 获取任务列表
 *                                      9. 遍历发送所有响应
 *
 * 线程安全设计：
 *   - enqueue() 加锁入队，解锁后写 eventfd
 *   - process() 加锁 swap 队列，解锁后遍历发送
 *   - 使用 swap 技巧：在锁内将队列交换到栈对象，锁外发送
 *     这样发送期间（可能较慢）不阻塞工作线程入队
 */

#include "async_response.h"
#include <sys/eventfd.h>
#include <unistd.h>
#include <cstring>
#include <sys/socket.h>
#include "utils.h"

/**
 * @brief 全局响应队列实例
 *
 * 在程序启动时构造，所有模块通过此全局实例进行通信。
 * 定义在此（cpp 文件）而非头文件中，避免多重定义链接错误。
 */
ResponseQueue g_responseQueue;

// ==================== ResponseTask 实现 ====================

/**
 * @brief 构造一个响应任务
 * @param fd   目标客户端文件描述符
 * @param data 完整的 HTTP 响应报文（使用 std::move 转移所有权，避免拷贝）
 */
ResponseTask::ResponseTask(int fd, std::string data){

    this->fd = fd;
    this->data = std::move(data);   // 移动语义：避免大字符串的深拷贝
}

/**
 * @brief 执行响应发送
 * @return true 发送成功，false 发送失败
 *
 * 调用 utils.h 中的 sendAll() 确保完整发送。
 * 发送失败时：
 *   1. 输出错误信息到 stderr
 *   2. close(fd) 关闭连接（::close 调用系统 API）
 *   3. 返回 false
 *
 * 注意：::close 使用全局命名空间限定，确保调用的是 POSIX close
 * 而非可能的同名成员函数。
 */
bool ResponseTask::send() const {

    // sendAll 来自 utils.h，循环发送直到全部数据发出或出错
    ssize_t ret = sendAll(fd, data.c_str(), data.size());
    if (ret < 0) {   // sendAll 返回 bool，ret==0 表示失败
            std::cerr << "发送响应失败 fd=" << fd << std::endl;
            ::close(fd);   // 发送失败，关闭连接
            return false;
    }

    return true;
}

// ==================== ResponseQueue 实现 ====================

/**
 * @brief 初始化 eventfd
 * @return 成功返回 eventfd 的文件描述符，失败返回 -1
 *
 * eventfd 是 Linux 特有的轻量级事件通知机制：
 *   - eventfd(0, flags) 创建一个初始值为 0 的 eventfd
 *   - EFD_NONBLOCK：read/write 操作非阻塞
 *   - EFD_SEMAPHORE：类似信号量行为，每次 read 消耗 1 个计数
 *     （而非清空全部计数）
 *
 * EFD_SEMAPHORE 的效果：
 *   如果工作线程连续 enqueue 了 5 个任务（write(eventfd) 5 次），
 *   主线程需要 read(eventfd) 5 次才能清空计数。
 *   每次 read 返回 1，但这里 process() 只 read 一次（清空全部剩余），
 *   因为 process 获取的是整个快照，发送全部任务。
 *
 * 返回值：调用者（main.cpp）需将此 fd 通过 epoll_ctl 加入 epoll 监听。
 */
int ResponseQueue::init(){

    /**
     * eventfd 参数：
     *   0：初始计数值
     *   EFD_NONBLOCK：非阻塞模式（read/write 不阻塞）
     *   EFD_SEMAPHORE：信号量模式（read 按单位消费，而非全部清零）
     *
     * 实际上 SEMAPHORE 模式在此场景并非必要，因为 process() 只 read 一次
     * 然后处理全部任务。使用 SEMAPHORE 是预防性设计。
     */
    event_fd = eventfd(0, EFD_NONBLOCK | EFD_SEMAPHORE);
    if (event_fd == -1) {
        std::cerr << "创建 eventfd 失败\n";
    }

    return event_fd;
}

/**
 * @brief 将响应任务加入队列并通知主线程
 * @param fd   目标客户端文件描述符
 * @param data 完整的 HTTP 响应报文
 *
 * 由工作线程调用。操作分两步：
 *   1. [加锁] 将任务入队（使用 emplace 原地构造 ResponseTask）
 *   2. [解锁] 向 eventfd 写入 1，唤醒阻塞在 epoll_wait 的主线程
 *
 * 步骤 2 在解锁后进行，因为 write(eventfd) 由内核保证原子性，
 * 不需要锁保护。如果步骤 2 失败（eventfd 满等情况），
 * 当前代码未处理（生产环境应添加错误处理）。
 */
void ResponseQueue::enqueue(int fd, const std::string& data){

    // 加锁后入队
    {
        std::lock_guard<std::mutex> lock(mtx);
        queue.emplace(fd, data);   // emplace 原地构造 ResponseTask(fd, data)
    }
    // 锁在此处释放

    /**
     * 向 eventfd 写入 1，唤醒 epoll
     *
     * eventfd 的写入操作：
     *   - 向内核维护的 64 位计数器加上写入的值
     *   - 如果计数器从 0 变为非 0，会触发 epoll 的 EPOLLIN 事件
     *   - 每次 write 增加计数，累积直到主线程 read 消费
     */
    uint64_t val = 1;
    write(event_fd, &val, sizeof(val));
}

/**
 * @brief 主线程处理所有排队的响应任务
 *
 * 由主线程在 epoll 检测到 eventfd 可读时调用。
 *
 * 处理流程：
 *   1. read(eventfd) 清空 eventfd 的计数器
 *      （防止下次 epoll_wait 立即再次触发）
 *   2. [加锁] swap 队列到本地栈对象
 *      （关键优化：简单的指针交换，O(1) 时间，极短的锁持有）
 *   3. [解锁] 遍历本地队列，逐个调用 task.send()
 *      （发送可能在锁外进行，不阻塞工作线程入队新任务）
 *
 * swap 技巧的优势：
 *   - 如果直接在锁内遍历+发送，发送期间其他线程无法入队
 *   - swap 只需交换两个 queue 对象的内部指针，极快
 *   - 发送期间工作线程可以正常 enqueue 到（现在为空的）成员 queue
 */
void ResponseQueue::process(){

    /**
     * 清空 eventfd 的计数
     *
     * read 会读取 eventfd 的当前计数值并清零（无 SEMAPHORE 模式时）。
     * 在 SEMAPHORE 模式下，read 消费 1 个单位（如果是 8 字节读取）。
     * 这里的 read 确保 epoll 不会因为未消费的计数而立即再次触发。
     */
    uint64_t dummy;
    read(event_fd, &dummy, sizeof(dummy));

    /**
     * swap 技巧：原子地获取所有待处理任务
     *
     * std::queue::swap 交换两个队列的内部容器指针，O(1) 复杂度。
     * 交换后：
     *   - tasks（栈上）包含所有之前的待发送任务
     *   - queue（成员）变为空，工作线程可以继续入队
     */
    std::queue<ResponseTask> tasks;
    {
        std::lock_guard<std::mutex> lock(mtx);
        tasks.swap(queue);
    }
    // 锁在此处释放

    // 遍历并发送所有任务（锁外操作，不阻塞生产者）
    while(!tasks.empty()){

        ResponseTask& task = tasks.front();
        // 调用任务自己的 send()，内部调用 sendAll
        task.send();

        tasks.pop();
    }
}