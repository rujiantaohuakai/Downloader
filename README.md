# HTTP 多线程下载器

## 项目简介

基于 C++17 实现 HTTP 多线程文件下载器，使用自定义线程池调度分块下载任务，支持 HTTP Range 请求、断点续传、暂停继续、任务队列和实时速度统计。项目通过 pwrite 实现多线程安全随机写文件，并使用原子变量和互斥锁维护任务状态与进度信息。

本项目是在已有纯 C++ `ThreadPool` 项目基础上扩展的第一版命令行下载器。第一版只支持 `http://` 直链文件下载，暂不支持 `https://`。

如果输入 HTTPS URL，程序会提示：

```text
当前版本暂不支持 HTTPS，请使用 HTTP URL，HTTPS 将在第二版中通过 OpenSSL 实现。
```

## 功能列表

- HTTP URL 解析：支持 `http://host/path/file` 和 `http://host:port/path/file`
- HTTP HEAD 请求：获取 `Content-Length`、`Accept-Ranges`、`ETag`、`Last-Modified`、`Content-Type`
- HTTP GET 请求和 HTTP Range GET 请求
- 基于 `Accept-Ranges: bytes` 和 `Content-Length` 的多线程分块下载
- 服务器不支持 Range 时降级为单线程下载
- `.part` 临时文件和 `.meta` 元数据文件
- 支持断点续传、暂停、继续、取消
- 下载任务列表、任务队列、最大同时下载任务数控制
- 每个任务默认 4 个分块，默认最大同时下载任务数为 2
- 显示进度、当前速度、平均速度和 ETA

## 架构设计

```text
include/
├── thread_pool.h        已有线程池
├── UrlParser.h          HTTP URL 解析
├── HttpClient.h         POSIX socket HTTP 客户端
├── DownloadTask.h       单个文件下载任务
├── DownloadManager.h    任务队列和调度器
├── DownloadMeta.h       断点续传元数据
├── FileDescriptor.h     文件描述符 RAII
├── Socket.h             socket RAII
└── Utils.h              格式化和字符串工具
```

`DownloadManager` 维护任务队列和最大同时下载任务数。`DownloadTask` 负责 HEAD 校验、分块切分、提交 chunk 任务、保存 meta 和完成后重命名文件。每个 chunk 下载任务通过已有 `ThreadPool::enqueue()` 提交到线程池执行。

## 核心模块说明

- `ThreadPoolLib`：原有线程池库，保留 `enqueue()`、`std::future`、`waitAll()`、`shutdown()` 和统计接口。
- `UrlParser`：校验 URL scheme、host、port、path、filename；HTTPS 会返回明确不支持提示。
- `HttpClient`：使用 POSIX socket 实现 HTTP/1.1 HEAD、GET、Range GET，不调用 wget/curl/libcurl/Boost.Asio。
- `DownloadTask`：表示一个文件下载，维护 chunk 状态、暂停/取消标志、进度和速度。
- `DownloadMeta`：以 key=value 格式保存 `.meta`，用于程序重启后恢复。
- `DownloadManager`：提供 `add/list/pause/resume/cancel/remove`，自动调度 Waiting 任务。
- `Socket` / `FileDescriptor`：RAII 封装，避免 socket 和 fd 泄漏。

## 编译方式

Ubuntu 24：

```bash
mkdir build
cd build
cmake ..
make -j
```

生成的下载器为：

```bash
./downloader
```

原线程池 demo 和测试仍保留：

```bash
./ThreadPool
./ThreadPoolTest
```

## 运行方式

```bash
./downloader
```

示例：

```text
> add http://example.com/test.zip
Task 1 added.

> list
ID   Status       Progress  Downloaded/Total        Speed         Avg           ETA       File
1    Downloading  42.3%     42.30 MB / 100.00 MB    1.25 MB/s     1.10 MB/s     46s       test.zip

> pause 1
Task 1 paused.

> resume 1
Task 1 resumed.
```

## 命令说明

```text
add <url> [output_filename]  添加 HTTP 下载任务
list                         查看任务列表、进度、速度和 ETA
pause <task_id>              暂停任务并保存 .meta
resume <task_id>             继续任务
cancel <task_id>             取消任务，保留 .part 和 .meta
remove <task_id>             从列表移除任务
help                         显示帮助
quit                         暂停活动任务，保存元数据并退出
```

