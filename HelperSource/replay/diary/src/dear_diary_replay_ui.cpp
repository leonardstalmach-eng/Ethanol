// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary v3.4 - "Replay Missioni" 100 % native fwui inside SCRN_PauseMenu (no overlay window, no input
// hooks, no pad gate). Contract, threading and the page tree are in include/dear_diary_replay_ui.h; the reverse
// engineering is in the design notes, the design notes and
// the design notes.
//
// File layout:
//   1. portable building blocks: menu model (catalog -> pages + action table), fwui layout generator on top of
//      the RBF0 reader / writer (dear_diary_rbf.cpp), x64 stub builder. Compiled everywhere, unit-tested on
//      Linux under ASan/UBSan (tools/tests/test_native_replay.cpp);
//   2. game runtime (Windows, and PengVIn through pengvin/compat): byte-checked hot patches (UiEventMgr::Post, RBF reader factory),
//      published layout buffers, event queue, launches.
#include "dear_diary_replay_ui.h"

#include "dear_diary_platform.h"
#include "dear_diary_rbf.h"

#include <algorithm>
#include <utility>
#include <atomic>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <new>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#if (defined(_WIN32) || defined(DEARDIARY_PENGVIN)) && !defined(DEARDIARY_REPLAY_UI_PORTABLE_ONLY)
#define DD_RUI_WIN 1
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#if defined(_MSC_VER) && !defined(__clang__)  // clang-cl takes the __atomic path (same code as the GCC build)
#include <intrin.h>
#endif
#include <map>
#include <memory>
#endif

namespace deardiary_replay_ui {

using deardiary_storage::CatalogCheckpointItem;
using deardiary_storage::CatalogMissionItem;
using deardiary_storage::kCharAny;
using deardiary_storage::kCharJason;
using deardiary_storage::kCharLucia;

uint32_t joaatStr(const std::string& s) { return joaat(s.c_str()); }

// =====================================================================================================
// 1. Portable building blocks
// =====================================================================================================

// ---- fwui layout generator ---------------------------------------------------------------------------
namespace layout {
namespace rbf = deardiary_rbf;
using rbf::Node;
using Path = std::vector<size_t>;

bool isVanillaPause(const uint8_t* p, size_t n) {
    if (!p || n != kVanillaPauseBytes || std::memcmp(p, "RBF0", 4) != 0) return false;
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h == kVanillaPauseFnv;
}

namespace {

// index path of the Item named `name` below `root` (depth first, kids order)
bool pathTo(const Node& root, const std::string& name, Path& out) {
    for (size_t i = 0; i < root.kids.size(); ++i) {
        const Node& k = root.kids[i];
        if (k.kind != rbf::Kind::Element) continue;
        out.push_back(i);
        if (k.name == "Item" && rbf::itemName(k) == name) return true;
        if (pathTo(k, name, out)) return true;
        out.pop_back();
    }
    return false;
}

Node* at(Node& root, const Path& p) {
    Node* n = &root;
    for (size_t i : p) {
        if (i >= n->kids.size()) return nullptr;
        n = &n->kids[i];
    }
    return n;
}

Node typed(const std::string& name, const std::string& type) {
    Node n = rbf::element(name);
    rbf::Attr a;
    a.name = "type";
    a.type = 6;
    a.str = type;
    n.attrs.push_back(std::move(a));
    return n;
}

Node withKids(Node n, std::initializer_list<Node> kids) {
    for (const Node& k : kids) n.kids.push_back(k);
    return n;
}

// Replaces the child element `from` (e.g. Text) with <to>text</to> at the same position; returns its index.
long replaceTextChild(Node& n, const std::string& from, const std::string& to, const std::string& text) {
    for (size_t i = 0; i < n.kids.size(); ++i) {
        if (n.kids[i].kind == rbf::Kind::Element && n.kids[i].name == from) {
            n.kids[i] = rbf::textElement(to, text);
            return long(i);
        }
    }
    return -1;
}

bool setLayoutValue(Node& item, const std::string& key, const std::string& value) {
    Node* lp = rbf::child(item, "LayoutParams");
    Node* v = lp ? rbf::child(*lp, key) : nullptr;
    if (!v) return false;
    rbf::setText(*v, value);
    return true;
}

Node floatLeaf(const std::string& name, double v) {
    Node n;
    n.kind = rbf::Kind::Float;
    n.name = name;
    static_assert(sizeof(double) == sizeof(uint64_t), "IEEE-754 double expected");
    std::memcpy(&n.raw, &v, sizeof(double));
    return n;
}

// Small layouts written as the text dump of the vanilla .zmt they come from. One node per line, one space per level:
//   <Name>text | <Item type="X"> | key=1.5 (float) | key=int:3 | key=true / false
Node fromText(const char* text) {
    Node root = rbf::element("root");
    std::vector<Node*> open{&root};  // open[d] = parent of a line indented by d; kids are only appended to the last one
    for (const char* p = text; *p;) {
        const char* end = std::strchr(p, '\n');
        std::string line = end ? std::string(p, end) : std::string(p);
        p = end ? end + 1 : p + line.size();
        const size_t depth = line.find_first_not_of(' ');
        if (depth == std::string::npos || depth >= open.size()) continue;
        line.erase(0, depth);
        open.resize(depth + 1);
        Node n;
        if (line[0] == '<') {
            const size_t gt = line.find('>');
            const std::string head = line.substr(1, gt - 1), body = line.substr(gt + 1);
            const size_t sp = head.find(" type=\"");
            n = sp == std::string::npos ? rbf::element(head)
                                        : typed(head.substr(0, sp), head.substr(sp + 7, head.size() - sp - 8));
            if (!body.empty()) rbf::setText(n, body);
        } else {
            const size_t eq = line.find('=');
            const std::string key = line.substr(0, eq), v = line.substr(eq + 1);
            if (v == "true" || v == "false") {
                n = rbf::boolLeaf(key, v == "true");
            } else if (v.rfind("int:", 0) == 0) {
                n.kind = rbf::Kind::Int;
                n.name = key;
                n.raw = uint64_t(std::stoll(v.substr(4)));
            } else {
                n = floatLeaf(key, std::stod(v));
            }
        }
        open.back()->kids.push_back(std::move(n));
        open.push_back(&open.back()->kids.back());
    }
    return root.kids.empty() ? root : std::move(root.kids.front());
}

// saveload/controls/list_item_game_save (8dcc58226e12b2c8): the row of the game's own Load Game list, without its
// data bindings. Fewer objects per row (the pool holds ~6482): no mission name wrapper, no panel around the divider, date
// and time in one text.
constexpr const char* kSaveRowText = R"(<Item type="rage__fwuiGrid">
 <BehaviorSet>
  <Behaviors>
   <Item type="uiScreenFocusableBehavior">
    <Name>focusable
   <Item type="uiBehaviorStyledState">
    <StyleConversion>
     <SourceID>common_controls+list_item_text_body_conversion
    <Context>
     <PathType>PATH_LOCAL
     <Path>TXT_Label
   <Item type="uiBehaviorStyledState">
    <StyleConversion>
     <SourceID>common_controls+list_item_text_body_conversion
    <Context>
     <PathType>PATH_LOCAL
     <Path>GRD_SaveSlotDetails.TXT_Kind
   <Item type="uiBehaviorStyledState">
    <StyleConversion>
     <SourceID>common_controls+list_item_text_body_conversion
    <Context>
     <PathType>PATH_LOCAL
     <Path>GRD_SaveSlotDetails.TXT_DateSaved
   <Item type="uiBehaviorStyledState">
    <StyleConversion>
     <SourceID>common_controls+list_item_background
    <Context>
     <PathType>PATH_LOCAL
     <Path>PRE_Background
 <Style>MENU_LISTITEM_LAYOUT_PARAMS
 <Name>ROW
 <Children>
  <Item type="UIRectangle">
   <LayoutParams>
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_AUTO
    <horizontalAlignment>HALIGN_STRETCH
    <verticalAlignment>VALIGN_STRETCH
   <SpecializedLayoutParams type="rage__fwuiStretchParams">
    <Stretch>FILL
   <DependencyLayoutParams type="rage__GridChildParams">
    columnSpan=int:5
   <Style>MENU_BACKGROUND_NEUTRAL_ENABLED
   <Name>PRE_Background
  <Item type="UIRectangle">
   <LayoutParams>
    height=3
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_RAW
    <horizontalAlignment>HALIGN_STRETCH
    <verticalAlignment>VALIGN_BOTTOM
   <SpecializedLayoutParams type="rage__fwuiStretchParams">
    <Stretch>FILL
   <DependencyLayoutParams type="rage__GridChildParams">
    columnSpan=int:5
   <Style>DIVIDER_LIGHT_GRADIENT_FADE_RIGHT
   <Name>RECT_Divider
  <Item type="UIText">
   <LayoutParams>
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_AUTO
    <horizontalAlignment>HALIGN_STRETCH
    <verticalAlignment>VALIGN_CENTER
   <DependencyLayoutParams type="rage__GridChildParams">
    column=int:1
   <Style>MENU_TEXT_NEUTRAL_ENABLED
   <Name>TXT_Label
   <RawText>LABEL
   <TruncationType>ELLIPSIS
   <ParagraphStyle>SINGLELINE
  <Item type="rage__fwuiGrid">
   <LayoutParams>
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_AUTO
    <horizontalAlignment>HALIGN_RIGHT
    <verticalAlignment>VALIGN_CENTER
   <SpecializedLayoutParams type="rage__GridParams">
    <columns>
     <Item>
      <type>SIZING_TYPE_AUTO
     <Item>
      <type>SIZING_TYPE_AUTO
    <rows>
     <Item>
   <DependencyLayoutParams type="rage__GridChildParams">
    column=int:3
   <Name>GRD_SaveSlotDetails
   <Children>
    <Item type="UIText">
     <LayoutParams>
      rightMargin=48
      <widthContentMode>CONTENT_MODE_AUTO
      <heightContentMode>CONTENT_MODE_AUTO
      <horizontalAlignment>HALIGN_LEFT
      <verticalAlignment>VALIGN_CENTER
     <DependencyLayoutParams type="rage__GridChildParams">
     <Style>MENU_TEXT_NEUTRAL_ENABLED
     <Name>TXT_Kind
     Alpha=int:50
     <RawText>KIND
    <Item type="UIText">
     <LayoutParams>
      <widthContentMode>CONTENT_MODE_AUTO
      <heightContentMode>CONTENT_MODE_AUTO
      <horizontalAlignment>HALIGN_LEFT
      <verticalAlignment>VALIGN_CENTER
     <DependencyLayoutParams type="rage__GridChildParams">
      column=int:1
     <Style>MENU_TEXT_NEUTRAL_ENABLED
     <Name>TXT_DateSaved
     <RawText>DATE
)";

// Breadcrumb + title of SCRN_SaveLoadGame (93cd3e2293619436, GRD_MenuHeader)
constexpr const char* kHeaderText = R"(<Item type="rage__fwuiGrid">
 <LayoutParams>
  <widthContentMode>CONTENT_MODE_AUTO
  <heightContentMode>CONTENT_MODE_AUTO
  <horizontalAlignment>HALIGN_STRETCH
  <verticalAlignment>VALIGN_TOP
 <SpecializedLayoutParams type="rage__GridParams">
  <columns>
   <Item>
  <rows>
   <Item>
    size=72
    <type>SIZING_TYPE_PIXEL
   <Item>
 <Name>GRD_MenuHeader
 <Children>
  <Item type="UIText">
   <LayoutParams>
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_AUTO
    <horizontalAlignment>HALIGN_LEFT
    <verticalAlignment>VALIGN_CENTER
   <DependencyLayoutParams type="rage__GridChildParams">
   <Style>MENU_SUBHEADER
   <Name>TXT_Breadcrumb
   <Color>COLOR_TEXT_LIGHT_EMPHASIS_HIGH
   Alpha=int:50
   <Text>PM_INDX_GAME
  <Item type="UIText">
   <LayoutParams>
    topMargin=-16
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_AUTO
    <horizontalAlignment>HALIGN_LEFT
    <verticalAlignment>VALIGN_CENTER
   <DependencyLayoutParams type="rage__GridChildParams">
    row=int:1
   <Style>MENU_HEADER
   <Name>TXT_Header
   <RawText>HEADER
)";

// Tab strip of the player menu (ea4c0c7f1d6bab28, PRE_Header_Tabs): the header control itself moves the Active flag
// of its items on LB / RB, both ways.
constexpr const char* kTabHeaderText = R"(<Item type="rage__fwuiTabHeaderControl">
 <LayoutParams>
  <widthContentMode>CONTENT_MODE_AUTO
  <heightContentMode>CONTENT_MODE_AUTO
  <horizontalAlignment>HALIGN_LEFT
  <verticalAlignment>VALIGN_TOP
 <DependencyLayoutParams type="rage__GridChildParams">
  row=int:1
 <Name>PRE_Header_Tabs
 <Children>
  <Item type="rage__fwuiGrid">
   <LayoutParams>
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_AUTO
    <horizontalAlignment>HALIGN_LEFT
    <verticalAlignment>VALIGN_TOP
   <SpecializedLayoutParams type="rage__GridParams">
    <columns>
     <Item>
      size=64
      <type>SIZING_TYPE_PIXEL
     <Item>
      size=48
      <type>SIZING_TYPE_PIXEL
     <Item>
      <type>SIZING_TYPE_AUTO
     <Item>
      size=48
      <type>SIZING_TYPE_PIXEL
     <Item>
      size=64
      <type>SIZING_TYPE_PIXEL
    <rows>
     <Item>
   <Name>GRD_TabGroup
   <Children>
    <Item type="rage__fwuiStackPanel">
     <LayoutParams>
      <widthContentMode>CONTENT_MODE_AUTO
      <heightContentMode>CONTENT_MODE_AUTO
      <horizontalAlignment>HALIGN_LEFT
      <verticalAlignment>VALIGN_CENTER
     <SpecializedLayoutParams type="rage__StackPanelParams">
      padding=80
      <orientation>PANEL_ORIENT_HORIZONTAL
     <DependencyLayoutParams type="rage__GridChildParams">
      column=int:2
     <Name>STACK_TabGroups
     <Children>
    <Item type="UIIcon">
     <LayoutParams>
      <widthContentMode>CONTENT_MODE_AUTO
      <heightContentMode>CONTENT_MODE_AUTO
      <horizontalAlignment>HALIGN_LEFT
      <verticalAlignment>VALIGN_CENTER
     <BehaviorSet>
      <Behaviors>
       <Item type="uiInputIconCursorInteractionBehavior">
        <Name>interactionBehavior
     <DependencyLayoutParams type="rage__GridChildParams">
     <Name>ICON_Left
     <IconToken>~INPUT_FRONTEND_LB~
    <Item type="UIIcon">
     <LayoutParams>
      <widthContentMode>CONTENT_MODE_AUTO
      <heightContentMode>CONTENT_MODE_AUTO
      <horizontalAlignment>HALIGN_RIGHT
      <verticalAlignment>VALIGN_CENTER
     <BehaviorSet>
      <Behaviors>
       <Item type="uiInputIconCursorInteractionBehavior">
        <Name>interactionBehavior
     <DependencyLayoutParams type="rage__GridChildParams">
      column=int:4
     <Name>ICON_right
     <IconToken>~INPUT_FRONTEND_RB~
 <TabSelection>
  <ScriptEventOp type="rage__fwuiScreenInputScriptEventOperation">
   <EventChannel>DEAR_DIARY
   <HashParameter>dd_tab
  <Message>rage__fwuiInputMessageItemNavigatePage
 <TabItemContainerPath>
  <Path>GRD_TabGroup.STACK_TabGroups
 <TabControlPath>
  <Path>^.COR_TabControl
)";
constexpr const char* kTabItemText = R"(<Item type="rage__fwuiTabItemControl">
 <LayoutParams>
  <widthContentMode>CONTENT_MODE_AUTO
  <heightContentMode>CONTENT_MODE_AUTO
  <horizontalAlignment>HALIGN_LEFT
  <verticalAlignment>VALIGN_CENTER
 <Name>TAB
 <Children>
  <Item type="rage__fwuiPanel">
   <LayoutParams>
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_AUTO
    <horizontalAlignment>HALIGN_LEFT
    <verticalAlignment>VALIGN_CENTER
   <Name>PAN_Tab
   <Children>
    <Item type="UIText">
     <LayoutParams>
      <widthContentMode>CONTENT_MODE_AUTO
      <heightContentMode>CONTENT_MODE_AUTO
      <horizontalAlignment>HALIGN_CENTER
      <verticalAlignment>VALIGN_CENTER
     <BindingSet>
      <LinkRequests>
       <Item>
        <MemberPath>
         <PathType>PATH_LOCAL
         <Path>Style
        <BindingSetup>
         <PathType>PATH_LOCAL
         <Path>^.^.^.^.Active
        <Converter type="rage__fwuiBoolHashValueConversion">
         <OnTrue>HEADER_TAB_ACTIVE
         <OnFalse>HEADER_TAB_INACTIVE
     <Style>HEADER_TAB_INACTIVE
     <Name>TXT_Tab
     <RawText>TAB
     <HAlign>CENTER
    <Item type="UIRectangle">
     <LayoutParams>
      height=3
      <widthContentMode>CONTENT_MODE_AUTO
      <heightContentMode>CONTENT_MODE_RAW
      <horizontalAlignment>HALIGN_STRETCH
      <verticalAlignment>VALIGN_BOTTOM
     <BindingSet>
      <LinkRequests>
       <Item>
        <MemberPath>
         <PathType>PATH_LOCAL
         <Path>Visible
        <BindingSetup>
         <PathType>PATH_LOCAL
         <Path>^.^.^.^.Active
     <Style>DIVIDER_THEME_GRADIENT_CENTRAL
     <Name>RECT_Underline
     Visible=false
)";
// As in the social media feed (e5e97ec74084b71c): the header needs a TabControl, the content is shown by bindings.
constexpr const char* kTabControlText = R"(<Item type="rage__fwuiTabControl">
 <LayoutParams>
  <widthContentMode>CONTENT_MODE_AUTO
  <heightContentMode>CONTENT_MODE_AUTO
  <horizontalAlignment>HALIGN_STRETCH
  <verticalAlignment>VALIGN_STRETCH
 <Name>COR_TabControl
 <TabContentContainerPath>
  <Path>^.PAN_DD_TabCount
)";
// One line of text above a list: the sort order (with the LS icon) or the question of a confirmation page.
constexpr const char* kSubtitleText = R"(<Item type="rage__fwuiStackPanel">
 <LayoutParams>
  <widthContentMode>CONTENT_MODE_AUTO
  <heightContentMode>CONTENT_MODE_AUTO
  <horizontalAlignment>HALIGN_LEFT
  <verticalAlignment>VALIGN_CENTER
 <SpecializedLayoutParams type="rage__StackPanelParams">
  padding=24
  <orientation>PANEL_ORIENT_HORIZONTAL
 <DependencyLayoutParams type="rage__GridChildParams">
 <Name>STACK_DD_Subtitle
 <Children>
  <Item type="UIText">
   <LayoutParams>
    <widthContentMode>CONTENT_MODE_AUTO
    <heightContentMode>CONTENT_MODE_AUTO
    <horizontalAlignment>HALIGN_LEFT
    <verticalAlignment>VALIGN_CENTER
   <Style>MENU_TEXT_NEUTRAL_ENABLED
   <Name>TXT_Subtitle
   <RawText>SUBTITLE
)";
constexpr const char* kSortIconText = R"(<Item type="UIIcon">
 <LayoutParams>
  <widthContentMode>CONTENT_MODE_AUTO
  <heightContentMode>CONTENT_MODE_AUTO
  <horizontalAlignment>HALIGN_LEFT
  <verticalAlignment>VALIGN_CENTER
 <Name>ICON_Sort
 <IconToken>~INPUT_FRONTEND_LS~
)";

// The Visible member of `item` follows `path` (inverted: hidden while it is true). Goes right after LayoutParams.
void bindMember(Node& item, const std::string& member, const std::string& path, bool invert) {
    Node* reqs = nullptr;
    if (Node* bs = rbf::child(item, "BindingSet")) reqs = rbf::child(*bs, "LinkRequests");
    Node req = rbf::element("Item");
    req.kids.push_back(withKids(rbf::element("MemberPath"),
                                {rbf::textElement("PathType", "PATH_LOCAL"), rbf::textElement("Path", member)}));
    req.kids.push_back(withKids(rbf::element("BindingSetup"),
                                {rbf::textElement("PathType", "PATH_LOCAL"), rbf::textElement("Path", path)}));
    if (invert)
        req.kids.push_back(withKids(typed("Converter", "rage__fwuiBoolValueConversion"), {rbf::boolLeaf("Invert", true)}));
    if (reqs) {
        reqs->kids.push_back(std::move(req));
        return;
    }
    size_t pos = 0;
    while (pos < item.kids.size() && item.kids[pos].name != "LayoutParams") ++pos;
    pos = pos < item.kids.size() ? pos + 1 : 0;
    if (pos < item.kids.size() && item.kids[pos].name == "BehaviorSet") ++pos;
    item.kids.insert(item.kids.begin() + long(pos),
                     withKids(rbf::element("BindingSet"), {withKids(rbf::element("LinkRequests"), {std::move(req)})}));
}

