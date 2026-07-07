#include "DownloadTask.h"

#include "UrlParser.h"
#include "Utils.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace {

std::string httpStatusMessage(const HttpResponse& response) {
    if (response.isRedirect()) {
        const std::string location = response.header("Location");
        if (!location.empty()) {
            return "服务器返回重定向，当前版本暂不支持自动重定向。Location: " + location;
        }
        return "服务器返回重定向，当前版本暂不支持自动重定向。";
    }
    if (response.statusCode == 404) {
        return "服务器返回 404 Not Found。";
    }
    if (response.statusCode == 416) {
        return "服务器返回 416 Range Not Satisfiable。";
    }
    if (response.statusCode >= 500) {
        return "服务器返回 " + std::to_string(response.statusCode) + " Server Error。";
    }
    return "HTTP 请求失败，状态码: " + std::to_string(response.statusCode) + " "
           + response.reason;
}

bool isDoneStatus(DownloadStatus status) {
    return status == DownloadStatus::Completed
           || status == DownloadStatus::Failed
           || status == DownloadStatus::Canceled;
}

} // namespace

std::string toString(DownloadStatus status) {
    switch (status) {
    case DownloadStatus::Waiting:
        return "Waiting";
    case DownloadStatus::Downloading:
        return "Downloading";
    case DownloadStatus::Paused:
        return "Paused";
    case DownloadStatus::Completed:
        return "Completed";
    case DownloadStatus::Failed:
        return "Failed";
    case DownloadStatus::Canceled:
        return "Canceled";
    }
    return "Unknown";
}

DownloadChunk::DownloadChunk(int chunkIndex, long long chunkStart, long long chunkEnd)
    : index(chunkIndex), start(chunkStart), end(chunkEnd) {}

DownloadChunk::DownloadChunk(const DownloadChunk& other)
    : index(other.index),
      start(other.start),
      end(other.end),
      downloaded(other.downloaded.load(std::memory_order_relaxed)),
      finished(other.finished.load(std::memory_order_relaxed)) {}

DownloadChunk& DownloadChunk::operator=(const DownloadChunk& other) {
    if (this != &other) {
        index = other.index;
        start = other.start;
        end = other.end;
        downloaded.store(other.downloaded.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
        finished.store(other.finished.load(std::memory_order_relaxed),
                       std::memory_order_relaxed);
    }
    return *this;
}

long long DownloadChunk::size() const {
    if (end < start) {
        return 0;
    }
    return end - start + 1;
}

DownloadTask::DownloadTask(int id,
                           std::string url,
                           std::filesystem::path finalPath,
                           int defaultChunkCount)
    : id_(id),
      url_(std::move(url)),
      finalPath_(std::move(finalPath)),
      defaultChunkCount_(std::max(1, defaultChunkCount)),
      status_(DownloadStatus::Waiting),
      metaLoaded_(false),
      totalSize_(-1),
      acceptRanges_(false),
      pauseFlag_(false),
      cancelFlag_(false),
      failedFlag_(false),
      downloadedBytes_(0),
      createdAt_(std::chrono::steady_clock::now()),
      startedAt_(createdAt_),
      lastSampleAt_(createdAt_),
      lastSampleBytes_(0) {}

std::shared_ptr<DownloadTask> DownloadTask::fromMetaFile(int id,
                                                         const std::filesystem::path& metaPath,
                                                         int defaultChunkCount,
                                                         std::string* errorMessage) {
    DownloadMetaData meta;
    if (!DownloadMeta::load(metaPath, meta, errorMessage)) {
        return nullptr;
    }

    std::filesystem::path outputPath(meta.outputFilename);
    if (!outputPath.is_absolute()) {
        outputPath = metaPath.parent_path() / outputPath;
    }

    auto task = std::make_shared<DownloadTask>(id, meta.url, outputPath, defaultChunkCount);
    task->loadMetaData(meta, metaPath);
    return task;
}

int DownloadTask::id() const {
    return id_;
}

std::string DownloadTask::url() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return url_;
}

std::filesystem::path DownloadTask::finalPath() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return finalPath_;
}

DownloadStatus DownloadTask::status() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return status_;
}