## HTTP Range 下载原理

下载器先发送 HEAD 请求。如果服务器返回 `Accept-Ranges: bytes` 且可以获取 `Content-Length`，任务会按文件大小切分为多个闭区间，例如 100 MB 文件、4 个分块：

```text
chunk 0: 0 ~ 24MB
chunk 1: 25MB ~ 49MB
chunk 2: 50MB ~ 74MB
chunk 3: 75MB ~ 99MB
```

每个 chunk 发送自己的请求：

```http
GET /file.zip HTTP/1.1
Host: example.com
Range: bytes=0-1048575
Connection: close
```

服务器应返回 `206 Partial Content`。如果返回 `301/302`，程序提示当前版本不支持自动重定向；如果返回 `404/416/5xx`，任务会失败并保留 `.part` 和 `.meta`。

## 断点续传原理

下载时会生成：

```text
downloads/filename.part
downloads/filename.meta
```

`.part` 保存已下载数据，`.meta` 保存：

```text
url
output_filename
total_size
etag
last_modified
accept_ranges
chunk_count
chunk_0_start
chunk_0_end
chunk_0_downloaded
chunk_0_finished
...
```

继续下载前会重新发送 HEAD 请求，校验 `Content-Length`、`ETag`、`Last-Modified`。如果远程文件已变化，程序不会错误续传，会提示重新下载。

程序启动时会扫描当前目录和 `downloads` 目录中的 `.meta` 文件，恢复为 Paused 任务。执行 `resume <task_id>` 后会重新提交未完成 chunk。

## 暂停 / 继续原理

暂停和取消不会强制杀线程。`DownloadTask` 使用：

```cpp
std::atomic<bool> pauseFlag;
std::atomic<bool> cancelFlag;
```

chunk 下载循环在收到数据前后检查标志，发现暂停或取消后主动退出。暂停时保存 `.meta`，继续时读取 `.meta` 并只提交未完成 chunk。

取消策略：第一版默认保留 `.part` 和 `.meta`，方便之后手动检查或继续下载；`remove` 只从任务列表移除，不删除临时文件。

## 线程池在项目中的作用

已有线程池没有被删除，也没有被绕过。每个下载分块通过：

```cpp
pool.enqueue([self, chunkIndex]() {
    self->downloadChunk(chunkIndex);
});
```

提交到原 `ThreadPool`。`DownloadManager` 只负责调度任务队列和轮询状态，不直接创建大量下载线程。

对线程池的小幅修改：

- 在 `worker()` 中增加任务包装层异常保护。
- 修改原因：确保即使任务包装器抛出异常，也能恢复 `activeTasks/idleThreadCount` 统计并通知 `waitAll()`，避免线程池状态卡住。

## 测试步骤

编译：

```bash
mkdir build
cd build
cmake ..
make -j
```

运行：

```bash
./downloader
```

添加任务：

```text
> add http://example.com/test.zip
```

查看任务：

```text
> list
```

暂停继续：

```text
> pause 1
> resume 1
```

断点续传测试：

```text
下载大文件时执行 quit 或直接结束程序，重新启动 ./downloader 后 list 查看扫描出的 Paused 任务，再执行 resume <task_id>。
```

## 当前限制

1. 第一版仅支持 HTTP，不支持 HTTPS。
2. HTTPS 将在第二版中通过 OpenSSL 实现。
3. 当前只支持直链文件下载，不支持视频网站页面解析。
4. 当前不支持 HLS / DASH / m3u8 视频流下载。
5. 当前不自动跟随 301/302 重定向。
6. 对不支持 Range 的服务器可以单线程下载，但无法真正从中间位置续传；恢复时会从头重新下载该文件。

## 后续扩展方向

- 使用 OpenSSL 增加 HTTPS 支持。
- 支持 301/302 自动重定向和更多 HTTP 头处理。
- 增加配置文件，支持自定义最大同时任务数、线程池大小和默认分块数。
- 增加校验功能，如 SHA256。
- 增加更完善的单元测试和本地 HTTP 测试服务器脚本。
