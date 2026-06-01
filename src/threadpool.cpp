#include <iostream>
#include "threadpool.h"

ThreadPool::ThreadPool(size_t s_threads){

    for(size_t i = 0; i < s_threads; i++){

        workers.emplace_back(&ThreadPool::workerLoop, this);
        std::cout << "线程 " << workers.size() << " 已创建" << std::endl;

    }

    std::cout << "线程池初始化完成，共 " << workers.size() << " 个线程" << std::endl;

}

ThreadPool::~ThreadPool(){

    {
        std::lock_guard<std::mutex> lock(mtx);
        stop = true;
    }

    cv.notify_all();

    for(std::thread& worker : workers){

        if(worker.joinable()){
            
            worker.join();
        }
    }
}

void ThreadPool::submit(std::function<void()> task){

    // 添加任务
    {
        std::lock_guard<std::mutex> lock(mtx);
        tasks.push(std::move(task));
    }
    std::cout << "任务已入队，队列大小=" << tasks.size() << std::endl;

    cv.notify_one();

    std::cout << "已发送通知" << std::endl;

}

void ThreadPool::workerLoop() {

    //std::cerr << "[POOL] 工作线程 " << std::this_thread::get_id() << " 启动" << std::endl;

    while (1) {

        std::function<void()> task;

        {
            std::unique_lock<std::mutex> lock(mtx);

            //std::cerr << "[POOL] 线程 " << std::this_thread::get_id() << " 等待任务..." << std::endl;

            cv.wait(lock, [this]() { return !tasks.empty() || stop; });

            //std::cerr << "[POOL] 线程 " << std::this_thread::get_id() << " 被唤醒" << std::endl;

            if (stop && tasks.empty()) {
                //std::cerr << "[POOL] 线程 " << std::this_thread::get_id() << " 退出" << std::endl;
                return;
            }

            task = std::move(tasks.front());
            tasks.pop();
        }

        //std::cerr << "[POOL] 线程 " << std::this_thread::get_id() << " 执行任务" << std::endl;
        
        task();
    }
}