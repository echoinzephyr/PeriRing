#pragma once

#include "periring_core.h"
#include "storage/paths.h"
#include "win32_support.h"

#include <array>
#include <functional>

namespace pr {

using Version = std::array<int, 4>;
std::optional<Version> parse_version(std::string_view text);

struct ReleaseAsset {
    std::string name;
    std::string url;
    std::string sha256;
    size_t size{};
};

struct Release {
    std::string version;
    std::string page;
    bool available{};
    ReleaseAsset asset;
    ReleaseAsset checksums;
};

std::optional<Release> parse_release(std::string_view response, const Version& current, std::string_view arch);
std::string read_release_digest(std::string_view checksums, std::string_view filename);
bool commit_update_executable(const Path& target, std::string_view bytes, HANDLE stop);

class Updater {
public:
    Updater(Path data, bool preview, std::function<void(const PrUpdateInfo&)> notify);
    ~Updater();
    bool start();
    void shutdown();
    PrUpdateInfo info() const;
    bool check(bool auto_install);
    void install();
    void cancel();

private:
    enum class Action { none, check, check_and_install, install };

    static DWORD WINAPI worker(void* self) noexcept;
    bool queue(Action action);
    void run();
    void check_release(bool auto_install);
    void install_release();
    void publish(PrUpdateState state, std::string_view message, int progress = 0);

    Path data_;
    bool preview_;
    std::function<void(const PrUpdateInfo&)> notify_;
    mutable Mutex mutex_;
    PrUpdateInfo info_{};
    Release release_;
    Action pending_{Action::none};
    bool running_{};
    bool shutting_down_{};
    bool restart_pending_{};
    Handle wake_;
    Handle canceled_;
    Handle thread_;
};

} // namespace pr