void bindVisible(Node& item, const std::string& path, bool invert) { bindMember(item, "Visible", path, invert); }

}  // namespace

// Split pages, in the 3840 x 2160 virtual canvas (SCRN_SaveLoadGame: 1920 px list, 1416 px picture column)
constexpr double kListW = 1920.0, kGapW = 104.0, kPreviewW = 1408.0, kPreviewH = 1320.0;
constexpr double kFrameH = 1780.0, kTitleH = 200.0, kTabsH = 120.0, kSubtitleH = 88.0;

struct Builder::Impl {
    rbf::Doc doc;             // vanilla SCRN_PauseMenu
    Path partitaStack;        // doc.root -> STACK_Navigation_SaveGame_Index (Partita rows)
    Path partitaPage;         // doc.root -> SS_SaveGame_Index_Open
    Node codeEventOp;         // <CodeEventOp><EventData type="uiGenericEventData_HashString"/></CodeEventOp>
    Node row;                 // slim clone of PREFAB_List_Item_Load (selectable rebuilt per row)
    Node rowSoviet;           // `row` without the divider line and the marquee
    Path rowName, rowLabel, rowBehaviors;  // in `row`: Name element, TXT_Label RawText element, Behaviors
    Path rowLabelSoviet;                   // RawText in `rowSoviet` (the other paths are the same)
    size_t rowSelectable = 0;              // index of the selectable in Behaviors.kids
    Node shell;               // clone of SS_SaveGame_Index_Open: no rows, no build number, RawText header
    Path shellName, shellHeader, shellStack, shellHost;  // Name / RawText / STACK item / PAN_Navigation_List_Host
    Path shellBackParam;      // HashParameter text element of the page's Back hotkey
    size_t shellChildren = 0; // index of <Children> in the page (kids[0] = PREFAB_Options blade)
    Node hidePanel;           // rage__fwuiPanel wrapper: Visible <- NOT <path> (path / child set per use)
    Node scrollViewer;        // rage__fwuiScrollViewer with empty Children, linked to the bar in scrollBox
    Node scrollBox;           // PAN_ScrollBar_Container {SBAR_ScrollBar {RECT_Nub}} (GRD_List_and_ScrollBar pattern)
    Node saveRow = fromText(kSaveRowText);
    bool ok = false;

    Node selectable(const std::string& behaviorName, const char* message, const std::string& hint,
                    const std::string& event, bool exitToGame, const std::string& subscreen) const {
        Node s = rbf::item("uiScreenSelectableBehavior");
        s.kids.push_back(rbf::textElement("Name", behaviorName));
        s.kids.push_back(rbf::textElement("Flags", "OP_TRIGGER_FLAGS_ON_SELECT"));
        s.kids.push_back(codeEventOp);
        Node op = rbf::element("ScriptEventOp");
        op.kids.push_back(rbf::textElement("EventChannel", event.empty() ? "0" : "DEAR_DIARY"));
        if (!event.empty()) op.kids.push_back(rbf::textElement("HashParameter", event));
        s.kids.push_back(std::move(op));
        if (exitToGame) s.kids.push_back(withKids(rbf::element("FlowOp"), {rbf::textElement("Link", "exit_to_game")}));
        s.kids.push_back(rbf::textElement("HintText", hint));
        s.kids.push_back(rbf::textElement("Message", message));
        if (!subscreen.empty()) s.kids.push_back(rbf::textElement("SubscreenLink", subscreen));
        return s;
    }

    Node makeRow(const Row& r, size_t uid, bool slim) const {
        const std::string nm = "PREFAB_List_Item_DD_" + std::to_string(uid);
        const bool save = !r.date.empty();
        Node n = save ? saveRow : slim ? rowSoviet : row;
        Node* beh = nullptr;
        size_t at0 = 0;  // where the accept behaviour goes
        if (save) {
            rbf::setText(*rbf::child(n, "Name"), nm);
            const std::pair<const char*, const std::string*> texts[] = {
                {"TXT_Label", &r.label}, {"TXT_Kind", &r.kind}, {"TXT_DateSaved", &r.date}};
            for (const auto& t : texts) rbf::setText(*rbf::child(*rbf::findItem(n, t.first), "RawText"), *t.second);
            beh = rbf::child(*rbf::child(n, "BehaviorSet"), "Behaviors");
            at0 = 1;
            beh->kids.insert(beh->kids.begin() + 1, Node());
        } else {
            rbf::setText(*at(n, rowName), nm);
            rbf::setText(*at(n, slim ? rowLabelSoviet : rowLabel), r.label);
            beh = at(n, rowBehaviors);
            at0 = rowSelectable;
        }
        beh->kids[at0] = selectable("selectable", "rage__fwuiInputMessageAccept", r.hint, r.event, r.exitToGame, r.subscreen);
        if (!r.toggleEvent.empty() || !r.toggleSubscreen.empty()) {
            beh->kids.insert(beh->kids.begin() + long(at0) + 1,
                             selectable("toggle", "rage__fwuiInputMessageToggle", r.toggleHint, r.toggleEvent,
                                        r.toggleExitToGame, r.toggleSubscreen));
        }
        if (!r.focusEvent.empty()) {
            Node f = rbf::item("uiFocusedScriptEventBehavior");
            f.kids.push_back(rbf::textElement("Name", "focus"));
            f.kids.push_back(rbf::textElement("EventChannel", "DEAR_DIARY"));
            f.kids.push_back(rbf::textElement("HashParameter", r.focusEvent));
            beh->kids.push_back(std::move(f));
        }
        return n;
    }

    static Node makeGridColRow(double px) {
        if (px <= 0.0) return rbf::element("Item");  // 1* star sizing
        return withKids(rbf::element("Item"),
                        {floatLeaf("size", px), rbf::textElement("type", "SIZING_TYPE_PIXEL")});
    }

    static Node makeGridParams(const std::vector<double>& cols, const std::vector<double>& rows) {
        Node gp = typed("SpecializedLayoutParams", "rage__GridParams");
        Node c = rbf::element("columns");
        for (double w : cols) c.kids.push_back(makeGridColRow(w));
        Node r = rbf::element("rows");
        for (double h : rows) r.kids.push_back(makeGridColRow(h));
        gp.kids.push_back(std::move(c));
        gp.kids.push_back(std::move(r));
        return gp;
    }

    static Node makeGridChild(int col, int row, int colSpan = 1) {
        Node dlp = typed("DependencyLayoutParams", "rage__GridChildParams");
        if (col > 0) {
            Node n;
            n.kind = rbf::Kind::Int;
            n.name = "column";
            n.raw = uint32_t(col);
            dlp.kids.push_back(std::move(n));
        }
        if (row > 0) {
            Node n;
            n.kind = rbf::Kind::Int;
            n.name = "row";
            n.raw = uint32_t(row);
            dlp.kids.push_back(std::move(n));
        }
        if (colSpan > 1) {
            Node n;
            n.kind = rbf::Kind::Int;
            n.name = "columnSpan";
            n.raw = uint32_t(colSpan);
            dlp.kids.push_back(std::move(n));
        }
        return dlp;
    }

    static Node makeStretchLp(const char* hAlign = "HALIGN_STRETCH", const char* vAlign = "VALIGN_STRETCH") {
        return withKids(rbf::element("LayoutParams"),
                        {rbf::textElement("widthContentMode", "CONTENT_MODE_AUTO"),
                         rbf::textElement("heightContentMode", "CONTENT_MODE_AUTO"),
                         rbf::textElement("horizontalAlignment", hAlign),
                         rbf::textElement("verticalAlignment", vAlign)});
    }

    // Left scrollable list + right picture (a runtime texture the host redraws for the focused row).
    Node makeSplitPane(const Node& stackProto, const std::vector<Row>& rows, const std::string& previewTxd,
                       const std::string& previewTex, size_t tabIdx, size_t& uid, bool slim) const {
        const std::string sfx = std::to_string(tabIdx);
        const std::string leftName = "PAN_DD_Left_" + sfx;
        const std::string svName = "SV_DD_List_" + sfx;
        const std::string stackName = "STACK_DD_List_" + sfx;

        // 1. Left column: scrollable list stack inside PAN_DD_Left_<t> (col 0)
        Node st = stackProto;
        rbf::setText(*rbf::child(st, "Name"), stackName);
        setLayoutValue(st, "verticalAlignment", "VALIGN_TOP");
        if (Node* bs = rbf::child(st, "BehaviorSet"))
            if (Node* behs = rbf::child(*bs, "Behaviors"))
                behs->kids.erase(std::remove_if(behs->kids.begin(), behs->kids.end(), [](const Node& b) {
                    return b.kind == rbf::Kind::Element && rbf::itemType(b) == "uiScreenNavigationBehavior";
                }), behs->kids.end());
        {
            Node* bs = rbf::child(st, "BehaviorSet");
            if (!bs) {
                auto it = std::find_if(st.kids.begin(), st.kids.end(), [](const Node& k) {
                    return k.kind == rbf::Kind::Element && k.name == "SpecializedLayoutParams";
                });
                bs = &*st.kids.insert(it, withKids(rbf::element("BehaviorSet"), {rbf::element("Behaviors")}));
            }
            Node* behs = rbf::child(*bs, "Behaviors");
            Node sprite = rbf::item("rage__fwuiDisplayObjectBehavior");
            sprite.kids.push_back(rbf::textElement("SymbolName", "flash.display.Sprite"));
            behs->kids.push_back(std::move(sprite));
        }
        Node* stKids = rbf::child(st, "Children");
        stKids->kids.clear();
        stKids->kids.reserve(rows.size());
        for (const Row& r : rows) stKids->kids.push_back(makeRow(r, uid++, slim));

        Node leftPane = rbf::item("rage__fwuiPanel");
        leftPane.kids.push_back(makeStretchLp());
        leftPane.kids.push_back(rbf::textElement("Name", leftName));
        Node leftKids = rbf::element("Children");
        {
            Node sv = scrollViewer;
            rbf::setText(*rbf::child(sv, "Name"), svName);
            rbf::child(sv, "Children")->kids.push_back(std::move(st));
            leftKids.kids.push_back(std::move(sv));
            leftKids.kids.push_back(scrollBox);
        }
        leftPane.kids.push_back(std::move(leftKids));

        // 2. Right column: single crisp native UIImage bound to runtime TXD (screenshot + minimap + details card)
        Node rightBox = rbf::item("rage__fwuiPanel");
        rightBox.kids.push_back(makeStretchLp("HALIGN_LEFT", "VALIGN_TOP"));
        rightBox.kids.push_back(makeGridChild(2, 0));
        rightBox.kids.push_back(rbf::textElement("Name", "PAN_DD_RightBox_" + sfx));
        Node rightKids = rbf::element("Children");
        if (!previewTxd.empty() && !previewTex.empty()) {
            Node img = rbf::item("UIImage");
            Node lp = makeStretchLp("HALIGN_LEFT", "VALIGN_TOP");
            // the 896x840 picture in the right column (4K virtual canvas)
            lp.kids.insert(lp.kids.begin(), floatLeaf("height", kPreviewH));
            lp.kids.insert(lp.kids.begin(), floatLeaf("width", kPreviewW));
            img.kids.push_back(std::move(lp));
            setLayoutValue(img, "widthContentMode", "CONTENT_MODE_RAW");
            setLayoutValue(img, "heightContentMode", "CONTENT_MODE_RAW");
            Node stretch = typed("SpecializedLayoutParams", "rage__fwuiStretchParams");
            stretch.kids.push_back(rbf::textElement("Stretch", "FILL"));
            img.kids.push_back(std::move(stretch));
            img.kids.push_back(rbf::textElement("Name", "IMG_DD_Preview_" + sfx));
            img.kids.push_back(rbf::textElement("TextureDictionary", previewTxd));
            img.kids.push_back(rbf::textElement("Texture", previewTex));
            rightKids.kids.push_back(std::move(img));
        }
        rightBox.kids.push_back(std::move(rightKids));

        // 3. Split grid container (left list, gap, right picture)
        Node grid = rbf::item("rage__fwuiGrid");
        grid.kids.push_back(makeStretchLp());
        grid.kids.push_back(makeGridParams({kListW, kGapW, kPreviewW}, {0.0}));
        grid.kids.push_back(rbf::textElement("Name", "GRD_DD_Tab_" + sfx));
        grid.kids.push_back(withKids(rbf::element("Children"), {std::move(leftPane), std::move(rightBox)}));
        return grid;
    }

    // inner (a blade) wrapped in ONE panel hidden while any of `visiblePaths` (the child sub-screens) is visible:
    // one LinkRequest per child on the same Visible member (as UiHomeScreenApp back.Enabled has two sources), the
    // last child that changed wins, and only one child is open at a time. A chain of one wrapper per child nested
    // the tree 2 levels per child (206 for Secondarie, vanilla max 36) and crashed the game's RBF parser.
    Node hideWhileAny(Node inner, const std::vector<std::string>& visiblePaths) const {
        Node w = hidePanel;
        Node* reqs = rbf::child(*rbf::child(w, "BindingSet"), "LinkRequests");
        const Node proto = reqs->kids[0];
        reqs->kids.clear();
        reqs->kids.reserve(visiblePaths.size());
        for (const std::string& path : visiblePaths) {
            Node r = proto;
            rbf::setText(*rbf::child(*rbf::child(r, "BindingSetup"), "Path"), path);
            reqs->kids.push_back(std::move(r));
        }
        rbf::child(w, "Children")->kids.push_back(std::move(inner));
        return w;
    }

    // blade of `screen` (Children.kids[0]) hidden by the pages in `hidePaths`; one placeholder per child page after it
    void nestChildren(Node& screen, const std::vector<std::string>& hidePaths, const std::vector<std::string>& childNames) const {
        Node& kids = screen.kids[shellChildren];
        if (!hidePaths.empty()) {
            std::vector<std::string> vis;
            vis.reserve(hidePaths.size());
            for (const std::string& path : hidePaths) vis.push_back(path + ".Visible");
            kids.kids[0] = hideWhileAny(std::move(kids.kids[0]), vis);
        }
        for (const std::string& c : childNames) kids.kids.push_back(rbf::element(std::string(1, rbf::kPlaceholderMark) + c));
    }

    // The page in the other order (L3) opens at the tab the page under it shows. `path` (that page's tab control) is
    // absolute: ^ does not climb out of a sub-screen, vanilla never does it. Only this way round: an InitialTab bound
    // to the page's own control, or on both pages, stops LB / RB; without any InitialTab a page stays at its tab.
    void openAtTabOf(Node& screen, const std::string& path) const {
        bindMember(*rbf::findItem(screen.kids[shellChildren].kids[0], "PRE_Header_Tabs"), "InitialTab", path + ".CurrentContentIndex", false);
    }

    // A page of ours in the shape of the game's Load Game screen: breadcrumb + title, then (tabbed page) the tab strip,
    // then one line of text and the list on the left with the picture on the right.
    Node makeSplitFrame(const Page& p, const Node& stackProto, size_t& uid, bool slim) const {
        Node frame = rbf::item("rage__fwuiGrid");
        Node lp = makeStretchLp("HALIGN_CENTER", "VALIGN_CENTER");
        lp.kids.insert(lp.kids.begin(), floatLeaf("height", kFrameH));
        lp.kids.insert(lp.kids.begin(), floatLeaf("width", kListW + kGapW + kPreviewW));
        frame.kids.push_back(std::move(lp));
        setLayoutValue(frame, "widthContentMode", "CONTENT_MODE_RAW");
        setLayoutValue(frame, "heightContentMode", "CONTENT_MODE_RAW");
        const bool tabRow = !p.tabs.empty();
        frame.kids.push_back(makeGridParams({0.0}, {kTitleH, tabRow ? kTabsH : 1.0, 0.0}));
        frame.kids.push_back(rbf::textElement("Name", "GRD_DD_Split"));
        Node kids = rbf::element("Children");
        {
            Node title = fromText(kHeaderText);
            rbf::setText(*rbf::child(*rbf::findItem(title, "TXT_Header"), "RawText"), p.header);
            kids.kids.push_back(std::move(title));
        }
        if (tabRow) {
            // The control counts the children of its container; the lists themselves follow the Active flags.
            Node box = rbf::item("rage__fwuiPanel");
            box.kids.push_back(makeStretchLp("HALIGN_LEFT", "VALIGN_TOP"));
            box.kids.push_back(rbf::textElement("Name", "PAN_DD_TabCount"));
            Node each = rbf::element("Children");
            for (size_t ti = 0; ti < p.tabs.size(); ++ti) {
                Node one = rbf::item("rage__fwuiPanel");
                one.kids.push_back(makeStretchLp("HALIGN_LEFT", "VALIGN_TOP"));
                one.kids.push_back(rbf::textElement("Name", "PAN_DD_Tab_" + std::to_string(ti)));
                each.kids.push_back(std::move(one));
            }
            box.kids.push_back(std::move(each));
            kids.kids.push_back(fromText(kTabControlText));
            kids.kids.push_back(std::move(box));
            Node strip = fromText(kTabHeaderText);
            Node* items = rbf::child(*rbf::findItem(strip, "STACK_TabGroups"), "Children");
            for (size_t ti = 0; ti < p.tabs.size(); ++ti) {
                Node t = fromText(kTabItemText);
                rbf::setText(*rbf::child(t, "Name"), "PRE_DD_Tab_" + std::to_string(ti));
                rbf::setText(*rbf::child(*rbf::findItem(t, "TXT_Tab"), "RawText"), p.tabs[ti].label);
                items->kids.push_back(std::move(t));
            }
            kids.kids.push_back(std::move(strip));
        }
        Node content = rbf::item("rage__fwuiPanel");
        content.kids.push_back(makeStretchLp());
        content.kids.push_back(makeGridChild(0, 2));
        content.kids.push_back(rbf::textElement("Name", "PAN_DD_TabContent"));
        Node panes = rbf::element("Children");
        const size_t n = tabRow ? p.tabs.size() : 1;
        for (size_t ti = 0; ti < n; ++ti) {
            const std::string sfx = std::to_string(ti);
            Node pane = rbf::item("rage__fwuiGrid");
            pane.kids.push_back(makeStretchLp());
            const std::string& sub = tabRow ? p.tabs[ti].subtitle : p.subtitle;
            pane.kids.push_back(makeGridParams({0.0}, {sub.empty() ? 1.0 : kSubtitleH, 0.0}));
            pane.kids.push_back(rbf::textElement("Name", "GRD_DD_Pane_" + sfx));
            if (tabRow) {
                // ^ counts the Children collections too
                bindVisible(pane, "^.^.^.PRE_Header_Tabs.Children.GRD_TabGroup.Children.STACK_TabGroups.Children."
                                      "PRE_DD_Tab_" + sfx + ".Active", false);
                if (ti > 0) pane.kids.push_back(rbf::boolLeaf("Visible", false));
            }
            Node paneKids = rbf::element("Children");
            if (!sub.empty()) {
                Node line = fromText(kSubtitleText);
                Node* lineKids = rbf::child(line, "Children");
                rbf::setText(*rbf::child(lineKids->kids[0], "RawText"), sub);
                if (tabRow) lineKids->kids.insert(lineKids->kids.begin(), fromText(kSortIconText));
                paneKids.kids.push_back(std::move(line));
            }
            // The lists of the other tabs must not take input: hidden alone, all five answered every button at once.
            Node split = makeSplitPane(stackProto, tabRow ? p.tabs[ti].rows : p.rows, p.previewTxd, p.previewTex, ti, uid, slim);
            for (size_t i = 0; i < split.kids.size(); ++i) {
                if (split.kids[i].name != "SpecializedLayoutParams") continue;
                split.kids.insert(split.kids.begin() + long(i) + 1, makeGridChild(0, 1));
                break;
            }
            if (tabRow) {
                bindMember(*rbf::findItem(split, "SV_DD_List_" + sfx), "BehaviorSet.Behaviors.navigable.Enabled",
                           "^.^.^.^.^.^.Visible", false);  // ScrollViewer > left > split > pane
                for (Node& r : rbf::child(*rbf::findItem(split, "STACK_DD_List_" + sfx), "Children")->kids)
                    for (const char* b : {"selectable", "toggle"})
                        for (const char* what : {".Enabled", ".HintVisible"})
                            if (rbf::behavior(r, b))  // row > stack > ScrollViewer > left > split > pane
                                bindMember(r, std::string("BehaviorSet.Behaviors.") + b + what,
                                           "^.^.^.^.^.^.^.^.^.^.Visible", false);
            }
            paneKids.kids.push_back(std::move(split));
            pane.kids.push_back(std::move(paneKids));
            panes.kids.push_back(std::move(pane));
        }
        content.kids.push_back(std::move(panes));
        kids.kids.push_back(std::move(content));
        frame.kids.push_back(std::move(kids));
        return frame;
    }

