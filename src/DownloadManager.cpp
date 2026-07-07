#include "DownloadManager.h"

#include "UrlParser.h"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <stdexcept>

DownloadManager::DownloadManager(int maxConcurrentTasks,
                                 int defaultChunkCount,
                                 std::size_t poolThreads,
                                 std::filesystem::path downloadDirectory)
    : maxConcurrentTasks_(std::max(1, maxConcurrentTasks)),
      defaultChunkCount_(std::max(1, defaultChunkCount)),
      downloadDirectory_(std::move(downloadDirectory)),
      pool_(choosePoolThreads(maxConcurrentTasks_, defaultChunkCount_, poolThreads)),
      nextTaskId_(1),
      running_(true) {
    std::filesystem::create_directories(downloadDirectory_);
    scanMetaFiles();
    schedulerThread_ = std::thread(&DownloadManager::schedulerLoop, this);
}

DownloadManager::~DownloadManager() {
    shutdown();
}

int DownloadManager::addTask(const std::string& url,
                             const std::string& outputFilename,
                             std::string* message) {
    ParsedUrl parsed = UrlParser::parse(url);
    std::filesystem::path outputPath = outputFilename.empty()
                                           ? std::filesystem::path(parsed.filename)
                                           : std::filesystem::path(outputFilename);
    if (!outputPath.is_absolute()) {
        outputPath = downloadDirectory_ / outputPath;
    }

    std::lock_guard<std::mutex> lock(tasksMutex_);
    const int taskId = nextTaskId_++;
    tasks_[taskId] = std::make_shared<DownloadTask>(taskId,
                                                    url,
                                                    outputPath,
                                                    defaultChunkCount_);
    if (message != nullptr) {
        *message = "Task " + std::to_string(taskId) + " added.";
    }
    return taskId;
}

std::vector<DownloadSnapshot> DownloadManager::listTasks() const {
    std::vector<std::shared_ptr<DownloadTask>> tasks;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        tasks.reserve(tasks_.size());
        for (const auto& pair : tasks_) {
            tasks.push_back(pair.second);
        }
    }

    std::vector<DownloadSnapshot> snapshots;
    snapshots.reserve(tasks.size());
    for (const auto& task : tasks) {
        snapshots.push_back(task->snapshot());
    }
    return snapshots;
}

bool DownloadManager::pauseTask(int taskId, std::string* message) {
    std::shared_ptr<DownloadTask> task;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        task = findTaskLocked(taskId);
    }
    if (!task) {
        if (message != nullptr) {
            *message = "Task not found.";
        }
        return false;
    }

    task->pause();
    if (message != nullptr) {
        *message = "Task " + std::to_string(taskId) + " paused.";
    }
    return true;
}

bool DownloadManager::resumeTask(int taskId, std::string* message) {
    std::shared_ptr<DownloadTask> task;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        task = findTaskLocked(taskId);
    }
    if (!task) {
        if (message != nullptr) {
            *message = "Task not found.";
        }
        return false;
    }

    return task->resume(message);
}

bool DownloadManager::cancelTask(int taskId, std::string* message) {
    std::shared_ptr<DownloadTask> task;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        task = findTaskLocked(taskId);
    }
    if (!task) {
        if (message != nullptr) {
            *message = "Task not found.";
        }
        return false;
    }

    task->cancel();
    if (message != nullptr) {
        *message = "Task " + std::to_string(taskId) + " canceled. .part and .meta are kept.";
    }
    return true;
}

bool DownloadManager::removeTask(int taskId, std::string* message) {
    std::shared_ptr<DownloadTask> task;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        auto it = tasks_.find(taskId);
        if (it == tasks_.end()) {
            if (message != nullptr) {
                *message = "Task not found.";
            }
            return false;
        }
        task = it->second;
        tasks_.erase(it);
    }

    if (task->isActive()) {
        task->cancel();
    }

    if (message != nullptr) {
        *message = "Task " + std::to_string(taskId)
                   + " removed from list. Partial files are kept.";
    }
    return true;
}

