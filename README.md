# HTTP/HTTPS 多线程下载器

## 项目简介

基于 C++17 实现 HTTP/HTTPS 多线程文件下载器，使用自定义线程池调度分块下载任务，支持 HTTP Range 请求、断点续传、暂停继续、任务队列和实时速度统计。项目通过 OpenSSL 实现 HTTPS TLS 连接与证书校验，通过 pwrite 实现多线程安全随机写文件，并使用原子变量和互斥锁维护任务状态与进度信息。

本项目是在已有纯 C++ `ThreadPool` 项目基础上扩展的命令行下载器。第二版支持：

```text
http://...
https://...
```

本项目使用 OpenSSL 只负责 TLS 加密连接，不使用 libcurl 等高级下载库。HTTP 请求构造、响应解析、Range 分块下载、断点续传和任务调度仍然由项目自行实现。

## 功能列表

- HTTP/HTTPS URL 解析：支持 `host`、`host:port`、path 和默认文件名
- HTTP HEAD 请求：获取 `Content-Length`、`Accept-Ranges`、`ETag`、`Last-Modified`、`Content-Type`
- HTTP GET 请求和 HTTP Range GET 请求
- HTTPS：OpenSSL TLS 握手、SNI、证书链验证、hostname 校验
- 基于 `Accept-Ranges: bytes` 和 `Content-Length` 的多线程分块下载
- 服务器不支持 Range 时降级为单线程下载
- `.part` 临时文件和 `.meta` 元数据文件
- 支持断点续传、暂停、继续、取消
- 下载任务列表、任务队列、最大同时下载任务数控制
- 每个任务默认 4 个分块，默认最大同时下载任务数为 2
- 显示进度、当前速度、平均速度和 ETA

## OpenSSL 依赖

Ubuntu 24 安装依赖：

```bash
sudo apt update
sudo apt install libssl-dev
```

CMake 会在 Linux/Unix 下查找并链接：

```cmake
find_package(OpenSSL REQUIRED)
target_link_libraries(downloader PRIVATE OpenSSL::SSL OpenSSL::Crypto)
```

## 架构设计

```text
include/
├── thread_pool.h        已有线程池
├── UrlParser.h          HTTP/HTTPS URL 解析
├── Connection.h         IConnection/TcpConnection/TlsConnection/ConnectionFactory
├── HttpClient.h         HTTP 报文构造和响应解析
├── DownloadTask.h       单个文件下载任务
├── DownloadManager.h    任务队列和调度器
├── DownloadMeta.h       断点续传元数据
├── FileDescriptor.h     文件描述符 RAII
├── Socket.h             socket RAII
└── Utils.h              格式化和字符串工具
```

HTTP 和 HTTPS 的区别只在连接层：

- `http://` 使用 `TcpConnection`，内部是 socket、`connect()`、`send()`、`recv()`。
- `https://` 使用 `TlsConnection`，先建立 TCP 连接，再用 OpenSSL 做 TLS 握手，通过 `SSL_write()` / `SSL_read()` 收发。
- `HttpClient` 只通过 `IConnection::write()` 和 `IConnection::read()` 收发 HTTP 报文，不直接依赖 socket 或 OpenSSL。

## 核心模块说明

- `ThreadPoolLib`：原有线程池库，保留 `enqueue()`、`std::future`、`waitAll()`、`shutdown()` 和统计接口。
- `UrlParser`：校验 `http` / `https` scheme，HTTP 默认 80，HTTPS 默认 443。
- `IConnection`：统一连接接口，屏蔽 TCP 明文连接和 TLS 加密连接的差异。
- `TcpConnection`：HTTP 明文连接实现。
- `TlsConnection`：HTTPS TLS 连接实现，负责 OpenSSL 初始化、CA 加载、SNI、握手、证书验证和 SSL 读写。
- `ConnectionFactory`：根据 URL scheme 创建 `TcpConnection` 或 `TlsConnection`。
- `HttpClient`：复用同一套 HEAD、GET、Range GET、响应头解析逻辑。
- `DownloadTask`：维护 chunk 状态、暂停/取消标志、进度和速度。
- `DownloadMeta`：以 key=value 格式保存 `.meta`，用于程序重启后恢复。
- `DownloadManager`：提供 `add/list/pause/resume/cancel/remove`，自动调度 Waiting 任务。

## HTTPS 工作原理

HTTPS 下载流程：

