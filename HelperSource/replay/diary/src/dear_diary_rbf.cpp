// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary - RBF0 reader / writer (see include/dear_diary_rbf.h). Portable, no Windows headers.
#include "dear_diary_rbf.h"

#include <cstring>
#include <unordered_map>

namespace deardiary_rbf {

namespace {

constexpr int kMaxDepth = 256;  // the game's deepest file has 37

struct Reader {
    Reader(const uint8_t* data, size_t size) : b(data), n(size) {}
    const uint8_t* b;
    size_t n, p = 0;
    bool wide = true;
    std::vector<std::string> names;
    std::string err;

    bool fail(const char* what) {
        if (err.empty()) err = std::string(what) + " at offset " + std::to_string(p);
        return false;
    }
    bool need(size_t k) { return k <= n - p ? true : fail("truncated"); }
    bool u16(uint16_t& v) {
        if (!need(2)) return false;
        v = uint16_t(b[p] | (b[p + 1] << 8));
        p += 2;
        return true;
    }
    bool u32(uint32_t& v) {
        if (!need(4)) return false;
        v = uint32_t(b[p]) | (uint32_t(b[p + 1]) << 8) | (uint32_t(b[p + 2]) << 16) | (uint32_t(b[p + 3]) << 24);
        p += 4;
        return true;
    }
    bool number(uint64_t& v) {
        const size_t k = wide ? 8 : 4;
        if (!need(k)) return false;
        v = 0;
        for (size_t i = 0; i < k; ++i) v |= uint64_t(b[p + i]) << (8 * i);
        p += k;
        return true;
    }
    bool bytes(size_t k, std::string& out) {
        if (!need(k)) return false;
        out.assign(reinterpret_cast<const char*>(b + p), k);
        p += k;
        return true;
    }
    // ctl: 0 = named token (type / name set), else the control token (0xFFFB..0xFFFF)
    bool token(uint16_t& ctl, unsigned& type, std::string& name) {
        uint16_t t = 0;
        if (!u16(t)) return false;
        uint32_t id = 0;
        if (t == 0xFFFE) {
            uint32_t v = 0;
            if (!u32(v)) return false;
            type = v >> 28;
            id = v & 0x0FFFFFFFu;
        } else if ((t >> 12) == 0xF) {
            if (t < 0xFFFB) return fail("unknown control token");
            ctl = t;
            return true;
        } else {
            type = t >> 12;
            id = t & 0xFFFu;
        }
        ctl = 0;
        if (id == names.size()) {
            uint16_t len = 0;
            std::string s;
            if (!u16(len) || !bytes(len, s)) return false;
            names.push_back(std::move(s));
        } else if (id > names.size()) {
            return fail("name id out of order");
        }
        name = names[id];
        return true;
    }
    bool element(Node& e, int depth) {
        if (depth > kMaxDepth) return fail("nested too deep");
        uint16_t na = 0;
        if (!u16(e.w0) || !u16(e.w1) || !u16(na)) return false;
        e.attrs.reserve(na);
        for (uint16_t i = 0; i < na; ++i) {
            uint16_t ctl = 0;
            unsigned type = 0;
            Attr a;
            if (!token(ctl, type, a.name)) return false;
            if (ctl) return fail("control token in attributes");
            a.type = uint8_t(type);
            if (type == 1 || type == 4) {
                if (!number(a.raw)) return false;
            } else if (type == 6) {
                uint16_t len = 0;
                if (!u16(len) || !bytes(len, a.str)) return false;
            } else if (type != 2 && type != 3) {
                return fail("unsupported attribute type");
            }
            e.attrs.push_back(std::move(a));
        }
        for (;;) {
            uint16_t ctl = 0;
            unsigned type = 0;
            std::string name;
            if (!token(ctl, type, name)) return false;
            if (ctl == 0xFFFF) return true;
            if (ctl == 0xFFFD) {
                uint32_t len = 0;
                Node t;
                t.kind = Kind::Text;
                if (!u32(len) || !bytes(len, t.text)) return false;
                e.kids.push_back(std::move(t));
                continue;
            }
            if (ctl) return fail("comment / version token inside an element");
            Node k;
            k.name = std::move(name);
            switch (type) {
            case 0:
                k.kind = Kind::Element;
                if (!element(k, depth + 1)) return false;
                break;
            case 1:
            case 4:
                k.kind = Kind(type);
                if (!number(k.raw)) return false;
                break;
            case 2:
            case 3:
                k.kind = Kind(type);
                break;
            case 5:
                k.kind = Kind::Vec3;
                for (auto& v : k.vec)
                    if (!u32(v)) return false;
                break;
            default:
                return fail("unsupported node type");
            }
            e.kids.push_back(std::move(k));
        }
    }
};

struct Writer {
    Writer(std::vector<uint8_t>& out, bool w, const ExpandFn* x) : o(out), wide(w), expand(x) {}
    std::vector<uint8_t>& o;
    bool wide;
    const ExpandFn* expand;
    std::unordered_map<std::string, uint32_t> ids;
    std::string err;

