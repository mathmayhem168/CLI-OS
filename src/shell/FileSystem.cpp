// FileSystem.cpp
#include "FileSystem.h"
#include <algorithm>
#include <sstream>

namespace VFS {

Node::Node(std::string name, NodeType type, Node* parent)
    : name(std::move(name)), type(type), parent(parent) {}

bool Node::IsDirectory() const { return type == NodeType::Directory; }
bool Node::IsFile() const { return type == NodeType::File; }

FileSystem::FileSystem() {
    root = std::make_shared<Node>("/", NodeType::Directory, nullptr);
    currentDirectory = root.get();
}

std::vector<std::string> FileSystem::SplitPath(const std::string& path) {
    std::vector<std::string> parts;
    std::stringstream ss(path);
    std::string segment;
    while (std::getline(ss, segment, '/')) {
        if (!segment.empty()) parts.push_back(segment);
    }
    return parts;
}

Node* FileSystem::ResolvePath(const std::string& path) const {
    if (path.empty()) return currentDirectory;

    Node* cursor = (path.front() == '/') ? root.get() : currentDirectory;

    for (const auto& part : SplitPath(path)) {
        if (part == ".") {
            continue;
        } else if (part == "..") {
            if (cursor->parent) cursor = cursor->parent;
        } else {
            if (!cursor->IsDirectory()) return nullptr;
            auto it = cursor->children.find(part);
            if (it == cursor->children.end()) return nullptr;
            cursor = it->second.get();
        }
    }
    return cursor;
}

bool FileSystem::ChangeDirectory(const std::string& path) {
    Node* target = ResolvePath(path);
    if (!target || !target->IsDirectory()) return false;
    currentDirectory = target;
    return true;
}

std::string FileSystem::GetCurrentPath() const {
    if (currentDirectory == root.get()) return "/";

    std::vector<std::string> parts;
    for (Node* n = currentDirectory; n != nullptr && n != root.get(); n = n->parent) {
        parts.push_back(n->name);
    }
    std::reverse(parts.begin(), parts.end());

    std::string result;
    for (const auto& part : parts) result += "/" + part;
    return result;
}

std::vector<std::string> FileSystem::List(const std::string& path) const {
    Node* target = ResolvePath(path);
    std::vector<std::string> names;
    if (!target || !target->IsDirectory()) return names;

    names.reserve(target->children.size());
    for (const auto& [name, child] : target->children) {
        names.push_back(child->IsDirectory() ? name + "/" : name);
    }
    std::sort(names.begin(), names.end());
    return names;
}

bool FileSystem::CreateDirectory(const std::string& path) {
    auto parts = SplitPath(path);
    if (parts.empty()) return false; // e.g. "/" or ""

    std::string name = parts.back();
    parts.pop_back();

    std::string parentPath = (path.front() == '/' ? "/" : "") ;
    for (const auto& p : parts) parentPath += p + "/";
    if (parentPath.empty()) parentPath = ".";

    Node* parent = ResolvePath(parentPath);
    if (!parent || !parent->IsDirectory()) return false;
    if (parent->children.count(name)) return false; // already exists

    parent->children[name] = std::make_shared<Node>(name, NodeType::Directory, parent);
    return true;
}

bool FileSystem::CreateFile(const std::string& path) {
    auto parts = SplitPath(path);
    if (parts.empty()) return false;

    std::string name = parts.back();
    parts.pop_back();

    std::string parentPath = (path.front() == '/' ? "/" : "");
    for (const auto& p : parts) parentPath += p + "/";
    if (parentPath.empty()) parentPath = ".";

    Node* parent = ResolvePath(parentPath);
    if (!parent || !parent->IsDirectory()) return false;
    if (parent->children.count(name)) return false; // already exists

    parent->children[name] = std::make_shared<Node>(name, NodeType::File, parent);
    return true;
}

bool FileSystem::Remove(const std::string& path, bool recursive) {
    Node* target = ResolvePath(path);
    if (!target || target == root.get() || !target->parent) return false;
    if (target->IsDirectory() && !target->children.empty() && !recursive) return false;

    auto& siblings = target->parent->children;
    for (auto it = siblings.begin(); it != siblings.end(); ++it) {
        if (it->second.get() == target) {
            siblings.erase(it);
            return true;
        }
    }
    return false;
}

bool FileSystem::WriteFile(const std::string& path, const std::string& content, bool append) {
    Node* target = ResolvePath(path);
    if (!target) {
        if (!CreateFile(path)) return false;
        target = ResolvePath(path);
    }
    if (!target || !target->IsFile()) return false;

    if (append) target->content += content;
    else target->content = content;
    return true;
}

std::optional<std::string> FileSystem::ReadFile(const std::string& path) const {
    Node* target = ResolvePath(path);
    if (!target || !target->IsFile()) return std::nullopt;
    return target->content;
}

std::shared_ptr<Node> FileSystem::CloneSubtree(const Node& source, const std::string& newName, Node* newParent) {
    auto clone = std::make_shared<Node>(newName, source.type, newParent);
    clone->content = source.content;
    for (const auto& [childName, child] : source.children) {
        clone->children[childName] = CloneSubtree(*child, childName, clone.get());
    }
    return clone;
}

bool FileSystem::Move(const std::string& sourcePath, const std::string& destPath) {
    Node* source = ResolvePath(sourcePath);
    if (!source || source == root.get() || !source->parent) return false;

    auto parts = SplitPath(destPath);
    if (parts.empty()) return false;
    std::string newName = parts.back();
    parts.pop_back();

    std::string destParentPath = (destPath.front() == '/' ? "/" : "");
    for (const auto& p : parts) destParentPath += p + "/";
    if (destParentPath.empty()) destParentPath = ".";

    Node* destParent = ResolvePath(destParentPath);
    if (!destParent || !destParent->IsDirectory()) return false;
    if (destParent->children.count(newName)) return false; // don't clobber

    auto& siblings = source->parent->children;
    std::shared_ptr<Node> owned;
    for (auto it = siblings.begin(); it != siblings.end(); ++it) {
        if (it->second.get() == source) {
            owned = it->second;
            siblings.erase(it);
            break;
        }
    }
    if (!owned) return false;

    owned->name = newName;
    owned->parent = destParent;
    destParent->children[newName] = owned;
    return true;
}

bool FileSystem::Copy(const std::string& sourcePath, const std::string& destPath) {
    Node* source = ResolvePath(sourcePath);
    if (!source) return false;

    auto parts = SplitPath(destPath);
    if (parts.empty()) return false;
    std::string newName = parts.back();
    parts.pop_back();

    std::string destParentPath = (destPath.front() == '/' ? "/" : "");
    for (const auto& p : parts) destParentPath += p + "/";
    if (destParentPath.empty()) destParentPath = ".";

    Node* destParent = ResolvePath(destParentPath);
    if (!destParent || !destParent->IsDirectory()) return false;
    if (destParent->children.count(newName)) return false;

    destParent->children[newName] = CloneSubtree(*source, newName, destParent);
    return true;
}

bool FileSystem::Exists(const std::string& path) const {
    return ResolvePath(path) != nullptr;
}

bool FileSystem::IsDirectory(const std::string& path) const {
    Node* target = ResolvePath(path);
    return target && target->IsDirectory();
}

bool FileSystem::IsFile(const std::string& path) const {
    Node* target = ResolvePath(path);
    return target && target->IsFile();
}

} // namespace VFS
