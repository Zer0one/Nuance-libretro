#include "SamsungFrontPanel.h"
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

SamsungPanelOptions samsungPanelOptions;

void SamsungPanelOptions::Configure(const char* mode, const char* position, const char* opacity)
{
    size = std::strcmp(mode, "overlay") == 0 ? 100 : std::strcmp(mode, "overlay_half") == 0 ? 50 : 0;
    right = std::strstr(position, "right") != nullptr;
    bottom = std::strstr(position, "bottom") != nullptr;
    background = std::clamp(std::atoi(opacity), 0, 100);
}

namespace {
struct Stroke { float x1, y1, x2, y2; };
// Perimeter, middle bar, diagonals and centre vertical. The glass leans right.
constexpr Stroke strokes[] = {
    {2,0,10,0},{11,1,11,8},{11,10,11,17},{2,18,10,18},{1,10,1,17},
    {1,1,1,8},{2,9,10,9},{2,1,5.5f,8},{10,1,6.5f,8},
    {6.5f,10,10,17},{5.5f,10,2,17},{6,1,6,8},{6,10,6,17}
};
const char* segments(char c)
{
    static constexpr const char* digits[] = {"abcdef","bc","abged","abgcd","fgbc",
        "afgcd","afgecd","abc","abcdefg","abcdfg"};
    if (c >= '0' && c <= '9') return digits[c-'0'];
    switch (c) {
    case 'A': return "abcefg"; case 'C': return "adef"; case 'D': return "abcdlm";
    case 'E': return "adefg"; case 'H': return "bcefg"; case 'L': return "def";
    case 'M': return "bcefhi"; case 'N': return "bcefhj"; case 'O': return "abcdef";
    case 'P': return "abefg"; case 'S': return "acdfg"; case 'T': return "alm";
    case 'U': return "bcdef";
    default: return "";
    }
}

void cell(ImDrawList& list, ImVec2 origin, float scale, char value, ImU32 colour)
{
    auto point = [&](float x, float y) {
        return ImVec2(origin.x + (x + (18-y)*0.12f)*scale, origin.y + y*scale);
    };
    for (const char* s = segments(value); *s; ++s) {
        const auto& line = strokes[*s-'a'];
        list.AddLine(point(line.x1,line.y1), point(line.x2,line.y2), colour, 1.65f*scale);
    }
}
}

void SamsungFrontPanel::Draw(unsigned width, unsigned height) const
{
    const auto& options = samsungPanelOptions;
    const float scale = std::min(width/640.f, height/480.f) * options.size/100.f;
    constexpr float panelWidth = 264, panelHeight = 42;
    const float margin = std::max(3.f, height/80.f);
    const float x = options.right ? width-margin-panelWidth*scale : margin;
    const float y = options.bottom ? height-margin-panelHeight*scale : margin;
    auto point = [&](float px, float py) { return ImVec2(x+px*scale,y+py*scale); };
    auto& draw = *ImGui::GetBackgroundDrawList();
    draw.AddRectFilled(point(0,0),point(panelWidth,panelHeight),
                       IM_COL32(4,13,22,255*options.background/100),3*scale);
    const SamsungFrontPanelView view = View();
    if (view.standby) {
        const ImU32 red = IM_COL32(255,48,32,255);
        draw.AddCircleFilled(point(12,21),4*scale,red);
        draw.AddText(ImGui::GetFont(),11*scale,point(21,15),red,"STANDBY");
    }
    if (!view.shown) return;
    const ImU32 lit = view.dim ? IM_COL32(71,184,218,255) : IM_COL32(101,221,249,255);
    auto label = [&](float px,float py,const char* text) {
        draw.AddText(ImGui::GetFont(),11*scale,point(px,py),lit,text);
    };

    if (*view.disc) label(4,2,view.disc);
    if (view.angle) label(4,13,"ANGLE");
    if (view.threeD) label(4,24,"3D");
    if (*view.repeat) label(127,2,view.repeat);
    if (view.lpcm) label(194,2,"LPCM");
    if (view.dolby) label(225,2,"DOLBY");
    if (view.dts) label(225,12,"DTS");
    if (view.mp3) label(225,22,"MP3");
    if (view.mpeg) label(225,31,"MPEG");
    if (view.title) label(41,2,"TITLE");
    if (view.chapter) label(80,2,"CHP");
    if (view.track) label(80,2,"TRK");

    const char* text = view.text;
    for (unsigned i=0;text[i];++i) {
        const float gap = (i>=2?4.f:0.f)+(i>=4?6.f:0.f)+(i>=5?3.f:0.f)+(i>=7?3.f:0.f);
        cell(draw,point(40+i*18+gap,16),scale,text[i],lit);
    }
    if (view.clock) {
        for (float px : {140.f,179.f}) {
            draw.AddCircleFilled(point(px,22),scale,lit);
            draw.AddCircleFilled(point(px,29),scale,lit);
        }
    }
    if (view.symbol == SamsungFrontPanelView::Symbol::Pause) {
        draw.AddRectFilled(point(22,29),point(24,36),lit);
        draw.AddRectFilled(point(26,29),point(28,36),lit);
    } else if (view.symbol != SamsungFrontPanelView::Symbol::None) {
        const bool reverse = view.symbol == SamsungFrontPanelView::Symbol::Reverse;
        draw.AddTriangleFilled(point(reverse?29:22,28),point(reverse?29:22,36),
                               point(reverse?21:30,32),lit);
    }
}
