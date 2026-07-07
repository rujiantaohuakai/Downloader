#include "DownloadMeta.h"

#include "Utils.h"

#include <fstream>
#include <map>
#include <sstream>

namespace {

void setError(std::string* target, const std::string& message) {
    if (target != nullptr) {
        *target = message;
    }
}

std::map<std::string, std::string> readKeyValueFile(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input.is_open()) {
        throw std::runtime_error("无法打开 meta 文件: " + path.string());
    }

    std::map<std::string, std::string> values;
    std::string line;
    while (std::getline(input, line)) {
        line = Utils::trim(line);
        if (line.empty() || line[0] == '#') {
            continue;
        }

        const std::size_t equalPos = line.find('=');
        if (equalPos == std::string::npos) {
            continue;
        }
        const std::string key = Utils::trim(line.substr(0, equalPos));
        const std::string value = Utils::trim(line.substr(equalPos + 1));
        values[key] = value;
    }
    return values;
}

std::string requireValue(const std::map<std::string, std::string>& values,
                         const std::string& key) {
    const auto it = values.find(key);
    if (it == values.end()) {
        throw std::runtime_error("meta 缺少字段: " + key);
    }
    return it->second;
}

} // namespace

bool DownloadMeta::save(const std::filesystem::path& path,
                        const DownloadMetaData& data,
                        std::string* errorMessage) {
    try {
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path());
        }

        std::filesystem::path tmpPath = path;
        tmpPath += ".tmp";

        std::ofstream output(tmpPath, std::ios::trunc);
        if (!output.is_open()) {
            setError(errorMessage, "无法写入 meta 文件: " + tmpPath.string());
            return false;
        }

        // 断点续传 meta 设计：以 key=value 保存远端校验信息和每个块的进度，
        // 下次启动后先校验远端文件未变化，再只提交未完成的块。
        output << "url=" << data.url << '\n';
        output << "output_filename=" << data.outputFilename << '\n';
        output << "total_size=" << data.totalSize << '\n';
        output << "etag=" << data.etag << '\n';
        output << "last_modified=" << data.lastModified << '\n';
        output << "accept_ranges=" << Utils::boolToString(data.acceptRanges) << '\n';
        output << "chunk_count=" << data.chunks.size() << '\n';

        for (const DownloadChunkMeta& chunk : data.chunks) {
            const std::string prefix = "chunk_" + std::to_string(chunk.index) + "_";
            output << prefix << "start=" << chunk.start << '\n';
            output << prefix << "end=" << chunk.end << '\n';
            output << prefix << "downloaded=" << chunk.downloaded << '\n';
            output << prefix << "finished=" << Utils::boolToString(chunk.finished) << '\n';
        }

        output.close();
        if (!output) {
            setError(errorMessage, "写入 meta 文件失败: " + tmpPath.string());
            return false;
        }

        std::error_code ec;
        std::filesystem::rename(tmpPath, path, ec);
        if (ec) {
            std::filesystem::remove(path, ec);
            ec.clear();
            std::filesystem::rename(tmpPath, path, ec);
        }
        if (ec) {
            setError(errorMessage, "替换 meta 文件失败: " + ec.message());
            return false;
        }

        return true;
    } catch (const std::exception& ex) {
        setError(errorMessage, ex.what());
        return false;
    }
}

bool DownloadMeta::load(const std::filesystem::path& path,
                        DownloadMetaData& data,
                        std::string* errorMessage) {
    try {
        const std::map<std::string, std::string> values = readKeyValueFile(path);

        data = DownloadMetaData{};
        data.url = requireValue(values, "url");
        data.outputFilename = requireValue(values, "output_filename");
        data.totalSize = Utils::parseLongLong(requireValue(values, "total_size"), "total_size");
        data.etag = values.count("etag") == 0 ? "" : values.at("etag");
        data.lastModified = values.count("last_modified") == 0 ? "" : values.at("last_modified");
        data.acceptRanges = Utils::parseBool(requireValue(values, "accept_ranges"));
        data.chunkCount = static_cast<int>(
            Utils::parseLongLong(requireValue(values, "chunk_count"), "chunk_count"));

        if (data.chunkCount < 0) {
            throw std::runtime_error("meta chunk_count 不能为负数。");
        }

        data.chunks.clear();
        data.chunks.reserve(static_cast<std::size_t>(data.chunkCount));
        for (int index = 0; index < data.chunkCount; ++index) {
            const std::string prefix = "chunk_" + std::to_string(index) + "_";
            DownloadChunkMeta chunk;
            chunk.index = index;
            chunk.start = Utils::parseLongLong(requireValue(values, prefix + "start"),
                                               prefix + "start");
            chunk.end = Utils::parseLongLong(requireValue(values, prefix + "end"),
                                             prefix + "end");
            chunk.downloaded = Utils::parseLongLong(requireValue(values, prefix + "downloaded"),
                                                    prefix + "downloaded");
            chunk.finished = Utils::parseBool(requireValue(values, prefix + "finished"));
            data.chunks.push_back(chunk);
        }

        return true;
    } catch (const std::exception& ex) {
        setError(errorMessage, ex.what());
        return false;
    }
}