    Node makePage(const Page& p, size_t& uid, bool slim, const std::string& backEvent) const {
        Node n = shell;
        rbf::setText(*at(n, shellName), p.name);
        rbf::setText(*at(n, shellHeader), p.header);
        rbf::setText(*at(n, shellBackParam), p.backEvent.empty() ? backEvent : p.backEvent);
        if (!p.flipSubscreen.empty()) {
            // LS: SCRN_PauseMenu runs in the FRONTEND input context, where the left stick click is ToggleFreeCamera
            // (rage__fwuiInputMessageRename is bound to it in the shops only). One hotkey for the page: on the rows it
            // was answered once per list, and the page opened five times over.
            Node* behs = rbf::child(*rbf::child(n, "BehaviorSet"), "Behaviors");
            Node hk = rbf::item("uiScreenHotkeyBehavior");
            hk.kids.push_back(rbf::textElement("Name", "sort"));
            hk.kids.push_back(codeEventOp);
            hk.kids.push_back(withKids(rbf::element("ScriptEventOp"), {rbf::textElement("EventChannel", "DEAR_DIARY"),
                                                                        rbf::textElement("HashParameter", p.flipEvent)}));
            hk.kids.push_back(rbf::boolLeaf("HintVisible", false));
            hk.kids.push_back(rbf::textElement("Message", "uiInputMessageToggleFreeCamera"));
            hk.kids.push_back(rbf::textElement("SubscreenLink", p.flipSubscreen));
            behs->kids.push_back(std::move(hk));
        }
        // p.split comes first: the split panes bring their own scroll viewer, and the shell's paths are gone after it
        if (p.split) {
            const Node stackProto = *at(n, shellStack);  // before the blade is emptied
            Node& blade = n.kids[shellChildren].kids[0];
            rbf::removeChild(blade, "Style");
            for (rbf::Attr& a : blade.attrs) {
                if (a.name == "type" && a.type == 6) {
                    a.str = "rage__fwuiPanel";
                    break;
                }
            }
            if (Node* bladeKids = rbf::child(blade, "Children")) {
                bladeKids->kids.clear();
                bladeKids->kids.push_back(makeSplitFrame(p, stackProto, uid, slim));
            }
            return n;
        }
        Node* kids = rbf::child(*at(n, shellStack), "Children");
        kids->kids.reserve(kids->kids.size() + p.rows.size());
        for (const Row& r : p.rows) kids->kids.push_back(makeRow(r, uid++, slim));
        if (p.scroll) {
            Node* hostKids = rbf::child(*at(n, shellHost), "Children");
            const size_t si = shellStack.back();
            Node st = std::move(hostKids->kids[si]);
            setLayoutValue(st, "verticalAlignment", "VALIGN_TOP");  // a STRETCH stack never scrolls
            // the ScrollViewer must own the navigation (SV_List pattern: navigable SV, plain StackPanel); with the
            // stack's own navigable kept, focus moved past the 12th row and the view never followed (run B2)
            if (Node* bs = rbf::child(st, "BehaviorSet"))
                if (Node* behs = rbf::child(*bs, "Behaviors"))
                    behs->kids.erase(std::remove_if(behs->kids.begin(), behs->kids.end(), [](const Node& b) {
                        return b.kind == rbf::Kind::Element && rbf::itemType(b) == "uiScreenNavigationBehavior";
                    }), behs->kids.end());
            // the viewer scrolls by moving its content's own display object (SP_Items / SP_Settings_Content carry a
            // flash.display.Sprite); the Partita stack has none, so the bar followed the focus but the rows stayed put
            // (run B9)
            {
                Node* bs = rbf::child(st, "BehaviorSet");
                if (!bs) {
                    auto it = std::find_if(st.kids.begin(), st.kids.end(),
                                           [](const Node& k) { return k.kind == rbf::Kind::Element && k.name == "SpecializedLayoutParams"; });
                    bs = &*st.kids.insert(it, withKids(rbf::element("BehaviorSet"), {rbf::element("Behaviors")}));
                }
                Node* behs = rbf::child(*bs, "Behaviors");
                Node sprite = rbf::item("rage__fwuiDisplayObjectBehavior");
                sprite.kids.push_back(rbf::textElement("SymbolName", "flash.display.Sprite"));
                behs->kids.push_back(std::move(sprite));
            }
            // PAN_Navigation_List_Host (grid cell, flash sprite) = {SV_DD_List {stack}, PAN_ScrollBar_Container}: the
            // viewer follows the focus through the bar it names (GRD_List_and_ScrollBar pattern). Without the bar the
            // list was clipped at the 12th row and never scrolled (runs B3/B4); a rage__fwuiGrid wrapper with
            // StackPanelParams (as in that pattern) crashed the game on load (runs B5..B8)
            Node sv = scrollViewer;
            rbf::child(sv, "Children")->kids.push_back(std::move(st));
            hostKids->kids[si] = std::move(sv);
            hostKids->kids.push_back(scrollBox);
        }
        return n;
    }
};

Builder::Builder() : impl_(new Impl) {}
Builder::~Builder() { delete impl_; }
bool Builder::ready() const { return impl_->ok; }

bool Builder::init(const uint8_t* vanilla, size_t n, std::string* err) {
    auto fail = [&](const char* why) {
        if (err) *err = why;
        impl_->ok = false;
        return false;
    };
    if (!isVanillaPause(vanilla, n)) return fail("not the vanilla SCRN_PauseMenu of build 1794606036");
    Impl& m = *impl_;
    std::string perr;
    if (!rbf::parse(vanilla, n, m.doc, &perr)) return fail("vanilla SCRN_PauseMenu does not parse");
    if (m.doc.root.name != "UIScreen" || rbf::itemName(m.doc.root) != "SCRN_PauseMenu") return fail("root is not SCRN_PauseMenu");

    m.partitaPage.clear();
    m.partitaStack.clear();
    if (!pathTo(m.doc.root, "SS_SaveGame_Index_Open", m.partitaPage)) return fail("SS_SaveGame_Index_Open missing");
    if (!pathTo(m.doc.root, "STACK_Navigation_SaveGame_Index", m.partitaStack)) return fail("Partita stack missing");
    Path loadPath;
    if (!pathTo(m.doc.root, "PREFAB_List_Item_Load", loadPath)) return fail("PREFAB_List_Item_Load missing");

    // ---- row template: PREFAB_List_Item_Load without icon, alert, narration, data binding
    m.row = *at(m.doc.root, loadPath);
    Node& row = m.row;
    rbf::removeChild(row, "BindingSet");  // Enabled <- pause_menu.DataProvider.LoadingAvailable
    Node* beh = rbf::behavior(row, "selectable");
    if (!beh) return fail("Carica has no selectable");
    if (Node* ce = rbf::child(*beh, "CodeEventOp")) m.codeEventOp = *ce;
    else return fail("Carica selectable has no CodeEventOp");
    Node* behaviors = rbf::child(*rbf::child(row, "BehaviorSet"), "Behaviors");
    auto& bk = behaviors->kids;
    for (size_t i = 0; i < bk.size();) {
        const std::string type = rbf::itemType(bk[i]), name = rbf::itemName(bk[i]);
        bool drop = name == "exit_subscreen" || type == "rage__fwuiNarrationSourceOnFocusBehavior";
        if (type == "uiBehaviorStyledState") {
            const Node* ctx = rbf::child(bk[i], "Context");
            const Node* path = ctx ? rbf::child(*ctx, "Path") : nullptr;
            drop = path && rbf::textOf(*path).find("PAN_Icon") != std::string::npos;
        }
        if (drop) bk.erase(bk.begin() + long(i));
        else ++i;
    }
    m.rowSelectable = SIZE_MAX;
    for (size_t i = 0; i < bk.size(); ++i)
        if (rbf::itemName(bk[i]) == "selectable") m.rowSelectable = i;
    if (m.rowSelectable == SIZE_MAX) return fail("row template lost its selectable");
    Path grd;
    if (!pathTo(row, "GRD_List_Item_Content", grd)) return fail("GRD_List_Item_Content missing");
    for (const char* x : {"PAN_Icon", "Cir_Alert", "IMG_Alert_Halo"})
        if (rbf::removeChildItem(*at(row, grd), x) != 1) return fail("row template: icon / alert layout changed");
    Path label;
    if (!pathTo(row, "TXT_Label", label)) return fail("TXT_Label missing");
    const long li = replaceTextChild(*at(row, label), "Text", "RawText", "");
    if (li < 0) return fail("TXT_Label has no Text");
    label.push_back(size_t(li));
    m.rowLabel = label;
    m.rowName.clear();
    for (size_t i = 0; i < row.kids.size(); ++i)
        if (row.kids[i].kind == rbf::Kind::Element && row.kids[i].name == "Name") m.rowName = {i};
    if (m.rowName.empty()) return fail("row has no Name");
    m.rowBehaviors.clear();
    for (size_t i = 0; i < row.kids.size(); ++i)
        if (row.kids[i].kind == rbf::Kind::Element && row.kids[i].name == "BehaviorSet") {
            Node& bs = row.kids[i];
            for (size_t j = 0; j < bs.kids.size(); ++j)
                if (bs.kids[j].kind == rbf::Kind::Element && bs.kids[j].name == "Behaviors") m.rowBehaviors = {i, j};
        }
    if (m.rowBehaviors.empty()) return fail("row has no Behaviors");

    // soviet row: same paths (the removed parts come after TXT_Label's RawText / are below it)
    m.rowSoviet = row;
    {
        Node& r = m.rowSoviet;
        if (rbf::removeChildItem(r, "PRE_Divider") != 1) return fail("row template: divider layout changed");
        Path txt;
        if (!pathTo(r, "TXT_Label", txt)) return fail("TXT_Label missing (soviet)");
        Node* t = at(r, txt);
        rbf::removeChild(*t, "BehaviorSet");  // marquee
        rbf::removeChild(*t, "BindingSet");   // marquee.Enabled <- focusable.Focused
        long ri = -1;
        for (size_t i = 0; i < t->kids.size(); ++i)
            if (t->kids[i].kind == rbf::Kind::Element && t->kids[i].name == "RawText") ri = long(i);
        if (ri < 0) return fail("TXT_Label lost its RawText (soviet)");
        txt.push_back(size_t(ri));
        m.rowLabelSoviet = txt;
    }

    // ---- page template: Partita without rows / build number, header as RawText
    m.shell = *at(m.doc.root, m.partitaPage);
    Node& sh = m.shell;
    Node* bn_parent = nullptr;
    size_t bn_index = 0;
    if (!rbf::findItem(sh, "GRD_Build_Number", &bn_parent, &bn_index)) return fail("GRD_Build_Number missing");
    bn_parent->kids.erase(bn_parent->kids.begin() + long(bn_index));
    Path header;
    if (!pathTo(sh, "TXT_Header", header)) return fail("TXT_Header missing");
    const long hi = replaceTextChild(*at(sh, header), "Text", "RawText", "");
    if (hi < 0) return fail("TXT_Header has no Text");
    header.push_back(size_t(hi));
    m.shellHeader = header;
    m.shellStack.clear();
    m.shellHost.clear();
    if (!pathTo(sh, "STACK_Navigation_SaveGame_Index", m.shellStack)) return fail("page stack missing");
    if (!pathTo(sh, "PAN_Navigation_List_Host", m.shellHost)) return fail("PAN_Navigation_List_Host missing");
    {
        // the stack must be a direct child of the host's Children (wrapped by the ScrollViewer)
        Path expect = m.shellHost;
        Node* hostKids = rbf::child(*at(sh, m.shellHost), "Children");
        if (!hostKids) return fail("list host has no Children");
        size_t ci = 0;
        for (size_t i = 0; i < at(sh, m.shellHost)->kids.size(); ++i)
            if (&at(sh, m.shellHost)->kids[i] == hostKids) ci = i;
        expect.push_back(ci);
        if (m.shellStack.size() != expect.size() + 1 || !std::equal(expect.begin(), expect.end(), m.shellStack.begin()))
            return fail("page stack is not a direct child of the list host");
    }
    Node* stack = at(sh, m.shellStack);
    Node* sk = rbf::child(*stack, "Children");
    if (!sk || sk->kids.empty() || rbf::itemName(sk->kids[0]) != "PRE_Divider") return fail("page stack layout changed");
    sk->kids.resize(1);  // keep the top divider, drop Salva / Carica / Nuova / Esci and the narration counter
    m.shellName.clear();
    for (size_t i = 0; i < sh.kids.size(); ++i)
        if (sh.kids[i].kind == rbf::Kind::Element && sh.kids[i].name == "Name") m.shellName = {i};
    if (m.shellName.empty()) return fail("page has no Name");
    for (size_t i = 0; i < sh.kids.size(); ++i)
        if (sh.kids[i].kind == rbf::Kind::Element && sh.kids[i].name == "Children") m.shellChildren = i;
    if (sh.kids[m.shellChildren].name != "Children" || sh.kids[m.shellChildren].kids.empty() ||
        rbf::itemName(sh.kids[m.shellChildren].kids[0]) != "PREFAB_Options_SaveGame_Index")
        return fail("page blade layout changed");
    {
        // Back: {DEAR_DIARY, dd_back} + fwuiExitSubscreen (the pause script must not see BACK inside Partita)
        Node* hk = rbf::behavior(sh, "selectable");
        Node* op = hk && rbf::itemType(*hk) == "uiScreenHotkeyBehavior" ? rbf::child(*hk, "ScriptEventOp") : nullptr;
        Node* ch = op ? rbf::child(*op, "EventChannel") : nullptr;
        Node* hp = op ? rbf::child(*op, "HashParameter") : nullptr;
        Node* link = hk ? rbf::child(*hk, "SubscreenLink") : nullptr;
        if (!ch || !hp || !link || rbf::textOf(*ch) != "PAUSE_MENU" || rbf::textOf(*link) != "fwuiExitSubscreen")
            return fail("page Back hotkey layout changed");
        rbf::setText(*ch, "DEAR_DIARY");
        Path bs, hkp;
        for (size_t i = 0; i < sh.kids.size() && bs.empty(); ++i)
            if (sh.kids[i].kind == rbf::Kind::Element && sh.kids[i].name == "BehaviorSet") bs = {i};
        Node& behs = *rbf::child(sh.kids[bs[0]], "Behaviors");
        size_t bi = 0;
        for (size_t i = 0; i < sh.kids[bs[0]].kids.size(); ++i)
            if (&sh.kids[bs[0]].kids[i] == &behs) bi = i;
        size_t hi2 = 0, oi = 0, pi = 0;
        for (size_t i = 0; i < behs.kids.size(); ++i)
            if (&behs.kids[i] == hk) hi2 = i;
        for (size_t i = 0; i < hk->kids.size(); ++i)
            if (&hk->kids[i] == op) oi = i;
        for (size_t i = 0; i < op->kids.size(); ++i)
            if (&op->kids[i] == hp) pi = i;
        m.shellBackParam = {bs[0], bi, hi2, oi, pi};
        if (at(sh, m.shellBackParam) != hp) return fail("Back hotkey path");
    }
    {
        Node w = rbf::item("rage__fwuiPanel");
        if (const Node* lp = rbf::child(sh.kids[m.shellChildren].kids[0], "LayoutParams")) w.kids.push_back(*lp);
        Node req = rbf::element("Item");
        req.kids.push_back(withKids(rbf::element("MemberPath"), {rbf::textElement("PathType", "PATH_LOCAL"),
                                                                 rbf::textElement("Path", "Visible")}));
        req.kids.push_back(withKids(rbf::element("BindingSetup"), {rbf::textElement("PathType", "PATH_LOCAL"),
                                                                   rbf::textElement("Path", "")}));
        req.kids.push_back(withKids(typed("Converter", "rage__fwuiBoolValueConversion"), {rbf::boolLeaf("Invert", true)}));
        w.kids.push_back(withKids(rbf::element("BindingSet"), {withKids(rbf::element("LinkRequests"), {req})}));
        w.kids.push_back(rbf::textElement("Name", "PAN_DD_Hidden_By_Child"));
        w.kids.push_back(rbf::element("Children"));
        m.hidePanel = std::move(w);
    }
    // ---- ScrollViewer (SCRN_App_Vehicle_Management_Rename / SV_Rename_Content)
    Node sv = rbf::item("rage__fwuiScrollViewer");
    if (const Node* lp = rbf::child(*stack, "LayoutParams")) sv.kids.push_back(*lp);  // AUTO / AUTO / STRETCH / STRETCH
    setLayoutValue(sv, "verticalAlignment", "VALIGN_STRETCH");
    Node nav = rbf::item("uiScreenNavigationBehavior");
    nav.kids.push_back(rbf::textElement("Name", "navigable"));
    nav.kids.push_back(withKids(rbf::element("NavData"), {rbf::textElement("Flags", "NAV_FLAGS_WRAPPING_Y")}));
    sv.kids.push_back(withKids(rbf::element("BehaviorSet"), {withKids(rbf::element("Behaviors"), {nav})}));
    Node svp = typed("SpecializedLayoutParams", "rage__ScrollViewerParams");
    svp.kids.push_back(rbf::textElement("vScrollBarVisibility", "SCROLLBAR_VISIBILITY_AUTO"));
    svp.kids.push_back(rbf::boolLeaf("scrollHorizontally", false));
    sv.kids.push_back(std::move(svp));
    sv.kids.push_back(rbf::textElement("Name", "SV_DD_List"));
    sv.kids.push_back(rbf::element("Children"));
    // GRD_List_and_ScrollBar pattern (generic dynamic list menus): the viewer follows the focus through the scroll
    // bar sibling it names; without it the list was clipped at the 12th row and never scrolled (runs B3/B4)
    sv.kids.push_back(withKids(rbf::element("ScrollBarObjectPathLocal"),
                               {withKids(rbf::element("pathElements"),
                                         {rbf::textElement("Item", "^"), rbf::textElement("Item", "PAN_ScrollBar_Container"),
                                          rbf::textElement("Item", "SBAR_ScrollBar")})}));
    m.scrollViewer = std::move(sv);
    {
        auto stretchLp = [] {
            return withKids(rbf::element("LayoutParams"),
                            {rbf::textElement("widthContentMode", "CONTENT_MODE_AUTO"),
                             rbf::textElement("heightContentMode", "CONTENT_MODE_AUTO"),
                             rbf::textElement("horizontalAlignment", "HALIGN_STRETCH"),
                             rbf::textElement("verticalAlignment", "VALIGN_STRETCH")});
        };
        Node nub = rbf::item("UIRectangle");
        nub.kids.push_back(stretchLp());
        nub.kids.push_back(rbf::textElement("Style", "CONTROL_SCROLLBAR_NUB"));
        nub.kids.push_back(rbf::textElement("Name", "RECT_Nub"));
        Node bar = rbf::item("rage__fwuiScrollBarControl");
        bar.kids.push_back(stretchLp());
        bar.kids.push_back(rbf::textElement("Name", "SBAR_ScrollBar"));
        bar.kids.push_back(withKids(rbf::element("Children"), {nub}));
        bar.kids.push_back(withKids(rbf::element("NubPathLocal"),
                                    {withKids(rbf::element("pathElements"), {rbf::textElement("Item", "RECT_Nub")})}));
        Node box = rbf::item("rage__fwuiPanel");
        box.kids.push_back(rbf::textElement("Style", "MENU_SCROLLBAR_CONTAINER_VERTICAL"));
        box.kids.push_back(rbf::textElement("Name", "PAN_ScrollBar_Container"));
        box.kids.push_back(withKids(rbf::element("Children"), {bar}));
        m.scrollBox = std::move(box);
    }

    m.ok = true;
    return true;
}

