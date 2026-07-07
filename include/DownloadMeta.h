#pragma once

#include <filesystem>
#include <string>
#include <vector>

struct DownloadChunkMeta {
    int index = 0;
    long long start = 0;
    long long end = 0;
    long long downloaded = 0;
    bool finished = false;
};

struct DownloadMetaData {
    std::string url;
    std::string outputFilename;
    long long totalSize = -1;
    std::string etag;
    std::string lastModified;
    bool acceptRanges = false;
    int chunkCount = 0;
    std::vector<DownloadChunkMeta> chunks;
};

class DownloadMeta {
public:
    static bool save(const std::filesystem::path& path,
                     const DownloadMetaData& data,
                     std::string* errorMessage = nullptr);

    static bool load(const std::filesystem::path& path,
                     DownloadMetaData& data,
                     std::string* errorMessage = nullptr);
};