void DownloadTask::start(ThreadPool& pool) {
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (status_ != DownloadStatus::Waiting) {
            return;
        }
        status_ = DownloadStatus::Downloading;
        errorMessage_.clear();
        pauseFlag_.store(false);
        cancelFlag_.store(false);
        failedFlag_.store(false);
        futures_.clear();
        startedAt_ = std::chrono::steady_clock::now();
        lastSampleAt_ = startedAt_;
        lastSampleBytes_ = downloadedBytes_.load(std::memory_order_relaxed);
    }

    try {
        prepareForStart();

        if (pauseFlag_.load()) {
            setStatus(DownloadStatus::Paused);
            saveMetaSnapshot();
            return;
        }
        if (cancelFlag_.load()) {
            setStatus(DownloadStatus::Canceled);
            saveMetaSnapshot();
            return;
        }

        setStatus(DownloadStatus::Downloading);
        submitChunkTasks(pool);
    } catch (const std::exception& ex) {
        markFailed(ex.what());
        saveMetaSnapshot();
        partFile_.close();
    }
}

void DownloadTask::pause() {
    pauseFlag_.store(true);
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (status_ == DownloadStatus::Waiting || status_ == DownloadStatus::Downloading) {
            status_ = DownloadStatus::Paused;
        }
    }
    saveMetaSnapshot();
}

bool DownloadTask::resume(std::string* message) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (status_ == DownloadStatus::Completed) {
        if (message != nullptr) {
            *message = "Completed task cannot be resumed.";
        }
        return false;
    }
    if (status_ == DownloadStatus::Downloading) {
        if (message != nullptr) {
            *message = "Task is already downloading.";
        }
        return false;
    }
    if (!futures_.empty()) {
        if (message != nullptr) {
            *message = "Task is still stopping. Please resume it again in a moment.";
        }
        return false;
    }
    pauseFlag_.store(false);
    cancelFlag_.store(false);
    failedFlag_.store(false);
    errorMessage_.clear();
    status_ = DownloadStatus::Waiting;
    if (message != nullptr) {
        *message = "Task " + std::to_string(id_) + " resumed.";
    }
    return true;
}

void DownloadTask::cancel() {
    cancelFlag_.store(true);
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (status_ != DownloadStatus::Completed) {
            status_ = DownloadStatus::Canceled;
        }
    }
    saveMetaSnapshot();
}

void DownloadTask::poll() {
    std::vector<std::future<void>> readyFutures;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (futures_.empty()) {
            return;
        }

        for (auto& future : futures_) {
            if (future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                return;
            }
        }
        readyFutures.swap(futures_);
    }

    for (auto& future : readyFutures) {
        try {
            future.get();
        } catch (const std::exception& ex) {
            markFailed(ex.what());
        } catch (...) {
            markFailed("下载块出现未知异常。");
        }
    }

    if (failedFlag_.load()) {
        setStatus(DownloadStatus::Failed);
        saveMetaSnapshot();
        partFile_.close();
        return;
    }

    if (cancelFlag_.load()) {
        setStatus(DownloadStatus::Canceled);
        saveMetaSnapshot();
        partFile_.close();
        return;
    }

    if (pauseFlag_.load()) {
        setStatus(DownloadStatus::Paused);
        saveMetaSnapshot();
        partFile_.close();
        return;
    }

    const bool allChunksFinished = std::all_of(chunks_.begin(), chunks_.end(), [](const DownloadChunk& chunk) {
        return chunk.finished.load(std::memory_order_relaxed);
    });

    if (allChunksFinished) {
        completeDownload();
    } else {
        markFailed("下载未完成但所有块任务已退出。");
        saveMetaSnapshot();
        partFile_.close();
    }
}

bool DownloadTask::isActive() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return status_ == DownloadStatus::Downloading || !futures_.empty();
}

bool DownloadTask::isTerminal() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return isDoneStatus(status_);
}

DownloadSnapshot DownloadTask::snapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    const auto now = std::chrono::steady_clock::now();
    const long long downloaded = downloadedBytes_.load(std::memory_order_relaxed);

    const double sampleSeconds =
        std::chrono::duration<double>(now - lastSampleAt_).count();
    double currentSpeed = 0.0;
    if (sampleSeconds > 0.0 && status_ == DownloadStatus::Downloading) {
        currentSpeed = static_cast<double>(downloaded - lastSampleBytes_) / sampleSeconds;
    }
    lastSampleAt_ = now;
    lastSampleBytes_ = downloaded;

    const double elapsedSeconds =
        std::chrono::duration<double>(now - startedAt_).count();
    const double averageSpeed =
        elapsedSeconds > 0.0 ? static_cast<double>(downloaded) / elapsedSeconds : 0.0;

    double progress = 0.0;
    if (totalSize_ > 0) {
        progress = std::min(100.0,
                            static_cast<double>(downloaded) * 100.0
                                / static_cast<double>(totalSize_));
    } else if (status_ == DownloadStatus::Completed) {
        progress = 100.0;
    }

    long long eta = -1;
    if (totalSize_ > 0 && currentSpeed > 0.0 && downloaded < totalSize_) {
        eta = static_cast<long long>((totalSize_ - downloaded) / currentSpeed);
    }

    DownloadSnapshot snapshot;
    snapshot.id = id_;
    snapshot.filename = finalPath_.filename().string();
    snapshot.status = status_;
    snapshot.downloaded = downloaded;
    snapshot.totalSize = totalSize_;
    snapshot.progress = progress;
    snapshot.currentSpeed = currentSpeed;
    snapshot.averageSpeed = averageSpeed;
    snapshot.etaSeconds = eta;
    snapshot.errorMessage = errorMessage_;
    return snapshot;
}

