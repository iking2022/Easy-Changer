#pragma once

#include "catalog/packages.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace SkinCatalog {

struct Hero {
    int id = 0;
    int count = 0;
    std::string name;
    std::string iconUrl;
    std::string icon;
    std::string iconVtex;
}; // IDs are GameBanana category IDs.

struct File {
    int id = 0;
    uint64_t bytes = 0;
    std::string name;
    std::string url;
    std::string checksum;
};

struct Mod {
    int id = 0;
    std::string name;
    std::string author;
    std::string url;
    std::string thumbnail;
    std::string thumbnailUrl;
    std::string thumbnailVtex;
    uint64_t downloads = 0;
    uint64_t likes = 0;
    std::vector<std::string> imageUrls;
    std::vector<std::string> images;
    std::vector<std::string> imageVtexes;
    std::vector<std::string> tags;
    std::vector<std::string> captions;
    std::vector<File> files;
};

struct Download {
    int mod = 0;
    int file = 0;
    int category = 0;
    std::string name;
    std::vector<SkinPackages::Variant> variants;
};

struct Choice {
    int mod = 0;
    int file = 0;
    int variant = 0;
};

struct Snapshot {
    std::vector<Hero> heroes;
    std::vector<Mod> mods;
    std::vector<Download> downloads;
    std::map<int, Choice> choices;
    bool initialized = false;
    bool atlasReady = false;
    bool enabled = true;
    bool loading = false;
    bool working = false;
    bool clearingCache = false;
    std::string cacheReport;
    bool hasMore = false;
    int hero = 0;
    int page = 1;
    int total = 0;
    int detail = 0;
    int hotkey = 0; // VK_F6 default
    float progress = 0.0f;
    uint64_t downloadBytes = 0;
    uint64_t downloadTotal = 0;
    std::string status;
    std::string error;
};

// Skyboxes from GameBanana mod 600744 ("Skybox Replacement"): 31 skies split
// across a realistic and an anime archive, one pakNN_dir.vpk per sky. Applied
// through the same resource routes as hero skins, under choice key 1.
struct Sky {
    int pak = 0;
    int file = 0;
    std::string name;
    std::string preview;
    std::string previewVtex;
};

struct SkyView {
    std::vector<Sky> skies;
    int current = 0;
    int pending = 0;
    bool loading = false;
    bool downloading = false;
    float progress = 0.0f;
    std::string status;
};

bool IsAllowedUrl(const std::string& url);
void Initialize(const std::filesystem::path& assetsDir,
                const std::filesystem::path& dataDir,
                bool offline = false);
void RefreshHeroes();
void ClearCache();
void RefreshServers();
void PollServers(uint64_t now);
void SetServer(const std::string& key);
void Browse(int category, int page, const std::string& search = {}, int sort = 0);
void Details(int mod);
void DownloadFile(int mod, int file);
bool Select(int category, Choice choice);
bool SetEnabled(bool enabled);
void LoadSkies();
SkyView Skies();
bool SelectSky(int pak);
int ToggleKey();
Snapshot Get();
uint64_t Revision();
std::string SnapshotJson();
std::string Image(const std::string& originalResource);
std::string HeroPortrait(int nativeHeroId);
std::string CategoryPortrait(int category);
void SetOfflineData(std::vector<Hero> heroes, std::vector<Mod> mods);
void Shutdown();
void MarkProcessTerminating();

} // namespace SkinCatalog
