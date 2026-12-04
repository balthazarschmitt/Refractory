#pragma once
// The add-node menu's layout, kept apart from NodeInfo::category (which also picks a node's title
// colour) so the menu can be regrouped without changing how nodes look. Like Blender's Add menu,
// each submenu is split into sections by separators, and no submenu runs much past a screenful.
#include <string>
#include <vector>

namespace nodemenu {

struct Menu {
    std::string name;
    // Node type strings in order; an empty string is a separator.
    std::vector<std::string> items;
};

// Every visible registered node, each in exactly one menu. Types the layout doesn't list (a node
// added without updating it) are appended to the menu named after their category.
const std::vector<Menu>& menus();
// The menus for a photo or a video project: photo projects leave out video-only nodes
// (NodeInfo::videoOnly), and video projects leave out the photo-only ones (isPhotoOnly).
const std::vector<Menu>& menus(bool video);

// Nodes that make no sense frame by frame: the AI masks (a minute per frame), retouching placed
// on one picture (Spot Removal, Remove) and merging several photos.
bool isPhotoOnly(const std::string& type);

// The menu a type is listed in ("" for hidden or unknown types).
const std::string& menuOf(const std::string& type);

}  // namespace nodemenu