1. `UrlParser` 解析 `https://host[:port]/path`，默认端口为 443。
2. `ConnectionFactory` 创建 `TlsConnection`。
3. `TlsConnection` 建立 TCP 连接。
4. 使用 `SSL_CTX_new(TLS_client_method())` 创建 TLS 上下文。
5. 使用 `SSL_CTX_set_default_verify_paths()` 加载系统默认 CA。
6. 使用 `SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr)` 启用证书链验证。
7. 使用 `SSL_set_tlsext_host_name()` 设置 SNI。
8. 使用 `SSL_connect()` 完成 TLS 握手。
9. 使用 `SSL_get_verify_result()` 校验证书链。
10. 使用 `X509_check_host()` 校验证书 hostname。
11. 上层 HTTP 请求通过 `SSL_write()` 发送，响应通过 `SSL_read()` 读取。

证书验证默认开启，项目没有在正式逻辑中使用 `SSL_VERIFY_NONE`。不建议跳过证书验证，因为这会让 HTTPS 失去防中间人攻击的核心保护。

SNI 用于让同一 IP 上的多个 HTTPS 站点在握手阶段返回正确证书。如果不设置 SNI，很多网站会握手失败或返回不匹配证书。

## 编译方式

Ubuntu 24：

```bash
sudo apt update
sudo apt install libssl-dev

mkdir build
cd build
cmake ..
make -j
```

运行：

```bash
./downloader
```

原线程池 demo 和测试仍保留：

```bash
./ThreadPool
./ThreadPoolTest
```

## 命令说明

```text
add <url> [output_filename]  添加 HTTP/HTTPS 下载任务
list                         查看任务列表、进度、速度和 ETA
pause <task_id>              暂停任务并保存 .meta
resume <task_id>             继续任务
cancel <task_id>             取消任务，保留 .part 和 .meta
remove <task_id>             从列表移除任务
help                         显示帮助
quit                         暂停活动任务，保存元数据并退出
```

HTTP 示例：

```text
> add http://example.com/file.zip
> list
```

HTTPS 示例：

```text
> add https://example.com/file.zip
> list
> pause 1
> resume 1
```

## HTTP Range 下载原理

下载器先发送 HEAD 请求。如果服务器返回 `Accept-Ranges: bytes` 且可以获取 `Content-Length`，任务会按文件大小切分为多个闭区间，例如 100 MB 文件、4 个分块：

```text
chunk 0: 0 ~ 24MB
chunk 1: 25MB ~ 49MB
chunk 2: 50MB ~ 74MB
chunk 3: 75MB ~ 99MB
```

每个 chunk 发送自己的 Range 请求：

```http
GET /file.zip HTTP/1.1
Host: example.com
Range: bytes=0-1048575
Connection: close
```

HTTPS 的 Range 请求格式完全相同，区别只是底层通过 TLS 加密连接发送和接收。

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

## 暂停 / 继续原理

暂停和取消不会强制杀线程。`DownloadTask` 使用：

```cpp
std::atomic<bool> pauseFlag;
std::atomic<bool> cancelFlag;
```

chunk 下载循环在收到数据前后检查标志，发现暂停或取消后主动退出。暂停时保存 `.meta`，继续时读取 `.meta` 并只提交未完成 chunk。

取消策略：第二版默认保留 `.part` 和 `.meta`，方便之后手动检查或继续下载；`remove` 只从任务列表移除，不删除临时文件。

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

HTTP 兼容测试：

```text
> add http://example.com/file.zip
> list
```

HTTPS 下载测试：

```text
> add https://example.com/file.zip
> list
```

HTTPS Range 测试：

```text
找一个支持 Range 的 HTTPS 文件，添加任务后确认多线程分块下载可用。
服务器正常情况下应返回 206 Partial Content。
```

暂停继续测试：

```text
> pause 1
> resume 1
```

断点续传测试：

```text
下载 HTTPS 大文件时执行 quit 或直接结束程序，重新启动 ./downloader 后 list 查看扫描出的 Paused 任务，再执行 resume <task_id>。
```

证书错误测试：

```text
访问证书异常的 HTTPS 站点时，程序应提示 TLS certificate verification failed 或 TLS hostname verification failed，而不是崩溃。
```

## 当前限制

1. 当前只支持 HTTP/HTTPS 直链文件下载，不支持视频网站页面解析。
2. 当前不支持 HLS / DASH / m3u8 视频流下载。
3. 当前不自动跟随 301/302 重定向。
4. 对不支持 Range 的服务器可以单线程下载，但无法真正从中间位置续传；恢复时会从头重新下载该文件。
5. 当前没有为证书验证提供自定义 CA 文件参数，使用系统默认 CA 路径。

## 后续扩展方向

- 支持 301/302 自动重定向。
- 增加配置文件，支持自定义最大同时任务数、线程池大小和默认分块数。
- 支持自定义 CA bundle、代理和限速。
- 增加校验功能，如 SHA256。
- 增加更完善的单元测试和本地 HTTP/HTTPS 测试服务器脚本。