bool Builder::build(const Model& model, std::vector<uint8_t>& out, Stats* st, std::string* err) const {
    if (!impl_->ok) {
        if (err) *err = "builder not initialised";
        return false;
    }
    const Impl& m = *impl_;
    rbf::Doc doc = m.doc;
    size_t uid = 0;
    Stats s;
    // Partita: optionally rewire vanilla Salva / Carica, and add our Replay Missioni entry right under Carica
    Node* stackKids = rbf::child(*at(doc.root, m.partitaStack), "Children");
    size_t saveAt = SIZE_MAX, loadAt = SIZE_MAX;
    for (size_t i = 0; i < stackKids->kids.size(); ++i) {
        const std::string nm = rbf::itemName(stackKids->kids[i]);
        if (nm == "PREFAB_List_Item_Save") saveAt = i;
        else if (nm == "PREFAB_List_Item_Load") loadAt = i;
    }
    if (loadAt == SIZE_MAX) {
        if (err) *err = "Carica row missing";
        return false;
    }
    auto rewireRow = [&](Node& item, const Row& r, bool dropBinding) {
        if (dropBinding) rbf::removeChild(item, "BindingSet");
        if (Node* bs = rbf::child(item, "BehaviorSet")) {
            if (Node* behs = rbf::child(*bs, "Behaviors")) {
                for (Node& b : behs->kids) {
                    if (b.kind == rbf::Kind::Element && rbf::itemName(b) == "selectable") {
                        b = m.selectable("selectable", "rage__fwuiInputMessageAccept", "IB_SELECT", r.event,
                                         r.exitToGame, r.subscreen);
                        break;
                    }
                }
            }
        }
    };
    if (!model.saveEntry.event.empty() && saveAt != SIZE_MAX) {
        // Keep vanilla label & icon; drop SavingAvailable binding so Savegame+ works mid-mission too (2e)
        rewireRow(stackKids->kids[saveAt], model.saveEntry, true);
    }
    if (!model.loadEntry.subscreen.empty()) {
        // Keep vanilla label & icon; drop LoadingAvailable binding so the Vault is always reachable
        rewireRow(stackKids->kids[loadAt], model.loadEntry, true);
    }
    Node entry = m.makeRow(model.entry, uid++, false);
    rbf::setText(*at(entry, m.rowName), "PREFAB_List_Item_DD_Replay");
    stackKids->kids.insert(stackKids->kids.begin() + long(loadAt) + 1, std::move(entry));
    s.rows = 1;
    // our pages: a tree nested in Partita, each page written (then dropped) when its placeholder is reached
    std::map<std::string, size_t> byName;
    for (size_t i = 0; i < model.pages.size(); ++i) {
        if (!byName.emplace(model.pages[i].name, i).second) {
            if (err) *err = "duplicate page " + model.pages[i].name;
            return false;
        }
    }
    std::map<std::string, std::vector<std::string>> children;  // parent ("" = Partita) -> pages, in model order
    for (const Page& p : model.pages) {
        if (!p.parent.empty() && !byName.count(p.parent)) {
            if (err) *err = "page " + p.name + ": unknown parent " + p.parent;
            return false;
        }
        children[p.parent].push_back(p.name);
    }
    std::map<std::string, std::string> absPath;  // page -> "@.SCRN_PauseMenu.Children...<page>"
    const std::string partitaAbs = "@.SCRN_PauseMenu.Children.SS_SaveGame_Index_Open";
    for (const Page& p : model.pages) {
        std::vector<std::string> chain{p.name};
        for (std::string up = p.parent; !up.empty(); up = model.pages[byName[up]].parent) {
            if (chain.size() > model.pages.size()) {
                if (err) *err = "page tree has a cycle at " + p.name;
                return false;
            }
            chain.push_back(up);
        }
        std::string path = partitaAbs;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) path += ".Children." + *it;
        absPath[p.name] = path;
    }
    auto childPaths = [&](const std::string& parent) {
        std::vector<std::string> out;
        auto it = children.find(parent);
        if (it != children.end())
            for (const std::string& c : it->second) out.push_back(absPath[c]);
        return out;
    };
    auto childNames = [&](const std::string& parent) {
        auto it = children.find(parent);
        return it == children.end() ? std::vector<std::string>() : it->second;
    };
    m.nestChildren(*at(doc.root, m.partitaPage), childPaths(""), childNames(""));
    const rbf::ExpandFn expand = [&](const Node& placeholder, const rbf::EmitFn& emit) {
        auto it = byName.find(placeholder.name.substr(1));
        if (it == byName.end()) return false;
        const Page& p = model.pages[it->second];
        Node page = m.makePage(p, uid, model.slimRows, model.backEvent);
        m.nestChildren(page, childPaths(p.name), childNames(p.name));
        if (!p.tabOf.empty())
            m.openAtTabOf(page, absPath[p.tabOf] + ".Children." + rbf::itemName(m.hidePanel) + ".Children." +
                                    rbf::itemName(m.shell.kids[m.shellChildren].kids[0]) + ".Children.GRD_DD_Split.Children.COR_TabControl");
        s.objects += rbf::countElements(page);
        s.rows += p.rows.size();
        for (const auto& t : p.tabs) s.rows += t.rows.size();
        ++s.pages;
        return emit(page);
    };
    if (!rbf::write(doc, out, err, expand)) return false;
    s.bytes = out.size();
    s.objects += rbf::countElements(doc.root);
    if (st) *st = s;
    return true;
}

}  // namespace layout

// ---- menu model: catalog -> pages + action table --------------------------------------------------------
namespace model {

bool matchesFilter(const CatalogMissionItem& m, int filter) {
    switch (filter) {
    case kFilterStory:  // the native "Riassunto della storia" card + any other story mission
        return m.chapter > 0 || m.category == "story";
    case kFilterSide:
        return m.chapter == 0 && (m.category == "side" || m.category == "task" || m.category == "activity");
    default:
        return true;
    }
}

uint8_t effectiveChar(uint8_t missionDefault, uint8_t choice, bool storyResume) {
    if (missionDefault > kCharJason) missionDefault = kCharAny;
    if (choice > kCharJason) choice = kCharAny;
    if (storyResume) return missionDefault != kCharAny ? missionDefault : choice;  // exclusives always win
    return choice != kCharAny ? choice : missionDefault;                          // sandbox: the choice wins
}

const char* charName(uint8_t c) { return c == kCharLucia ? "Lucia" : c == kCharJason ? "Jason" : "Auto"; }
const char* loadoutName(uint8_t l, bool english) {
    static const char* const kIt[] = {"Vanilla", "Pistola", "Assalto", "Arsenale", "Stealth"};
    static const char* const kEn[] = {"Vanilla", "Pistol", "Assault", "Arsenal", "Stealth"};
    const char* const* k = english ? kEn : kIt;
    return l < deardiary_storage::kLoadoutCount ? k[l] : k[0];
}

std::string checkpointLabel(const CatalogCheckpointItem& cp, bool english) {
    // Internal stage names and script paths belong in the log. Location names recorded by the tracker are
    // shown when available, otherwise the real ordinal.
    if (cp.name == "introcs" || cp.name == "intro" || cp.name == "start")
        return english ? "Mission Start" : "Inizio missione";
    if (cp.name.find(' ') != std::string::npos && cp.name.find_first_of("@_") == std::string::npos) return cp.name;
    return "Checkpoint " + std::to_string(cp.ord);
}

namespace {
inline const char* tr(bool en, const char* enStr, const char* itStr) { return en ? enStr : itStr; }
std::string title(const CatalogMissionItem& m, bool en = false) {
    if (en) {
        if (!m.titleEn.empty()) return m.titleEn;
        if (!m.titleIt.empty()) return m.titleIt;
    } else {
        if (!m.titleIt.empty()) return m.titleIt;
        if (!m.titleEn.empty()) return m.titleEn;
    }
    return m.scriptName.empty() ? (std::string(en ? "Mission " : "Missione ") + std::to_string(m.order)) : m.scriptName;
}
std::string hex8(uint32_t v) {
    char b[9];
    std::snprintf(b, sizeof(b), "%08x", v);
    return b;
}
std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}
constexpr const char* kDot = "  \xC2\xB7  ";       // "  ·  "
// marks the current choice; the game font draws U+25CF "●" as the VI logo (run C), "·" renders as a middle dot
inline const char* kCurrentStr(bool en) { return en ? "  \xC2\xB7  current" : "  \xC2\xB7  attuale"; }
constexpr size_t kScrollRows = 9;                  // the blade shows ~11 rows of 128 + 16 px
}  // namespace

