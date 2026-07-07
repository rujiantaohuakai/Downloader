#include "DownloadManager.h"
#include "UrlParser.h"
#include "Utils.h"

#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

namespace {

void printTasks(const std::vector<DownloadSnapshot>& tasks) {
    if (tasks.empty()) {
        std::cout << "No tasks.\n";
        return;
    }

    std::cout << std::left
              << std::setw(5) << "ID"
              << std::setw(13) << "Status"
              << std::setw(10) << "Progress"
              << std::setw(24) << "Downloaded/Total"
              << std::setw(14) << "Speed"
              << std::setw(14) << "Avg"
              << std::setw(10) << "ETA"
              << "File\n";

    for (const DownloadSnapshot& task : tasks) {
        std::ostringstream progress;
        progress << std::fixed << std::setprecision(1) << task.progress << '%';

        const std::string sizeText =
            Utils::formatBytes(task.downloaded) + " / " + Utils::formatBytes(task.totalSize);

        std::cout << std::left
                  << std::setw(5) << task.id
                  << std::setw(13) << toString(task.status)
                  << std::setw(10) << progress.str()
                  << std::setw(24) << sizeText
                  << std::setw(14) << Utils::formatSpeed(task.currentSpeed)
                  << std::setw(14) << Utils::formatSpeed(task.averageSpeed)
                  << std::setw(10) << Utils::formatEta(task.etaSeconds)
                  << task.filename;
        if (!task.errorMessage.empty()) {
            std::cout << "  [" << task.errorMessage << ']';
        }
        std::cout << '\n';
    }
}

bool parseTaskId(std::istringstream& input, int& taskId) {
    input >> taskId;
    return !input.fail();
}

} // namespace

int main() {
    try {
        DownloadManager manager;

        std::cout << "HTTP multi-thread downloader v1\n";
        std::cout << "Type 'help' for commands. HTTPS is not supported in v1.\n";

        std::string line;
        while (true) {
            std::cout << "> " << std::flush;
            if (!std::getline(std::cin, line)) {
                std::cout << "\n";
                break;
            }

            std::istringstream input(line);
            std::string command;
            input >> command;
            if (command.empty()) {
                continue;
            }

            try {
                if (command == "add") {
                    std::string url;
                    std::string output;
                    input >> url >> output;
                    if (url.empty()) {
                        std::cout << "Usage: add <url> [output_filename]\n";
                        continue;
                    }

                    std::string message;
                    manager.addTask(url, output, &message);
                    std::cout << message << '\n';
                } else if (command == "list") {
                    printTasks(manager.listTasks());
                } else if (command == "pause") {
                    int taskId = 0;
                    if (!parseTaskId(input, taskId)) {
                        std::cout << "Usage: pause <task_id>\n";
                        continue;
                    }
                    std::string message;
                    manager.pauseTask(taskId, &message);
                    std::cout << message << '\n';
                } else if (command == "resume") {
                    int taskId = 0;
                    if (!parseTaskId(input, taskId)) {
                        std::cout << "Usage: resume <task_id>\n";
                        continue;
                    }
                    std::string message;
                    manager.resumeTask(taskId, &message);
                    std::cout << message << '\n';
                } else if (command == "cancel") {
                    int taskId = 0;
                    if (!parseTaskId(input, taskId)) {
                        std::cout << "Usage: cancel <task_id>\n";
                        continue;
                    }
                    std::string message;
                    manager.cancelTask(taskId, &message);
                    std::cout << message << '\n';
                } else if (command == "remove") {
                    int taskId = 0;
                    if (!parseTaskId(input, taskId)) {
                        std::cout << "Usage: remove <task_id>\n";
                        continue;
                    }
                    std::string message;
                    manager.removeTask(taskId, &message);
                    std::cout << message << '\n';
                } else if (command == "help") {
                    std::cout << DownloadManager::helpText();
                } else if (command == "quit" || command == "exit") {
                    std::cout << "Pausing active tasks and saving metadata...\n";
                    manager.shutdown();
                    break;
                } else {
                    std::cout << "Unknown command. Type 'help' for commands.\n";
                }
            } catch (const UrlParseException& ex) {
                std::cout << ex.what() << '\n';
            } catch (const std::exception& ex) {
                std::cout << "Command failed: " << ex.what() << '\n';
            }
        }

        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Fatal error: " << ex.what() << '\n';
        return 1;
    }
}
