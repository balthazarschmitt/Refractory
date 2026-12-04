#include "ui/FileDialog.h"

#include <utility>

#include "nodes/io/IONodes.h"
#include "nodes/io/VideoNodes.h"

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <shobjidl.h>

#include <vector>

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// "A|*.a|B|*.b" -> L"A\0*.a\0B\0*.b\0\0"
std::wstring makeFilter(const char* filter) {
    std::wstring f = widen(filter);
    for (auto& c : f)
        if (c == L'|') c = L'\0';
    f.push_back(L'\0');
    f.push_back(L'\0');
    return f;
}

std::optional<std::string> run(bool save, const char* title, const char* filter, const char* defaultExt) {
    std::vector<wchar_t> buf(32768, L'\0');
    std::wstring wfilter = makeFilter(filter);
    std::wstring wtitle = widen(title);
    std::wstring wext = defaultExt ? widen(defaultExt) : std::wstring();

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = wfilter.c_str();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = DWORD(buf.size());
    ofn.lpstrTitle = wtitle.c_str();
    ofn.lpstrDefExt = wext.empty() ? nullptr : wext.c_str();
    ofn.Flags = OFN_NOCHANGEDIR | OFN_EXPLORER;
    ofn.Flags |= save ? OFN_OVERWRITEPROMPT : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST);

    BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    if (!ok) return std::nullopt;
    return narrow(buf.data());
}

}  // namespace

std::optional<std::string> openFileDialog(const char* title, const char* filter) {
    return run(false, title, filter, nullptr);
}

std::optional<std::string> saveFileDialog(const char* title, const char* filter, const char* defaultExt) {
    return run(true, title, filter, defaultExt);
}

std::vector<std::string> openFilesDialog(const char* title, const char* filter) {
    std::vector<wchar_t> buf(1 << 20, L'\0');  // room for a few thousand names
    std::wstring wfilter = makeFilter(filter);
    std::wstring wtitle = widen(title);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = wfilter.c_str();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = DWORD(buf.size());
    ofn.lpstrTitle = wtitle.c_str();
    ofn.Flags = OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return {};
    // One file: its full path. Several: the folder, then each name, NUL-separated, ending in two NULs.
    std::vector<std::wstring> parts;
    for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) parts.emplace_back(p);
    std::vector<std::string> out;
    if (parts.size() == 1) out.push_back(narrow(parts[0].c_str()));
    else
        for (size_t i = 1; i < parts.size(); ++i) out.push_back(narrow((parts[0] + L"\\" + parts[i]).c_str()));
    return out;
}

std::optional<std::string> folderDialog(const char* title) {
    // The old SHBrowseForFolder tree is awkward; the Vista dialog in folder mode is what Explorer uses.
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::optional<std::string> result;
    IFileOpenDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        std::wstring wtitle = widen(title);
        dlg->SetTitle(wtitle.c_str());
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->Show(GetActiveWindow())) && SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = narrow(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
        dlg->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return result;
}

#else
// Linux: KDE's dialog through kdialog, or GTK's through zenity. Both run as a child process and
// print the chosen path(s), one per line; a non-zero exit means cancelled.
#include <spawn.h>
#include <cerrno>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>

extern char** environ;