std::string filterActiveMissions(const std::string& activeMissions, const std::set<std::string>& allowedLowerTitles) {
    if (activeMissions.empty() || allowedLowerTitles.empty()) return "";
    auto trimView = [](std::string s) {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
        return s.substr(a, b - a);
    };
    // Collect comma boundaries so titles containing commas (e.g. "Twist Wrist, Smash, Grab") match as one unit.
    std::vector<size_t> ends;
    for (size_t i = 0; i < activeMissions.size(); ++i)
        if (activeMissions[i] == ',') ends.push_back(i);
    ends.push_back(activeMissions.size());
    std::string out;
    size_t pos = 0;
    while (pos < activeMissions.size()) {
        while (pos < activeMissions.size() && (activeMissions[pos] == ' ' || activeMissions[pos] == ',')) ++pos;
        if (pos >= activeMissions.size()) break;
        size_t matchedEnd = std::string::npos;
        std::string matchedTok;
        for (size_t ei = ends.size(); ei > 0; --ei) {
            const size_t e = ends[ei - 1];
            if (e <= pos) break;
            std::string tok = trimView(activeMissions.substr(pos, e - pos));
            if (tok.empty()) continue;
            if (allowedLowerTitles.count(deardiary_storage::detail::lowerUtf8(tok))) {
                matchedEnd = e;
                matchedTok = std::move(tok);
                break;
            }
        }
        if (matchedEnd != std::string::npos) {
            if (!out.empty()) out += ", ";
            out += matchedTok;
            pos = matchedEnd + 1;
        } else {
            const size_t comma = activeMissions.find(',', pos);
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    return out;
}

bool buildMenu(std::vector<CatalogMissionItem> catalog, const Options& opt, Menu& out) {
    return buildMenu(std::move(catalog), {}, opt, out);
}

bool buildMenu(std::vector<CatalogMissionItem> catalog, const std::vector<SaveItem>& saves, const Options& opt,
               Menu& out) {
    out = Menu{};
    std::set<std::string> finishedTitlesLower;
    bool catalogHadCandidates = false;
    auto isGuideShot = [](const std::string& rel) { return rel.rfind("guide_shots/", 0) == 0; };
    for (auto& m : catalog) {
        auto& cps = m.checkpoints;
        cps.erase(std::remove_if(cps.begin(), cps.end(), [](const CatalogCheckpointItem& c) { return !c.hash; }), cps.end());
        const bool byNative = opt.completedScripts.count(m.scriptHash) > 0;
        const bool byVault = m.vaultCompleted;
        if (byNative || byVault) {
            if (!m.titleIt.empty()) finishedTitlesLower.insert(deardiary_storage::detail::lowerUtf8(m.titleIt));
            if (!m.titleEn.empty()) finishedTitlesLower.insert(deardiary_storage::detail::lowerUtf8(m.titleEn));
        }
    }
    for (auto& m : catalog) {
        if (!m.scriptHash || m.checkpoints.empty()) continue;
        if (!matchesFilter(m, kFilterStory) && !(opt.includeSide && matchesFilter(m, kFilterSide))) continue;
        catalogHadCandidates = true;
        if (!m.replayable) continue;  // the game cannot start it from Replay: not offered
        const bool byNative = opt.completedScripts.count(m.scriptHash) > 0;
        const bool byVault = m.vaultCompleted;
        const bool finished = byNative || byVault;
        int maxRecOrd = 0;
        for (const auto& cp : m.checkpoints)
            if (cp.recorded && cp.ord > maxRecOrd) maxRecOrd = cp.ord;
        const bool hasRecorded = maxRecOrd > 0;
        if (byNative) ++out.finishedNativeCount;
        if (byVault) ++out.finishedVaultCount;
        if (finished) ++out.finishedTotalCount;
        else if (hasRecorded) ++out.recordedOnlyCount;
        if (!opt.showAllMissions) {
            if (!finished && !hasRecorded) continue;
            if (!finished) {
                // Unfinished mission kept visible via recorded checkpoints: only expose checkpoints up to the
                // highest reached ordinal and strip guide notes/photos that could spoil later stages.
                auto& cps = m.checkpoints;
                cps.erase(std::remove_if(cps.begin(), cps.end(),
                                         [maxRecOrd](const CatalogCheckpointItem& c) {
                                             return !c.recorded && c.ord > maxRecOrd;
                                         }),
                          cps.end());
                if (cps.empty()) continue;
                if (isGuideShot(m.bestShotRel)) m.bestShotRel.clear();
                for (auto& cp : cps)
                    if (isGuideShot(cp.shotRel)) cp.shotRel.clear();
            }
        }
        out.missions.push_back(std::move(m));
    }
    bool ok = true;
    auto add = [&](const std::string& name, Action a) {
        a.name = name;
        const uint32_t h = joaatStr(name);
        auto it = out.actions.find(h);
        if (it != out.actions.end() && it->second.name != name) {
            ok = false;
            out.error = "joaat collision: " + name + " / " + it->second.name;
        }
        out.actions[h] = std::move(a);
        return name;
    };
    auto navRow = [&](const std::string& label, const std::string& page) {
        layout::Row r;
        r.label = label;
        r.subscreen = page;
        Action a;
        a.kind = Action::kNav;
        a.saveId = page;  // exact case-sensitive page name for live TXD preview navigation stack
        r.event = add("dd_nav_" + lower(page), a);
        return r;
    };
    auto focusPreview = [&](const std::string& page, size_t row) {
        Action a;
        a.kind = Action::kFocusPreview;
        a.saveId = page;
        a.cp = int(row);
        return add("dd_fp_" + lower(page) + "_" + std::to_string(row), a);
    };
    auto missionPage = [](size_t i) { return "SS_DD_M_" + std::to_string(i); };

    const bool en = opt.english;
    layout::Model& L = out.layout;
    L.slimRows = opt.slimRows;
    {
        Action a;
        a.kind = Action::kOpen;
        L.entry.label = tr(en, "Mission Replay", "Replay Missioni");
        L.entry.subscreen = "SS_DD_Replay";
        L.entry.event = add("dd_open", a);
        a.kind = Action::kBack;
        L.backEvent = add("dd_back", a);
    }
    layout::Page root;
    root.name = "SS_DD_Replay";
    root.header = tr(en, "Mission Replay", "Replay Missioni");
    const std::string settingsWhere = opt.hostRunOptions ? "in PengVIn > Mods > Dear Diary" : "in F4 > Dear Diary";
    auto addInfoRow = [&](const std::string& text) {
        layout::Row r;
        r.label = text;
        root.rows.push_back(std::move(r));
    };
    if (!catalogHadCandidates) {
        addInfoRow(tr(en, "Mission catalog unavailable", "Catalogo missioni non disponibile"));
    } else if (!opt.showAllMissions && out.missions.empty()) {
        if (!opt.completionReadable) {
            addInfoRow(tr(en, "Cannot read mission progress", "Stato missioni non leggibile"));
        } else {
            addInfoRow(tr(en, "No completed missions yet", "Nessuna missione completata finora"));
        }
        addInfoRow(tr(en, "Enable: Show all missions", "Attiva: Mostra tutte le missioni"));
        addInfoRow(settingsWhere);
    }
    int last = -1;
    for (size_t i = 0; i < out.missions.size(); ++i)
        if (opt.lastScript && out.missions[i].scriptHash == opt.lastScript) last = int(i);
    if (last >= 0) root.rows.push_back(navRow(std::string(tr(en, "Last: ", "Ultima: ")) + title(out.missions[size_t(last)], en), "SS_DD_Last"));

    // groups: chapters 1..5, other story missions, side missions
    struct Group {
        std::string page, header, rowLabel;
        std::vector<size_t> missions;
    };
    auto missionCountWord = [en](size_t n) {
        return n == 1 ? tr(en, " mission", " missione") : tr(en, " missions", " missioni");
    };
    std::vector<Group> groups;
    for (int ch = 1; ch <= 5; ++ch) {
        Group g;
        g.page = "SS_DD_Ch_" + std::to_string(ch);
        g.header = std::string(tr(en, "Chapter ", "Capitolo ")) + std::to_string(ch);
        for (size_t i = 0; i < out.missions.size(); ++i)
            if (out.missions[i].chapter == ch) g.missions.push_back(i);
        g.rowLabel = g.header + kDot + std::to_string(g.missions.size()) + missionCountWord(g.missions.size());
        groups.push_back(std::move(g));
    }
    {
        Group g;
        g.page = "SS_DD_Ch_0";
        g.header = tr(en, "Story: other missions", "Storia: altre missioni");
        for (size_t i = 0; i < out.missions.size(); ++i)
            if (out.missions[i].chapter == 0 && matchesFilter(out.missions[i], kFilterStory)) g.missions.push_back(i);
        g.rowLabel = g.header + kDot + std::to_string(g.missions.size());
        groups.push_back(std::move(g));
    }
    if (opt.includeSide) {
        Group g;
        g.page = "SS_DD_Side";
        g.header = tr(en, "Side Missions", "Secondarie");
        for (size_t i = 0; i < out.missions.size(); ++i)
            if (!matchesFilter(out.missions[i], kFilterStory)) g.missions.push_back(i);
        g.rowLabel = g.header + kDot + std::to_string(g.missions.size()) + missionCountWord(g.missions.size());
        groups.push_back(std::move(g));
    }
    auto formatMissionDetail = [&](const CatalogMissionItem& m) {
        std::string d;
        if (m.chapter > 0) d += std::string(tr(en, "Chapter ", "Capitolo ")) + std::to_string(m.chapter);
        else if (matchesFilter(m, kFilterStory)) d += tr(en, "Story", "Storia");
        else d += tr(en, "Side mission", "Missione secondaria");
        d += std::string(kDot) + std::to_string(m.checkpoints.size()) +
             tr(en, m.checkpoints.size() == 1 ? " checkpoint" : " checkpoints", " checkpoint");
        if (m.recordedCheckpoints > 0)
            d += " (" + std::to_string(m.recordedCheckpoints) + tr(en, " visited)", " visitati)");
        if (!m.guideGiver.empty()) d += std::string(tr(en, "\nContact: ", "\nContatto: ")) + m.guideGiver;
        if (!m.guideLocation.empty()) d += std::string(tr(en, "\nLocation: ", "\nLuogo: ")) + m.guideLocation;
        if (m.defaultChar == deardiary_storage::kCharLucia) d += tr(en, "\nCharacter: Lucia", "\nPersonaggio: Lucia");
        else if (m.defaultChar == deardiary_storage::kCharJason) d += tr(en, "\nCharacter: Jason", "\nPersonaggio: Jason");
        else if (m.charVariable) d += tr(en, "\nCharacter: Lucia / Jason", "\nPersonaggio: Lucia / Jason");
        d += std::string(tr(en, "\nOptions: ", "\nOpzioni: ")) + charName(opt.charChoice) + kDot +
             loadoutName(opt.loadout, en) + kDot +
             (opt.storyMode ? tr(en, "Story Resume", "Riprendi Storia") : "Replay");
        d += tr(en, "\n[A] Open checkpoint list", "\n[A] Apri lista checkpoint");
        return d;
    };

    std::vector<layout::Page> groupPages;
    std::vector<std::string> missionParent(out.missions.size());
    for (const Group& g : groups) {
        if (g.missions.empty()) continue;
        root.rows.push_back(navRow(g.rowLabel, g.page));
        layout::Page p;
        p.name = g.page;
        p.parent = root.name;
        p.header = g.header;
        p.split = true;
        p.previewTxd = "dd_diary_txd";
        p.previewTex = "dd_preview";
        auto& prevs = out.pagePreviews[p.name];
        for (size_t i : g.missions) {
            const auto& m = out.missions[i];
            layout::Row r = navRow(title(m, en) + kDot + std::to_string(m.checkpoints.size()) + " CP", missionPage(i));
            r.focusEvent = focusPreview(p.name, p.rows.size());
            p.rows.push_back(std::move(r));
            PreviewTarget pt;
            pt.key = "m_" + hex8(m.scriptHash);
            pt.shotRel = m.bestShotRel;
            pt.title = title(m, en);
            pt.detailText = formatMissionDetail(m);
            pt.x = m.triggerPos.x;
            pt.y = m.triggerPos.y;
            pt.hasCoords = m.hasTrigger;
            pt.isCheckpoint = false;
            prevs.push_back(std::move(pt));
            missionParent[i] = g.page;
        }
        p.scroll = p.rows.size() > kScrollRows;
        groupPages.push_back(std::move(p));
    }
    if (!opt.showAllMissions && !opt.completionReadable && !out.missions.empty()) {
        addInfoRow(tr(en, "Live progress unavailable", "Stato partita non leggibile"));
        addInfoRow(tr(en, "Option: Show all missions", "Opzione: Mostra tutte le missioni"));
    }
    if (!opt.hostRunOptions) {
        root.rows.push_back(navRow(std::string(tr(en, "Character: ", "Personaggio: ")) + charName(opt.charChoice), "SS_DD_Opt_Char"));
        root.rows.push_back(navRow(std::string("Loadout: ") + loadoutName(opt.loadout, en), "SS_DD_Opt_Lo"));
        root.rows.push_back(navRow(std::string(tr(en, "Mode: ", "Modalit\xC3\xA0: ")) +
                                       (opt.storyMode ? tr(en, "Story Resume", "Riprendi Storia") : "Replay"),
                                   "SS_DD_Opt_Mode"));
    }
    root.scroll = root.rows.size() > kScrollRows;
    L.pages.push_back(std::move(root));
    for (auto& p : groupPages) L.pages.push_back(std::move(p));

    // options: choice rows go back one level
    auto optPage = [&](const std::string& name, const std::string& header, const std::vector<std::string>& labels,
                       int selected, Action::Kind kind, const std::string& prefix) {
        layout::Page p;
        p.name = name;
        p.parent = "SS_DD_Replay";
        p.header = header;
        for (size_t v = 0; v < labels.size(); ++v) {
            layout::Row r;
            r.label = labels[v] + (int(v) == selected ? kCurrentStr(en) : "");
            r.subscreen = "fwuiExitSubscreen";
            Action a;
            a.kind = kind;
            a.value = uint8_t(v);
            r.event = add(prefix + std::to_string(v), a);
            p.rows.push_back(std::move(r));
        }
        L.pages.push_back(std::move(p));
    };
    if (!opt.hostRunOptions) {
        optPage("SS_DD_Opt_Char", tr(en, "Character", "Personaggio"),
                {tr(en, "Auto (mission default)", "Auto (quello della missione)"), "Lucia", "Jason"}, opt.charChoice,
                Action::kSetChar, "dd_opt_char_");
        std::vector<std::string> lo;
        for (uint8_t l = 0; l < deardiary_storage::kLoadoutCount; ++l) lo.push_back(loadoutName(l, en));
        optPage("SS_DD_Opt_Lo", "Loadout", lo, opt.loadout, Action::kSetLoadout, "dd_opt_lo_");
        optPage("SS_DD_Opt_Mode", tr(en, "Mode", "Modalit\xC3\xA0"),
                {"Replay", tr(en, "Story Resume", "Riprendi Storia")}, opt.storyMode ? 1 : 0, Action::kSetMode,
                "dd_opt_mode_");
    }

    // one page per mission (nested in its group page): one row per playable checkpoint; "Ultima" = a copy of the
    // last mission's page right below SS_DD_Replay (a link may only open a child page)
    std::vector<size_t> order;
    for (size_t i = 0; i < out.missions.size(); ++i)
        if (!missionParent[i].empty()) order.push_back(i);
    if (last >= 0) order.push_back(size_t(last));
    for (size_t k = 0; k < order.size(); ++k) {
        const size_t i = order[k];
        const bool lastCopy = last >= 0 && k + 1 == order.size();
        const auto& m = out.missions[i];
        layout::Page p;
        p.name = lastCopy ? "SS_DD_Last" : missionPage(i);
        p.parent = lastCopy ? "SS_DD_Replay" : missionParent[i];
        p.header = title(m, en);
        p.split = true;
        p.previewTxd = "dd_diary_txd";
        p.previewTex = "dd_preview";
        auto& prevs = out.pagePreviews[p.name];
        for (size_t c = 0; c < m.checkpoints.size(); ++c) {
            const auto& cp = m.checkpoints[c];
            layout::Row r;
            r.label = std::to_string(cp.ord) + ". " + checkpointLabel(cp, en);
            r.focusEvent = focusPreview(p.name, c);
            r.exitToGame = true;
            Action a;
            a.kind = Action::kLaunch;
            a.mission = int(i);
            a.cp = int(c);
            const std::string key = hex8(m.scriptHash) + "_" + hex8(cp.hash);
            r.event = add("dd_cp_" + key, a);
            if (m.replayId) {
                a.forceStory = true;
                r.toggleEvent = add("dd_sr_" + key, a);
                r.toggleHint = "IB_RESUME";
            }
            p.rows.push_back(std::move(r));
            PreviewTarget pt;
            pt.key = "cp_" + key;
            pt.shotRel = !cp.shotRel.empty() ? cp.shotRel : m.bestShotRel;
            pt.title = title(m, en) + " — CP #" + std::to_string(cp.ord);
            {
                std::string d = checkpointLabel(cp, en);
                if (!en && !cp.noteIt.empty()) d += "\n" + cp.noteIt;
                else if (!cp.guideStep.empty()) d += "\n" + cp.guideStep;
                else if (!cp.noteIt.empty()) d += "\n" + cp.noteIt;
                if (!cp.scene.empty()) d += std::string(tr(en, "\nScene: ", "\nScena: ")) + cp.scene;
                if (!m.guideLocation.empty()) d += std::string(tr(en, "\nLocation: ", "\nLuogo: ")) + m.guideLocation;
                d += cp.recorded ? tr(en, "\nStatus: Visited (your screenshot)", "\nStato: Visitato (screenshot tuo)")
                                 : tr(en, "\nStatus: Catalog / guide", "\nStato: Da catalogo / guida");
                d += std::string(tr(en, "\nOptions: ", "\nOpzioni: ")) + charName(opt.charChoice) + kDot +
                     loadoutName(opt.loadout, en);
                d += m.replayId ? tr(en, "\n[A] Launch Replay   \xC2\xB7   [Y] Story Resume",
                                     "\n[A] Avvia Replay   \xC2\xB7   [Y] Riprendi Storia")
                                : tr(en, "\n[A] Launch checkpoint", "\n[A] Avvia checkpoint");
                pt.detailText = std::move(d);
            }
            pt.x = m.triggerPos.x;
            pt.y = m.triggerPos.y;
            pt.hasCoords = m.hasTrigger;
            pt.isCheckpoint = true;
            prevs.push_back(std::move(pt));
        }
        p.scroll = p.rows.size() > kScrollRows;
        L.pages.push_back(std::move(p));
    }

    // ---- Native Save / Load pages replacing vanilla Salva / Carica in Partita -------------------------
    if (opt.replaceSaveLoad) {
        {
            Action a;
            a.kind = Action::kSaveNow;
            L.saveEntry.event = add("dd_save_now", a);
            L.saveEntry.exitToGame = true;
        }
        {
            Action a;
            a.kind = Action::kOpenLoad;
            L.loadEntry.subscreen = "SS_DD_Load";
            L.loadEntry.event = add("dd_load_open", a);
        }

        const size_t totalSaves = saves.size();
        out.saves = saves;
        if (!opt.showAllMissions) {
            for (SaveItem& sv : out.saves) {
                if (!sv.activeMissions.empty())
                    sv.activeMissions = filterActiveMissions(sv.activeMissions, finishedTitlesLower);
            }
        }

        auto parsePct = [](const std::string& pct) -> double {
            if (pct.empty()) return -1.0;
            try {
                std::string s = pct;
                for (char& c : s) if (c == ',') c = '.';
                return std::stod(s);
            } catch (...) {
                return -1.0;
            }
        };

        auto toLowerAscii = [](std::string s) {
            for (char& c : s)
                if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
            return s;
        };

        // "Prime impressioni (48,51%)" | Autosave | 22/12/2026  14:38, as the game's own list writes them
        auto makeSaveRow = [&](size_t idx, const std::string& sfx, int tab) {
            const SaveItem& sv = saves[idx];
            layout::Row r;
            r.label = sv.title.empty() ? sv.id : sv.title;
            if (!sv.pct.empty()) {
                std::string pct = sv.pct;
                if (!en) std::replace(pct.begin(), pct.end(), '.', ',');
                r.label += " (" + pct + ")";
            }
            r.kind = sv.isCheckpoint ? "Checkpoint " + std::to_string(sv.cpOrd > 0 ? sv.cpOrd : 1)
                     : sv.kind == "quicksave" ? "QuickSave"
                     : sv.kind == "autosave" ? "Autosave" : "";
            if (sv.starred) r.kind = std::string(tr(en, "Favorite", "Preferito")) + (r.kind.empty() ? "" : kDot + r.kind);
            const std::string& ts = sv.timestamp;  // 2026-12-22 14:38
            const bool dated = ts.size() >= 16 && ts[4] == '-' && ts[7] == '-';
            r.date = !dated ? "-" : en ? ts.substr(5, 2) + "/" + ts.substr(8, 2) + "/" + ts.substr(0, 4)
                                       : ts.substr(8, 2) + "/" + ts.substr(5, 2) + "/" + ts.substr(0, 4);
            if (dated) r.date += "  " + ts.substr(11, 5);
            Action a;
            a.cp = int(idx);
            a.kind = Action::kFocusSave;
            // named after the save, not the row: a page still on screen may be older than the menu (a save deleted
            // meanwhile shifts the rows), and its events must keep meaning the same save
            // every list of the page tells its focus, on screen or not: value = which list
            a.value = uint8_t(tab + (sfx.empty() ? 0 : model::kSaveTabs));
            r.focusEvent = add("dd_fs_" + std::to_string(a.value) + "_" + lower(sv.id), a);
            a.value = 0;
            // A and Y open pages shared by all the rows: the row only says which save they are about
            a.kind = Action::kPickSave;
            r.event = r.toggleEvent = add("dd_pk_" + lower(sv.id), a);
            r.subscreen = (sv.isCheckpoint ? "SS_DD_Ask_Cp" : "SS_DD_Ask_Save") + sfx;
            r.hint = "IB_LOAD";
            r.toggleSubscreen = std::string(sv.isCheckpoint ? "SS_DD_Opt_Cp" : "SS_DD_Opt_Save") + (sv.starred ? "_Fav" : "") + sfx;
            r.toggleHint = "IB_OPTIONS";
            r.toggleExitToGame = false;
            return r;
        };

        // Build sorted index lists for all 5 tabs in BOTH standard and inverted sort orders
        std::vector<size_t> allIdx(totalSaves);
        for (size_t i = 0; i < totalSaves; ++i) allIdx[i] = i;

        auto buildTabLists = [&](bool inverted, std::vector<size_t> outIdx[5]) {
            // Tab 0: All (newest first by default, oldest first when inverted)
            outIdx[0] = allIdx;
            if (inverted) std::reverse(outIdx[0].begin(), outIdx[0].end());
            // Tab 1: Favorites
            outIdx[1].clear();
            for (size_t i : outIdx[0])
                if (saves[i].starred) outIdx[1].push_back(i);
            // Tab 2: Completion %
            outIdx[2] = allIdx;
            std::stable_sort(outIdx[2].begin(), outIdx[2].end(), [&](size_t a, size_t b) {
                const double pa = parsePct(saves[a].pct), pb = parsePct(saves[b].pct);
                return inverted ? (pa < pb) : (pa > pb);
            });
            // Tab 3: Locations (by district/neighborhood, e.g. La Perle, Ambrosia)
            outIdx[3] = allIdx;
            std::stable_sort(outIdx[3].begin(), outIdx[3].end(), [&](size_t a, size_t b) {
                auto locKey = [&](const SaveItem& sv) {
                    const std::string& p = !sv.district.empty() ? sv.district
                                         : (!sv.region.empty() ? sv.region : sv.place);
                    return toLowerAscii(p);
                };
                const std::string la = locKey(saves[a]), lb = locKey(saves[b]);
                if (la.empty() != lb.empty()) return !la.empty();
                return inverted ? (la > lb) : (la < lb);
            });
            // Tab 4: Missions
            outIdx[4] = allIdx;
            std::stable_sort(outIdx[4].begin(), outIdx[4].end(), [&](size_t a, size_t b) {
                auto mKey = [&](const SaveItem& sv) {
                    return toLowerAscii(!sv.mission.empty() ? sv.mission : sv.title);
                };
                const std::string ma = mKey(saves[a]), mb = mKey(saves[b]);
                if (ma.empty() != mb.empty()) return !ma.empty();
                return inverted ? (ma > mb) : (ma < mb);
            });
        };

        std::vector<size_t> tabIdx[2][5];
        buildTabLists(false, tabIdx[0]);
        buildTabLists(true, tabIdx[1]);

        const size_t winStart = opt.savePageOffset < totalSaves ? (opt.savePageOffset / kSavesPerTab) * kSavesPerTab : 0;
        const size_t pageNum = winStart / kSavesPerTab + 1;
        const size_t totalPages = totalSaves == 0 ? 1 : (totalSaves + kSavesPerTab - 1) / kSavesPerTab;

        auto simple = [&](const std::string& name, Action::Kind kind) {
            Action a;
            a.kind = kind;
            return add(name, a);
        };
        const std::string flipEv = simple("dd_sort_flip", Action::kFlipSort);
        const std::string subBack = simple("dd_back_sub", Action::kSubBack);
        simple("dd_tab", Action::kSelectSaveTab);  // posted by the tab strip

        const char* const tabNames[5] = {tr(en, "All", "Tutti"), tr(en, "Favorites", "Preferiti"), "%",
                                         tr(en, "Locations", "Luoghi"), tr(en, "Missions", "Missioni")};
        const std::string newest = tr(en, "Newest first", "Dal pi\xC3\xB9 recente"),
                          oldest = tr(en, "Oldest first", "Dal meno recente");
        const std::string orders[2][5] = {
            {newest, newest, tr(en, "Highest completion first", "Dal completamento pi\xC3\xB9 alto"),
             tr(en, "By location, A-Z", "Per luogo, A-Z"), tr(en, "By mission, A-Z", "Per missione, A-Z")},
            {oldest, oldest, tr(en, "Lowest completion first", "Dal completamento pi\xC3\xB9 basso"),
             tr(en, "By location, Z-A", "Per luogo, Z-A"), tr(en, "By mission, Z-A", "Per missione, Z-A")}};

        std::string header = tr(en, "Load Game", "Carica partita");
        if (totalPages > 1) header += " (" + std::to_string(pageNum) + "/" + std::to_string(totalPages) + ")";

        // SS_DD_Load holds the five lists; its child SS_DD_Load_Inv holds them the other way round (L3).
        for (int inv = 0; inv < 2; ++inv) {
            const std::string sfx = inv ? "_Inv" : "";
            layout::Page pg;
            pg.name = "SS_DD_Load" + sfx;
            pg.parent = inv ? "SS_DD_Load" : "";
            pg.header = header;
            pg.split = true;
            pg.tabOf = inv ? "SS_DD_Load" : "";
            pg.flipEvent = flipEv;
            pg.flipSubscreen = inv ? "fwuiExitSubscreen" : "SS_DD_Load_Inv";
            pg.backEvent = inv ? subBack : "";
            pg.previewTxd = "dd_diary_txd";
            pg.previewTex = "dd_preview";
            for (int ti = 0; ti < model::kSaveTabs; ++ti) {
                const auto& idxs = tabIdx[inv][ti];
                const std::string pfx = std::to_string(ti) + (inv ? "i" : "");
                layout::Tab tab;
                tab.label = tabNames[ti];
                tab.subtitle = orders[inv][ti];
                auto addRow = [&](layout::Row r) {
                    tab.rows.push_back(std::move(r));
                };
                auto pageRow = [&](const std::string& label, Action::Kind kind, const std::string& ev) {
                    layout::Row r;
                    r.label = label;
                    r.subscreen = "fwuiExitSubscreen";
                    r.event = simple(ev + pfx, kind);
                    addRow(std::move(r));
                };
                const size_t from = winStart < idxs.size() ? winStart : 0, to = std::min(idxs.size(), from + kSavesPerTab);
                if (from > 0)
                    pageRow(tr(en, "Previous page (reopen the pause menu)", "Pagina precedente (riapri la pausa)"),
                            Action::kSavePagePrev, "dd_sp_prev_");
                for (size_t k = from; k < to; ++k) addRow(makeSaveRow(idxs[k], sfx, ti));
                if (to < idxs.size())
                    pageRow(std::string(tr(en, "Next page (", "Pagina successiva (")) + std::to_string(idxs.size() - to) +
                                tr(en, " more, reopen the pause menu)", " altri, riapri la pausa)"),
                            Action::kSavePageNext, "dd_sp_next_");
                if (idxs.empty()) {
                    layout::Row empty;
                    empty.label = ti == 1 ? tr(en, "No favorite saves yet", "Nessun salvataggio tra i Preferiti")
                                          : tr(en, "No saves in Vault", "Nessun salvataggio nel Vault");
                    addRow(std::move(empty));
                }
                pg.tabs.push_back(std::move(tab));
            }
            L.pages.push_back(std::move(pg));
        }

        // Confirmation and options pages, once per list page (a Back goes to the page they are nested in). They are
        // about the picked save, which the picture on the right shows.
        const std::string evLoad = simple("dd_do_load", Action::kLoadPicked), evBase = simple("dd_do_load_base", Action::kLoadPickedBase),
                          evStar = simple("dd_do_star", Action::kStarPicked), evDel = simple("dd_do_delete", Action::kDeletePicked);
        for (const char* sfxC : {"", "_Inv"}) {
            const std::string sfx = sfxC;
            auto page = [&](const std::string& name, const std::string& head, const std::string& question,
                            std::vector<layout::Row> rows) {
                layout::Page p;
                p.name = name + sfx;
                p.parent = "SS_DD_Load" + sfx;
                p.header = head;
                p.subtitle = question;
                p.split = true;
                p.backEvent = subBack;
                p.previewTxd = "dd_diary_txd";
                p.previewTex = "dd_preview";
                p.rows = std::move(rows);
                L.pages.push_back(std::move(p));
            };
            auto run = [](const std::string& label, const std::string& ev) {  // closes the pause menu
                layout::Row r;
                r.label = label;
                r.event = ev;
                r.exitToGame = true;
                return r;
            };
            auto go = [](const std::string& label, const std::string& ev, const std::string& sub) {
                layout::Row r;
                r.label = label;
                r.event = ev;
                r.subscreen = sub;
                return r;
            };
            const std::string exit = "fwuiExitSubscreen", load = tr(en, "Load Game", "Carica partita"),
                              cancel = tr(en, "Cancel", "Annulla");
            page("SS_DD_Ask_Cp", load,
                 tr(en, "Load the base save or the checkpoint?", "Vuoi caricare il save base o il checkpoint?"),
                 {run(tr(en, "Load the checkpoint", "Carica il checkpoint"), evLoad),
                  run(tr(en, "Load the base save", "Carica il save base"), evBase), go(cancel, subBack, exit)});
            page("SS_DD_Ask_Save", load, tr(en, "Load this save? Unsaved progress will be lost.",
                                            "Vuoi caricare questa partita? I progressi non salvati andranno persi."),
                 {run(tr(en, "Load", "Carica"), evLoad), go(cancel, subBack, exit)});
            page("SS_DD_Ask_Del", tr(en, "Delete", "Elimina"),
                 tr(en, "Delete this save? It stays in the trash for 72 hours.",
                    "Vuoi eliminare questo salvataggio? Resta nel cestino per 72 ore."),
                 {go(cancel, subBack, exit), go(tr(en, "Delete", "Elimina"), evDel, exit)});
            for (bool cp : {false, true})
                for (bool fav : {false, true})
                    page(std::string(cp ? "SS_DD_Opt_Cp" : "SS_DD_Opt_Save") + (fav ? "_Fav" : ""),
                         tr(en, "Options", "Opzioni"), "",
                         {go(tr(en, "Load", "Carica"), subBack, (cp ? "SS_DD_Ask_Cp" : "SS_DD_Ask_Save") + sfx),
                          go(fav ? tr(en, "Remove from Favorites", "Rimuovi dai Preferiti")
                                 : tr(en, "Add to Favorites", "Aggiungi ai Preferiti"), evStar, exit),
                          go(tr(en, "Delete", "Elimina"), subBack, "SS_DD_Ask_Del" + sfx)});
        }
    }
    return ok;
}

bool launchRequest(const Menu& menu, const Action& a, const Options& opt, LaunchRequest& r) {
    if (a.kind != Action::kLaunch || a.mission < 0 || size_t(a.mission) >= menu.missions.size()) return false;
    const CatalogMissionItem& m = menu.missions[size_t(a.mission)];
    if (a.cp < 0 || size_t(a.cp) >= m.checkpoints.size()) return false;
    const CatalogCheckpointItem& cp = m.checkpoints[size_t(a.cp)];
    r = LaunchRequest{};
    r.missionScript = m.scriptHash;
    r.checkpointHash = cp.hash;
    r.ord = cp.ord;
    r.storyResume = (a.forceStory || opt.storyMode) && m.replayId != 0;  // Story needs the hub's Replay id
    r.charChoice = r.storyResume && m.defaultChar != kCharAny ? m.defaultChar : opt.charChoice;
    r.loadoutPreset = opt.loadout;
    r.missionDefaultChar = m.defaultChar;
    r.missionTitle = title(m);
    return true;
}

}  // namespace model

namespace detail {

const uint8_t kPostPrologue[19] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
                                   0x55, 0x53, 0x48, 0x81, 0xEC, 0x78, 0x01, 0x00, 0x00};
const uint8_t kRbfFactoryPrologue[7] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20};