void DownloadTask::loadMetaData(const DownloadMetaData& meta,
                                const std::filesystem::path& metaPathValue) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    url_ = meta.url;
    std::filesystem::path outputPath(meta.outputFilename);
    if (!outputPath.is_absolute()) {
        outputPath = metaPathValue.parent_path() / outputPath;
    }
    finalPath_ = outputPath;
    totalSize_ = meta.totalSize;
    acceptRanges_ = meta.acceptRanges;
    etag_ = meta.etag;
    lastModified_ = meta.lastModified;
    chunks_.clear();
    chunks_.reserve(meta.chunks.size());
    for (const DownloadChunkMeta& chunk : meta.chunks) {
        DownloadChunk item(chunk.index, chunk.start, chunk.end);
        item.downloaded.store(chunk.downloaded, std::memory_order_relaxed);
        item.finished.store(chunk.finished, std::memory_order_relaxed);
        chunks_.push_back(item);
    }
    downloadedBytes_.store(downloadedBytesFromChunks(), std::memory_order_relaxed);
    metaLoaded_ = true;
    status_ = DownloadStatus::Paused;
}

void DownloadTask::prepareForStart() {
    parsedUrl_ = UrlParser::parse(url_);
    HttpClient client;
    const HttpResponse headResponse = client.head(parsedUrl_);

    if (headResponse.statusCode != 200) {
        throw std::runtime_error(httpStatusMessage(headResponse));
    }

    bool resumedFromMeta = metaLoaded_;
    const bool hasExistingMeta = std::filesystem::exists(metaPath());
    if (!metaLoaded_ && hasExistingMeta) {
        DownloadMetaData meta;
        std::string error;
        if (!DownloadMeta::load(metaPath(), meta, &error)) {
            throw std::runtime_error("读取断点续传 meta 失败: " + error);
        }
        loadMetaData(meta, metaPath());
        resumedFromMeta = true;
    }

    if (metaLoaded_) {
        validateRemoteFile(headResponse);
    } else {
        initializeFreshTask(headResponse);
    }

    if (resumedFromMeta && !std::filesystem::exists(partPath())) {
        throw std::runtime_error("找到 meta 文件，但对应的 .part 文件不存在，无法续传。");
    }

    if (!acceptRanges_ && !chunks_.empty() && !chunks_[0].finished.load()) {
        chunks_[0].downloaded.store(0, std::memory_order_relaxed);
        downloadedBytes_.store(0, std::memory_order_relaxed);
    } else {
        downloadedBytes_.store(downloadedBytesFromChunks(), std::memory_order_relaxed);
    }

    openPartFile();
    saveMetaSnapshot();
}

void DownloadTask::validateRemoteFile(const HttpResponse& headResponse) const {
    const std::optional<long long> remoteSize = headResponse.contentLength();
    if (totalSize_ >= 0 && remoteSize.has_value() && totalSize_ != *remoteSize) {
        throw std::runtime_error("远程文件 Content-Length 已变化，请重新下载。");
    }

    const std::string remoteEtag = headResponse.header("ETag");
    if (!etag_.empty() && !remoteEtag.empty() && etag_ != remoteEtag) {
        throw std::runtime_error("远程文件 ETag 已变化，请重新下载。");
    }

    const std::string remoteLastModified = headResponse.header("Last-Modified");
    if (!lastModified_.empty()
        && !remoteLastModified.empty()
        && lastModified_ != remoteLastModified) {
        throw std::runtime_error("远程文件 Last-Modified 已变化，请重新下载。");
    }
}