namespace {

bool haveTool(const char* name) {
    const char* path = std::getenv("PATH");
    std::string dirs = path ? path : "/usr/bin:/bin";
    size_t start = 0;
    while (start <= dirs.size()) {
        size_t end = dirs.find(':', start);
        if (end == std::string::npos) end = dirs.size();
        const std::string file = dirs.substr(start, end - start) + "/" + name;
        if (access(file.c_str(), X_OK) == 0) return true;
        start = end + 1;
    }
    return false;
}

// Runs argv, returns its stdout split into lines; nullopt if it couldn't start or exited non-zero.
std::optional<std::vector<std::string>> runLines(const std::vector<std::string>& args) {
    int fds[2];
    if (pipe(fds) != 0) return std::nullopt;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return std::nullopt;
    }
    std::string out;
    char buf[4096];
    for (ssize_t n; (n = read(fds[0], buf, sizeof buf)) != 0;) {
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        out.append(buf, size_t(n));
    }
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < out.size()) {
        size_t end = out.find('\n', start);
        if (end == std::string::npos) end = out.size();
        if (end > start) lines.push_back(out.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

// "Images|*.png;*.jpg|All files|*.*" -> {{"Images", "*.png *.jpg"}, {"All files", "*"}}
std::vector<std::pair<std::string, std::string>> parseFilter(const char* filter) {
    std::vector<std::string> parts;
    std::string cur;
    for (const char* p = filter ? filter : ""; *p; ++p) {
        if (*p == '|') {
            parts.push_back(cur);
            cur.clear();
        } else cur += *p;
    }
    if (!cur.empty()) parts.push_back(cur);
    std::vector<std::pair<std::string, std::string>> out;
    for (size_t i = 0; i + 1 < parts.size(); i += 2) {
        std::string pat = parts[i + 1];
        for (auto& c : pat)
            if (c == ';') c = ' ';
        if (pat == "*.*") pat = "*";
        out.emplace_back(parts[i], pat);
    }
    return out;
}

enum class Mode { Open, OpenMany, Save, Folder };

std::optional<std::vector<std::string>> run(Mode mode, const char* title, const char* filter) {
    const auto filters = parseFilter(filter);
    std::vector<std::string> args;
    if (haveTool("kdialog")) {
        args = {"kdialog", "--title", title ? title : ""};
        switch (mode) {
        case Mode::Open: args.push_back("--getopenfilename"); break;
        case Mode::OpenMany: args.insert(args.end(), {"--multiple", "--separate-output", "--getopenfilename"}); break;
        case Mode::Save: args.push_back("--getsavefilename"); break;
        case Mode::Folder: args.push_back("--getexistingdirectory"); break;
        }
        args.push_back(":refractory");  // remembers the last folder used
        if (mode != Mode::Folder && !filters.empty()) {
            std::string f;
            for (const auto& [label, pat] : filters) f += (f.empty() ? "" : "\n") + pat + "|" + label;
            args.push_back(f);
        }
    } else if (haveTool("zenity")) {
        args = {"zenity", "--file-selection", std::string("--title=") + (title ? title : "")};
        if (mode == Mode::OpenMany) args.insert(args.end(), {"--multiple", "--separator=\n"});
        if (mode == Mode::Save) args.insert(args.end(), {"--save", "--confirm-overwrite"});
        if (mode == Mode::Folder) args.push_back("--directory");
        for (const auto& [label, pat] : filters) args.push_back("--file-filter=" + label + " | " + pat);
    } else {
        return std::nullopt;
    }
    auto lines = runLines(args);
    if (!lines || lines->empty()) return std::nullopt;
    return lines;
}

}  // namespace

std::optional<std::string> openFileDialog(const char* title, const char* filter) {
    auto r = run(Mode::Open, title, filter);
    if (!r) return std::nullopt;
    return r->front();
}

std::optional<std::string> saveFileDialog(const char* title, const char* filter, const char* defaultExt) {
    auto r = run(Mode::Save, title, filter);
    if (!r) return std::nullopt;
    std::string path = r->front();
    if (defaultExt && *defaultExt && std::filesystem::path(path).extension().empty())
        path += std::string(".") + (defaultExt[0] == '.' ? defaultExt + 1 : defaultExt);
    return path;
}

std::vector<std::string> openFilesDialog(const char* title, const char* filter) {
    auto r = run(Mode::OpenMany, title, filter);
    return r ? *r : std::vector<std::string>{};
}

std::optional<std::string> folderDialog(const char* title) {
    auto r = run(Mode::Folder, title, nullptr);
    if (!r) return std::nullopt;
    return r->front();
}
#endif

namespace {
bool rawChosen = false;  // UI thread only
}

void chooseImageFile(Node& n, int param, const std::string& pathU8) {
    if (param == 0 && n.info().type == ImageInputNode::staticInfo().type) {
        if (static_cast<ImageInputNode&>(n).chooseFile(pathU8)) rawChosen = true;
        return;
    }
    n.params[param] = pathU8;
}

bool takeRawChosen() { return std::exchange(rawChosen, false); }

const char* pathDialogTitle(const Node& n) {
    return n.info().type == MovieClipNode::staticInfo().type ? "Choose video" : "Choose image";
}

const char* pathFilter(const Node& n) {
    return n.info().type == MovieClipNode::staticInfo().type ? video::kVideoFileFilter : kImageFileFilter;
}