void buildPostStub(uint8_t* page, uint64_t pageAddr, uint64_t filterAddr, uint64_t resumeAddr) {
    size_t o = 0;
    auto emit = [&](std::initializer_list<uint8_t> b) {
        for (uint8_t x : b) page[o++] = x;
    };
    auto rel32To = [&](size_t slotOff, size_t instrEnd) {
        const int32_t d = int32_t(int64_t(pageAddr + slotOff) - int64_t(pageAddr + instrEnd));
        std::memcpy(page + o, &d, 4);
        o += 4;
    };
    std::memset(page, 0xCC, kPostStubSize);
    // Entered by `jmp` from Post+12: the 8 pushes are done, rcx/rdx/r8/r9 still hold the arguments and
    // rsp == 8 (mod 16). Keep the arguments, call the filter on an aligned stack with shadow space.
    emit({0x51, 0x52, 0x41, 0x50, 0x41, 0x51});  // push rcx; push rdx; push r8; push r9
    emit({0x48, 0x83, 0xEC, 0x28});              // sub rsp,28h   (32 B shadow + 8 B align -> rsp % 16 == 0)
    emit({0x48, 0x8B, 0x05});                    // mov rax,[rip+filterSlot]
    rel32To(kPostStubFilterSlotOff, o + 4);
    emit({0xFF, 0xD0});                          // call rax
    emit({0x48, 0x83, 0xC4, 0x28});              // add rsp,28h
    emit({0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});  // pop r9; pop r8; pop rdx; pop rcx
    emit({0x85, 0xC0});                          // test eax,eax
    emit({0x75, 0x0D});                          // jnz swallow (skips the next 13 bytes)
    emit({0x48, 0x81, 0xEC, 0x78, 0x01, 0x00, 0x00});  // sub rsp,178h  (the displaced instruction)
    emit({0xFF, 0x25});                          // jmp [rip+resumeSlot]  -> Post+19
    rel32To(kPostStubResumeSlotOff, o + 4);
    // swallow: undo Post's 8 pushes and return to Post's caller (Post is void)
    emit({0x31, 0xC0});                          // xor eax,eax
    emit({0x5B, 0x5D, 0x5F, 0x5E});              // pop rbx; pop rbp; pop rdi; pop rsi
    emit({0x41, 0x5C, 0x41, 0x5D, 0x41, 0x5E, 0x41, 0x5F});  // pop r12; pop r13; pop r14; pop r15
    emit({0xC3});                                // ret
    // safe filter used after uninstall (late arrivals never call into an unloaded DLL)
    page[kPostStubSafeFilterOff + 0] = 0x31;  // xor eax,eax
    page[kPostStubSafeFilterOff + 1] = 0xC0;
    page[kPostStubSafeFilterOff + 2] = 0xC3;  // ret
    std::memcpy(page + kPostStubFilterSlotOff, &filterAddr, 8);
    std::memcpy(page + kPostStubResumeSlotOff, &resumeAddr, 8);
}

}  // namespace detail

const char* hookStateName(HookState s) {
    switch (s) {
    case HookState::Off: return "off";
    case HookState::Active: return "active";
    case HookState::SignatureMismatch: return "signature-mismatch";
    case HookState::Failed: return "failed";
    }
    return "?";
}


#ifdef DD_RUI_WIN
// =====================================================================================================
// 2. Windows runtime
// =====================================================================================================
namespace {

constexpr uint32_t kUiMsgAccepted = 0xB841988Cu;
constexpr uint32_t kUiMsgFocused = 0x984750E7u;   // joaat("item_focused"): uiFocusedScriptEventBehavior
constexpr uint32_t kUiMsgNextTab = 0x29EB385Cu;   // TabSelection of a tab header: RB ...
constexpr uint32_t kUiMsgPrevTab = 0xD4E9057Du;   // ... and LB
constexpr uint32_t kUiMsgSourceTag = 0x26D96F23u;
constexpr uint64_t kRbfProbeMax = 4;
constexpr uint64_t kProbeAllWindowMs = 60000;

// ---- configuration / status (worker thread unless noted) ---------------------------------------------
Config g_cfg;
bool g_installed = false;
uintptr_t g_base = 0;
SRWLOCK g_statusLock = SRWLOCK_INIT;  // g_postState / g_rbfState / g_lastError / g_lastStats for status()
HookState g_postState = HookState::Off;
HookState g_rbfState = HookState::Off;
std::string g_lastError;
layout::Stats g_lastStats;

// ---- shared with game threads (detours) -----------------------------------------------------------------
std::atomic<int> g_postInFlight{0}, g_rbfInFlight{0};
std::atomic<uint64_t> g_uiPostCalls{0}, g_ddEvents{0}, g_pauseEvents{0}, g_rbfCalls{0}, g_probeDropped{0};
std::atomic<uint64_t> g_launches{0}, g_pauseReads{0};
std::atomic<uint32_t> g_lastPauseValue{0};
std::atomic<uint64_t> g_probeAllUntilMs{0};
std::atomic<bool> g_layoutInjected{false};

// DEAR_DIARY events: the Post detour (game UI thread) queues the two candidate hash slots of the message, the
// worker resolves them against its menu. Never blocks the game for more than a worker swap.
struct DdEvent {
    uint32_t type = 0, v1 = 0, v2 = 0;
};
SRWLOCK g_evLock = SRWLOCK_INIT;
std::vector<DdEvent> g_events;  // reserved at install; a burst beyond the reserve still works (allocation)

void logLine(const char* s) {
    if (g_cfg.log) {
        g_cfg.log(s);
    } else {
        OutputDebugStringA(s);
        OutputDebugStringA("\n");
    }
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
void logf(const char* fmt, ...) {
    char buf[1024];
    int n = std::snprintf(buf, sizeof(buf), "replay_ui: ");
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf + n, sizeof(buf) - size_t(n), fmt, ap);
    va_end(ap);
    logLine(buf);
}

void setError(const std::string& e) {
    AcquireSRWLockExclusive(&g_statusLock);
    g_lastError = e;
    ReleaseSRWLockExclusive(&g_statusLock);
    logf("%s", e.c_str());
}

void setHookState(HookState& slot, HookState v) {
    AcquireSRWLockExclusive(&g_statusLock);
    slot = v;
    ReleaseSRWLockExclusive(&g_statusLock);
}

std::string hexBytes(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof(b), "%02X", p[i]);
        if (i) s += ' ';
        s += b;
    }
    return s;
}

// ---- probe ring: filled by game threads (try-lock, never blocks), drained and logged by the worker --------
struct ProbeRec {
    uint8_t kind = 0;  // 1 UI post, 2 RBF stream, 3 replacement supplied, 4 rejected layout, 5 plan: vanilla
    uint32_t channel = 0;
    uint32_t m[4] = {};
    uint64_t a = 0, b = 0, c = 0;
};
SRWLOCK g_probeLock = SRWLOCK_INIT;
ProbeRec g_probe[128];
unsigned g_probeCount = 0;

void pushProbe(const ProbeRec& r) {
    if (!TryAcquireSRWLockExclusive(&g_probeLock)) {
        g_probeDropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (g_probeCount < sizeof(g_probe) / sizeof(g_probe[0])) {
        g_probe[g_probeCount++] = r;
    } else {
        g_probeDropped.fetch_add(1, std::memory_order_relaxed);
    }
    ReleaseSRWLockExclusive(&g_probeLock);
}

const char* channelName(uint32_t ch) {
    switch (ch) {
    case kDdChannel: return "DEAR_DIARY";
    case kUiChanPauseMenu: return "PAUSE_MENU";
    case kUiChanProgressMenu: return "progress_menu";
    case 0x6BAD79F2u: return "Feed";
    case 0x7EE5DFB9u: return "MAP_MENU";
    case 0xE1B6886Fu: return "PHOTOMODE";
    case 0x8D41E8EAu: return "HOME_MENU";
    default: return "?";
    }
}

void drainProbes() {
    ProbeRec local[128];
    unsigned n = 0;
    AcquireSRWLockExclusive(&g_probeLock);
    n = g_probeCount;
    std::memcpy(local, g_probe, sizeof(ProbeRec) * n);
    g_probeCount = 0;
    ReleaseSRWLockExclusive(&g_probeLock);
    for (unsigned i = 0; i < n; ++i) {
        const ProbeRec& r = local[i];
        if (r.kind == 1) {
            logf("ui post %08" PRIX32 " (%s) msg=[%08" PRIX32 " %08" PRIX32 " %08" PRIX32 " %08" PRIX32 "]", r.channel,
                 channelName(r.channel), r.m[0], r.m[1], r.m[2], r.m[3]);
        } else if (r.kind == 2) {
            logf("rbf reader #%" PRIu64 " device RVA=%08" PRIX64 " handle=%" PRIu64
                 " bytes=%u cursor=%u filled=%u base=%u", r.b, r.a, r.c, r.m[0], r.m[1], r.m[2], r.m[3]);
        } else if (r.kind == 3) {
            logf("SCRN_PauseMenu: reader #%" PRIu64 " (pause read %" PRIu64 ") received the native Replay Missioni "
                 "layout (%u bytes, synchronous build %.1f ms, factory %.2f ms)", r.b, r.c, r.m[0], double(r.a) / 1000.0,
                 double(r.m[1]) / 1000.0);
        } else if (r.kind == 4) {
            logf("SCRN_PauseMenu: reader #%" PRIu64 " kept original (size=%u position=%u capacity=%u)",
                 r.b, r.m[0], r.m[1], r.m[2]);
        } else if (r.kind == 5) {
            logf("SCRN_PauseMenu: reader #%" PRIu64 " (pause read %" PRIu64 ") vanilla by pause plan", r.b, r.c);
        }
    }
    static uint64_t s_dropLogged = 0;
    const uint64_t dropped = g_probeDropped.load(std::memory_order_relaxed);
    if (dropped != s_dropLogged) {
        logf("probe ring: %" PRIu64 " record(s) dropped (contention / burst)", dropped - s_dropLogged);
        s_dropLogged = dropped;
    }
}

bool safeRead(const void* p, void* out, size_t n) {
    SIZE_T got = 0;
    return p && ReadProcessMemory(GetCurrentProcess(), p, out, n, &got) && got == n;
}

}  // namespace

// Same logic as the Post detour (game UI thread): atomics, a short lock and the try-locked ring only.
bool notifyUiPost(uint32_t channel, const uint32_t* msg) {
    g_uiPostCalls.fetch_add(1, std::memory_order_relaxed);
    if (!msg) return false;
    const uint32_t type = msg[0], v1 = msg[1], v2 = msg[2];
    bool ours = false, record = false;
    if (channel == kDdChannel) {
        g_ddEvents.fetch_add(1, std::memory_order_relaxed);
        // the C++ builder puts the value at +4 (source tag at +8), the layout ScriptEventOp at +8: keep both
        if (type == kUiMsgAccepted || type == kUiMsgFocused || type == kUiMsgNextTab || type == kUiMsgPrevTab) {
            AcquireSRWLockExclusive(&g_evLock);
            if (g_events.size() < 4096) g_events.push_back(DdEvent{type, v1, v2});
            ReleaseSRWLockExclusive(&g_evLock);
        }
        ours = true;  // private channel: no script listens to it, never forwarded
        record = true;
    } else if (channel == kUiChanPauseMenu) {
        g_pauseEvents.fetch_add(1, std::memory_order_relaxed);
        const uint32_t v = (v1 != 0 && v1 != kUiMsgSourceTag) ? v1 : v2;
        g_lastPauseValue.store(v, std::memory_order_relaxed);
        record = true;
    } else if (channel == kUiChanProgressMenu) {
        record = true;
    } else {
        const uint64_t until = g_probeAllUntilMs.load(std::memory_order_relaxed);
        record = until != 0 && GetTickCount64() < until;
    }
    if (record) {
        ProbeRec r;
        r.kind = 1;
        r.channel = channel;
        r.m[0] = type;
        r.m[1] = v1;
        r.m[2] = v2;
        r.m[3] = msg[3];
        pushProbe(r);
    }
    return ours;
}

namespace {

// ---- detour targets ---------------------------------------------------------------------------------
int DD_GAMEABI ddPostFilter(uintptr_t /*mgr*/, uint32_t channel, const uint32_t* msg) {
    g_postInFlight.fetch_add(1, std::memory_order_acq_rel);
    const int r = notifyUiPost(channel, msg) ? 1 : 0;
    g_postInFlight.fetch_sub(1, std::memory_order_acq_rel);
    return r;
}

using RbfFactoryFn = void* (DD_GAMEABI*)(void* stream, void* opts);
RbfFactoryFn g_rbfTramp = nullptr;  // set before the patch, never cleared (the page is leaked)

// fiStream is a 0x30-byte record (allocator 01FB1EB0). Its first qword is a
// device, NOT the vtable. Device Read (00313F50) resolves handle h to
// [memoryDevice + 0x30 + h * 0x18]. The backing store holds the entire file,
// even when only 4096 bytes are visible in fiStream's read-ahead buffer.
struct RbfStream {
    uintptr_t device, handle;
    const uint8_t* buffer;
    int64_t base;
    int32_t cursor, filled, capacity, flags;
};
struct MemoryFile {
    const uint8_t* bytes;
    int32_t size, position;
    uint64_t ownership;
};
static_assert(sizeof(RbfStream) == 0x30 && sizeof(MemoryFile) == 0x18, "RAGE 9 memory stream");

// ---- published layouts --------------------------------------------------------------------------------
// A reader borrows its stream (016B320D) and may outlive the call, even the DLL: the shadow streams live in a
// page that is never freed, the layout buffers (VirtualAlloc, immutable once published) are freed only when
// they are neither the current one nor among the last kServedKeep handed to a reader, and never at uninstall.
struct LayoutBuf {
    uint8_t* bytes = nullptr;
    int32_t size = 0;
    uint64_t menuGen = 0;
};
constexpr size_t kServedKeep = 4;
// exception-safe exclusive SRW section (a bad_alloc in a build must never leave a lock taken)
struct ExclusiveLock {
    explicit ExclusiveLock(SRWLOCK* l) : lock(l) { AcquireSRWLockExclusive(lock); }
    ~ExclusiveLock() { ReleaseSRWLockExclusive(lock); }
    ExclusiveLock(const ExclusiveLock&) = delete;
    ExclusiveLock& operator=(const ExclusiveLock&) = delete;
    SRWLOCK* lock;
};
SRWLOCK g_buildLock = SRWLOCK_INIT;        // everything below (hook: game thread; worker: prebuild / GC)
layout::Builder* g_builder = nullptr;      // templates from the first vanilla SCRN_PauseMenu seen
std::shared_ptr<const model::Menu> g_pubMenu;  // menu the next layout is built from
uint64_t g_pubMenuGen = 0;
LayoutBuf* g_ready = nullptr;              // layout of g_pubMenuGen (or older, rebuilt on demand)
LayoutBuf* g_served[kServedKeep] = {};
size_t g_servedPos = 0;
std::vector<LayoutBuf*> g_bufs;            // every live buffer (owned)
RbfStream* g_shadows = nullptr;            // [64], one per memory-device handle, never freed
std::string g_buildError;                  // last refusal (logged by the worker)
uint64_t g_buildUs = 0, g_buildCount = 0;

LayoutBuf* allocLayout(const std::vector<uint8_t>& bytes, uint64_t gen) {
    if (bytes.empty() || bytes.size() > 0x7FFFFFFF) return nullptr;
    void* mem = VirtualAlloc(nullptr, bytes.size(), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) return nullptr;
    std::memcpy(mem, bytes.data(), bytes.size());
    auto* b = new (std::nothrow) LayoutBuf;
    if (!b) {
        VirtualFree(mem, 0, MEM_RELEASE);
        return nullptr;
    }
    b->bytes = static_cast<uint8_t*>(mem);
    b->size = int32_t(bytes.size());
    b->menuGen = gen;
    g_bufs.push_back(b);
    return b;
}

uint64_t qpcUs() {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return uint64_t(c.QuadPart) * 1000000ull / uint64_t(f.QuadPart ? f.QuadPart : 1);
}

// g_buildLock held. Builds the layout of the published menu (a placeholder menu before the first one).
LayoutBuf* buildLocked() {
    if (!g_builder || !g_builder->ready()) return nullptr;
    std::shared_ptr<const model::Menu> menu = g_pubMenu;
    model::Menu fallback;
    if (!menu) {
        model::Options o;
        model::buildMenu({}, o, fallback);
    }
    const uint64_t t0 = qpcUs();
    std::vector<uint8_t> bytes;
    layout::Stats st;
    std::string err;
    if (!g_builder->build(menu ? menu->layout : fallback.layout, bytes, &st, &err)) {
        g_buildError = "layout build failed: " + err;
        return nullptr;
    }
    LayoutBuf* b = allocLayout(bytes, g_pubMenuGen);
    if (!b) {
        g_buildError = "layout buffer allocation failed";
        return nullptr;
    }
    g_buildUs = qpcUs() - t0;
    ++g_buildCount;
    g_ready = b;
    AcquireSRWLockExclusive(&g_statusLock);
    g_lastStats = st;
    ReleaseSRWLockExclusive(&g_statusLock);
    return b;
}

// g_buildLock held (worker): frees buffers no reader can still hold.
void gcLocked() {
    for (size_t i = 0; i < g_bufs.size();) {
        LayoutBuf* b = g_bufs[i];
        bool live = b == g_ready;
        for (LayoutBuf* s : g_served) live = live || s == b;
        if (live) {
            ++i;
            continue;
        }
        VirtualFree(b->bytes, 0, MEM_RELEASE);
        delete b;
        g_bufs.erase(g_bufs.begin() + long(i));
    }
}

// ---- E3 timing: frame gaps and memory around a SCRN_PauseMenu read (only with Config::measurePauseOpen) ----
struct PauseTiming {
    uint64_t read = 0;            // pause read index (1-based)
    bool ours = false;            // our layout (false = vanilla pass-through)
    uint32_t bytes = 0;
    uint64_t buildUs = 0, factoryUs = 0;
    uint64_t firstPresentUs = 0;  // hook return -> first Present
    uint64_t maxGapUs = 0;        // longest interval between two Presents in the window
    uint64_t frames = 0;
    uint64_t wsBefore = 0, wsAfter = 0, privBefore = 0, privAfter = 0;  // bytes
};
SRWLOCK g_timingLock = SRWLOCK_INIT;
std::vector<PauseTiming> g_timings;  // filled by the monitor thread, logged by the worker
HANDLE g_monitorEvent = nullptr, g_monitorThread = nullptr;
std::atomic<bool> g_monitorStop{false};
PauseTiming g_monitorJob;  // written by the hook before SetEvent, read by the monitor after the wait
uint64_t g_monitorJobStartUs = 0;
std::atomic<bool> g_monitorBusy{false};
constexpr uint64_t kMonitorWindowUs = 4000000;

void memoryNow(uint64_t& ws, uint64_t& priv) {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        ws = pmc.WorkingSetSize;
        priv = pmc.PrivateUsage;
    }
}

DWORD WINAPI monitorProc(LPVOID) {
    for (;;) {
        WaitForSingleObject(g_monitorEvent, INFINITE);
        if (g_monitorStop.load()) return 0;
        PauseTiming t = g_monitorJob;
        const uint64_t start = g_monitorJobStartUs;
        uint64_t lastCount = g_cfg.presentCount ? g_cfg.presentCount() : 0, lastAt = start, now = start;
        while ((now = qpcUs()) - start < kMonitorWindowUs && !g_monitorStop.load()) {
            const uint64_t c = g_cfg.presentCount ? g_cfg.presentCount() : 0;
            if (c != lastCount) {
                if (!t.frames) t.firstPresentUs = now - start;
                t.maxGapUs = std::max(t.maxGapUs, now - lastAt);
                t.frames += c - lastCount;
                lastCount = c;
                lastAt = now;
            }
            YieldProcessor();
            SwitchToThread();
        }
        t.maxGapUs = std::max(t.maxGapUs, now - lastAt);
        memoryNow(t.wsAfter, t.privAfter);
        AcquireSRWLockExclusive(&g_timingLock);
        g_timings.push_back(t);
        ReleaseSRWLockExclusive(&g_timingLock);
        g_monitorBusy.store(false);
    }
}

// E3: Config::pausePlan token of a pause read ("vanilla", "ours" or a variant of planVariant(); the last token
// repeats; empty plan = always "ours")
std::string planToken(uint64_t read) {
    const std::string& plan = g_cfg.pausePlan;
    if (plan.empty()) return "ours";
    size_t start = 0;
    uint64_t i = 1;
    std::string last;
    for (;;) {
        const size_t comma = plan.find(',', start);
        last = plan.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (i == read || comma == std::string::npos) break;
        start = comma + 1;
        ++i;
    }
    return last;
}
// variants: full (story + side), story (story only), + "slim" = soviet rows
bool planVariant(const std::string& token, bool& side, bool& slim) {
    if (token == "full" || token == "fullslim") side = true;
    else if (token == "story" || token == "storyslim") side = false;
    else return false;
    slim = token.size() > 4 && token.compare(token.size() - 4, 4, "slim") == 0;
    return true;
}
std::map<std::string, std::shared_ptr<const model::Menu>> g_planMenus;  // g_buildLock; built by the worker