    void u16(unsigned v) {
        o.push_back(uint8_t(v));
        o.push_back(uint8_t(v >> 8));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) o.push_back(uint8_t(v >> (8 * i)));
    }
    void number(uint64_t v) {
        for (size_t i = 0; i < (wide ? 8u : 4u); ++i) o.push_back(uint8_t(v >> (8 * i)));
    }
    bool token(unsigned type, const std::string& name) {
        auto it = ids.find(name);
        const bool fresh = it == ids.end();
        const uint32_t id = fresh ? uint32_t(ids.size()) : it->second;
        if (id > 0x0FFFFFFFu) return err = "name table full", false;
        if (id < 0x1000) {
            u16((type << 12) | id);
        } else {
            u16(0xFFFE);
            u32((uint32_t(type) << 28) | id);
        }
        if (fresh) {
            if (name.size() > 0xFFFF) return err = "name too long", false;
            ids.emplace(name, id);
            u16(unsigned(name.size()));
            o.insert(o.end(), name.begin(), name.end());
        }
        return true;
    }
    bool element(const Node& e, int depth) {
        if (depth > kMaxDepth) return err = "nested too deep", false;
        if (!token(0, e.name)) return false;
        if (e.attrs.size() > 0xFFFF) return err = "too many attributes", false;
        u16(e.w0);
        u16(e.w1);
        u16(unsigned(e.attrs.size()));
        for (const Attr& a : e.attrs) {
            if (!token(a.type, a.name)) return false;
            if (a.type == 1 || a.type == 4) {
                number(a.raw);
            } else if (a.type == 6) {
                if (a.str.size() > 0xFFFF) return err = "attribute string too long: " + a.name, false;
                u16(unsigned(a.str.size()));
                o.insert(o.end(), a.str.begin(), a.str.end());
            } else if (a.type != 2 && a.type != 3) {
                return err = "bad attribute type: " + a.name, false;
            }
        }
        for (const Node& k : e.kids) {
            switch (k.kind) {
            case Kind::Element:
                if (!k.name.empty() && k.name[0] == kPlaceholderMark) {
                    if (!expand || !*expand) return err = "placeholder without expander", false;
                    const EmitFn emit = [&](const Node& x) { return x.kind == Kind::Element ? element(x, depth + 1) : leaf(x); };
                    if (!(*expand)(k, emit)) return err.empty() ? (err = "placeholder expansion failed", false) : false;
                    break;
                }
                if (!element(k, depth + 1)) return false;
                break;
            default:
                if (!leaf(k)) return false;
                break;
            }
        }
        u16(0xFFFF);
        return true;
    }
    bool leaf(const Node& k) {
        switch (k.kind) {
            case Kind::Element:
                return err = "element as leaf", false;
            case Kind::Int:
            case Kind::Float:
                if (!token(unsigned(k.kind), k.name)) return false;
                number(k.raw);
                break;
            case Kind::True:
            case Kind::False:
                if (!token(unsigned(k.kind), k.name)) return false;
                break;
            case Kind::Vec3:
                if (!token(5, k.name)) return false;
                for (uint32_t v : k.vec) u32(v);
                break;
            case Kind::Text:
                if (k.text.size() > 0xFFFFFFFFull) return err = "text too long", false;
                u16(0xFFFD);
                u32(uint32_t(k.text.size()));
                o.insert(o.end(), k.text.begin(), k.text.end());
                break;
        }
        return true;
    }
};

}  // namespace

bool parse(const uint8_t* data, size_t n, Doc& out, std::string* err) {
    Reader r(data, n);
    auto done = [&](bool ok) {
        if (!ok && err) *err = r.err.empty() ? "parse error" : r.err;
        return ok;
    };
    if (!data || n < 6 || std::memcmp(data, "RBF0", 4) != 0) {
        r.err = "not an RBF0 document";
        return done(false);
    }
    r.p = 4;
    Doc d;
    d.hasVersion = false;
    if (data[4] == 0xFB && data[5] == 0xFF) {
        uint16_t tag = 0;
        if (!r.u16(tag) || !r.u16(d.version)) return done(false);
        d.hasVersion = true;
    }
    if (d.hasVersion && d.version != 1) {
        r.err = "unsupported version";
        return done(false);
    }
    r.wide = d.wide();
    uint16_t ctl = 0;
    unsigned type = 0;
    if (!r.token(ctl, type, d.root.name)) return done(false);
    if (ctl || type != 0) {
        r.err = "root is not an element";
        return done(false);
    }
    if (!r.element(d.root, 1)) return done(false);
    if (r.p != n) {
        r.err = "trailing bytes after the root element";
        return done(false);
    }
    out = std::move(d);
    return done(true);
}

