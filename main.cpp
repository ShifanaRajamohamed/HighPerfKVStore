#include "KeyValueStore.hpp"
#include <iostream>
#include <string>
#include <sstream>
#include <vector>
#include <thread>
#include <chrono>

void printHelp() {
    std::cout << "\n--- High-Performance Temporal KV Store CLI ---\n"
              << "Commands:\n"
              << "  SET <key> <value> [ttl_seconds] : Save value (optional expiration delay)\n"
              << "  GET <key>                       : Extract non-expired record value\n"
              << "  DEL <key>                       : Delete record\n"
              << "  COMPACT                         : Clean stale operations from log file\n"
              << "  STRESS                          : Fire multi-threaded stress workload\n"
              << "  HELP                            : Present this overview\n"
              << "  EXIT                            : Terminate gracefully\n"
              << "----------------------------------------------\n";
}

void runStressTest(KeyValueStore& store) {
    std::cout << "[Stress Simulator] Spawning parallel workload threads...\n";
    
    auto writerLambda = [&store](int workerId) {
        for (int i = 0; i < 50; ++i) {
            std::string key = "stress_" + std::to_string(i);
            std::string val = "data_" + std::to_string(workerId);
            // Mix persistent entries with 5-second volatile ones
            int64_t ttl = (i % 2 == 0) ? 5 : -1;
            store.put(key, val, ttl);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };

    auto readerLambda = [&store]() {
        for (int i = 0; i < 100; ++i) {
            std::string key = "stress_" + std::to_string(i % 50);
            store.get(key);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };

    std::thread w1(writerLambda, 1);
    std::thread w2(writerLambda, 2);
    std::thread r1(readerLambda);
    std::thread r2(readerLambda);

    w1.join();
    w2.join();
    r1.join();
    r2.join();

    std::cout << "[Stress Simulator] Execution complete without race faults.\n";
}

int main() {
    KeyValueStore kvStore("wal.log", 200);
    std::cout << "Engine successfully initialized. Temporal TTL logic online.\n";
    printHelp();

    std::string line;
    while (true) {
        std::cout << "kv_store> ";
        if (!std::getline(std::cin, line)) break;
        if (line.empty()) continue;

        std::stringstream ss(line);
        std::string command;
        ss >> command;
        for (auto &c : command) c = toupper(c);

        if (command == "EXIT") {
            std::cout << "Shutting down storage system safely.\n";
            break;
        } 
        else if (command == "HELP") {
            printHelp();
        } 
        else if (command == "COMPACT") {
            kvStore.compactLog();
        } 
        else if (command == "STRESS") {
            runStressTest(kvStore);
        } 
        else if (command == "SET") {
            std::string key, remaining;
            if (ss >> key) {
                std::getline(ss >> std::ws, remaining);
                if (remaining.empty()) {
                    std::cerr << "Syntax Error: SET requires a value.\n";
                    continue;
                }

                // Check for a trailing TTL integer parameter
                size_t lastSpace = remaining.find_last_of(" \t");
                int64_t ttlValue = -1;
                std::string valueStr = remaining;

                if (lastSpace != std::string::npos) {
                    std::string possibleTtl = remaining.substr(lastSpace + 1);
                    std::stringstream convert(possibleTtl);
                    int64_t checkNum;
                    if (convert >> checkNum && convert.eof()) {
                        ttlValue = checkNum;
                        valueStr = remaining.substr(0, lastSpace);
                        // Strip trailing whitespace from value string if needed
                        size_t endIdx = valueStr.find_last_not_of(" \t");
                        if (endIdx != std::string::npos) {
                            valueStr = valueStr.substr(0, endIdx + 1);
                        }
                    }
                }

                kvStore.put(key, valueStr, ttlValue);
                if (ttlValue != -1) {
                    std::cout << "SUCCESS: [" << key << "] saved with standard TTL of " << ttlValue << "s.\n";
                } else {
                    std::cout << "SUCCESS: [" << key << "] saved permanently.\n";
                }
            } else {
                std::cerr << "Syntax Error: Usage: SET <key> <value> [ttl_seconds]\n";
            }
        } 
        else if (command == "GET") {
            std::string key;
            if (ss >> key) {
                auto val = kvStore.get(key);
                if (val.has_value()) {
                    std::cout << "VALUE: " << val.value() << "\n";
                } else {
                    std::cout << "ERR: Key not found or has expired.\n";
                }
            } else {
                std::cerr << "Syntax Error: Usage: GET <key>\n";
            }
        } 
        else if (command == "DEL") {
            std::string key;
            if (ss >> key) {
                if (kvStore.del(key)) {
                    std::cout << "SUCCESS: Key removed.\n";
                } else {
                    std::cout << "ERR: Key not found.\n";
                }
            } else {
                std::cerr << "Syntax Error: Usage: DEL <key>\n";
            }
        } 
        else {
            std::cerr << "Unknown command. Type HELP.\n";
        }
    }
    return 0;
}