RbfStream* pauseStream(void* stream, uint64_t call, PauseTiming& timing) {
    RbfStream s{};
    MemoryFile file{};
    if (!safeRead(stream, &s, sizeof(s))) return nullptr;
    const bool memory = s.device == g_base + kMemoryDeviceRva && s.handle < 64 &&
        safeRead(reinterpret_cast<void*>(s.device + 0x30 + s.handle * sizeof(file)), &file, sizeof(file));
    const bool candidate = memory && file.bytes && file.size == int32_t(layout::kVanillaPauseBytes);
    char name[sizeof("SCRN_PauseMenu")]{};
    const bool pause = memory && file.bytes && file.size >= int(1027 + sizeof(name)) &&
        safeRead(file.bytes + 1027, name, sizeof(name)) && !std::memcmp(name, "SCRN_PauseMenu", sizeof(name));
    if (call < kRbfProbeMax || candidate || pause) {
        ProbeRec r{};
        r.kind = 2;
        r.a = s.device - g_base;
        r.b = call;
        r.c = s.handle;
        r.m[0] = uint32_t(file.size);
        r.m[1] = uint32_t(s.cursor);
        r.m[2] = uint32_t(s.filled);
        r.m[3] = uint32_t(s.base);
        pushProbe(r);
    }
    if (!pause) return nullptr;
    auto reject = [&]() -> RbfStream* {
        ProbeRec r{};
        r.kind = 4;
        r.b = call;
        r.m[0] = uint32_t(file.size);
        r.m[1] = uint32_t(file.position);
        r.m[2] = uint32_t(s.capacity);
        pushProbe(r);
        return nullptr;
    };
    if (!candidate || s.base < 0 || s.base > 8 || s.cursor < 0 || s.cursor > s.filled ||
        s.filled > s.capacity || s.filled > file.size || s.base + s.filled != file.position) return reject();
    const int64_t offset = s.base + s.cursor;
    if (offset != 0 && offset != 4 && offset != 8) return reject();
    timing.read = g_pauseReads.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::string token = planToken(timing.read);
    RbfStream* out = nullptr;
    bool vanilla = false;
    {
        ExclusiveLock guard(&g_buildLock);
        do {
            if (!g_shadows) {
                g_shadows = static_cast<RbfStream*>(VirtualAlloc(nullptr, sizeof(RbfStream) * 64, MEM_RESERVE | MEM_COMMIT,
                                                                 PAGE_READWRITE));
                if (!g_shadows) break;
            }
            if (!g_builder) {
                std::vector<uint8_t> original(layout::kVanillaPauseBytes);
                if (!safeRead(file.bytes, original.data(), original.size())) break;
                std::unique_ptr<layout::Builder> b(new layout::Builder);
                std::string err;
                if (!b->init(original.data(), original.size(), &err)) {
                    g_buildError = "templates refused: " + err;
                    break;
                }
                g_builder = b.release();
            }
            if (token == "vanilla") {  // E3 baseline (the templates are taken all the same)
                vanilla = true;
                break;
            }
            LayoutBuf* buf = g_ready;
            auto variant = g_planMenus.find(token);
            if (variant != g_planMenus.end() && variant->second) {
                // E3 variant: built for this read only
                const uint64_t t0 = qpcUs();
                std::vector<uint8_t> bytes;
                layout::Stats st;
                std::string err;
                buf = g_builder->build(variant->second->layout, bytes, &st, &err) ? allocLayout(bytes, 0) : nullptr;
                timing.buildUs = qpcUs() - t0;
                if (!buf) g_buildError = "E3 variant " + token + ": " + err;
            } else if (!buf || buf->menuGen != g_pubMenuGen) {
                const uint64_t t0 = qpcUs();
                buf = buildLocked();
                timing.buildUs = qpcUs() - t0;
            }
            if (!buf) break;
            g_served[g_servedPos++ % kServedKeep] = buf;
            // Read (051D2260) consumes [buffer+cursor, buffer+filled) directly.
            // The full document is resident. An over-read must never refill from the old file.
            RbfStream& shadow = g_shadows[s.handle];
            shadow = {s.device, UINTPTR_MAX, buf->bytes, 0, int32_t(offset), buf->size, buf->size, s.flags};
            timing.ours = true;
            timing.bytes = uint32_t(buf->size);
            out = &shadow;
        } while (false);
    }
    if (vanilla) {
        ProbeRec r{};
        r.kind = 5;
        r.b = call;
        r.c = timing.read;
        pushProbe(r);
        return nullptr;
    }
    return out ? out : reject();
}

void* DD_GAMEABI hookedRbfFactory(void* stream, void* opts) {
    g_rbfInFlight.fetch_add(1, std::memory_order_acq_rel);
    const uint64_t n = g_rbfCalls.fetch_add(1, std::memory_order_relaxed);
    RbfStream* shadow = nullptr;
    PauseTiming timing;
    const bool measure = g_cfg.measurePauseOpen && g_monitorEvent;
    if (measure) memoryNow(timing.wsBefore, timing.privBefore);
    try {
        shadow = pauseStream(stream, n, timing);
    } catch (...) {
        // Allocation failure must leave the original document available.
        shadow = nullptr;
    }
    const uint64_t t0 = qpcUs();
    void* out = g_rbfTramp(shadow ? shadow : stream, opts);
    timing.factoryUs = qpcUs() - t0;
    if (shadow && out) {
        g_layoutInjected.store(true, std::memory_order_release);
        ProbeRec r{};
        r.kind = 3;
        r.b = n;
        r.c = timing.read;
        r.a = timing.buildUs;
        r.m[0] = uint32_t(shadow->filled);
        r.m[1] = uint32_t(timing.factoryUs);
        pushProbe(r);
    }
    if (measure && timing.read && !g_monitorBusy.exchange(true)) {
        g_monitorJob = timing;
        g_monitorJobStartUs = qpcUs();
        SetEvent(g_monitorEvent);
    }
    g_rbfInFlight.fetch_sub(1, std::memory_order_acq_rel);
    return out;
}

// ---- code patching ----------------------------------------------------------------------------------
uint8_t* allocNearPage(uint64_t at) {
#ifdef DEARDIARY_PENGVIN
    return ddp::nearPage();
#else
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const uint64_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    const uint64_t lo = at > 0x7FF00000ull ? at - 0x7FF00000ull : gran;
    const uint64_t hi = at + 0x7FF00000ull;
    for (uint64_t d = gran; d < 0x7FF00000ull; d += gran) {
        for (int sgn = 0; sgn < 2; ++sgn) {
            const uint64_t a = sgn ? ((at + d) & ~(gran - 1)) : ((at - d) & ~(gran - 1));
            if (a < lo || a > hi) continue;
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery(reinterpret_cast<void*>(uintptr_t(a)), &mi, sizeof(mi)) || mi.State != MEM_FREE) continue;
            void* p = VirtualAlloc(reinterpret_cast<void*>(uintptr_t(a)), 0x1000, MEM_RESERVE | MEM_COMMIT,
                                   PAGE_EXECUTE_READWRITE);
            if (p) return static_cast<uint8_t*>(p);
        }
    }
    return nullptr;
#endif
}

// Atomic 16-bit store (x86: an aligned 2-byte locked exchange never tears)
void atomicStore16(uint8_t* at, uint16_t v) {
#if defined(_MSC_VER) && !defined(__clang__)  // clang-cl takes the __atomic path (same code as the GCC build)
    _InterlockedExchange16(reinterpret_cast<short volatile*>(at), short(v));
#else
    __atomic_exchange_n(reinterpret_cast<uint16_t volatile*>(at), v, __ATOMIC_SEQ_CST);
#endif
}

