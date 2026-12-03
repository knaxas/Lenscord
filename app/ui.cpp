#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstdio>
#include <nlohmann/json.hpp>

#include "app.h"
#include "qrcodegen.hpp"
#include "version.h"

namespace lenscord {
namespace {

ImVec4 Hex(uint32_t rgb, float a = 1.0f) {
    return ImVec4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, a);
}

const ImVec4 kBg = Hex(0x0D0F13);
const ImVec4 kPanel = Hex(0x15181E);
const ImVec4 kPanelHi = Hex(0x1C2028);
const ImVec4 kBorder = Hex(0x252A34);
const ImVec4 kText = Hex(0xE8EBF1);
const ImVec4 kMuted = Hex(0x8A93A6);
const ImVec4 kAccent = Hex(0x4D8DFF);
const ImVec4 kGreen = Hex(0x3DD68C);
const ImVec4 kOrange = Hex(0xF5A524);
const ImVec4 kRed = Hex(0xF06A6A);

ImU32 U32(const ImVec4& c) { return ImGui::GetColorU32(c); }

ImVec4 StateColor(DeviceState s) {
    switch (s) {
        case DeviceState::Streaming: return kGreen;
        case DeviceState::Ready: return kAccent;
        case DeviceState::NeedsApp:
        case DeviceState::Unauthorized: return kOrange;
        default: return kMuted;
    }
}

std::string ResolutionLabel(int w, int h) {
    char buf[64];
    const char* tag = "";
    const int longSide = std::max(w, h), shortSide = std::min(w, h);
    if (longSide >= 7680) tag = "8K";
    else if (longSide >= 3840) tag = "4K";
    else if (shortSide >= 1440) tag = "1440p";
    else if (shortSide >= 1080) tag = "1080p";
    else if (shortSide >= 720) tag = "720p";
    else if (shortSide >= 480) tag = "SD";
    std::snprintf(buf, sizeof(buf), "%d × %d", w, h);
    std::string s = buf;
    if (*tag) s += std::string("   ") + tag;
    if (w * 3 == h * 4) s += "  (4:3)";
    else if (w * 9 != h * 16 && w * 16 != h * 9) {
        std::snprintf(buf, sizeof(buf), "  (%.2f:1)", static_cast<double>(w) / h);
        s += buf;
    }
    return s;
}

void SectionTitle(ImFont* font, const char* title) {
    ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y * 0.5f));
    ImGui::PushFont(font);
    ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

void Dot(const ImVec4& color, float radius) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetTextLineHeight();
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + radius, p.y + h * 0.5f), radius, U32(color), 16);
    ImGui::Dummy(ImVec2(radius * 2, h));
    ImGui::SameLine();
}

void HelpTooltip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 22);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

bool Segmented(const char* id, const std::vector<std::string>& labels, int& index, const std::vector<bool>& enabled = {}) {
    bool changed = false;
    ImGui::PushID(id);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float spacing = ImGui::GetStyle().ItemSpacing.x * 0.5f;
    float lineX = 0;
    for (int i = 0; i < static_cast<int>(labels.size()); ++i) {
        const bool sel = i == index;
        const bool en = enabled.empty() || enabled[i];
        const float w = std::max(ImGui::CalcTextSize(labels[i].c_str()).x + ImGui::GetStyle().FramePadding.x * 2.6f,
                                 ImGui::GetFontSize() * 3.2f);
        if (i > 0) {
            if (lineX + spacing + w <= avail) {
                ImGui::SameLine(0, spacing);
                lineX += spacing;
            } else {
                lineX = 0;
            }
        }
        lineX += w;
        ImGui::PushStyleColor(ImGuiCol_Button, sel ? kAccent : kPanelHi);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sel ? kAccent : Hex(0x262B35));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, sel ? kAccent : Hex(0x2C3240));
        ImGui::PushStyleColor(ImGuiCol_Text, sel ? Hex(0xFFFFFF) : kText);
        ImGui::BeginDisabled(!en);
        ImGui::PushID(i);
        if (ImGui::Button(labels[i].c_str(), ImVec2(w, 0)) && !sel) {
            index = i;
            changed = true;
        }
        ImGui::PopID();
        ImGui::EndDisabled();
        ImGui::PopStyleColor(4);
    }
    ImGui::PopID();
    return changed;
}

bool SmallCheckbox(const char* label, bool* v) {
    const float p = ImGui::GetFontSize() * 0.2f;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(p, p));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, ImGui::GetFontSize() * 0.3f);
    const bool r = ImGui::Checkbox(label, v);
    ImGui::PopStyleVar(2);
    return r;
}

bool PrimaryButton(const char* label, const ImVec4& color, float width) {
    ImGui::PushStyleColor(ImGuiCol_Button, color);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(color.x * 1.12f, color.y * 1.12f, color.z * 1.12f, 1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(color.x * 0.9f, color.y * 0.9f, color.z * 0.9f, 1));
    ImGui::PushStyleColor(ImGuiCol_Text, Hex(0xFFFFFF));
    const bool r = ImGui::Button(label, ImVec2(width, ImGui::GetFrameHeight() * 1.35f));
    ImGui::PopStyleColor(4);
    return r;
}

void DrawQr(const std::string& text, float maxSize) {
    static std::string cachedText;
    static std::vector<uint8_t> modules;
    static int count = 0;
    if (text != cachedText) {
        cachedText = text;
        modules.clear();
        count = 0;
        try {
            const auto qr = qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
            count = qr.getSize();
            modules.resize(static_cast<size_t>(count) * count);
            for (int y = 0; y < count; ++y)
                for (int x = 0; x < count; ++x) modules[static_cast<size_t>(y) * count + x] = qr.getModule(x, y) ? 1 : 0;
        } catch (...) {
            count = 0;
        }
    }
    if (count == 0) return;
    const int quiet = 2;
    const float cell = std::max(1.0f, std::floor(maxSize / (count + quiet * 2)));
    const float total = cell * (count + quiet * 2);
    const float avail = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (avail - total) * 0.5f));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + total, p.y + total), IM_COL32(255, 255, 255, 255), cell * 1.5f);
    for (int y = 0; y < count; ++y)
        for (int x = 0; x < count; ++x)
            if (modules[static_cast<size_t>(y) * count + x]) {
                const ImVec2 a(p.x + (x + quiet) * cell, p.y + (y + quiet) * cell);
                dl->AddRectFilled(a, ImVec2(a.x + cell, a.y + cell), IM_COL32(0, 0, 0, 255));
            }
    ImGui::Dummy(ImVec2(total, total));
}

bool BeginPanel(const char* id, ImVec2 size, bool scroll = false) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, kPanel);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ImGui::GetFontSize(), ImGui::GetFontSize()));
    const bool open = ImGui::BeginChild(id, size, ImGuiChildFlags_AlwaysUseWindowPadding,
                                        scroll ? 0 : (ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    return open;
}

}

