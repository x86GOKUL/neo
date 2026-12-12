// First-run setup: fetches llama.cpp's latest Windows build from its GitHub
// releases, picks the right flavor for this PC's GPU, and unpacks it into
// runtime\. Two steps, so the user sees the size before anything downloads:
// check() reads the release info, install() downloads and unpacks.
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace rt {

struct Asset {
    std::string name, url;
    double size = 0;
};

enum class Flavor { Cuda13, Cuda12, Vulkan, Cpu };
const char* flavorName(Flavor f);
// From GPU names and the NVIDIA driver's CUDA version (e.g. 13050, 0 if none).
Flavor detect(const std::vector<std::string>& gpuNames, int cudaDriverVersion);

bool parseRelease(const std::string& json, std::string& tag, std::vector<Asset>& assets);
// The zips for a flavor: the llama.cpp build, plus the CUDA runtime for CUDA
// builds. Falls back to Vulkan, then CPU, if the release lacks the flavor.
std::vector<Asset> pick(const std::vector<Asset>& assets, Flavor& flavor);
// From a list of releases (newest first): the newest that has the wanted flavor,
// else the newest with any Windows build. Some releases carry no builds at all.
bool pickRelease(const std::string& listJson, Flavor& flavor, std::string& tag, std::vector<Asset>& out);

// The release tag install() wrote into dir\VERSION.txt, or "" if unknown.
std::string installedTag(const std::wstring& dir);

class Installer {
public:
    Installer();
    ~Installer();
    enum class Stage { Idle, Checking, Found, Downloading, Unpacking, Done, Failed };
    struct Status {
        Stage stage = Stage::Idle;
        std::string tag, error, current;  // current: file being downloaded
        Flavor flavor = Flavor::Cpu;
        std::vector<Asset> assets;        // what install() will fetch
        double total = 0, done = 0, bytesPerSec = 0;
    };
    void check(Flavor wanted);                // async: fills tag, flavor, assets
    void install(const std::wstring& dir);    // async: download, unpack into dir
    void cancel();
    void reset();  // back to Idle, to look up the release again
    Status status() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_;
};

}  // namespace rt