void DownloadTask::initializeFreshTask(const HttpResponse& headResponse) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    const std::optional<long long> contentLength = headResponse.contentLength();
    totalSize_ = contentLength.value_or(-1);
    acceptRanges_ = headResponse.acceptRangesBytes() && totalSize_ > 0;
    etag_ = headResponse.header("ETag");
    lastModified_ = headResponse.header("Last-Modified");
    contentType_ = headResponse.header("Content-Type");

    chunks_.clear();
    if (acceptRanges_) {
        const int count = static_cast<int>(
            std::max<long long>(1, std::min<long long>(defaultChunkCount_, totalSize_)));
        const long long baseSize = totalSize_ / count;
        const long long remainder = totalSize_ % count;
        long long cursor = 0;

        // 分块切分逻辑：把 Content-Length 均匀拆成 count 个闭区间，
        // 前 remainder 个块多拿 1 字节，避免遗漏或重叠。
        for (int index = 0; index < count; ++index) {
            const long long currentSize = baseSize + (index < remainder ? 1 : 0);
            const long long start = cursor;
            const long long end = cursor + currentSize - 1;
            chunks_.emplace_back(index, start, end);
            cursor = end + 1;
        }
    } else {
        chunks_.emplace_back(0, 0, totalSize_ > 0 ? totalSize_ - 1 : -1);
    }

    downloadedBytes_.store(0, std::memory_order_relaxed);
    metaLoaded_ = true;
}

void DownloadTask::openPartFile() {
    if (finalPath_.has_parent_path()) {
        std::filesystem::create_directories(finalPath_.parent_path());
    }

    const std::string partFileName = partPath().string();
    const int fd = ::open(partFileName.c_str(), O_CREAT | O_RDWR, 0644);
    if (fd < 0) {
        throw std::runtime_error("无法打开临时文件: " + partPath().string()
                                 + ", " + std::strerror(errno));
    }

    partFile_ = FileDescriptor(fd);
    if (totalSize_ >= 0) {
        if (::ftruncate(partFile_.fd(), static_cast<off_t>(totalSize_)) != 0) {
            throw std::runtime_error("调整 .part 文件大小失败: " + std::string(std::strerror(errno)));
        }
    } else if (!acceptRanges_) {
        if (::ftruncate(partFile_.fd(), 0) != 0) {
            throw std::runtime_error("清空 .part 文件失败: " + std::string(std::strerror(errno)));
        }
    }
}

void DownloadTask::submitChunkTasks(ThreadPool& pool) {
    std::vector<std::size_t> pendingChunks;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        for (std::size_t index = 0; index < chunks_.size(); ++index) {
            if (!chunks_[index].finished.load(std::memory_order_relaxed)) {
                pendingChunks.push_back(index);
            }
        }
    }

    if (pendingChunks.empty()) {
        completeDownload();
        return;
    }

    auto self = shared_from_this();
    for (std::size_t chunkIndex : pendingChunks) {
        // 线程池任务提交：每个文件块都是一个独立任务，下载线程来自已有 ThreadPool。
        std::future<void> future = pool.enqueue([self, chunkIndex]() {
            self->downloadChunk(chunkIndex);
        });
        std::lock_guard<std::mutex> lock(stateMutex_);
        futures_.push_back(std::move(future));
    }
}

void DownloadTask::downloadChunk(std::size_t chunkIndex) {
    try {
        DownloadChunk& chunk = chunks_.at(chunkIndex);
        if (chunk.finished.load(std::memory_order_relaxed)) {
            return;
        }

        const long long expectedSize = chunk.size();
        long long alreadyDownloaded = chunk.downloaded.load(std::memory_order_relaxed);
        if (expectedSize > 0 && alreadyDownloaded >= expectedSize) {
            chunk.finished.store(true, std::memory_order_relaxed);
            return;
        }

        HttpClient client;
        const bool useRange = acceptRanges_ && chunk.end >= chunk.start;
        HttpResponse response;

        if (useRange) {
            const long long rangeStart = chunk.start + alreadyDownloaded;
            if (rangeStart > chunk.end) {
                chunk.finished.store(true, std::memory_order_relaxed);
                return;
            }

            // HTTP Range 请求：续传时从该块尚未完成的位置继续请求。
            response = client.getRange(parsedUrl_, rangeStart, chunk.end,
                [this, &chunk](const char* data, std::size_t size) {
                    if (pauseFlag_.load() || cancelFlag_.load()) {
                        return false;
                    }
                    const long long offset =
                        chunk.start + chunk.downloaded.load(std::memory_order_relaxed);
                    writeDataAt(offset, data, size, chunk);
                    return true;
                });
            if (response.statusCode == 416 && chunk.downloaded.load() >= expectedSize) {
                chunk.finished.store(true, std::memory_order_relaxed);
                return;
            }
            if (response.statusCode != 206) {
                throw std::runtime_error(httpStatusMessage(response));
            }
        } else {
            response = client.get(parsedUrl_,
                [this, &chunk](const char* data, std::size_t size) {
                    if (pauseFlag_.load() || cancelFlag_.load()) {
                        return false;
                    }
                    const long long offset =
                        chunk.start + chunk.downloaded.load(std::memory_order_relaxed);
                    writeDataAt(offset, data, size, chunk);
                    return true;
                });
            if (response.statusCode != 200) {
                throw std::runtime_error(httpStatusMessage(response));
            }
        }

        if (pauseFlag_.load() || cancelFlag_.load()) {
            return;
        }

        alreadyDownloaded = chunk.downloaded.load(std::memory_order_relaxed);
        if (expectedSize == 0 || totalSize_ < 0 || alreadyDownloaded >= expectedSize) {
            chunk.finished.store(true, std::memory_order_relaxed);
            saveMetaSnapshot();
            return;
        }

        throw std::runtime_error("下载块 " + std::to_string(chunk.index) + " 数据不完整。");
    } catch (const std::exception&) {
        failedFlag_.store(true);
        cancelFlag_.store(true);
        throw;
    }
}