void App::LoadFonts(float dpiScale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    static const ImWchar ranges[] = {0x0020, 0x00FF, 0x2013, 0x2014, 0x2018, 0x201E, 0x2022, 0x2022, 0x2026, 0x2026, 0};
    ImFontConfig cfg;
    cfg.OversampleH = 3;
    cfg.OversampleV = 2;
    const char* regular = "C:\\Windows\\Fonts\\segoeui.ttf";
    const char* semibold = "C:\\Windows\\Fonts\\seguisb.ttf";
    auto load = [&](const char* path, float size) -> ImFont* {
        if (FILE* f = nullptr; fopen_s(&f, path, "rb") == 0 && f) {
            fclose(f);
            return io.Fonts->AddFontFromFileTTF(path, size * dpiScale, &cfg, ranges);
        }
        ImFontConfig def;
        def.SizePixels = size * dpiScale;
        return io.Fonts->AddFontDefault(&def);
    };
    fontRegular_ = load(regular, 17.0f);
    fontBold_ = load(semibold, 17.0f);
    fontSmall_ = load(semibold, 13.0f);
    fontTitle_ = load(semibold, 22.0f);
    io.FontDefault = fontRegular_;
}

void App::ApplyTheme() {
    static bool applied = false;
    if (applied) return;
    applied = true;
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0;
    s.ChildRounding = 12;
    s.FrameRounding = 8;
    s.PopupRounding = 10;
    s.GrabRounding = 8;
    s.ScrollbarRounding = 8;
    s.TabRounding = 8;
    s.WindowBorderSize = 0;
    s.ChildBorderSize = 0;
    s.PopupBorderSize = 1;
    s.FrameBorderSize = 0;
    s.WindowPadding = ImVec2(16, 16);
    s.FramePadding = ImVec2(12, 8);
    s.ItemSpacing = ImVec2(10, 10);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.ScrollbarSize = 10;
    s.GrabMinSize = 14;
    s.ScaleAllSizes(dpi_);

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = kText;
    c[ImGuiCol_TextDisabled] = Hex(0x5C6474);
    c[ImGuiCol_WindowBg] = kBg;
    c[ImGuiCol_ChildBg] = kPanel;
    c[ImGuiCol_PopupBg] = Hex(0x1A1E26);
    c[ImGuiCol_Border] = kBorder;
    c[ImGuiCol_FrameBg] = kPanelHi;
    c[ImGuiCol_FrameBgHovered] = Hex(0x232833);
    c[ImGuiCol_FrameBgActive] = Hex(0x2A303C);
    c[ImGuiCol_Button] = kPanelHi;
    c[ImGuiCol_ButtonHovered] = Hex(0x262B35);
    c[ImGuiCol_ButtonActive] = Hex(0x2C3240);
    c[ImGuiCol_Header] = Hex(0x232833);
    c[ImGuiCol_HeaderHovered] = Hex(0x2A303C);
    c[ImGuiCol_HeaderActive] = Hex(0x303746);
    c[ImGuiCol_CheckMark] = kAccent;
    c[ImGuiCol_SliderGrab] = kAccent;
    c[ImGuiCol_SliderGrabActive] = Hex(0x6FA3FF);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = Hex(0x2A303C);
    c[ImGuiCol_ScrollbarGrabHovered] = Hex(0x343B4A);
    c[ImGuiCol_ScrollbarGrabActive] = Hex(0x3E4657);
    c[ImGuiCol_Separator] = kBorder;
    c[ImGuiCol_NavHighlight] = kAccent;
}

void App::DrawUI() {
    ApplyTheme();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();

    const float pad = 16 * dpi_;
    const float headerH = 64 * dpi_;
    const float statusH = 36 * dpi_;
    const float leftW = 280 * dpi_;
    const float rightW = 360 * dpi_;
    const ImVec2 size = vp->WorkSize;
    const float bodyH = std::max(100.0f, size.y - headerH - statusH - pad);

    ImGui::SetCursorPos(ImVec2(pad, 0));
    DrawHeader();

    ImGui::SetCursorPos(ImVec2(pad, headerH));
    if (page_ == Page::Plugins) {
        if (BeginPanel("##plugins", ImVec2(leftW, bodyH), true)) DrawPluginList();
    } else if (BeginPanel("##devices", ImVec2(leftW, bodyH), true)) {
        DrawDeviceList();
    }
    ImGui::EndChild();

    const float centerW = std::max(100.0f, size.x - leftW - rightW - pad * 4);
    ImGui::SetCursorPos(ImVec2(pad * 2 + leftW, headerH));
    DrawPreview();
    (void)centerW;

    ImGui::SetCursorPos(ImVec2(size.x - rightW - pad, headerH));
    if (page_ == Page::Plugins) {
        if (BeginPanel("##pluginsettings", ImVec2(rightW, bodyH), true)) DrawPluginSettings();
    } else if (BeginPanel("##settings", ImVec2(rightW, bodyH), true)) {
        DrawSettings();
    }
    ImGui::EndChild();

    ImGui::SetCursorPos(ImVec2(pad, size.y - statusH));
    DrawStatusBar();
    ImGui::End();
}

void App::DrawHeader() {
    const float headerH = 64 * dpi_;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float logo = 30 * dpi_;
    const ImVec2 lp(start.x, start.y + (headerH - logo) * 0.5f);
    dl->AddRectFilled(lp, ImVec2(lp.x + logo, lp.y + logo), U32(kAccent), 8 * dpi_);
    const ImVec2 lc(lp.x + logo * 0.5f, lp.y + logo * 0.5f);
    dl->AddCircleFilled(lc, logo * 0.28f, U32(Hex(0xFFFFFF)), 24);
    dl->AddCircleFilled(lc, logo * 0.15f, U32(kAccent), 24);

    ImGui::PushFont(fontTitle_);
    const float titleH = ImGui::GetTextLineHeight();
    ImGui::SetCursorScreenPos(ImVec2(lp.x + logo + 12 * dpi_, start.y + (headerH - titleH) * 0.5f));
    ImGui::TextUnformatted("Lenscord");
    ImGui::PopFont();
    ImGui::SameLine(0, 36 * dpi_);
    DrawTabs(start.y, headerH);

    std::string text;
    ImVec4 color;
    if (!vcamSupported_) {
        text = "Windows 11 erforderlich";
        color = kRed;
    } else if (!driverInstalled_) {
        text = driverOutdated_ ? "Kameratreiber veraltet" : "Kameratreiber nicht installiert";
        color = kOrange;
    } else if (!vcam_.Registered()) {
        text = vcam_.Error().empty() ? "Virtuelle Kamera startet..." : vcam_.Error();
        color = kOrange;
    } else if (consumer_.active) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Kamera in Verwendung  ·  %d × %d @ %d fps", consumer_.width, consumer_.height,
                      consumer_.fps);
        text = buf;
        color = kGreen;
    } else {
        text = "„Lenscord Kamera“ bereit";
        color = kAccent;
    }
    ImGui::PushFont(fontBold_);
    const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
    const float pillH = ts.y + 12 * dpi_;
    const float pillW = ts.x + 40 * dpi_;
    const float right = ImGui::GetMainViewport()->WorkPos.x + ImGui::GetMainViewport()->WorkSize.x - 16 * dpi_;
    const ImVec2 pp(right - pillW, start.y + (headerH - pillH) * 0.5f);
    dl->AddRectFilled(pp, ImVec2(pp.x + pillW, pp.y + pillH), U32(ImVec4(color.x, color.y, color.z, 0.14f)), pillH * 0.5f);
    dl->AddCircleFilled(ImVec2(pp.x + 16 * dpi_, pp.y + pillH * 0.5f), 4.5f * dpi_, U32(color), 16);
    dl->AddText(ImVec2(pp.x + 28 * dpi_, pp.y + 6 * dpi_), U32(color), text.c_str());
    ImGui::PopFont();

    ImGui::SetCursorScreenPos(ImVec2(start.x, start.y + headerH));
}