// Writes n (>= 2) bytes at a 2-aligned code address so that no thread can run a torn instruction: the first
// two bytes become `jmp $` (EB FE, one atomic 16-bit store), the tail is written, then the head is stored
// atomically. A thread reaching the site meanwhile spins for a few instructions.
bool hotPatch(uint8_t* at, const uint8_t* bytes, size_t n) {
    if (n < 2 || (uintptr_t(at) & 1)) return false;
    DWORD old = 0;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return false;
    atomicStore16(at, 0xFEEB);  // EB FE = jmp $
    FlushInstructionCache(GetCurrentProcess(), at, n);
    std::memcpy(at + 2, bytes + 2, n - 2);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    uint16_t head = 0;
    std::memcpy(&head, bytes, 2);
    atomicStore16(at, head);
    DWORD tmp = 0;
    VirtualProtect(at, n, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return true;
}

bool makeRelJmp(uint8_t out[5], const uint8_t* from, const uint8_t* to) {
    const int64_t rel = int64_t(uintptr_t(to)) - int64_t(uintptr_t(from) + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return false;
    const int32_t r32 = int32_t(rel);
    out[0] = 0xE9;
    std::memcpy(out + 1, &r32, 4);
    return true;
}
void waitInFlight(std::atomic<int>& c, const char* what) {
    for (int i = 0; i < 100 && c.load(std::memory_order_acquire) > 0; ++i) Sleep(5);
    if (c.load(std::memory_order_acquire) > 0) logf("uninstall: a game thread is still inside the %s detour", what);
}

uint8_t* g_postPage = nullptr;
uint8_t* g_rbfPage = nullptr;
uint8_t g_postPatch[5] = {};
uint8_t g_rbfPatch[5] = {};

void installPostHook() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(g_base + kUiEventMgrPostRva);
    uint8_t cur[19] = {};
    if (!safeRead(fn, cur, sizeof(cur))) {
        setHookState(g_postState, HookState::Failed);
        setError("UiEventMgr::Post: prologue unreadable");
        return;
    }
    if (std::memcmp(cur, detail::kPostPrologue, sizeof(cur)) != 0) {
        setHookState(g_postState, HookState::SignatureMismatch);
        setError("UiEventMgr::Post prologue differs (other build or already hooked): " + hexBytes(cur, sizeof(cur)));
        return;
    }
    uint8_t* site = fn + 12;  // `sub rsp,178h`: the 12 push bytes stay intact for callUiPost's check
    uint8_t* page = allocNearPage(uint64_t(uintptr_t(site)));
    if (!page) {
        setHookState(g_postState, HookState::Failed);
        setError("UiEventMgr::Post: no free page within +-2 GB");
        return;
    }
    detail::buildPostStub(page, uint64_t(uintptr_t(page)), uint64_t(uintptr_t(&ddPostFilter)), uint64_t(uintptr_t(fn + 19)));
    FlushInstructionCache(GetCurrentProcess(), page, detail::kPostStubSize);
    if (!makeRelJmp(g_postPatch, site, page) || !hotPatch(site, g_postPatch, sizeof(g_postPatch))) {
        setHookState(g_postState, HookState::Failed);
        setError("UiEventMgr::Post: patch failed");
        return;  // the page stays allocated, nothing points to it
    }
    g_postPage = page;
    setHookState(g_postState, HookState::Active);
    logf("UiEventMgr::Post detour active at +12 (stub %p, channel DEAR_DIARY=%08" PRIX32 ", open=%08" PRIX32 ")",
         static_cast<void*>(page), kDdChannel, kDdOpenReplay);
}

void uninstallPostHook(bool wait = true) {
    if (!g_postPage) return;
    uint8_t* site = reinterpret_cast<uint8_t*>(g_base + kUiEventMgrPostRva + 12);
    uint8_t cur[5] = {};
    if (safeRead(site, cur, sizeof(cur)) && std::memcmp(cur, g_postPatch, sizeof(cur)) == 0) {
        hotPatch(site, detail::kPostPrologue + 12, 5);
    } else {
        logf("uninstall: Post+12 was changed by someone else (%s): left as is", hexBytes(cur, sizeof(cur)).c_str());
    }
    // late arrivals already inside the stub call the page's own `xor eax,eax; ret`, never this DLL
    const LONG64 safe = LONG64(uintptr_t(g_postPage + detail::kPostStubSafeFilterOff));
    InterlockedExchange64(reinterpret_cast<LONG64 volatile*>(g_postPage + detail::kPostStubFilterSlotOff), safe);
    if (wait) waitInFlight(g_postInFlight, "Post");
    g_postPage = nullptr;  // leaked on purpose (4 KB)
    setHookState(g_postState, HookState::Off);
}

// RBF page: +0x00 relay `jmp [slot40]`, +0x20 trampoline (7 original bytes + `jmp [slot48]`),
// slot40 = hookedRbfFactory (-> trampoline after uninstall), slot48 = factory + 7.
constexpr size_t kRbfRelaySlot = 0x40, kRbfResumeSlot = 0x48, kRbfTrampOff = 0x20;

void installRbfHook() {
    uint8_t* fn = reinterpret_cast<uint8_t*>(g_base + kRbfReaderFactoryRva);
    uint8_t cur[7] = {};
    if (!safeRead(fn, cur, sizeof(cur))) {
        setHookState(g_rbfState, HookState::Failed);
        setError("RBF reader factory: prologue unreadable");
        return;
    }
    if (std::memcmp(cur, detail::kRbfFactoryPrologue, sizeof(cur)) != 0) {
        setHookState(g_rbfState, HookState::SignatureMismatch);
        setError("RBF reader factory prologue differs: " + hexBytes(cur, sizeof(cur)));
        return;
    }
    uint8_t* page = allocNearPage(uint64_t(uintptr_t(fn)));
    if (!page) {
        setHookState(g_rbfState, HookState::Failed);
        setError("RBF reader factory: no free page within +-2 GB");
        return;
    }
    std::memset(page, 0xCC, 0x60);
    auto jmpSlot = [&](size_t at, size_t slot) {  // FF 25 disp32 : jmp [rip+disp]
        page[at] = 0xFF;
        page[at + 1] = 0x25;
        const int32_t d = int32_t(int64_t(slot) - int64_t(at + 6));
        std::memcpy(page + at + 2, &d, 4);
    };
    jmpSlot(0, kRbfRelaySlot);
    std::memcpy(page + kRbfTrampOff, detail::kRbfFactoryPrologue, 7);
    jmpSlot(kRbfTrampOff + 7, kRbfResumeSlot);
    const uint64_t target = uint64_t(uintptr_t(&hookedRbfFactory)), resume = uint64_t(uintptr_t(fn + 7));
    std::memcpy(page + kRbfRelaySlot, &target, 8);
    std::memcpy(page + kRbfResumeSlot, &resume, 8);
    FlushInstructionCache(GetCurrentProcess(), page, 0x60);
    g_rbfTramp = reinterpret_cast<RbfFactoryFn>(reinterpret_cast<void*>(page + kRbfTrampOff));
    if (!makeRelJmp(g_rbfPatch, fn, page) || !hotPatch(fn, g_rbfPatch, sizeof(g_rbfPatch))) {
        setHookState(g_rbfState, HookState::Failed);
        setError("RBF reader factory: patch failed");
        return;
    }
    g_rbfPage = page;
    setHookState(g_rbfState, HookState::Active);
    logf("RBF reader factory active, waiting for SCRN_PauseMenu");
}

void uninstallRbfHook(bool wait = true) {
    if (!g_rbfPage) return;
    uint8_t* fn = reinterpret_cast<uint8_t*>(g_base + kRbfReaderFactoryRva);
    uint8_t cur[5] = {};
    if (safeRead(fn, cur, sizeof(cur)) && std::memcmp(cur, g_rbfPatch, sizeof(cur)) == 0) {
        hotPatch(fn, detail::kRbfFactoryPrologue, 5);
    } else {
        logf("uninstall: RBF factory entry was changed by someone else (%s): left as is", hexBytes(cur, sizeof(cur)).c_str());
    }
    const LONG64 tramp = LONG64(uintptr_t(g_rbfPage + kRbfTrampOff));
    InterlockedExchange64(reinterpret_cast<LONG64 volatile*>(g_rbfPage + kRbfRelaySlot), tramp);
    if (wait) waitInFlight(g_rbfInFlight, "RBF factory");
    g_rbfPage = nullptr;  // leaked on purpose: the trampoline must outlive any late caller
    setHookState(g_rbfState, HookState::Off);
}


// ---- worker state ---------------------------------------------------------------------------------------
model::Options g_opt;
std::shared_ptr<const model::Menu> g_menu;  // the worker's view (== g_pubMenu once published)
std::atomic<bool> g_menuDirty{true};
uint64_t g_lastMenuTryMs = 0;
uint64_t g_loggedBuildCount = 0;
HostState g_host;
std::atomic<bool> g_loadScreenActive{false};
std::atomic<bool> g_replaySplitActive{false};
std::atomic<int> g_hostRunOptions{-1};  // setRunOptions: char | loadout << 8 | story << 16, -1 = nothing new
std::atomic<int> g_showAllPending{-1};  // setShowAllMissions: 0 = off, 1 = on, -1 = unchanged
std::vector<std::string> g_replayNavStack;
// Worker thread only
SaveItem g_picked;                  // the save the confirmation / options pages are about ("" id = none)
const model::Action* g_focused = nullptr;  // last focus event of this tick (into g_menu): one picture per tick
std::string g_listFocus[2 * model::kSaveTabs];  // Load Game: save id under the focus of each list ("" = not told yet)
int g_loadTab[2] = {};              // tab of each page, counted from its LB / RB events; the control starts at 0 with every pause
int g_loadOrder = 0;                // page on screen: 0 = SS_DD_Load, 1 = SS_DD_Load_Inv (the last one that told a focus)
bool g_saveFocusMoved = false;
uint64_t g_loadPauseRead = 0;

void emitFocused() {
    const model::Action* a = std::exchange(g_focused, nullptr);
    const bool moved = std::exchange(g_saveFocusMoved, false);
    if (!g_menu) return;
    try {
        if (moved && g_cfg.onFocusSave) {
            const std::string& id = g_listFocus[g_loadOrder * model::kSaveTabs + g_loadTab[g_loadOrder]];
            bool shown = false;
            for (const SaveItem& sv : g_menu->saves)
                if (!id.empty() && sv.id == id) {
                    g_cfg.onFocusSave(sv);
                    shown = true;
                    break;
                }
            if (!shown && g_cfg.onFocusPreview) {  // a list without saves: not the picture of the tab before
                PreviewTarget none;
                none.key = "dd_no_save";
                none.title = g_cfg.english ? "Load Game" : "Carica partita";
                g_cfg.onFocusPreview(none);
            }
        }
        if (a && g_cfg.onFocusPreview) {
            auto it = g_menu->pagePreviews.find(a->saveId);
            if (it != g_menu->pagePreviews.end() && size_t(a->cp) < it->second.size()) g_cfg.onFocusPreview(it->second[size_t(a->cp)]);
        }
    } catch (...) {
    }
}

void publishMenu(std::shared_ptr<const model::Menu> menu) {
    ExclusiveLock guard(&g_buildLock);
    g_pubMenu = std::move(menu);
    ++g_pubMenuGen;
    const uint64_t t0 = qpcUs();
    LayoutBuf* b = nullptr;
    try {
        b = buildLocked();  // prebuild (only once the templates are known)
    } catch (...) {
        g_buildError = "layout prebuild threw";
    }
    const uint64_t us = qpcUs() - t0;
    gcLocked();
    if (b) logf("layout prebuilt for menu #%" PRIu64 ": %d bytes in %.1f ms", b->menuGen, b->size, double(us) / 1000.0);
}

void rebuildMenu() {
    std::vector<CatalogMissionItem> cat;
    std::vector<SaveItem> saves;
    CompletionSnapshot comp;
    bool hasCompletionProvider = false;
    // Cleared before the data is read: a markDirty() during the build (a mission just finished) asks for another one.
    g_menuDirty.store(false, std::memory_order_release);
    try {
        if (g_cfg.catalog) cat = g_cfg.catalog();
        if (g_cfg.completion) {
            comp = g_cfg.completion();
            hasCompletionProvider = true;
        }
        if (g_cfg.replaceSaveLoad && g_cfg.saves) saves = g_cfg.saves();
    } catch (...) {
        g_menuDirty.store(true, std::memory_order_release);
        logf("menu: catalog/saves provider threw");
        return;
    }
    auto menu = std::make_shared<model::Menu>();
    model::Options o = g_opt;
    o.includeSide = g_cfg.includeSide;
    o.hostRunOptions = g_cfg.hostRunOptions;
    o.slimRows = g_cfg.slimRows;
    o.replaceSaveLoad = g_cfg.replaceSaveLoad;
    o.english = g_cfg.english;
    o.showAllMissions = g_cfg.showAllMissions;
    o.completionReadable = hasCompletionProvider ? comp.readable : false;
    o.completedScripts = std::move(comp.completedScripts);
    const bool ok = model::buildMenu(std::move(cat), saves, o, *menu);
    if (!ok) {
        setError("menu refused (" + menu->error + "): the previous layout stays");
        return;
    }
    size_t rows = 0;
    for (const auto& p : menu->layout.pages) rows += p.rows.size();
    std::string src;
    if (menu->finishedNativeCount > 0) src += "native";
    if (menu->finishedVaultCount > 0) src += (src.empty() ? "" : "+") + std::string("vault");
    if (menu->recordedOnlyCount > 0) src += (src.empty() ? "" : "+") + std::string("recorded_cp");
    if (src.empty()) src = "none";
    logf("mission completion: %u finished (native=%u, vault=%u), %u via recorded CP, %u shown (source=%s, state=%s, show_all=%d)",
         unsigned(menu->finishedTotalCount), unsigned(menu->finishedNativeCount), unsigned(menu->finishedVaultCount),
         unsigned(menu->recordedOnlyCount), unsigned(menu->missions.size()), src.c_str(),
         o.completionReadable ? "readable" : "unreadable", int(o.showAllMissions));
    logf("menu: %u missions, %u saves, %u pages, %u rows, %u events (char=%s loadout=%s mode=%s side=%d slim=%d sl=%d show_all=%d)",
         unsigned(menu->missions.size()), unsigned(saves.size()), unsigned(menu->layout.pages.size()), unsigned(rows),
         unsigned(menu->actions.size()), model::charName(g_opt.charChoice),
         model::loadoutName(g_opt.loadout), g_opt.storyMode ? "story" : "replay", int(o.includeSide), int(o.slimRows),
         int(o.replaceSaveLoad), int(o.showAllMissions));
    g_menu = menu;
    // E3: the variants named by the pause plan (same events, other pages / rows)
    std::map<std::string, std::shared_ptr<const model::Menu>> variants;
    for (size_t start = 0; !g_cfg.pausePlan.empty() && start <= g_cfg.pausePlan.size();) {
        const size_t comma = g_cfg.pausePlan.find(',', start);
        const std::string tok = g_cfg.pausePlan.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        bool side = false, slim = false;
        if (planVariant(tok, side, slim) && !variants.count(tok)) {
            auto v = std::make_shared<model::Menu>();
            model::Options vo = o;
            vo.includeSide = side;
            vo.slimRows = slim;
            std::vector<CatalogMissionItem> vc;
            try {
                if (g_cfg.catalog) vc = g_cfg.catalog();
            } catch (...) {
            }
            if (model::buildMenu(std::move(vc), saves, vo, *v)) variants[tok] = v;
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (!variants.empty()) {
        ExclusiveLock guard(&g_buildLock);
        g_planMenus = std::move(variants);
    }
    publishMenu(std::move(menu));
}

void resolveEvent(const DdEvent& e) {
    const model::Action* a = nullptr;
    uint32_t hit = 0;
    if (g_menu) {
        for (uint32_t v : {e.v2, e.v1}) {
            auto it = g_menu->actions.find(v);
            if (it != g_menu->actions.end()) {
                a = &it->second;
                hit = v;
                break;
            }
        }
    }
    if (!a) {
        g_picked = SaveItem{};  // the row of a save that is gone: nothing below its page may act on an earlier pick
        logf("DEAR_DIARY event [%08" PRIX32 " %08" PRIX32 "] not in the menu", e.v1, e.v2);
        return;
    }
    // SS_DD_Load_Inv goes to the tab of SS_DD_Load whenever it comes on screen: opened (L3) or back from a page of its rows
    if (e.type == kUiMsgAccepted) g_loadTab[1] = g_loadTab[0];
    switch (a->kind) {
    case model::Action::kOpen:
        g_loadScreenActive.store(false, std::memory_order_release);
        g_replayNavStack.clear();
        g_replayNavStack.push_back("SS_DD_Replay");
        g_replaySplitActive.store(false, std::memory_order_release);
        logf("fwui: Partita > Replay Missioni (%s)", a->name.c_str());
        break;
    case model::Action::kOpenLoad:
        g_replayNavStack.clear();
        g_replaySplitActive.store(false, std::memory_order_release);
        g_loadScreenActive.store(true, std::memory_order_release);
        g_picked = SaveItem{};
        logf("fwui: Partita > Carica partita (%s)", a->name.c_str());
        break;
    case model::Action::kSaveNow: {
        std::string toast;
        bool ok = false;
        try {
            ok = g_cfg.onSaveGame && g_cfg.onSaveGame(toast);
        } catch (...) {
            toast = "errore interno nel salvataggio";
        }
        logf("fwui: Partita > Salva la partita -> %s%s%s", ok ? "queued" : "refused",
             toast.empty() ? "" : " - ", toast.c_str());
        break;
    }
    case model::Action::kFocusSave:
        g_loadScreenActive.store(true, std::memory_order_release);
        if (a->value < std::size(g_listFocus) && size_t(a->cp) < g_menu->saves.size()) {
            g_listFocus[a->value] = g_menu->saves[size_t(a->cp)].id;
            g_loadOrder = a->value / model::kSaveTabs;
            g_saveFocusMoved = true;
        }
        break;
    case model::Action::kFocusPreview:
        g_replaySplitActive.store(true, std::memory_order_release);
        g_focused = a;
        break;
    case model::Action::kPickSave:
        g_picked = size_t(a->cp) < g_menu->saves.size() ? g_menu->saves[size_t(a->cp)] : SaveItem{};
        logf("fwui: picked %s%s", g_picked.isCheckpoint ? "[CP] " : "", g_picked.id.c_str());
        break;
    case model::Action::kLoadPicked:
    case model::Action::kLoadPickedBase:
    case model::Action::kStarPicked:
    case model::Action::kDeletePicked: {
        const bool base = a->kind == model::Action::kLoadPickedBase;
        const std::string id = base ? g_picked.baseSaveId : g_picked.id;
        const bool cp = !base && g_picked.isCheckpoint;
        const auto& fn = a->kind == model::Action::kStarPicked     ? g_cfg.onToggleStarSave
                         : a->kind == model::Action::kDeletePicked ? g_cfg.onDeleteSave
                                                                   : g_cfg.onLoadSave;
        std::string toast;
        bool ok = false;
        try {
            ok = !id.empty() && fn && fn(id, cp, toast);
        } catch (...) {
            toast = "errore interno";
        }
        logf("fwui: %s %s%s -> %s%s%s", a->name.c_str(), cp ? "[CP] " : "", id.c_str(), ok ? "ok" : "refused",
             toast.empty() ? "" : " - ", toast.c_str());
        if ((a->kind == model::Action::kStarPicked || a->kind == model::Action::kDeletePicked) && ok)
            g_menuDirty.store(true, std::memory_order_release);
        g_picked = SaveItem{};
        break;
    }
    case model::Action::kSubBack:
        break;
    case model::Action::kSavePageNext:
        g_opt.savePageOffset += model::kSavesPerTab;
        g_menuDirty = true;
        logf("fwui: Carica pagine successive -> offset=%zu", g_opt.savePageOffset);
        break;
    case model::Action::kSavePagePrev:
        g_opt.savePageOffset = g_opt.savePageOffset - std::min(g_opt.savePageOffset, model::kSavesPerTab);
        g_menuDirty = true;
        logf("fwui: Carica pagine precedenti -> offset=%zu", g_opt.savePageOffset);
        break;
    case model::Action::kFlipSort:
        logf("fwui: L3 sort order");
        break;
    case model::Action::kSelectSaveTab:
        g_loadTab[g_loadOrder] = (g_loadTab[g_loadOrder] + (e.type == kUiMsgPrevTab ? model::kSaveTabs - 1 : 1)) % model::kSaveTabs;
        g_saveFocusMoved = true;
        logf("fwui: LB/RB tab %d", g_loadTab[g_loadOrder]);
        break;
    case model::Action::kNav:
        if (!a->saveId.empty() && g_menu && g_menu->pagePreviews.count(a->saveId)) {
            g_replayNavStack.push_back(a->saveId);
            g_replaySplitActive.store(true, std::memory_order_release);
        }
        logf("fwui: page %s", a->name.c_str() + 7);
        break;
    case model::Action::kBack:
        if (g_loadScreenActive.load(std::memory_order_acquire)) {
            g_loadScreenActive.store(false, std::memory_order_release);
        } else if (!g_replayNavStack.empty()) {
            g_replayNavStack.pop_back();
            const bool stillSplit = !g_replayNavStack.empty() && g_menu &&
                                    g_menu->pagePreviews.count(g_replayNavStack.back()) != 0;
            g_replaySplitActive.store(stillSplit, std::memory_order_release);
        }
        logf("fwui: back");
        break;
    case model::Action::kSetChar:
        g_opt.charChoice = a->value;
        g_menuDirty = true;
        logf("fwui: Personaggio = %s", model::charName(a->value));
        break;
    case model::Action::kSetLoadout:
        g_opt.loadout = a->value;
        g_menuDirty = true;
        logf("fwui: Loadout = %s", model::loadoutName(a->value));
        break;
    case model::Action::kSetMode:
        g_opt.storyMode = a->value != 0;
        g_menuDirty = true;
        logf("fwui: Modalita = %s", g_opt.storyMode ? "Riprendi Storia" : "Replay");
        break;
    case model::Action::kLaunch: {
        LaunchRequest r;
        if (!model::launchRequest(*g_menu, *a, g_opt, r)) {
            logf("fwui: %s: stale checkpoint action", a->name.c_str());
            break;
        }
        std::string toast;
        bool ok = false;
        try {
            ok = g_cfg.onLaunch && g_cfg.onLaunch(r, toast);
        } catch (...) {
            toast = "errore interno nel lancio";
        }
        logf("fwui: %s (%08" PRIX32 ") -> %s %08" PRIX32 " CP#%d %08" PRIX32 " char=%u loadout=%u%s: %s%s%s", a->name.c_str(),
             hit, r.storyResume ? "story" : "replay", r.missionScript, r.ord, r.checkpointHash, unsigned(r.charChoice),
             unsigned(r.loadoutPreset), a->forceStory ? " (Toggle)" : "", ok ? "armed" : "refused",
             toast.empty() ? "" : " - ", toast.c_str());
        if (ok) {
            g_launches.fetch_add(1, std::memory_order_relaxed);
            if (g_opt.lastScript != r.missionScript) {
                g_opt.lastScript = r.missionScript;
                g_menuDirty = true;
            }
        }
        break;
    }
    default:
        break;
    }
}

}  // namespace

// =====================================================================================================
// Public API (Windows)
// =====================================================================================================
bool install(uint64_t gameBase, const Config& cfg) {
    if (g_installed) return g_postState == HookState::Active && g_rbfState == HookState::Active;
    g_cfg = cfg;
    g_base = uintptr_t(gameBase);
    g_installed = true;
    g_layoutInjected.store(false);
    g_menuDirty = true;
    g_lastMenuTryMs = 0;
    AcquireSRWLockExclusive(&g_evLock);
    g_events.reserve(256);
    ReleaseSRWLockExclusive(&g_evLock);
    if (cfg.measurePauseOpen && cfg.presentCount) {
        g_monitorStop.store(false);
        g_monitorEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        g_monitorThread = g_monitorEvent ? CreateThread(nullptr, 0, monitorProc, nullptr, 0, nullptr) : nullptr;
        if (!g_monitorThread && g_monitorEvent) {
            CloseHandle(g_monitorEvent);
            g_monitorEvent = nullptr;
        }
    }
    if (!gameBase) {
        setError("install: game base unknown, hooks skipped");
    } else {
        if (cfg.hookUiPost) installPostHook();
        if (g_postState == HookState::Active && cfg.hookRbfFactory) installRbfHook();
    }
    if (cfg.probeAllUiPosts) g_probeAllUntilMs.store(GetTickCount64() + kProbeAllWindowMs);
    logf("installed: Post=%s RBF=%s (native fwui pages, no overlay / input hooks)%s%s", hookStateName(g_postState),
         hookStateName(g_rbfState), g_monitorThread ? ", pause-open timing on" : "",
         cfg.pausePlan.empty() ? "" : (", pause plan " + cfg.pausePlan).c_str());
    return g_postState == HookState::Active && g_rbfState == HookState::Active;
}

void uninstall() {
    if (!g_installed) return;
    uninstallRbfHook();
    uninstallPostHook();
    if (g_monitorThread) {
        g_monitorStop.store(true);
        SetEvent(g_monitorEvent);
        WaitForSingleObject(g_monitorThread, 6000);
        CloseHandle(g_monitorThread);
        CloseHandle(g_monitorEvent);
        g_monitorThread = nullptr;
        g_monitorEvent = nullptr;
    }
    g_layoutInjected.store(false);
    AcquireSRWLockExclusive(&g_buildLock);
    // the buffers and the shadow streams stay allocated: a reader may still borrow them
    delete g_builder;
    g_builder = nullptr;
    g_pubMenu.reset();
    g_planMenus.clear();
    g_ready = nullptr;
    for (auto*& s : g_served) s = nullptr;
    g_bufs.clear();
    ReleaseSRWLockExclusive(&g_buildLock);
    drainProbes();
    g_menu.reset();
    AcquireSRWLockExclusive(&g_evLock);
    g_events.clear();
    ReleaseSRWLockExclusive(&g_evLock);
    g_installed = false;
    logf("uninstalled");
}

void detachNoWait() {
    // Loader lock held: no waits. Late callers already inside a stub end up in the stub page's own safe filter /
    // trampoline (leaked pages), never in this module.
    uninstallRbfHook(false);
    uninstallPostHook(false);
    g_monitorStop.store(true);
    if (g_monitorEvent) SetEvent(g_monitorEvent);
}

Status status() {
    Status s;
    AcquireSRWLockShared(&g_statusLock);
    s.uiPost = g_postState;
    s.rbfFactory = g_rbfState;
    s.lastError = g_lastError;
    s.layoutBytes = g_lastStats.bytes;
    s.layoutPages = g_lastStats.pages;
    s.layoutRows = g_lastStats.rows;
    ReleaseSRWLockShared(&g_statusLock);
    s.layoutInjected = g_layoutInjected.load(std::memory_order_acquire);
    s.uiPostCalls = g_uiPostCalls.load();
    s.ddEvents = g_ddEvents.load();
    s.pauseMenuEvents = g_pauseEvents.load();
    s.lastPauseMenuValue = g_lastPauseValue.load();
    s.rbfCalls = g_rbfCalls.load();
    s.launches = g_launches.load();
    return s;
}

void markDirty() {
    if (g_installed) g_menuDirty.store(true, std::memory_order_release);
}

void setEnglish(bool english) {
    if (g_cfg.english != english) {
        g_cfg.english = english;
        if (g_installed) g_menuDirty.store(true, std::memory_order_release);
    }
}

void setShowAllMissions(bool showAll) {
    g_showAllPending.store(showAll ? 1 : 0, std::memory_order_release);
}

void tick(uint64_t nowMs, const HostState& host) {
    if (!g_installed) return;
    g_host = host;
    drainProbes();
    if (g_probeAllUntilMs.load() && GetTickCount64() >= g_probeAllUntilMs.load()) {
        g_probeAllUntilMs.store(0);
        logf("UI post probe window over");
    }

    // 1. events posted by our rows (in order)
    std::vector<DdEvent> evs;
    AcquireSRWLockExclusive(&g_evLock);
    evs.swap(g_events);
    g_events.reserve(256);
    ReleaseSRWLockExclusive(&g_evLock);
    if (const uint64_t reads = g_pauseReads.load(); reads != g_loadPauseRead) {  // a new pause menu: first tab, no focus yet
        g_loadPauseRead = reads;
        g_loadTab[0] = g_loadTab[1] = g_loadOrder = 0;
        for (std::string& id : g_listFocus) id.clear();
    }
    for (const DdEvent& e : evs) resolveEvent(e);
    emitFocused();
    if (!host.pauseMenuOpen) {
        g_loadScreenActive.store(false, std::memory_order_release);
        g_replaySplitActive.store(false, std::memory_order_release);
        g_replayNavStack.clear();
    }
    if (const int run = g_hostRunOptions.exchange(-1, std::memory_order_acq_rel); run >= 0) {
        g_opt.charChoice = uint8_t(run & 0xFF);
        g_opt.loadout = uint8_t((run >> 8) & 0xFF);
        g_opt.storyMode = (run >> 16) != 0;
        g_menuDirty = true;
    }
    if (const int sa = g_showAllPending.exchange(-1, std::memory_order_acq_rel); sa >= 0) {
        const bool want = sa != 0;
        if (g_cfg.showAllMissions != want) {
            g_cfg.showAllMissions = want;
            g_menuDirty.store(true, std::memory_order_release);
            logf("fwui: Show all missions = %s", want ? "ON" : "OFF");
        }
    }
    // 2. menu (first tick, option changes, launches): the next pause read gets the new pages
    if (g_menuDirty.load(std::memory_order_acquire) &&
        (g_lastMenuTryMs == 0 || nowMs - g_lastMenuTryMs >= 1000 || nowMs < g_lastMenuTryMs)) {
        g_lastMenuTryMs = nowMs;
        try {
            rebuildMenu();
        } catch (...) {
            logf("menu: rebuild threw (allocation)");
        }
    }

    // 3. what the hook did meanwhile
    std::string buildError;
    uint64_t builds = 0, buildUs = 0;
    size_t live = 0;
    {
        ExclusiveLock guard(&g_buildLock);
        if (g_builder && g_pubMenu && (!g_ready || g_ready->menuGen != g_pubMenuGen)) {
            try {
                buildLocked();  // first prebuild once the hook has taken the templates
            } catch (...) {
                g_buildError = "layout prebuild threw";
            }
        }
        buildError.swap(g_buildError);
        builds = g_buildCount;
        buildUs = g_buildUs;
        gcLocked();
        live = g_bufs.size();
    }
    if (!buildError.empty()) setError(buildError);
    if (builds != g_loggedBuildCount) {
        g_loggedBuildCount = builds;
        const Status st = status();
        logf("layout #%" PRIu64 ": %u bytes, %u pages, %u rows, built in %.1f ms (%u buffer(s) alive)", builds,
             unsigned(st.layoutBytes), unsigned(st.layoutPages), unsigned(st.layoutRows), double(buildUs) / 1000.0,
             unsigned(live));
    }
    std::vector<PauseTiming> timings;
    AcquireSRWLockExclusive(&g_timingLock);
    timings.swap(g_timings);
    ReleaseSRWLockExclusive(&g_timingLock);
    for (const PauseTiming& t : timings) {
        logf("E3 pause read #%" PRIu64 " (%s / plan %s, %u bytes): build %.1f ms, factory %.2f ms, first Present after %.1f ms, "
             "longest frame gap %.1f ms over %" PRIu64 " frames in %.0f s, working set %+.1f MB (%.0f MB), private %+.1f MB",
             t.read, t.ours ? "Dear Diary layout" : "vanilla", planToken(t.read).c_str(), t.bytes, double(t.buildUs) / 1000.0,
             double(t.factoryUs) / 1000.0, double(t.firstPresentUs) / 1000.0, double(t.maxGapUs) / 1000.0, t.frames,
             double(kMonitorWindowUs) / 1e6, (double(t.wsAfter) - double(t.wsBefore)) / 1048576.0,
             double(t.wsAfter) / 1048576.0, (double(t.privAfter) - double(t.privBefore)) / 1048576.0);
    }
}

bool isLoadScreenActive() { return g_loadScreenActive.load(std::memory_order_acquire); }
bool isSplitScreenActive() {
    return g_loadScreenActive.load(std::memory_order_acquire) || g_replaySplitActive.load(std::memory_order_acquire);
}

void setRunOptions(uint8_t charChoice, uint8_t loadout, bool storyMode) {
    g_hostRunOptions.store(charChoice | loadout << 8 | (storyMode ? 1 << 16 : 0), std::memory_order_release);
}

#else  // !DD_RUI_WIN: portable stubs (Linux unit tests link the model / generator / stub builder only)

bool notifyUiPost(uint32_t channel, const uint32_t* msg) {
    return msg && channel == kDdChannel;
}
bool isLoadScreenActive() { return false; }
bool isSplitScreenActive() { return false; }
void setRunOptions(uint8_t, uint8_t, bool) {}
bool install(uint64_t, const Config&) { return false; }
void uninstall() {}
void detachNoWait() {}
void tick(uint64_t, const HostState&) {}
void markDirty() {}
void setEnglish(bool) {}
void setShowAllMissions(bool) {}
Status status() { return Status{}; }

#endif  // DD_RUI_WIN

}  // namespace deardiary_replay_ui
