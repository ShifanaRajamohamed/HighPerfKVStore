#pragma once
#include "LRUCache.hpp"
#include <fstream>
#include <sstream>
#include <shared_mutex>
#include <mutex>
#include <iostream>
#include <vector>
#include <cstdint>

class KeyValueStore {
private:
    LRUCache cache;
    std::string logFilename;
    std::ofstream walOut;
    mutable std::shared_mutex dbMutex;

    bool readString(std::ifstream& in, std::string& str, uint32_t length) {
        if (length == 0) { str = ""; return true; }
        std::vector<char> buffer(length);
        if (!in.read(buffer.data(), length)) return false;
        str.assign(buffer.data(), length);
        return true;
    }

    void recoverFromWAL() {
        std::ifstream walIn(logFilename, std::ios::in | std::ios::binary);
        if (!walIn.is_open()) return;

        while (walIn.peek() != EOF) {
            char opCode;
            if (!walIn.read(&opCode, 1)) break;

            uint32_t keyLen = 0;
            if (!walIn.read(reinterpret_cast<char*>(&keyLen), sizeof(keyLen))) break;
            std::string key;
            if (!readString(walIn, key, keyLen)) break;

            if (opCode == 0x01) { // PUT Frame
                uint32_t valLen = 0;
                if (!walIn.read(reinterpret_cast<char*>(&valLen), sizeof(valLen))) break;
                std::string value;
                if (!readString(walIn, value, valLen)) break;
                
                int64_t ttlMs = 0;
                if (!walIn.read(reinterpret_cast<char*>(&ttlMs), sizeof(ttlMs))) break;

                std::chrono::steady_clock::time_point expiry;
                if (ttlMs == -1) {
                    expiry = std::chrono::steady_clock::time_point::max();
                } else {
                    // Approximate time reference relative to recovery startup window
                    expiry = std::chrono::steady_clock::now() + std::chrono::milliseconds(ttlMs);
                }
                
                // Only load if it hasn't expired yet
                if (ttlMs == -1 || expiry > std::chrono::steady_clock::now()) {
                    cache.put(key, value, expiry);
                }
            } 
            else if (opCode == 0x02) { // DEL Frame
                cache.remove(key);
            }
        }
        walIn.close();
    }

    void writeBinaryRecord(std::ofstream& out, char opCode, const std::string& key, const std::string& value = "", int64_t ttlMs = -1) {
        out.write(&opCode, 1);
        uint32_t keyLen = static_cast<uint32_t>(key.length());
        out.write(reinterpret_cast<const char*>(&keyLen), sizeof(keyLen));
        out.write(key.data(), keyLen);

        if (opCode == 0x01) {
            uint32_t valLen = static_cast<uint32_t>(value.length());
            out.write(reinterpret_cast<const char*>(&valLen), sizeof(valLen));
            out.write(value.data(), valLen);
            out.write(reinterpret_cast<const char*>(&ttlMs), sizeof(ttlMs));
        }
    }

public:
    KeyValueStore(std::string filename, size_t capacity) 
        : cache(capacity), logFilename(std::move(filename)) 
    {
        recoverFromWAL();
        walOut.open(logFilename, std::ios::out | std::ios::app | std::ios::binary);
    }

    ~KeyValueStore() {
        if (walOut.is_open()) walOut.close();
    }

    std::optional<std::string> get(const std::string& key) {
        std::unique_lock<std::shared_mutex> lock(dbMutex); // Upgraded to Unique Lock due to lazy eviction writes
        return cache.get(key);
    }

    void put(const std::string& key, const std::string& value, int64_t ttlSeconds = -1) {
        std::unique_lock<std::shared_mutex> lock(dbMutex);
        
        std::chrono::steady_clock::time_point expiry;
        int64_t ttlMs = -1;
        
        if (ttlSeconds == -1) {
            expiry = std::chrono::steady_clock::time_point::max();
        } else {
            ttlMs = ttlSeconds * 1000;
            expiry = std::chrono::steady_clock::now() + std::chrono::seconds(ttlSeconds);
        }

        if (walOut.is_open()) {
            writeBinaryRecord(walOut, 0x01, key, value, ttlMs);
            walOut.flush();
        }
        cache.put(key, value, expiry);
    }

    bool del(const std::string& key) {
        std::unique_lock<std::shared_mutex> lock(dbMutex);
        if (walOut.is_open()) {
            writeBinaryRecord(walOut, 0x02, key);
            walOut.flush();
        }
        return cache.remove(key);
    }

    void compactLog() {
        std::unique_lock<std::shared_mutex> lock(dbMutex);
        std::cout << "[Compaction] Purging expired/stale records...\n";

        if (walOut.is_open()) walOut.close();

        std::string tempFilename = logFilename + ".tmp";
        std::ofstream tempOut(tempFilename, std::ios::out | std::ios::binary);
        
        if (!tempOut.is_open()) {
            std::cerr << "[Compaction Error] Temporary space write blocked.\n";
            walOut.open(logFilename, std::ios::out | std::ios::app | std::ios::binary);
            return;
        }

        auto liveElements = cache.getAllLiveElements();
        for (auto it = liveElements.rbegin(); it != liveElements.rend(); ++it) {
            int64_t remainingMs = -1;
            if (it->second.expiryTime != std::chrono::steady_clock::time_point::max()) {
                auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(it->second.expiryTime - std::chrono::steady_clock::now());
                remainingMs = (duration.count() > 0) ? duration.count() : 0;
            }
            writeBinaryRecord(tempOut, 0x01, it->first, it->second.value, remainingMs);
        }
        tempOut.close();

        std::remove(logFilename.c_str());
        std::rename(tempFilename.c_str(), logFilename.c_str());

        walOut.open(logFilename, std::ios::out | std::ios::app | std::ios::binary);
        std::cout << "[Compaction Success] Active layout restored. Total living keys: " << liveElements.size() << "\n";
    }
};