void App::DrawDeviceList() {
    SectionTitle(fontSmall_, "GERÄTE");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string active = ActiveKey();
    bool anySource = false;
    for (const auto& p : pluginSnapshot_) anySource |= p.source && p.active;

    if (snapshot_.empty() && !anySource) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kMuted, "Noch kein Gerät gefunden.");
        ImGui::Spacing();
        ImGui::TextUnformatted("1.  iPhone, iPad oder Android-Gerät per USB anschließen");
        ImGui::TextUnformatted("2.  Die Lenscord-App auf dem Gerät öffnen");
        ImGui::TextUnformatted("3.  iOS: „Diesem Computer vertrauen“ bestätigen\n     Android: USB-Debugging erlauben");
        ImGui::PopTextWrapPos();
    }

    for (const auto& dev : snapshot_) {
        ImGui::PushID(dev.key.c_str());
        const bool sel = dev.key == selected_;
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = 66 * dpi_;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::InvisibleButton("##card", ImVec2(w, h))) selected_ = dev.key;
        const bool hovered = ImGui::IsItemHovered();
        const float r = 10 * dpi_;
        if (sel) {
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(kPanelHi), r);
            dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.55f)), r, 0, 1.5f * dpi_);
        } else if (hovered) {
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(Hex(0x1A1D24)), r);
        }

        const float gx = p.x + 14 * dpi_, gy = p.y + 15 * dpi_;
        const bool tablet = dev.name.find("iPad") != std::string::npos || dev.model.find("iPad") != std::string::npos;
        const float gw = (tablet ? 26 : 20) * dpi_, gh = 36 * dpi_;
        dl->AddRect(ImVec2(gx, gy), ImVec2(gx + gw, gy + gh), U32(sel ? kText : kMuted), 5 * dpi_, 0, 1.6f * dpi_);
        dl->AddLine(ImVec2(gx + gw * 0.35f, gy + gh - 5 * dpi_), ImVec2(gx + gw * 0.65f, gy + gh - 5 * dpi_),
                    U32(sel ? kText : kMuted), 1.6f * dpi_);
        const ImVec4 sc = StateColor(dev.state);
        dl->AddCircleFilled(ImVec2(gx + gw, gy + 1 * dpi_), 5 * dpi_, U32(kPanel), 16);
        dl->AddCircleFilled(ImVec2(gx + gw, gy + 1 * dpi_), 3.8f * dpi_, U32(sc), 16);

        const float tx = gx + gw + 16 * dpi_;
        ImGui::PushFont(fontBold_);
        std::string name = dev.name;
        const float maxW = p.x + w - tx - 8 * dpi_;
        while (name.size() > 3 && ImGui::CalcTextSize(name.c_str()).x > maxW) name = name.substr(0, name.size() - 4) + "...";
        dl->AddText(ImVec2(tx, p.y + 12 * dpi_), U32(kText), name.c_str());
        ImGui::PopFont();

        std::string sub = dev.platform == "ios" ? "iOS · USB" : "Android · USB";
        if (dev.state == DeviceState::Streaming && dev.key == active) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%dp%d · %s", std::min(dev.streamWidth, dev.streamHeight), dev.streamFps,
                          dev.streamCodec == "hevc" ? "HEVC" : "H.264");
            sub = buf;
        } else if (dev.state != DeviceState::Ready) {
            sub = StateText(dev.state);
        }
        ImGui::PushFont(fontSmall_);
        std::string subFit = sub;
        while (subFit.size() > 3 && ImGui::CalcTextSize(subFit.c_str()).x > maxW)
            subFit = subFit.substr(0, subFit.size() - 4) + "...";
        dl->AddText(ImVec2(tx, p.y + 38 * dpi_), U32(dev.state == DeviceState::Streaming ? kGreen : kMuted), subFit.c_str());
        ImGui::PopFont();
        if (hovered && subFit != sub) ImGui::SetTooltip("%s", sub.c_str());
        ImGui::PopID();
    }
    for (const auto& p : pluginSnapshot_)
        if (p.source && p.active) DrawPluginCard(p, active);

    const float lineH = ImGui::GetTextLineHeightWithSpacing();
    const float bottom = ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y - lineH * 3.2f;
    if (ImGui::GetCursorPosY() < bottom) ImGui::SetCursorPosY(bottom);
    ImGui::Separator();
    ImGui::PushFont(fontSmall_);
    Dot(devices_.UsbmuxAvailable() ? kGreen : kRed, 3.5f * dpi_);
    ImGui::TextColored(kMuted, devices_.UsbmuxAvailable() ? "Apple-Gerätedienst aktiv" : "Apple-Gerätedienst fehlt (App „Apple Devices“)");
    Dot(devices_.AdbAvailable() ? kGreen : kMuted, 3.5f * dpi_);
    ImGui::TextColored(kMuted, devices_.AdbAvailable() ? "Android (adb) aktiv" : "adb nicht gefunden (Android Platform-Tools)");
    ImGui::PopFont();
}

void App::DrawPluginCard(const PluginView& pv, const std::string& active) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const std::string key = "plugin:" + pv.id;
    ImGui::PushID(key.c_str());
    const bool sel = key == selected_;
    const bool live = pv.sourceState == 2;
    const bool streaming = live && (key == active || (active.empty() && stats_.source == pv.name));
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = 66 * dpi_;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##card", ImVec2(w, h))) selected_ = key;
    const bool hovered = ImGui::IsItemHovered();
    const float r = 10 * dpi_;
    if (sel) {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(kPanelHi), r);
        dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.55f)), r, 0, 1.5f * dpi_);
    } else if (hovered) {
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(Hex(0x1A1D24)), r);
    }

    const float gx = p.x + 14 * dpi_, gy = p.y + 15 * dpi_;
    const float gw = 20 * dpi_, gh = 36 * dpi_;
    const ImU32 ink = U32(sel ? kText : kMuted);
    dl->AddRect(ImVec2(gx, gy), ImVec2(gx + gw, gy + gh), ink, 5 * dpi_, 0, 1.6f * dpi_);
    const ImVec2 wc(gx + gw * 0.5f, gy + gh * 0.62f);
    dl->AddCircleFilled(wc, 1.8f * dpi_, ink, 8);
    dl->PathArcTo(wc, 5 * dpi_, -2.36f, -0.79f, 8);
    dl->PathStroke(ink, 0, 1.4f * dpi_);
    dl->PathArcTo(wc, 9 * dpi_, -2.36f, -0.79f, 10);
    dl->PathStroke(ink, 0, 1.4f * dpi_);
    const ImVec4 sc = streaming ? kGreen : live ? kAccent : kMuted;
    dl->AddCircleFilled(ImVec2(gx + gw, gy + 1 * dpi_), 5 * dpi_, U32(kPanel), 16);
    dl->AddCircleFilled(ImVec2(gx + gw, gy + 1 * dpi_), 3.8f * dpi_, U32(sc), 16);

    const float tx = gx + gw + 16 * dpi_;
    const float maxW = p.x + w - tx - 8 * dpi_;
    ImGui::PushFont(fontBold_);
    std::string name = pv.name;
    while (name.size() > 3 && ImGui::CalcTextSize(name.c_str()).x > maxW) name = name.substr(0, name.size() - 4) + "...";
    dl->AddText(ImVec2(tx, p.y + 12 * dpi_), U32(kText), name.c_str());
    ImGui::PopFont();

    std::string sub = streaming ? "Überträgt · WLAN" : live ? "Verbunden · WLAN" : "Wartet auf Verbindung";
    if (!pv.error.empty()) sub = pv.error;
    ImGui::PushFont(fontSmall_);
    std::string subFit = sub;
    while (subFit.size() > 3 && ImGui::CalcTextSize(subFit.c_str()).x > maxW) subFit = subFit.substr(0, subFit.size() - 4) + "...";
    dl->AddText(ImVec2(tx, p.y + 38 * dpi_), U32(streaming ? kGreen : kMuted), subFit.c_str());
    ImGui::PopFont();
    if (hovered && subFit != sub) ImGui::SetTooltip("%s", sub.c_str());
    ImGui::PopID();
}