bool write(const Doc& doc, std::vector<uint8_t>& out, std::string* err) { return write(doc, out, err, ExpandFn()); }

bool write(const Doc& doc, std::vector<uint8_t>& out, std::string* err, const ExpandFn& expand) {
    std::vector<uint8_t> o;
    o.reserve(1 << 16);
    Writer w(o, doc.wide(), &expand);
    o.insert(o.end(), {'R', 'B', 'F', '0'});
    if (doc.hasVersion) {
        w.u16(0xFFFB);
        w.u16(doc.version);
    }
    if (doc.root.kind != Kind::Element) {
        if (err) *err = "root is not an element";
        return false;
    }
    if (!w.element(doc.root, 1)) {
        if (err) *err = w.err;
        return false;
    }
    out.swap(o);
    return true;
}

// ---- tree helpers ------------------------------------------------------------------------------------------
Node element(const std::string& name) {
    Node n;
    n.name = name;
    return n;
}

Node textNode(const std::string& s) {
    Node t;
    t.kind = Kind::Text;
    t.text = s;
    t.text.push_back('\0');
    return t;
}

Node textElement(const std::string& name, const std::string& s) {
    Node n = element(name);
    n.kids.push_back(textNode(s));
    return n;
}

Node boolLeaf(const std::string& name, bool v) {
    Node n;
    n.kind = v ? Kind::True : Kind::False;
    n.name = name;
    return n;
}

Node item(const std::string& type) {
    Node n = element("Item");
    Attr a;
    a.name = "type";
    a.type = 6;
    a.str = type;
    n.attrs.push_back(std::move(a));
    return n;
}

const Attr* attr(const Node& n, const std::string& name) {
    for (const Attr& a : n.attrs)
        if (a.name == name) return &a;
    return nullptr;
}

std::string textOf(const Node& n) {
    for (const Node& k : n.kids) {
        if (k.kind != Kind::Text) continue;
        std::string s = k.text;
        if (!s.empty() && s.back() == '\0') s.pop_back();
        return s;
    }
    return {};
}

void setText(Node& n, const std::string& s) {
    for (Node& k : n.kids) {
        if (k.kind != Kind::Text) continue;
        k.text = s;
        k.text.push_back('\0');
        return;
    }
    n.kids.push_back(textNode(s));
}

Node* child(Node& n, const std::string& name) {
    for (Node& k : n.kids)
        if (k.kind != Kind::Text && k.name == name) return &k;
    return nullptr;
}

const Node* child(const Node& n, const std::string& name) {
    for (const Node& k : n.kids)
        if (k.kind != Kind::Text && k.name == name) return &k;
    return nullptr;
}

bool removeChild(Node& n, const std::string& name) {
    for (size_t i = 0; i < n.kids.size(); ++i) {
        if (n.kids[i].kind != Kind::Text && n.kids[i].name == name) {
            n.kids.erase(n.kids.begin() + long(i));
            return true;
        }
    }
    return false;
}

std::string itemName(const Node& n) {
    const Node* nm = child(n, "Name");
    return nm ? textOf(*nm) : std::string();
}

std::string itemType(const Node& n) {
    const Attr* a = attr(n, "type");
    return a && a->type == 6 ? a->str : std::string();
}

Node* findItem(Node& root, const std::string& name, Node** parent, size_t* index) {
    for (size_t i = 0; i < root.kids.size(); ++i) {
        Node& k = root.kids[i];
        if (k.kind != Kind::Element) continue;
        if (k.name == "Item" && itemName(k) == name) {
            if (parent) *parent = &root;
            if (index) *index = i;
            return &k;
        }
        if (Node* f = findItem(k, name, parent, index)) return f;
    }
    return nullptr;
}

Node* behavior(Node& n, const std::string& name) {
    Node* bs = child(n, "BehaviorSet");
    Node* bh = bs ? child(*bs, "Behaviors") : nullptr;
    if (!bh) return nullptr;
    for (Node& k : bh->kids)
        if (k.kind == Kind::Element && itemName(k) == name) return &k;
    return nullptr;
}

size_t removeChildItem(Node& n, const std::string& name) {
    Node* ch = child(n, "Children");
    if (!ch) return 0;
    size_t removed = 0;
    for (size_t i = 0; i < ch->kids.size();) {
        if (ch->kids[i].kind == Kind::Element && itemName(ch->kids[i]) == name) {
            ch->kids.erase(ch->kids.begin() + long(i));
            ++removed;
        } else {
            ++i;
        }
    }
    return removed;
}

size_t countElements(const Node& n) {
    if (n.kind == Kind::Text) return 0;
    size_t c = 1;
    for (const Node& k : n.kids) c += countElements(k);
    return c;
}

}  // namespace deardiary_rbf
