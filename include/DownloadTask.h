#pragma once

#include "DownloadMeta.h"
#include "FileDescriptor.h"
#include "HttpClient.h"
#include "thread_pool.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

enum class DownloadStatus {
    Waiting,
    Downloading,
    Paused,
    Completed,
    Failed,
    Canceled
};

std::string toString(DownloadStatus status);

struct DownloadChunk {
    int index = 0;
    long long start = 0;
    long long end = 0;
    std::atomic<long long> downloaded{0};
    std::atomic<bool> finished{false};

    DownloadChunk() = default;
    DownloadChunk(int chunkIndex, long long chunkStart, long long chunkEnd);
    DownloadChunk(const DownloadChunk& other);
    DownloadChunk& operator=(const DownloadChunk& other);

    long long size() const;
};

struct DownloadSnapshot {
    int id = 0;
    std::string filename;
    DownloadStatus status = DownloadStatus::Waiting;
    long long downloaded = 0;
    long long totalSize = -1;
    double progress = 0.0;
    double currentSpeed = 0.0;
    double averageSpeed = 0.0;
    long long etaSeconds = -1;
    std::string errorMessage;
};

class DownloadTask : public std::enable_shared_from_this<DownloadTask> {
public:
    DownloadTask(int id,
                 std::string url,
                 std::filesystem::path finalPath,
                 int defaultChunkCount);

    static std::shared_ptr<DownloadTask> fromMetaFile(int id,
                                                      const std::filesystem::path& metaPath,
                                                      int defaultChunkCount,
                                                      std::string* errorMessage);

    int id() const;
    std::string url() const;
    std::filesystem::path finalPath() const;
    DownloadStatus status() const;

    void start(ThreadPool& pool);
    void pause();
    bool resume(std::string* message = nullptr);
    void cancel();
    void poll();

    bool isActive() const;
    bool isTerminal() const;
    DownloadSnapshot snapshot() const;

private:
    void loadMetaData(const DownloadMetaData& meta, const std::filesystem::path& metaPath);
    void prepareForStart();
    void validateRemoteFile(const HttpResponse& headResponse) const;
    void initializeFreshTask(const HttpResponse& headResponse);
    void openPartFile();
    void submitChunkTasks(ThreadPool& pool);
    void downloadChunk(std::size_t chunkIndex);
    void writeDataAt(long long fileOffset,
                     const char* data,
                     std::size_t size,
                     DownloadChunk& chunk);
    void completeDownload();
    void saveMetaSnapshot() const;
    DownloadMetaData makeMetaSnapshot() const;
    long long downloadedBytesFromChunks() const;
    void markFailed(const std::string& message);
    void setStatus(DownloadStatus status);

    std::filesystem::path partPath() const;
    std::filesystem::path metaPath() const;

    int id_;
    std::string url_;
    std::filesystem::path finalPath_;
    int defaultChunkCount_;

    mutable std::mutex stateMutex_;
    mutable std::mutex metaFileMutex_;
    DownloadStatus status_;
    std::string errorMessage_;
    bool metaLoaded_;

    ParsedUrl parsedUrl_;
    long long totalSize_;
    bool acceptRanges_;
    std::string etag_;
    std::string lastModified_;
    std::string contentType_;
    std::vector<DownloadChunk> chunks_;
    FileDescriptor partFile_;
    std::vector<std::future<void>> futures_;

    std::atomic<bool> pauseFlag_;
    std::atomic<bool> cancelFlag_;
    std::atomic<bool> failedFlag_;
    std::atomic<long long> downloadedBytes_;

    std::chrono::steady_clock::time_point createdAt_;
    std::chrono::steady_clock::time_point startedAt_;
    mutable std::chrono::steady_clock::time_point lastSampleAt_;
    mutable long long lastSampleBytes_;
};
