// FileSystem.h
//
// Skeleton for an in-memory virtual filesystem (VFS). This is just the data
// structure and its operations -- nothing here is wired into any shell
// command yet. Paths are POSIX-style ("/", "..", "foo/bar"), resolved either
// from root (leading "/") or relative to the current directory.
#pragma once
#include <string>
#include <vector>
#include <memory>
#include <unordered_map>
#include <optional>

namespace VFS {

enum class NodeType {
    File,
    Directory
};

// A single file or directory in the tree. Directories own their children via
// shared_ptr; `parent` is a plain observer pointer for walking back up
// (a child never outlives the parent that owns it, so this is safe).
struct Node {
    std::string name;
    NodeType type;
    Node* parent = nullptr;

    std::string content;                                             // File only
    std::unordered_map<std::string, std::shared_ptr<Node>> children; // Directory only

    Node(std::string name, NodeType type, Node* parent = nullptr);

    bool IsDirectory() const;
    bool IsFile() const;
};

// A single-rooted in-memory filesystem. One instance = one independent tree,
// with its own notion of "current directory" for relative path resolution.
class FileSystem {
public:
    FileSystem();

    // --- Navigation ---------------------------------------------------
    bool ChangeDirectory(const std::string& path);
    std::string GetCurrentPath() const;

    // --- Listing --------------------------------------------------------
    // Returns child names (directories suffixed with '/'), sorted. Empty
    // (and ok=false via Exists/IsDirectory checks) if path isn't a directory.
    std::vector<std::string> List(const std::string& path = ".") const;

    // --- Creation / deletion --------------------------------------------
    bool CreateDirectory(const std::string& path);
    bool CreateFile(const std::string& path);

    // Fails on a non-empty directory unless recursive is true.
    bool Remove(const std::string& path, bool recursive = false);

    // --- Content ----------------------------------------------------------
    // Creates the file if it doesn't already exist (its parent directory
    // must exist). append=false overwrites; append=true adds to the end.
    bool WriteFile(const std::string& path, const std::string& content, bool append = false);
    std::optional<std::string> ReadFile(const std::string& path) const;

    // --- Move / copy ------------------------------------------------------
    bool Move(const std::string& sourcePath, const std::string& destPath);
    bool Copy(const std::string& sourcePath, const std::string& destPath);

    // --- Queries ------------------------------------------------------
    bool Exists(const std::string& path) const;
    bool IsDirectory(const std::string& path) const;
    bool IsFile(const std::string& path) const;

private:
    std::shared_ptr<Node> root;
    Node* currentDirectory;

    // Resolves an absolute or relative path to the node it names, or
    // nullptr if any component doesn't exist / isn't traversable.
    Node* ResolvePath(const std::string& path) const;

    // Splits "a/b/../c" into {"a", "b", "..", "c"}, dropping empty segments
    // (so repeated/leading/trailing slashes are harmless).
    static std::vector<std::string> SplitPath(const std::string& path);

    // Deep-copies a node (and, for directories, its whole subtree) so it can
    // be attached elsewhere in the tree under a new parent/name.
    static std::shared_ptr<Node> CloneSubtree(const Node& source, const std::string& newName, Node* newParent);
};

} // namespace VFS