void DownloadTask::writeDataAt(long long fileOffset,
                               const char* data,
                               std::size_t size,
                               DownloadChunk& chunk) {
    std::size_t written = 0;
    while (written < size) {
        // pwrite() 多线程写文件：指定绝对偏移写入，不修改共享文件指针，
        // 因此多个 chunk 可以安全写同一个 .part 文件的不同区间。
        const ssize_t rc = ::pwrite(partFile_.fd(),
                                    data + written,
                                    size - written,
                                    static_cast<off_t>(fileOffset + written));
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error("写入 .part 文件失败: " + std::string(std::strerror(errno)));
        }
        if (rc == 0) {
            throw std::runtime_error("写入 .part 文件失败: pwrite 返回 0。");
        }
        written += static_cast<std::size_t>(rc);
        chunk.downloaded.fetch_add(rc, std::memory_order_relaxed);
        downloadedBytes_.fetch_add(rc, std::memory_order_relaxed);
    }
}

void DownloadTask::completeDownload() {
    partFile_.close();

    std::error_code ec;
    std::filesystem::rename(partPath(), finalPath_, ec);
    if (ec) {
        std::filesystem::remove(finalPath_, ec);
        ec.clear();
        std::filesystem::rename(partPath(), finalPath_, ec);
    }
    if (ec) {
        markFailed("重命名 .part 文件失败: " + ec.message());
        saveMetaSnapshot();
        return;
    }

    std::filesystem::remove(metaPath(), ec);
    setStatus(DownloadStatus::Completed);
}

void DownloadTask::saveMetaSnapshot() const {
    std::lock_guard<std::mutex> fileLock(metaFileMutex_);
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (chunks_.empty() || status_ == DownloadStatus::Completed) {
            return;
        }
    }

    std::string ignoredError;
    DownloadMeta::save(metaPath(), makeMetaSnapshot(), &ignoredError);
}

DownloadMetaData DownloadTask::makeMetaSnapshot() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    DownloadMetaData meta;
    meta.url = url_;
    meta.outputFilename = finalPath_.filename().string();
    meta.totalSize = totalSize_;
    meta.etag = etag_;
    meta.lastModified = lastModified_;
    meta.acceptRanges = acceptRanges_;
    meta.chunkCount = static_cast<int>(chunks_.size());
    meta.chunks.reserve(chunks_.size());

    for (const DownloadChunk& chunk : chunks_) {
        DownloadChunkMeta item;
        item.index = chunk.index;
        item.start = chunk.start;
        item.end = chunk.end;
        item.downloaded = chunk.downloaded.load(std::memory_order_relaxed);
        item.finished = chunk.finished.load(std::memory_order_relaxed);
        meta.chunks.push_back(item);
    }
    return meta;
}

long long DownloadTask::downloadedBytesFromChunks() const {
    long long total = 0;
    for (const DownloadChunk& chunk : chunks_) {
        total += chunk.downloaded.load(std::memory_order_relaxed);
    }
    return total;
}

void DownloadTask::markFailed(const std::string& message) {
    failedFlag_.store(true);
    cancelFlag_.store(true);
    std::lock_guard<std::mutex> lock(stateMutex_);
    status_ = DownloadStatus::Failed;
    errorMessage_ = message;
}

void DownloadTask::setStatus(DownloadStatus status) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    status_ = status;
}

std::filesystem::path DownloadTask::partPath() const {
    std::filesystem::path path = finalPath_;
    path += ".part";
    return path;
}

std::filesystem::path DownloadTask::metaPath() const {
    std::filesystem::path path = finalPath_;
    path += ".meta";
    return path;
}
