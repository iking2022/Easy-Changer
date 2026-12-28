#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace ServerPicker {

struct Node {
    std::string code;
    std::string region;
    std::string city;
    int ping;
    bool operator==(const Node&) const = default;
};

struct Report {
    bool ready = false;
    bool measuring = false;
    std::vector<std::string> active;
    std::vector<Node> nodes;
    bool operator==(const Report&) const = default;
};

struct Backend {
    virtual ~Backend() = default;
    virtual Report Read(bool refresh) = 0;
    virtual bool Set(const std::vector<std::string>& codes) = 0;
};

Backend& Steam();
void Shutdown();
void MarkProcessTerminating();

// "auto", one region ("EU", "NA", ...), or a comma-separated list of distinct
// known Deadlock datacenter codes. Backend::Set receives all active codes at once
// so Deadlock matchmaking searches across every selected server simultaneously.
bool Valid(std::string_view choice);

struct Controller {
    Report report;
    std::string choice = "auto";
    std::string error;
    bool pending = false;

    void Restore(const std::string& key);
    void Refresh(Backend& steam, bool refresh, bool lastPoll = false);
    bool Choose(Backend& steam, const std::string& key);
    bool operator==(const Controller&) const = default;

private:
    bool Apply(Backend& steam, const std::string& key);
};

} // namespace ServerPicker
