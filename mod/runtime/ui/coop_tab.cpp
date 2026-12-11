// The Coop tab of the in-game menu: host a game or join one over UDP (coop_net.c). Radmin VPN: the host gives its
// Radmin address, the guest types it here. Co-op starts by itself once connected. Plain strings, no catalog ids.
#include <stdio.h>
#include <stdlib.h>

#include "imgui.h"
#include "ui/option_rows.h"

extern "C" {
#include "cfg.h"
#include "coop_net.h"
}

static const ImVec4 ACCENT(0.98f, 0.66f, 0.28f, 1), GOOD(0.45f, 0.85f, 0.45f, 1), BAD(1.0f, 0.45f, 0.4f, 1);

static void heading(const char *title) {
    ImGui::TextColored(ACCENT, "%s", title);
    ImGui::Spacing();
}

// The friend's panel on the left of the picture: name, hearts (400 health each), special gauge, and the
// character's own gauge where it is known (Urbosa: four lightning charges of 125).
static void heart(ImDrawList *dl, ImVec2 p, float s, ImU32 color) {
    float r = s * 0.27f;
    dl->AddCircleFilled(ImVec2(p.x + r, p.y + r), r, color);
    dl->AddCircleFilled(ImVec2(p.x + s - r, p.y + r), r, color);
    dl->AddTriangleFilled(ImVec2(p.x + s * 0.02f, p.y + r * 1.35f), ImVec2(p.x + s * 0.98f, p.y + r * 1.35f),
                          ImVec2(p.x + s * 0.5f, p.y + s * 0.95f), color);
}

static void bar(ImDrawList *dl, ImVec2 p, float w, float h, float part, ImU32 color) {
    part = part < 0 ? 0 : part > 1 ? 1 : part;
    dl->AddRectFilled(ImVec2(p.x - 1, p.y - 1), ImVec2(p.x + w + 1, p.y + h + 1), IM_COL32(0, 0, 0, 150), h / 2);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), IM_COL32(60, 70, 80, 200), h / 2);
    if (part > 0) dl->AddRectFilled(p, ImVec2(p.x + w * part, p.y + h), color, h / 2);
}

// One colour per player, whichever screen it is seen on: the host is green, the guest purple.
static ImU32 friend_color(void) {
    return coop_net_role() == COOP_HOST ? IM_COL32(205, 120, 255, 255) : IM_COL32(90, 230, 120, 255);
}

// The portrait of the hero the friend plays: greyed and ringed in their colour, with a small player figure beside it.
static void taken(ImDrawList *dl, ImVec2 p, float s) {
    ImU32 color = friend_color();
    dl->AddRectFilled(p, ImVec2(p.x + 102 * s, p.y + 29 * s), IM_COL32(75, 75, 80, 190), 14.5f * s);
    dl->AddRect(p, ImVec2(p.x + 102 * s, p.y + 29 * s), color, 14.5f * s, 0, 2 * s);
    ImVec2 c(p.x + 118 * s, p.y + 14.5f * s);
    ImU32 ink = IM_COL32(20, 20, 25, 255);
    dl->AddCircleFilled(c, 13 * s, IM_COL32(0, 0, 0, 180));
    dl->AddCircleFilled(c, 12 * s, color);
    dl->AddCircleFilled(ImVec2(c.x, c.y - 4 * s), 3.6f * s, ink);
    dl->AddRectFilled(ImVec2(c.x - 6 * s, c.y + 1 * s), ImVec2(c.x + 6 * s, c.y + 7 * s), ink, 5 * s,
                      ImDrawFlags_RoundCornersTop);
}

extern "C" int coop_hud_wanted(void) {
    CoopFriend f;
    return coop_net_friend(&f);
}

