#include "kvstore/kv_store.hpp"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <sstream>
#include <string>

namespace {

std::string ToUpperAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return text;
}

void PrintHelp() {
    std::cout << "\nHighPerfKVStore CLI (Milestone 1 - In-Memory Engine)\n"
              << "Commands:\n"
              << "  PUT <key> <value>  Store or overwrite a key-value pair\n"
              << "  GET <key>          Retrieve the value for a key\n"
              << "  DELETE <key>       Remove a key from the store\n"
              << "  SIZE               Print the number of stored keys\n"
              << "  HELP               Show this help message\n"
              << "  EXIT               Exit the CLI\n\n";
}

}  // namespace

int main() {
    kvstore::KVStore store;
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
            const bool inserted = store.Put(key, value);
            std::cout << (inserted ? "OK (inserted)\n" : "OK (updated)\n");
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
            std::cout << (store.Delete(key) ? "1\n" : "0\n");
        } else {
            std::cerr << "Unknown command '" << rawCommand << "'. Type HELP for usage.\n";
        }
    }

    return 0;
}