void App::DrawLink(const std::string& label, const std::string& link) {
    const float fullW = ImGui::GetContentRegionAvail().x;
    if (!label.empty()) ImGui::TextUnformatted(label.c_str());
    if (link.empty()) {
        ImGui::PushFont(fontSmall_);
        ImGui::TextColored(kMuted, "Wird vorbereitet ...");
        ImGui::PopFont();
        return;
    }
    ImGui::Spacing();
    DrawQr(link, std::min(fullW, 210 * dpi_));
    ImGui::Spacing();
    ImGui::PushFont(fontBold_);
    const float tw = ImGui::CalcTextSize(link.c_str()).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, (fullW - tw) * 0.5f));
    ImGui::TextColored(kAccent, "%s", link.c_str());
    ImGui::PopFont();
    if (ImGui::Button("Link kopieren", ImVec2(fullW, 0))) ImGui::SetClipboardText(link.c_str());
    ImGui::PushFont(fontSmall_);
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted, "Mit der Handykamera scannen. Handy und PC müssen im gleichen WLAN sein.");
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
}

void App::DrawSourcePluginSettings(const PluginView& p) {
    const std::string key = "plugin:" + p.id;
    const std::string active = ActiveKey();
    const float fullW = ImGui::GetContentRegionAvail().x;
    SectionTitle(fontSmall_, "QUELLE");
    ImGui::PushFont(fontTitle_);
    ImGui::TextUnformatted(p.name.c_str());
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0);
    if (!p.error.empty()) {
        Dot(kRed, 4 * dpi_);
        ImGui::TextColored(kRed, "%s", p.error.c_str());
    } else {
        Dot(p.sourceState == 2 ? kGreen : kMuted, 4 * dpi_);
        ImGui::TextUnformatted(p.sourceState == 2 ? "Handy verbunden" : "Noch kein Handy verbunden");
    }
    ImGui::PopTextWrapPos();

    for (const auto& prm : p.params)
        if (prm.type == LC_PARAM_LINK && p.sourceState != 2) {
            ImGui::Spacing();
            DrawLink("", prm.text);
        }

    ImGui::Spacing();
    if (active == key) {
        if (PrimaryButton("Übertragung stoppen", Hex(0x3A2228), fullW)) StopStreaming();
    } else {
        if (PrimaryButton("Als Kamera verwenden", kAccent, fullW)) StartPluginSource(key);
        if (const DeviceInfo* usb = FindDevice(active)) {
            ImGui::PushFont(fontSmall_);
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(kMuted, "Die Übertragung von „%s“ wird dabei beendet.", usb->name.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
        }
    }
    if (ImGui::Button("Plugin-Einstellungen", ImVec2(fullW, 0))) {
        page_ = Page::Plugins;
        selectedPlugin_ = p.id;
    }
}

void App::DrawPreview() {
    const float pad = 16 * dpi_;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float w = std::max(100.0f, vp->WorkSize.x - (280 + 360) * dpi_ - pad * 4);
    const float h = std::max(100.0f, vp->WorkSize.y - (64 + 36) * dpi_ - pad);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + w, origin.y + h), U32(Hex(0x08090C)), 12 * dpi_);

    const std::string active = ActiveKey();
    const DeviceInfo* activeDev = FindDevice(active);
    const bool fresh = preview_.HasFrame() &&
                       std::chrono::steady_clock::now() - lastFrameTime_ < std::chrono::seconds(2);
    if (fresh) {
        const float fw = static_cast<float>(preview_.FrameWidth()), fh = static_cast<float>(preview_.FrameHeight());
        const float scale = std::min((w - 2) / fw, (h - 2) / fh);
        const float iw = std::floor(fw * scale), ih = std::floor(fh * scale);
        if (ID3D11ShaderResourceView* srv = preview_.Render(static_cast<int>(iw), static_cast<int>(ih), settings_.mirror)) {
            const ImVec2 ip(std::floor(origin.x + (w - iw) * 0.5f), std::floor(origin.y + (h - ih) * 0.5f));
            dl->AddImageRounded(reinterpret_cast<ImTextureID>(srv), ip, ImVec2(ip.x + iw, ip.y + ih), ImVec2(0, 0),
                                ImVec2(1, 1), IM_COL32_WHITE, 10 * dpi_);
            const bool usb = activeDev && activeDev->state == DeviceState::Streaming && activeDev->streamWidth > 0;
            if (usb || !stats_.source.empty()) {
                char buf[128];
                if (usb)
                    std::snprintf(buf, sizeof(buf), "%d × %d  ·  %d fps  ·  %s", activeDev->streamWidth,
                                  activeDev->streamHeight, activeDev->streamFps,
                                  activeDev->streamCodec == "hevc" ? "HEVC" : "H.264");
                else
                    std::snprintf(buf, sizeof(buf), "%s  ·  %d × %d  ·  %.0f fps", stats_.source.c_str(), preview_.FrameWidth(),
                                  preview_.FrameHeight(), stats_.outputFps);
                ImGui::PushFont(fontSmall_);
                const ImVec2 ts = ImGui::CalcTextSize(buf);
                const ImVec2 cp(ip.x + 12 * dpi_, ip.y + 12 * dpi_);
                dl->AddRectFilled(cp, ImVec2(cp.x + ts.x + 20 * dpi_, cp.y + ts.y + 10 * dpi_), IM_COL32(0, 0, 0, 150),
                                  8 * dpi_);
                dl->AddText(ImVec2(cp.x + 10 * dpi_, cp.y + 5 * dpi_), IM_COL32(255, 255, 255, 230), buf);
                ImGui::PopFont();
            }
        }
    } else {
        const char* title = "Kein Signal";
        std::string hint;
        const DeviceInfo* sel = FindDevice(selected_);
        const PluginView* activeSource = FindSourcePlugin(active);
        const PluginView* selSource = FindSourcePlugin(selected_);
        if (activeSource) {
            title = "Warte auf Bild...";
            hint = "Scanne rechts den QR-Code mit dem Handy und tippe dort auf „Kamera starten“.";
        } else if (selSource) {
            hint = "Klicke rechts auf „Als Kamera verwenden“.";
        } else if (snapshot_.empty()) {
            hint = "Schließe dein iPhone, iPad oder Android-Gerät per USB an.";
        } else if (sel && sel->state == DeviceState::NeedsApp) {
            hint = "Öffne die Lenscord-App auf „" + sel->name + "“.";
        } else if (sel && sel->state == DeviceState::Unauthorized) {
            hint = "Erlaube USB-Debugging auf dem Android-Gerät.";
        } else if (activeDev && (activeDev->state == DeviceState::Streaming || active == selected_)) {
            title = "Warte auf Bild...";
            hint = activeDev->message.empty() ? "Das Gerät startet die Kamera." : activeDev->message;
        } else if (sel && sel->state == DeviceState::Ready) {
            hint = "Klicke rechts auf „Übertragung starten“.";
        } else {
            hint = "Verbinde...";
        }
        if (!stats_.error.empty()) hint = stats_.error;
        ImGui::PushFont(fontTitle_);
        ImVec2 ts = ImGui::CalcTextSize(title);
        const float cy = origin.y + h * 0.5f;
        dl->AddText(ImVec2(origin.x + (w - ts.x) * 0.5f, cy - ts.y - 4 * dpi_), U32(kText), title);
        ImGui::PopFont();
        ts = ImGui::CalcTextSize(hint.c_str());
        dl->AddText(ImVec2(origin.x + (w - ts.x) * 0.5f, cy + 6 * dpi_), U32(kMuted), hint.c_str());
    }
    ImGui::Dummy(ImVec2(w, h));
}