extern "C" void coop_hud_draw(float width, float height) {
    CoopFriend f;
    if (!coop_net_friend(&f)) return;
    float iw = width < height * 16 / 9 ? width : height * 16 / 9, ih = iw * 9 / 16, s = ih / 720;
    float left = (width - iw) / 2, top = (height - ih) / 2;
    // under the game's character-switch capsules (36.5 apart), aligned with their left edge
    float x = left + 32 * s, y = top + (236 + 36.5f * (f.capsules > 2 ? f.capsules - 2 : 0)) * s;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    if (f.theirs) taken(dl, ImVec2(left + 35 * s, top + (193 + 36.5f * (f.theirs - 1)) * s), s);
    ImFont *font = ImGui::GetFont();
    float text = 22 * s;
    dl->AddText(font, text, ImVec2(x + 2 * s, y + 2 * s), IM_COL32(0, 0, 0, 210), f.name);
    dl->AddText(font, text, ImVec2(x, y), friend_color(), f.name);
    // beside the name: the round trip, then the friend's state (connection lost, menu open) and K.O. count
    {
        char info[96];
        int n = 0;
        float small = 16 * s, nx = x + ImGui::CalcTextSize(f.name).x * text / ImGui::GetFontSize() + 12 * s;
        ImU32 tint = IM_COL32(200, 205, 215, 230);
        if (f.lost) n = snprintf(info, sizeof info, "Connection lost"), tint = IM_COL32(255, 110, 100, 255);
        else {
            if (f.ping_ms >= 0) n += snprintf(info + n, sizeof info - n, "%d ms", f.ping_ms);
            if (f.ping_ms >= 150) tint = IM_COL32(255, 190, 90, 240);
            if (f.paused) n += snprintf(info + n, sizeof info - n, "%sPaused", n ? "  |  " : "");
            if (f.ko >= 0) n += snprintf(info + n, sizeof info - n, "%sK.O. %d", n ? "  |  " : "", f.ko);
        }
        if (n > 0) {
            float ny = y + (text - small) / 2;
            dl->AddText(font, small, ImVec2(nx + 1 * s, ny + 1 * s), IM_COL32(0, 0, 0, 200), info);
            dl->AddText(font, small, ImVec2(nx, ny), tint, info);
        }
    }
    y += text + 5 * s;
    float size = 17 * s, step = 19 * s;
    int hearts = (int)((f.hp_max + 399) / 400), per_row = 10;
    hearts = hearts < 1 ? 1 : hearts > 40 ? 40 : hearts;
    for (int i = 0; i < hearts; i++) {
        ImVec2 p(x + (i % per_row) * step, y + (i / per_row) * step);
        float full = (f.hp - 400 * i) / 400;
        heart(dl, ImVec2(p.x - 1.5f * s, p.y - 1.5f * s), size + 3 * s, IM_COL32(0, 0, 0, 160));
        heart(dl, p, size, IM_COL32(70, 45, 50, 220));
        if (full <= 0) continue;
        dl->PushClipRect(p, ImVec2(p.x + size * (full > 1 ? 1 : full), p.y + size), true);
        heart(dl, p, size, IM_COL32(232, 45, 55, 255));
        dl->PopClipRect();
    }
    y += (hearts + per_row - 1) / per_row * step + 5 * s;
    bar(dl, ImVec2(x, y), 150 * s, 8 * s, f.special,
        f.special >= 1 ? IM_COL32(255, 210, 70, 255) : IM_COL32(225, 235, 245, 255));
    y += 16 * s;
    if (f.unit == 7)
        for (int i = 0; i < 4; i++)
            bar(dl, ImVec2(x + i * 38 * s, y), 35 * s, 8 * s, (f.own - 125 * i) / 125, IM_COL32(255, 105, 105, 255));
}

