// Hugging Face: model search, file lists, header peeks (HTTP range requests)
// and a resumable downloader. Only public repos for now. All calls block, so
// run them off the UI thread (the Downloader has its own thread).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hf {

struct Repo {
    std::string id;  // "owner/name"
    double downloads = 0, likes = 0;
};

struct ModelFile {
    std::string path;               // first part's path in the repo
    std::vector<std::string> parts;  // all parts (1 unless split "-00001-of-00003")
    double size = 0;                // all parts together
    std::string quant;
};

// Hugging Face access token, for gated repos. Sent to huggingface.co only.
void setToken(const std::string& token);
bool hasToken();
bool saveToken(const std::wstring& file, const std::string& token);  // encrypted for this Windows user; "" deletes
std::string loadToken(const std::wstring& file);

bool search(const std::string& query, std::vector<Repo>& out, std::string& error);
// Projectors, drafts, MTP heads, imatrix files: GGUF, but not a model to run.
bool isAddOn(const std::string& path);
// GGUF model files in a repo (vision projectors left out), smallest first.
bool listFiles(const std::string& repo, std::vector<ModelFile>& out, std::string& error);
// First `bytes` of a file.
bool fetchHead(const std::string& repo, const std::string& path, std::size_t bytes, std::vector<std::uint8_t>& out,
               std::string& error);

class Downloader {
public:
    Downloader();
    ~Downloader();
    // Downloads all parts into `dir` (as <name>.part, renamed when complete).
    // Resumes a .part left by an earlier pause.
    bool start(const std::string& repo, const ModelFile& file, const std::wstring& dir);
    void pause();  // stops; start() again resumes
    // After a restart: shows a download left paused earlier, done bytes in.
    void showPaused(const std::string& repo, const ModelFile& file, double done);
    bool active() const;
    struct Progress {
        std::string name, repo, error;
        double done = 0, total = 0, bytesPerSec = 0;
        bool finished = false;
    };
    Progress progress() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_;
};

// Helpers (unit-tested).
std::vector<std::string> splitJsonArray(const std::string& json);  // top-level objects of a JSON array
std::string urlEncode(const std::string& s, bool keepSlash = false);
// "Model-Q4_K_M-00001-of-00003.gguf" -> part 1 of 3 and base "Model-Q4_K_M.gguf"; false if not split.
bool splitPart(const std::string& name, int& part, int& count, std::string& base);

}  // namespace hf
