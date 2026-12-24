#include "kvstore/kv_store.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

std::string ToUpperAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return text;
}

void PrintHelp() {
    std::cout << "\nHighPerfKVStore CLI (Milestone 3 - WAL + LRU Cache Engine)\n"
              << "Commands:\n"
              << "  PUT <key> <value>  Persist and store/overwrite a key-value pair\n"
              << "  GET <key>          Retrieve the value for a key (LRU-cached)\n"
              << "  DELETE <key>       Persist and remove a key from store & cache\n"
              << "  SIZE               Print the number of stored keys\n"
              << "  STATS              Print store and LRU cache statistics\n"
              << "  HELP               Show this help message\n"
              << "  EXIT               Exit the CLI\n\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    const std::filesystem::path walPath =
        (argc > 1 && argv[1] != nullptr) ? std::filesystem::path(argv[1])
                                         : std::filesystem::path("data") / "kvstore.wal";

    std::size_t cacheCapacity = kvstore::kDefaultCacheCapacity;
    if (argc > 2 && argv[2] != nullptr) {
        const std::string capArg(argv[2]);
        try {
            if (capArg.empty() || capArg[0] == '-') {
                throw std::invalid_argument("negative or empty capacity");
            }
            std::size_t parsedLen = 0;
            cacheCapacity = static_cast<std::size_t>(std::stoull(capArg, &parsedLen));
            if (parsedLen != capArg.size()) {
                throw std::invalid_argument("trailing characters");
            }
        } catch (const std::exception&) {
            std::cerr << "Invalid cache capacity argument: '" << argv[2] << "'\n";
            return 1;
        }
    }

    try {
        kvstore::KVStore store(walPath, cacheCapacity);
        const auto& stats = store.LastRecoveryStats();
        std::cout << "WAL initialized at: " << walPath.string() << "\n"
                  << "Recovered " << stats.recordsReplayed << " record(s), "
                  << "active keys: " << store.Size()
                  << ", LRU cache capacity: " << store.CacheCapacity() << "\n";
        if (stats.truncatedIncompleteTail) {
            std::cout << "Notice: truncated " << stats.truncatedBytes
                      << " incomplete trailing byte(s) during recovery.\n";
        }

        PrintHelp();

        std::string line;
        while (true) {
            std::cout << "kvstore> ";
            if (!std::getline(std::cin, line)) {
                break;
            }

            std::istringstream iss(line);
            std::string rawCommand;
            if (!(iss >> rawCommand)) {
                continue;
            }

            const std::string command = ToUpperAscii(rawCommand);

            if (command == "EXIT" || command == "QUIT") {
                break;
            } else if (command == "HELP") {
                PrintHelp();
            } else if (command == "SIZE") {
                std::cout << store.Size() << "\n";
            } else if (command == "STATS") {
                const auto cacheStats = store.GetCacheStats();
                std::cout << "keys=" << store.Size()
                          << ", cache_size=" << store.CacheSize()
                          << "/" << store.CacheCapacity()
                          << ", hits=" << cacheStats.hits
                          << ", misses=" << cacheStats.misses
                          << ", evictions=" << cacheStats.evictions << "\n";
            } else if (command == "PUT") {
                std::string key;
                if (!(iss >> key)) {
                    std::cerr << "Error: Usage: PUT <key> <value>\n";
                    continue;
                }
                std::string value;
                std::getline(iss >> std::ws, value);
                if (value.empty()) {
                    std::cerr << "Error: PUT requires a non-empty value.\n";
                    continue;
                }
                try {
                    const bool inserted = store.Put(key, value);
                    std::cout << (inserted ? "OK (inserted)\n" : "OK (updated)\n");
                } catch (const std::exception& ex) {
                    std::cerr << "Error: PUT failed: " << ex.what() << "\n";
                }
            } else if (command == "GET") {
                std::string key;
                if (!(iss >> key)) {
                    std::cerr << "Error: Usage: GET <key>\n";
                    continue;
                }
                const auto result = store.Get(key);
                if (result.has_value()) {
                    std::cout << *result << "\n";
                } else {
                    std::cout << "(nil)\n";
                }
            } else if (command == "DELETE") {
                std::string key;
                if (!(iss >> key)) {
                    std::cerr << "Error: Usage: DELETE <key>\n";
                    continue;
                }
                try {
                    std::cout << (store.Delete(key) ? "1\n" : "0\n");
                } catch (const std::exception& ex) {
                    std::cerr << "Error: DELETE failed: " << ex.what() << "\n";
                }
            } else {
                std::cerr << "Unknown command '" << rawCommand << "'. Type HELP for usage.\n";
            }
        }
    } catch (const std::exception& ex) {
        std::cerr << "Fatal WAL error: " << ex.what() << "\n";
        return 1;
    }

    return 0;
}