extern "C" void tab_coop(float scale) {
    static char ip[64] = "127.0.0.1";   // same PC test; Radmin VPN addresses start with 26.
    static char port[8] = "7777";
    static char error[128] = "";
    static char name[48];   // kept in settings.ini
    static bool loaded;
    if (!loaded) {
        const char *saved = cfg_get("ACR_COOP_NAME");
        snprintf(name, sizeof name, "%s", saved ? saved : "");
        loaded = true;
    }

    // a centred page of its own, so the lines and the wrapped text stop at its edges
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float width = avail.x, most = 860 * scale;
    if (width > most) width = most, ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail.x - most) / 2);
    ImGui::BeginChild("##coop", ImVec2(width, avail.y - opt_bottom()), ImGuiChildFlags_NavFlattened);
    width = ImGui::GetContentRegionAvail().x;

    int st = coop_net_state(), role = coop_net_role();
    ImGui::Dummy(ImVec2(0, 8 * scale));
    if (!st) ImGui::TextDisabled("Not connected");
    else if (st == 1) ImGui::TextColored(ACCENT, role == COOP_HOST ? "Waiting for your friend to join..." : "Looking for the host...");
    else ImGui::TextColored(GOOD, role == COOP_HOST ? "Connected - you are the host" : "Connected - you are the guest");
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, 8 * scale));

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Your name");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(260 * scale);
    if (ImGui::InputText("##coop_name", name, sizeof name)) {
        cfg_set("ACR_COOP_NAME", name);
        opt_save_soon();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("12 characters, shown over your character");
    ImGui::Dummy(ImVec2(0, 8 * scale));

    int p = atoi(port);
    if (p < 1 || p > 65535) p = 7777;
    if (!st) {
        // two columns side by side; the right one first, so that the two big buttons can share a line
        float gap = 40 * scale, col = (width - gap) / 2;
        float x = ImGui::GetCursorPosX(), y = ImGui::GetCursorPosY();

        ImGui::SetCursorPos(ImVec2(x + col + gap, y));
        ImGui::BeginGroup();
        heading("Join a game");
        ImGui::TextUnformatted("Host address");
        float paste = ImGui::CalcTextSize("Paste").x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SetNextItemWidth(col - paste - ImGui::GetStyle().ItemSpacing.x);
        ImGui::InputText("##coop_ip", ip, sizeof ip);
        ImGui::SameLine();
        if (ImGui::Button("Paste") && ImGui::GetClipboardText()) snprintf(ip, sizeof ip, "%s", ImGui::GetClipboardText());
        ImGui::Spacing();
        float buttons = ImGui::GetCursorPosY();
        if (ImGui::Button("Join", ImVec2(col, 0))) {
            error[0] = 0;
            if (!coop_net_join(ip, p)) snprintf(error, sizeof error, "This address is not valid: %s", ip);
        }
        ImGui::EndGroup();
        float end = ImGui::GetCursorPosY();

        ImGui::SetCursorPos(ImVec2(x, y));
        ImGui::BeginGroup();
        heading("Host a game");
        ImGui::PushTextWrapPos(x + col);
        ImGui::TextUnformatted("Your friend types your Radmin VPN address and joins you.");
        ImGui::PopTextWrapPos();
        ImGui::SetCursorPosY(buttons);
        if (ImGui::Button("Host", ImVec2(col, 0))) {
            error[0] = 0;
            if (!coop_net_host(p)) snprintf(error, sizeof error, "Could not open UDP port %d.", p);
        }
        ImGui::SetItemDefaultFocus();
        ImGui::EndGroup();
        ImGui::SetCursorPos(ImVec2(x, end));

        ImGui::Dummy(ImVec2(0, 8 * scale));
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("UDP port (same on both PCs)");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(100 * scale);
        ImGui::InputText("##coop_port", port, sizeof port, ImGuiInputTextFlags_CharsDecimal);
    } else {
        if (role == COOP_HOST) ImGui::Text("Hosting on UDP port %d", p);
        else ImGui::Text("Host: %s, UDP port %d", ip, p);
        int ping = coop_net_ping();
        if (ping >= 0) {
            ImGui::SameLine();
            ImGui::TextColored(ping < 150 ? GOOD : ACCENT, "   ping %d ms", ping);
        }
        ImGui::Spacing();
        if (ImGui::Button("Disconnect", ImVec2(220 * scale, 0))) coop_net_stop();
        ImGui::SameLine();
        ImGui::BeginDisabled(!coop_net_can_join());
        if (ImGui::Button("Go to my friend", ImVec2(220 * scale, 0))) coop_net_join_friend();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("puts you next to your friend during a mission");
    }
    if (error[0]) ImGui::TextColored(BAD, "%s", error);

    ImGui::Dummy(ImVec2(0, 16 * scale));
    ImGui::Separator();
    heading("How to play");
    ImGui::Bullet();
    ImGui::TextWrapped("Both players need the same game version and a save with the mission unlocked.");
    ImGui::Bullet();
    ImGui::TextWrapped("The host starts a mission from the map. The guest follows automatically when idle on the map.");
    ImGui::Bullet();
    ImGui::TextWrapped("Over the Internet, use Radmin VPN: the host's address starts with 26.");

    ImGui::EndChild();
}
