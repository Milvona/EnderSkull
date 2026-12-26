#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace enderskull {

// The last Endstone parameter is a message so URLs reach us intact.
// Recover the optional avatar target without splitting quoted gamertags.
inline bool splitArguments(std::string_view tail, std::vector<std::string> &args)
{
    while (!tail.empty()) {
        const auto start = tail.find_first_not_of(" \t");
        if (start == tail.npos) {
            break;
        }
        if (args.size() >= 3) {
            return false;
        }
        tail.remove_prefix(start);
        if (tail.front() == '"') {
            tail.remove_prefix(1);
            const auto end = tail.find('"');
            if (end == tail.npos) {
                return false;
            }
            args.emplace_back(tail.substr(0, end));
            tail.remove_prefix(end + 1);
            if (!tail.empty() && tail.front() != ' ' && tail.front() != '\t') {
                return false;
            }
        }
        else {
            const auto end = tail.find_first_of(" \t");
            args.emplace_back(tail.substr(0, end));
            if (end == tail.npos) {
                break;
            }
            tail.remove_prefix(end);
        }
    }
    return true;
}

}  // namespace enderskull
