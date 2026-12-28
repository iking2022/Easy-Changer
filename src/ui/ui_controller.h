#pragma once

#include <functional>
#include <string>

namespace UiController {

struct Actions {
    std::function<void()> refreshHeroes;
    std::function<void()> clearCache;
    std::function<void()> refreshServers;
    std::function<void(const std::string&)> setServer;
    std::function<void(int category, int page, const std::string& search, int sort)> browse;
    std::function<void(int mod)> details;
    std::function<void(int mod, int file)> download;
    std::function<void(int category, int mod, int file, int variant)> select;
    std::function<void(int category)> clearHero;
    std::function<void()> loadSkies;
    std::function<void(int pak)> selectSky;
    std::function<void(bool enabled)> setEnabled;
    std::function<void(const std::string& url)> openUrl;
    std::function<void()> close;
};

struct DispatchResult {
    bool ok = false;
    std::string error;
};

DispatchResult DispatchJson(const std::string& rawJson, const Actions& actions);
Actions DefaultActions();

} // namespace UiController
