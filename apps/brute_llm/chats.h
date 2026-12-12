// Saved conversations: one small JSON file per chat in the chats\ folder.
#pragma once

#include <string>
#include <vector>

#include "engine.h"

namespace chats {

struct Turn {
    llm::Message msg;
    llm::GenStats stats;  // for assistant replies
};

struct Chat {
    std::wstring file;  // full path once saved (empty = not saved yet)
    std::string title, model;
    long long created = 0;  // Unix seconds
    std::vector<Turn> turns;
};

std::string serialize(const Chat& c);
bool parse(const std::string& json, Chat& out);
// First line of the first message, shortened: the chat's name in the list.
std::string makeTitle(const std::string& firstMessage);

// Files. save() names a new chat's file after its creation time.
bool save(const std::wstring& dir, Chat& c);
bool load(const std::wstring& file, Chat& out);
// All chats in `dir` (title, model and date only; turns left empty), newest first.
std::vector<Chat> list(const std::wstring& dir);

}  // namespace chats
