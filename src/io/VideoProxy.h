#pragma once
// Playback proxies, as Blender's: a copy of each clip at the preview size that every frame seeks
// to at once (ProRes 422 Proxy, all-intra, 10-bit so HDR survives, the clip's frame rate made
// constant so frame n is the same picture as in the original). They are built in the background
// when a clip is opened and kept in a folder (appDataDir()/proxies), named by the clip's path,
// size and modification time, so an edited clip gets a new one. The oldest are removed past a
// size budget.
//
// The frame cache (video::Cache) decodes preview-sized frames from a clip's proxy once it is
// ready; full-size frames (exports, zoomed-in detail) always come from the original. Proxies are
// off until enable() (the app turns them on; tests, --render and automated runs keep the exact
// decode).
#include <filesystem>
#include <string>

#include "io/Video.h"

namespace video::proxy {

constexpr int kEdge = 1280;  // the proxies' long edge (ImageCache::kProxyEdge)

void enable(bool on, const std::filesystem::path& folder = {});
bool enabled();
// The folder's size budget in bytes (default 20 GB).
void setBudget(unsigned long long bytes);

enum State { None, Queued, Building, Ready, Failed };
struct Status {
    State state = None;
    float progress = 0;  // 0..1 while Building
    std::string error;   // when Failed
};
// Queues a proxy for the clip unless it has one (or is being built). Cheap to call every frame.
void request(const std::string& pathU8);
Status status(const std::string& pathU8);
// The clip's proxy when it is ready: its file and how to decode it (the original's frame rate,
// count and colour, at the proxy's size and video range).
bool ready(const std::string& pathU8, std::string& proxyFile, Info& proxyInfo);
// Stops the build in progress and forgets the queue (on exit).
void shutdown();

}  // namespace video::proxy
