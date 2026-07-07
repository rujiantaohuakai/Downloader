#pragma once

#include "DownloadTask.h"
#include "thread_pool.h"

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class DownloadManager {
public:
    DownloadManager(int maxConcurrentTasks = 2,
                    int defaultChunkCount = 4,
                    std::size_t poolThreads = 0,
                    std::filesystem::path downloadDirectory = "downloads");
    ~DownloadManager();

    DownloadManager(const DownloadManager&) = delete;
    DownloadManager& operator=(const DownloadManager&) = delete;

    int addTask(const std::string& url,
                const std::string& outputFilename,
                std::string* message);
    std::vector<DownloadSnapshot> listTasks() const;

    bool pauseTask(int taskId, std::string* message);
    bool resumeTask(int taskId, std::string* message);
    bool cancelTask(int taskId, std::string* message);
    bool removeTask(int taskId, std::string* message);

    void shutdown();
    static std::string helpText();

private:
    static std::size_t choosePoolThreads(int maxConcurrentTasks,
                                         int defaultChunkCount,
                                         std::size_t requestedThreads);

    void schedulerLoop();
    void scheduleWaitingTasks();
    void pollTasks();
    void scanMetaFiles();
    void scanMetaDirectory(const std::filesystem::path& directory,
                           std::map<std::string, bool>& seenMetaFiles);
    std::shared_ptr<DownloadTask> findTaskLocked(int taskId) const;

    int maxConcurrentTasks_;
    int defaultChunkCount_;
    std::filesystem::path downloadDirectory_;

    ThreadPool pool_;
    mutable std::mutex tasksMutex_;
    std::map<int, std::shared_ptr<DownloadTask>> tasks_;
    int nextTaskId_;

    std::atomic<bool> running_;
    std::thread schedulerThread_;
};