void DownloadManager::shutdown() {
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false)) {
        return;
    }

    std::vector<std::shared_ptr<DownloadTask>> tasks;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        for (const auto& pair : tasks_) {
            tasks.push_back(pair.second);
        }
    }

    for (const auto& task : tasks) {
        if (task->isActive() || task->status() == DownloadStatus::Waiting) {
            task->pause();
        }
    }

    if (schedulerThread_.joinable()) {
        schedulerThread_.join();
    }

    while (pool_.getTasksCount() > 0) {
        pollTasks();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    pollTasks();
    pool_.shutdown();
}

std::string DownloadManager::helpText() {
    return
        "Commands:\n"
        "  add <url> [output_filename]  Add an HTTP/HTTPS download task\n"
        "  list                         Show tasks, progress, speed and ETA\n"
        "  pause <task_id>              Pause a task and save .meta\n"
        "  resume <task_id>             Resume a paused/failed/canceled task\n"
        "  cancel <task_id>             Cancel a task, keeping .part and .meta\n"
        "  remove <task_id>             Remove a task from the list\n"
        "  help                         Show this help\n"
        "  quit                         Pause active tasks and exit\n";
}

std::size_t DownloadManager::choosePoolThreads(int maxConcurrentTasks,
                                               int defaultChunkCount,
                                               std::size_t requestedThreads) {
    if (requestedThreads > 0) {
        return requestedThreads;
    }
    return static_cast<std::size_t>(std::max(1, maxConcurrentTasks * defaultChunkCount));
}

void DownloadManager::schedulerLoop() {
    while (running_.load()) {
        pollTasks();
        scheduleWaitingTasks();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

void DownloadManager::scheduleWaitingTasks() {
    std::vector<std::shared_ptr<DownloadTask>> toStart;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        int activeCount = 0;
        for (const auto& pair : tasks_) {
            if (pair.second->isActive()) {
                ++activeCount;
            }
        }

        for (const auto& pair : tasks_) {
            if (activeCount >= maxConcurrentTasks_) {
                break;
            }
            if (pair.second->status() == DownloadStatus::Waiting) {
                toStart.push_back(pair.second);
                ++activeCount;
            }
        }
    }

    for (const auto& task : toStart) {
        task->start(pool_);
    }
}

void DownloadManager::pollTasks() {
    std::vector<std::shared_ptr<DownloadTask>> tasks;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        for (const auto& pair : tasks_) {
            tasks.push_back(pair.second);
        }
    }

    for (const auto& task : tasks) {
        task->poll();
    }
}

void DownloadManager::scanMetaFiles() {
    std::map<std::string, bool> seenMetaFiles;
    scanMetaDirectory(downloadDirectory_, seenMetaFiles);
    scanMetaDirectory(std::filesystem::current_path(), seenMetaFiles);
}

void DownloadManager::scanMetaDirectory(const std::filesystem::path& directory,
                                        std::map<std::string, bool>& seenMetaFiles) {
    std::error_code ec;
    if (!std::filesystem::exists(directory, ec) || !std::filesystem::is_directory(directory, ec)) {
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(directory, ec)) {
        if (ec) {
            return;
        }
        if (!entry.is_regular_file(ec) || entry.path().extension() != ".meta") {
            continue;
        }

        const std::string key = std::filesystem::absolute(entry.path(), ec).string();
        if (seenMetaFiles[key]) {
            continue;
        }
        seenMetaFiles[key] = true;

        std::string error;
        auto task = DownloadTask::fromMetaFile(nextTaskId_,
                                               entry.path(),
                                               defaultChunkCount_,
                                               &error);
        if (!task) {
            continue;
        }
        tasks_[nextTaskId_] = task;
        ++nextTaskId_;
    }
}

std::shared_ptr<DownloadTask> DownloadManager::findTaskLocked(int taskId) const {
    const auto it = tasks_.find(taskId);
    if (it == tasks_.end()) {
        return nullptr;
    }
    return it->second;
}
