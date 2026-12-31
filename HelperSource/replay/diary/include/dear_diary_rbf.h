// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary - RBF0 ("binary XML" of the RAGE UI layouts, .zmt stored as a file) reader / writer.
// Portable (no Windows): unit-tested on Linux under ASan/UBSan (tools/tests/test_rbf.cpp), where the vanilla
// SCRN_PauseMenu must round-trip byte for byte.
//
// Format (binary XML, §RBF0, game reader 0x1451d2070 / 0x14128be20):
//   "RBF0" [u16 0xFFFB, u16 version] element
//   token = u16 (type << 12 | id), or 0xFFFE + u32 (type << 28 | id). The writer MUST use the long form from
//   id 0x1000 (the short form would overlap the type bits). Name ids are given in order of first use; the first
//   use of an id is followed by { u16 length, bytes }.
//   control tokens: 0xFFFB u16 version, 0xFFFC comment (refused), 0xFFFD u32 length + text, 0xFFFF end.
//   node types: 0 element (u16, u16, u16 attribute count, attributes, nodes, 0xFFFF), 1 integer, 2 true,
//   3 false, 4 float (8 bytes each when version == 1, else 4), 5 three f32.
//   attribute: token + value (1 / 4 numbers as above, 2 / 3 no bytes, 6 { u16 length, bytes }).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace deardiary_rbf {

enum class Kind : uint8_t { Element = 0, Int = 1, True = 2, False = 3, Float = 4, Vec3 = 5, Text = 0xFD };

struct Attr {
    std::string name;
    uint8_t type = 6;  // 1 int, 2 true, 3 false, 4 float, 6 string
    uint64_t raw = 0;  // int / float bits (4 or 8 bytes depending on the document width)
    std::string str;   // type 6
};

struct Node {
    Kind kind = Kind::Element;
    std::string name;            // element / leaf name (empty for Text)
    uint16_t w0 = 0, w1 = 0;     // element's two reserved words (0 in every game file)
    std::vector<Attr> attrs;     // element only
    std::vector<Node> kids;      // element only: child elements, leaves and text, in file order
    uint64_t raw = 0;            // Int / Float bits
    uint32_t vec[3] = {0, 0, 0}; // Vec3
    std::string text;            // Text: raw bytes (game strings include their NUL)
};

struct Doc {
    bool hasVersion = true;
    uint16_t version = 1;  // 1 = 8-byte numbers
    Node root;
    bool wide() const { return hasVersion && version == 1; }
};

// Parses a whole RBF0 document. false (and *err) on any malformed / unsupported input, never reads past `n`.
bool parse(const uint8_t* data, size_t n, Doc& out, std::string* err = nullptr);
// Serialises the document (names in order of first use, long tokens from id 0x1000).
bool write(const Doc& doc, std::vector<uint8_t>& out, std::string* err = nullptr);
// Streaming variant for big generated documents: an element whose name starts with '\x01' is a placeholder.
// It is not written; `expand` is called instead and writes, in its place, the nodes it passes to `emit` (each
// written whole, then dropped by the caller), so a multi-MB layout never exists as one tree.
using EmitFn = std::function<bool(const Node&)>;
using ExpandFn = std::function<bool(const Node& placeholder, const EmitFn& emit)>;
bool write(const Doc& doc, std::vector<uint8_t>& out, std::string* err, const ExpandFn& expand);
constexpr char kPlaceholderMark = '\x01';

// ---- tree helpers (layouts: <Item type="..."><Name>X</Name>...</Item>) --------------------------------------
Node element(const std::string& name);
Node textNode(const std::string& s);                          // Text node, NUL appended
Node textElement(const std::string& name, const std::string& s);  // <name>s</name>
Node boolLeaf(const std::string& name, bool v);               // <name value="bool:v"/>
Node item(const std::string& type);                           // <Item type="type"/>
const Attr* attr(const Node& n, const std::string& name);
std::string textOf(const Node& n);                            // first Text child, without its NUL
void setText(Node& n, const std::string& s);                  // replaces the element's text (NUL appended)
Node* child(Node& n, const std::string& name);                // first child element named `name`
const Node* child(const Node& n, const std::string& name);
bool removeChild(Node& n, const std::string& name);           // first child element named `name`
std::string itemName(const Node& n);                          // text of <Name> (empty if none)
std::string itemType(const Node& n);                          // value of the `type` attribute
// Depth-first search for the Item whose <Name> is `name`; `parent` / `index` locate it in parent->kids.
Node* findItem(Node& root, const std::string& name, Node** parent = nullptr, size_t* index = nullptr);
// The behaviour Item named `name` inside n.BehaviorSet.Behaviors (nullptr if none).
Node* behavior(Node& n, const std::string& name);
// Removes, among n.Children, the child Items named `name` (direct children only). Returns how many.
size_t removeChildItem(Node& n, const std::string& name);
size_t countElements(const Node& n);  // elements + leaves (≈ fwui objects + properties), for budgets / logs

}  // namespace deardiary_rbf
