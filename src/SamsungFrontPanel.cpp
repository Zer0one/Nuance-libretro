#include "SamsungFrontPanel.h"
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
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

void SamsungFrontPanel::Receive(unsigned command, const uint8_t* bytes, unsigned length)
{
    if (length == 4 && command >= 0x0c && command <= 0x0e) {
        std::copy_n(bytes, numbers.size(), numbers.begin());
    } else if (length == 1) {
        switch (command) {
        case 0x00: state = bytes[0]; initialized = true; break;
        case 0x02: medium = bytes[0]; break;
        case 0x03: indicators = bytes[0]; break;
        case 0x04: repeat = bytes[0]; break;
        case 0x06: special = bytes[0]; break;
        case 0x07: speed = bytes[0]; break;
        case 0x08: intensity = bytes[0]; break;
        }
    }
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
    if (!initialized || state == 0 || state == 10 || state == 11) return;
    const ImU32 lit = intensity ? IM_COL32(71,184,218,255) : IM_COL32(101,221,249,255);
    auto label = [&](float px,float py,const char* text) {
        draw.AddText(ImGui::GetFont(),11*scale,point(px,py),lit,text);
    };

    const bool playing = state == 4 || state == 5;
    const bool dvd = medium == 1;
    const bool music = medium == 2 || medium == 3 || medium == 4 || medium == 5;
    const char* disc[] = {"","DVD","VCD","VCD","CD","SVCD"};
    if (medium < 6) label(4,2,disc[medium]);
    if (indicators & 0x20) label(4,13,"ANGLE");
    if (indicators & 0x40) label(4,24,"3D");
    if (repeat) label(127,2,repeat>=4?"A-B":"REPEAT");
    if (indicators & 4) label(194,2,"LPCM");
    if (indicators & 2) label(225,2,"DOLBY");
    if (indicators & 8) label(225,12,"DTS");
    if (indicators & 0x80) label(225,22,"MP3");
    if (indicators & 0x10) label(225,31,"MPEG");

    char text[10]{};
    bool clock = false;
    if (playing && (special & 0x20) && !(numbers[0] & 1)) {
        std::snprintf(text,sizeof(text),"  HDCD");
    } else if (playing) {
        unsigned minutes=numbers[1], seconds=numbers[0];
        char prefix[5]="    ";
        if (dvd) {
            label(41,2,"TITLE"); label(80,2,"CHP");
            std::snprintf(prefix,sizeof(prefix),"%02u%02u",numbers[3]%100u,numbers[2]%100u);
        } else if (music) {
            label(80,2,"TRK");
            // On CD-DA the firmware sends index in byte 2 and track in byte 3.
            const unsigned track = medium == 4 ? numbers[3] : numbers[2];
            std::snprintf(prefix,sizeof(prefix),"  %02u",track%100u);
        }
        std::snprintf(text,sizeof(text),"%s%u%02u%02u",prefix,minutes/60,minutes%60,seconds%60);
        clock = true;
    } else {
        const char* message = nullptr;
        switch (state) {
        case 1: message="CLOSE"; break;
        case 2: message="OPEN"; break;
        case 3: message="STOP"; break;
        case 6: message="MENU"; break;
        case 7: message="LOAD"; break;
        case 8: message="SETUP"; break;
        }
        if (message) std::snprintf(text,sizeof(text),"  %s",message);
    }
    for (unsigned i=0;text[i];++i) {
        const float gap = (i>=2?4.f:0.f)+(i>=4?6.f:0.f)+(i>=5?3.f:0.f)+(i>=7?3.f:0.f);
        cell(draw,point(40+i*18+gap,16),scale,text[i],lit);
    }
    if (clock) {
        for (float px : {140.f,179.f}) {
            draw.AddCircleFilled(point(px,22),scale,lit);
            draw.AddCircleFilled(point(px,29),scale,lit);
        }
    }
    if (state==5) {
        draw.AddRectFilled(point(22,29),point(24,36),lit);
        draw.AddRectFilled(point(26,29),point(28,36),lit);
    } else if (state==4) {
        const bool reverse = speed & 0x80;
        draw.AddTriangleFilled(point(reverse?29:22,28),point(reverse?29:22,36),
                               point(reverse?21:30,32),lit);
    }
}