void App::DrawSettings() {
    const DeviceInfo* dev = FindDevice(selected_);
    if (const PluginView* src = FindSourcePlugin(selected_)) {
        DrawSourcePluginSettings(*src);
    } else if (dev && (dev->state == DeviceState::Ready || dev->state == DeviceState::Streaming) && !dev->cameras.empty()) {
        DrawStreamSettings(*dev);
    } else {
        SectionTitle(fontSmall_, "ÜBERTRAGUNG");
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kMuted, dev ? StateText(dev->state) : "Kein Gerät ausgewählt.");
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    ImGui::Separator();
    DrawVirtualCameraSettings();
}

void App::DrawStreamSettings(const DeviceInfo& dev) {
    DeviceSettings& ds = settings_.devices[dev.key];
    ResolveConfig(dev, ds);
    bool changed = false;
    const float fullW = ImGui::GetContentRegionAvail().x;

    const CameraInfo* cam = &dev.cameras.front();
    for (const auto& c : dev.cameras)
        if (c.id == ds.cameraId) cam = &c;

    SectionTitle(fontSmall_, "KAMERA");
    ImGui::SetNextItemWidth(fullW);
    if (ImGui::BeginCombo("##camera", cam->name.c_str())) {
        for (const auto& c : dev.cameras) {
            if (ImGui::Selectable(c.name.c_str(), c.id == cam->id) && c.id != cam->id) {
                ds.cameraId = c.id;
                ds.width = ds.height = 0;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    for (const auto& c : dev.cameras)
        if (c.id == ds.cameraId) cam = &c;

    const CameraMode* mode = &cam->modes.front();
    for (const auto& m : cam->modes)
        if (m.width == ds.width && m.height == ds.height) mode = &m;
    SectionTitle(fontSmall_, "AUFLÖSUNG");
    ImGui::SetNextItemWidth(fullW);
    if (ImGui::BeginCombo("##res", ResolutionLabel(mode->width, mode->height).c_str(), ImGuiComboFlags_HeightLarge)) {
        for (const auto& m : cam->modes) {
            char label[96];
            std::snprintf(label, sizeof(label), "%s      bis %d fps", ResolutionLabel(m.width, m.height).c_str(), m.MaxFps());
            if (ImGui::Selectable(label, &m == mode) && &m != mode) {
                ds.width = m.width;
                ds.height = m.height;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    SectionTitle(fontSmall_, "BILDRATE");
    {
        std::vector<std::string> labels;
        int index = 0;
        for (size_t i = 0; i < mode->fps.size(); ++i) {
            labels.push_back(std::to_string(mode->fps[i]) + (i == 0 ? " fps (max)" : " fps"));
            if (mode->fps[i] == ds.fps) index = static_cast<int>(i);
        }
        if (Segmented("fps", labels, index)) {
            ds.fps = mode->fps[index];
            changed = true;
        }
    }

    SectionTitle(fontSmall_, "CODEC");
    {
        const bool devHevc = std::find(dev.codecs.begin(), dev.codecs.end(), "hevc") != dev.codecs.end();
        int index = ds.codec == "hevc" ? 1 : 0;
        if (Segmented("codec", {"H.264", "HEVC (H.265)"}, index, {true, devHevc && hevcAvailable_})) {
            ds.codec = index == 1 ? "hevc" : "h264";
            changed = true;
        }
        if (!hevcAvailable_) {
            ImGui::PushFont(fontSmall_);
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(kMuted, "HEVC benötigt die „HEVC-Videoerweiterungen“ aus dem Microsoft Store.");
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
        }
    }

    SectionTitle(fontSmall_, "BITRATE");
    {
        char autoLabel[64];
        std::snprintf(autoLabel, sizeof(autoLabel), "Automatisch (%d Mbit/s)",
                      AutoBitrate(ds.width, ds.height, ds.fps, ds.codec) / 1'000'000);
        if (SmallCheckbox(autoLabel, &ds.autoBitrate)) {
            if (!ds.autoBitrate) ds.bitrateMbps = AutoBitrate(ds.width, ds.height, ds.fps, ds.codec) / 1'000'000;
            changed = true;
        }
        if (!ds.autoBitrate) {
            ImGui::SetNextItemWidth(fullW);
            ImGui::SliderInt("##bitrate", &ds.bitrateMbps, 2, 200, "%d Mbit/s", ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;
        }
    }

    ImGui::Spacing();
    if (ImGui::Button("Maximale Qualität", ImVec2(fullW, 0))) {
        const CameraMode* best = nullptr;
        for (const auto& m : cam->modes) {
            const long long score = 1LL * m.width * m.height * m.MaxFps();
            const long long bestScore = best ? 1LL * best->width * best->height * best->MaxFps() : -1;
            if (score > bestScore || (score == bestScore && 1LL * m.width * m.height > 1LL * best->width * best->height))
                best = &m;
        }
        if (best) {
            ds.width = best->width;
            ds.height = best->height;
            ds.fps = best->MaxFps();
            ds.autoBitrate = true;
            changed = true;
        }
    }
    HelpTooltip("Wählt die Kombination aus Auflösung und Bildrate mit den meisten Pixeln pro Sekunde, z. B. 4K mit 60 fps.");

    const std::string active = ActiveKey();
    const bool streamingThis = active == dev.key;
    ImGui::Spacing();
    if (streamingThis) {
        if (PrimaryButton("Übertragung stoppen", Hex(0x3A2228), fullW)) StopStreaming();
    } else if (PrimaryButton("Übertragung starten", kAccent, fullW)) {
        StartStreaming(dev.key);
    }

    if (controlsDevice_ != dev.key) {
        controlsDevice_ = dev.key;
        zoom_ = 1.0f;
        torch_ = false;
    }
    if (cam->maxZoom > 1.01 || cam->torch) {
        SectionTitle(fontSmall_, "STEUERUNG");
        if (cam->maxZoom > 1.01) {
            ImGui::SetNextItemWidth(fullW);
            const float maxZoom = static_cast<float>(std::min(cam->maxZoom, 15.0));
            if (ImGui::SliderFloat("##zoom", &zoom_, 1.0f, maxZoom, "Zoom %.1fx")) {
                devices_.SendControl(dev.key, nlohmann::json{{"zoom", zoom_}}.dump());
            }
        }
        if (cam->torch && SmallCheckbox("Taschenlampe", &torch_)) {
            devices_.SendControl(dev.key, nlohmann::json{{"torch", torch_}}.dump());
        }
    }

    if (changed) RestartIfActive(dev.key);
}

void App::DrawVirtualCameraSettings() {
    SectionTitle(fontSmall_, "VIRTUELLE KAMERA");
    const float fullW = ImGui::GetContentRegionAvail().x;
    ImGui::PushTextWrapPos(0);
    if (!vcamSupported_) {
        ImGui::TextColored(kRed, "Virtuelle Kameras benötigen Windows 11 (Build 22000 oder neuer).");
    } else if (!driverInstalled_) {
        ImGui::TextColored(kMuted, driverOutdated_
                                       ? "Der installierte Kameratreiber stammt von einer anderen Version und muss aktualisiert werden. Dafür sind Administratorrechte nötig."
                                       : "Der Kameratreiber muss einmalig installiert werden. Dafür sind Administratorrechte nötig.");
        if (PrimaryButton(driverOutdated_ ? "Kameratreiber aktualisieren" : "Kameratreiber installieren", kAccent, fullW)) {
            installMessage_ = VcamHost::LaunchElevatedInstaller(true) ? "" : "Installation abgebrochen oder fehlgeschlagen.";
            driverOutdated_ = VcamHost::IsInstalled() && !VcamHost::IsCurrent();
            driverInstalled_ = VcamHost::IsInstalled() && !driverOutdated_;
        }
    } else {
        Dot(vcam_.Registered() ? kGreen : kOrange, 4 * dpi_);
        ImGui::TextUnformatted(vcam_.Registered() ? "„Lenscord Kamera“ ist in Windows verfügbar"
                                                  : (vcam_.Error().empty() ? "Wird registriert..." : vcam_.Error().c_str()));
        ImGui::PushFont(fontSmall_);
        if (consumer_.active) {
            ImGui::TextColored(kGreen, "Eine App nutzt die Kamera: %d × %d @ %d fps", consumer_.width, consumer_.height,
                               consumer_.fps);
        } else {
            ImGui::TextColored(kMuted, "Wähle in Zoom, Teams, OBS, Discord usw. „Lenscord Kamera“ aus.");
        }
        ImGui::PopFont();
    }
    if (!installMessage_.empty()) ImGui::TextColored(kOrange, "%s", installMessage_.c_str());
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    if (SmallCheckbox("Horizontal spiegeln", &settings_.mirror)) {
        vcam_.SetMirror(settings_.mirror);
        settings_.Save();
    }
    if (SmallCheckbox("Format der App übernehmen", &settings_.followApp)) {
        followed_ = {};
        settings_.Save();
    }
    HelpTooltip("Wenn eine App (z. B. Teams) eine bestimmte Auflösung und Bildrate anfordert, wird das Gerät automatisch "
                "darauf umgestellt. Sonst liefert das Gerät die rechts gewählte Qualität und der Treiber skaliert.");
    if (SmallCheckbox("Hardware-Decoding (GPU)", &settings_.hardwareDecode)) {
        pipeline_.SetHardwareDecoding(settings_.hardwareDecode);
        const std::string active = ActiveKey();
        if (!active.empty()) RestartIfActive(active);
        settings_.Save();
    }
    if (SmallCheckbox("Bei Verbindung automatisch starten", &settings_.autoStart)) settings_.Save();

    if (driverInstalled_ && !VcamHost::ManagedBySetup()) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        if (ImGui::SmallButton("Kameratreiber deinstallieren")) {
            VcamHost::LaunchElevatedInstaller(false);
            driverInstalled_ = driverOutdated_ = false;
        }
        ImGui::PopStyleColor(2);
    }
}

void App::DrawStatusBar() {
    ImGui::PushFont(fontSmall_);
    const float h = 36 * dpi_;
    const float y = ImGui::GetCursorPosY() + (h - ImGui::GetTextLineHeight()) * 0.5f - 2 * dpi_;
    ImGui::SetCursorPosY(y);
    const std::string active = ActiveKey();
    const DeviceInfo* dev = FindDevice(active);
    if (!(dev && dev->state == DeviceState::Streaming) && !stats_.source.empty()) {
        Dot(kGreen, 3.5f * dpi_);
        ImGui::TextColored(kMuted, "%s  ·  %d × %d  ·  %.0f fps", stats_.source.c_str(), stats_.width, stats_.height,
                           stats_.outputFps);
    } else if (dev && dev->state == DeviceState::Streaming && stats_.outputFps > 0) {
        Dot(kGreen, 3.5f * dpi_);
        ImGui::TextColored(kMuted, "%s  ·  %d × %d  ·  %.0f fps  ·  %.1f Mbit/s  ·  Decoder: %s (%.1f ms)",
                           dev->name.c_str(), stats_.width, stats_.height, stats_.outputFps, stats_.mbps,
                           stats_.hardware ? "GPU" : "CPU", stats_.decodeMs);
    } else if (!stats_.error.empty()) {
        Dot(kRed, 3.5f * dpi_);
        ImGui::TextColored(kRed, "%s", stats_.error.c_str());
    } else {
        Dot(kMuted, 3.5f * dpi_);
        ImGui::TextColored(kMuted, active.empty() ? "Bereit" : "Warte auf Videodaten...");
    }
    const char* version = "Lenscord " LENSCORD_VERSION;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SameLine();
    ImGui::SetCursorPosX(vp->WorkSize.x - 16 * dpi_ - ImGui::CalcTextSize(version).x);
    ImGui::TextColored(Hex(0x5C6474), "%s", version);
    ImGui::PopFont();
}

namespace {

bool ToggleSwitch(const char* id, bool* v, float scale) {
    const float h = 20 * scale, w = 36 * scale;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    if (clicked) *v = !*v;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const bool hovered = ImGui::IsItemHovered();
    ImVec4 bg = *v ? kAccent : Hex(0x343B4A);
    if (hovered) bg = ImVec4(bg.x * 1.1f, bg.y * 1.1f, bg.z * 1.1f, 1);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(bg), h * 0.5f);
    const float r = h * 0.5f - 3 * scale;
    const float cx = *v ? p.x + w - h * 0.5f : p.x + h * 0.5f;
    dl->AddCircleFilled(ImVec2(cx, p.y + h * 0.5f), r, IM_COL32(255, 255, 255, 255), 20);
    return clicked;
}

std::wstring Widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool PickFile(const wchar_t* title, const std::wstring& filterName, const std::wstring& filterSpec, std::wstring& out) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    const COMDLG_FILTERSPEC filter[] = {{filterName.c_str(), filterSpec.c_str()}};
    dlg->SetFileTypes(1, filter);
    dlg->SetTitle(title);
    bool ok = false;
    if (SUCCEEDED(dlg->Show(GetActiveWindow()))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                out = path;
                ok = true;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

}

void App::DrawTabs(float top, float headerH) {
    const char* labels[] = {"Kamera", "Plugins"};
    const Page pages[] = {Page::Camera, Page::Plugins};
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::PushFont(fontBold_);
    const float lineH = ImGui::GetTextLineHeight();
    for (int i = 0; i < 2; ++i) {
        if (i > 0) ImGui::SameLine(0, 26 * dpi_);
        const ImVec2 ts = ImGui::CalcTextSize(labels[i]);
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, top + (headerH - lineH) * 0.5f));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##tab", ImVec2(ts.x, lineH + 10 * dpi_))) page_ = pages[i];
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool sel = page_ == pages[i];
        dl->AddText(p, U32(sel ? kText : (hovered ? Hex(0xB8BFCC) : kMuted)), labels[i]);
        if (sel)
            dl->AddRectFilled(ImVec2(p.x, p.y + lineH + 5 * dpi_), ImVec2(p.x + ts.x, p.y + lineH + 7.5f * dpi_), U32(kAccent),
                              2 * dpi_);
        if (i == 1) {
            int active = 0;
            for (const auto& pl : pluginSnapshot_) active += pl.active;
            if (active > 0) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "%d", active);
                ImGui::PushFont(fontSmall_);
                const ImVec2 bs = ImGui::CalcTextSize(buf);
                const float bw = std::max(bs.x + 10 * dpi_, bs.y + 4 * dpi_);
                const ImVec2 bp(p.x + ts.x + 6 * dpi_, p.y + (lineH - bs.y - 4 * dpi_) * 0.5f);
                dl->AddRectFilled(bp, ImVec2(bp.x + bw, bp.y + bs.y + 4 * dpi_), U32(kAccent), 10 * dpi_);
                dl->AddText(ImVec2(bp.x + (bw - bs.x) * 0.5f, bp.y + 2 * dpi_), IM_COL32(255, 255, 255, 255), buf);
                ImGui::PopFont();
            }
        }
    }
    ImGui::PopFont();
}

void App::DrawPluginList() {
    SectionTitle(fontSmall_, "PLUGINS");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (pluginSnapshot_.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kMuted, "Keine Plugins installiert.");
        ImGui::PopTextWrapPos();
    }
    if ((selectedPlugin_.empty() || std::none_of(pluginSnapshot_.begin(), pluginSnapshot_.end(),
                                                 [&](const PluginView& p) { return p.id == selectedPlugin_; })) &&
        !pluginSnapshot_.empty())
        selectedPlugin_ = pluginSnapshot_.front().id;

    for (const auto& pl : pluginSnapshot_) {
        ImGui::PushID(pl.id.c_str());
        const bool sel = pl.id == selectedPlugin_;
        const float w = ImGui::GetContentRegionAvail().x;
        const float h = 62 * dpi_;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float toggleW = 36 * dpi_;
        if (ImGui::InvisibleButton("##card", ImVec2(w - toggleW - 14 * dpi_, h))) selectedPlugin_ = pl.id;
        const bool hovered = ImGui::IsItemHovered();
        const float r = 10 * dpi_;
        if (sel) {
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(kPanelHi), r);
            dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.55f)), r, 0, 1.5f * dpi_);
        } else if (hovered) {
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(Hex(0x1A1D24)), r);
        }
        const float tx = p.x + 14 * dpi_;
        const float maxW = w - toggleW - 40 * dpi_;
        ImGui::PushFont(fontBold_);
        std::string name = pl.name;
        while (name.size() > 3 && ImGui::CalcTextSize(name.c_str()).x > maxW) name = name.substr(0, name.size() - 4) + "...";
        dl->AddText(ImVec2(tx, p.y + 11 * dpi_), U32(kText), name.c_str());
        ImGui::PopFont();
        ImGui::PushFont(fontSmall_);
        std::string sub;
        ImVec4 subColor = kMuted;
        if (!pl.error.empty()) {
            sub = "Fehler";
            subColor = kRed;
        } else if (pl.active) {
            sub = pl.status.empty() ? "Aktiv" : pl.status;
            subColor = kGreen;
        } else {
            sub = "v" + pl.version + (pl.bundled ? "  ·  mitgeliefert" : "");
        }
        while (sub.size() > 3 && ImGui::CalcTextSize(sub.c_str()).x > maxW) sub = sub.substr(0, sub.size() - 4) + "...";
        dl->AddText(ImVec2(tx, p.y + 36 * dpi_), U32(subColor), sub.c_str());
        ImGui::PopFont();

        ImGui::SetCursorScreenPos(ImVec2(p.x + w - toggleW - 12 * dpi_, p.y + (h - 20 * dpi_) * 0.5f));
        bool on = pl.enabled;
        if (ToggleSwitch("##on", &on, dpi_)) {
            plugins_.SetEnabled(pl.id, on);
            selectedPlugin_ = pl.id;
            settings_.Save();
            pluginSnapshot_ = plugins_.Snapshot();
        }
        ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + ImGui::GetStyle().ItemSpacing.y));
        ImGui::PopID();
    }

    const float lineH = ImGui::GetFrameHeightWithSpacing();
    const float bottom = ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y - lineH * 2 - 70 * dpi_;
    if (ImGui::GetCursorPosY() < bottom) ImGui::SetCursorPosY(bottom);
    ImGui::Separator();
    const float fullW = ImGui::GetContentRegionAvail().x;
    if (ImGui::Button("Plugin installieren (.zip) ...", ImVec2(fullW, 0))) {
        std::wstring zip;
        if (PickFile(L"Plugin installieren", L"Lenscord-Plugin (*.zip)", L"*.zip", zip)) {
            std::string msg;
            pluginMessageError_ = !plugins_.InstallFromZip(zip, msg);
            pluginMessage_ = msg;
            settings_.Save();
            pluginSnapshot_ = plugins_.Snapshot();
        }
    }
    if (ImGui::Button("Plugin-Ordner öffnen", ImVec2(fullW, 0))) {
        ShellExecuteW(nullptr, L"open", plugins_.UserDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::PushFont(fontSmall_);
    ImGui::PushTextWrapPos(0);
    ImGui::TextColored(kMuted, "Plugins sind Programme mit vollem Zugriff auf deinen PC. Installiere nur Plugins aus Quellen, denen du vertraust.");
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
}

void App::DrawPluginSettings() {
    const PluginView* pl = nullptr;
    for (const auto& p : pluginSnapshot_)
        if (p.id == selectedPlugin_) pl = &p;
    if (!pluginMessage_.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(pluginMessageError_ ? kRed : kGreen, "%s", pluginMessage_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Separator();
    }
    if (!pl) {
        SectionTitle(fontSmall_, "PLUGIN");
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kMuted, "Wähle links ein Plugin aus.");
        ImGui::PopTextWrapPos();
        return;
    }
    const PluginView& p = *pl;
    const float fullW = ImGui::GetContentRegionAvail().x;

    ImGui::PushFont(fontTitle_);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(p.name.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::PushFont(fontSmall_);
    std::string meta = "Version " + p.version;
    if (!p.author.empty()) meta += "  ·  " + p.author;
    meta += p.bundled ? "  ·  mitgeliefert" : "  ·  installiert";
    ImGui::TextColored(kMuted, "%s", meta.c_str());
    ImGui::PopFont();
    if (!p.description.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(p.description.c_str());
        ImGui::PopTextWrapPos();
    }

    ImGui::Spacing();
    bool on = p.enabled;
    if (ToggleSwitch("##enable", &on, dpi_)) {
        plugins_.SetEnabled(p.id, on);
        settings_.Save();
        pluginSnapshot_ = plugins_.Snapshot();
        return;
    }
    ImGui::SameLine(0, 10 * dpi_);
    ImGui::TextUnformatted(on ? "Aktiviert" : "Deaktiviert");

    ImGui::PushTextWrapPos(0);
    if (!p.error.empty()) {
        Dot(kRed, 4 * dpi_);
        ImGui::TextColored(kRed, "%s", p.error.c_str());
    } else if (p.active) {
        Dot(kGreen, 4 * dpi_);
        ImGui::TextUnformatted(p.status.empty() ? "Läuft" : p.status.c_str());
        ImGui::PushFont(fontSmall_);
        if (p.avgMs > 0)
            ImGui::TextColored(kMuted, "Rechenzeit: %.1f ms pro Bild", p.avgMs);
        else
            ImGui::TextColored(kMuted, "Wartet auf Videobild ...");
        ImGui::PopFont();
    }
    ImGui::PopTextWrapPos();

    if (!p.params.empty()) {
        SectionTitle(fontSmall_, "EINSTELLUNGEN");
        for (const auto& prm : p.params) {
            ImGui::PushID(prm.id.c_str());
            bool changed = false, commit = false;
            float value = prm.value;
            switch (prm.type) {
                case LC_PARAM_BOOL: {
                    bool b = value >= 0.5f;
                    if (SmallCheckbox(prm.label.c_str(), &b)) {
                        value = b ? 1.0f : 0.0f;
                        changed = commit = true;
                    }
                    break;
                }
                case LC_PARAM_INT: {
                    ImGui::TextUnformatted(prm.label.c_str());
                    int iv = static_cast<int>(value + 0.5f);
                    ImGui::SetNextItemWidth(fullW);
                    if (ImGui::SliderInt("##v", &iv, static_cast<int>(prm.minValue), static_cast<int>(prm.maxValue),
                                         prm.format.empty() ? "%d" : prm.format.c_str())) {
                        value = static_cast<float>(iv);
                        changed = true;
                    }
                    commit = ImGui::IsItemDeactivatedAfterEdit();
                    break;
                }
                case LC_PARAM_CHOICE: {
                    ImGui::TextUnformatted(prm.label.c_str());
                    const int idx = static_cast<int>(value + 0.5f);
                    const char* preview = idx >= 0 && idx < static_cast<int>(prm.choices.size()) ? prm.choices[idx].c_str() : "";
                    ImGui::SetNextItemWidth(fullW);
                    if (ImGui::BeginCombo("##v", preview)) {
                        for (int c = 0; c < static_cast<int>(prm.choices.size()); ++c)
                            if (ImGui::Selectable(prm.choices[c].c_str(), c == idx)) {
                                value = static_cast<float>(c);
                                changed = commit = true;
                            }
                        ImGui::EndCombo();
                    }
                    break;
                }
                case LC_PARAM_FILE: {
                    ImGui::TextUnformatted(prm.label.c_str());
                    const std::wstring wpath = Widen(prm.text);
                    std::string shown = prm.text.empty() ? "Nichts ausgewählt" : Narrow(std::filesystem::path(wpath).filename().wstring());
                    ImGui::PushFont(fontSmall_);
                    ImGui::PushTextWrapPos(0);
                    ImGui::TextColored(prm.text.empty() ? kMuted : kText, "%s", shown.c_str());
                    ImGui::PopTextWrapPos();
                    ImGui::PopFont();
                    if (!prm.text.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", prm.text.c_str());
                    std::wstring filterName = L"Dateien", filterSpec = L"*.*";
                    if (!prm.format.empty()) {
                        const std::wstring fmt = Widen(prm.format);
                        const size_t bar = fmt.find(L'|');
                        filterName = bar == std::wstring::npos ? fmt : fmt.substr(0, bar);
                        filterSpec = bar == std::wstring::npos ? fmt : fmt.substr(bar + 1);
                    }
                    const float half = (fullW - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
                    if (ImGui::Button("Auswählen ...", ImVec2(prm.text.empty() ? fullW : half, 0))) {
                        std::wstring chosen;
                        if (PickFile(Widen(prm.label).c_str(), filterName, filterSpec, chosen)) {
                            plugins_.SetText(p.id, prm.id, Narrow(chosen));
                            settings_.Save();
                            pluginSnapshot_ = plugins_.Snapshot();
                        }
                    }
                    if (!prm.text.empty()) {
                        ImGui::SameLine();
                        if (ImGui::Button("Entfernen", ImVec2(half, 0))) {
                            plugins_.SetText(p.id, prm.id, "");
                            settings_.Save();
                            pluginSnapshot_ = plugins_.Snapshot();
                        }
                    }
                    break;
                }
                case LC_PARAM_LINK: {
                    DrawLink(prm.label, prm.text);
                    break;
                }
                default: {
                    ImGui::TextUnformatted(prm.label.c_str());
                    ImGui::SetNextItemWidth(fullW);
                    if (ImGui::SliderFloat("##v", &value, prm.minValue, prm.maxValue,
                                           prm.format.empty() ? "%.2f" : prm.format.c_str()))
                        changed = true;
                    commit = ImGui::IsItemDeactivatedAfterEdit();
                    break;
                }
            }
            if (!prm.description.empty()) HelpTooltip(prm.description.c_str());
            if (changed) {
                plugins_.SetParam(p.id, prm.id, value);
                for (auto& sp : pluginSnapshot_)
                    if (sp.id == p.id)
                        for (auto& spp : sp.params)
                            if (spp.id == prm.id) spp.value = value;
            }
            if (commit) settings_.Save();
            ImGui::PopID();
        }
        ImGui::Spacing();
        if (ImGui::Button("Standardwerte", ImVec2(fullW, 0))) {
            plugins_.ResetParams(p.id);
            settings_.Save();
            pluginSnapshot_ = plugins_.Snapshot();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    if (!p.bundled) {
        ImGui::PushStyleColor(ImGuiCol_Text, kRed);
        if (ImGui::Button("Plugin deinstallieren", ImVec2(fullW, 0))) {
            std::string msg;
            pluginMessageError_ = !plugins_.Uninstall(p.id, msg);
            pluginMessage_ = msg;
            settings_.Save();
            pluginSnapshot_ = plugins_.Snapshot();
        }
        ImGui::PopStyleColor();
    }
    if (ImGui::Button("Testbild speichern", ImVec2(fullW, 0))) {
        plugins_.RequestCapture(plugins_.UserDir().parent_path() / L"testbilder");
        pluginMessage_ = "Testbild wird beim nächsten Kamerabild gespeichert ...";
        pluginMessageError_ = false;
    }
    HelpTooltip("Speichert das aktuelle Kamerabild einmal ohne und einmal mit Plugins, dazu die Einstellungen. Hilfreich zur Fehlersuche. Die Bilder bleiben auf deinem PC.");
    if (ImGui::SmallButton("Testbilder-Ordner öffnen")) {
        const auto dir = plugins_.UserDir().parent_path() / L"testbilder";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    if (ImGui::SmallButton("Ordner dieses Plugins öffnen"))
        ShellExecuteW(nullptr, L"open", p.dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

}