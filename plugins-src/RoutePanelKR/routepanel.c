// RoutePanelKR — 1.0.2 팬 패치(dh4mod.dll)가 항로도 위에 띄우는 '○○ 보물 / ○○ 세력치' 판에
// 오른쪽 위 접기(−)/펼치기(+) 버튼을 붙인다. 접으면 아래로 접혀 제목 한 줄('북해 보물 2 / 11 (18%)')만 남는다.
//
// dh4mod.dll 은 소스가 없는 남의 DLL 이라 함수 두 개를 가로채서 한다.
// ── dh4mod.dll 구조 (RVA, 2026-11-26 빌드 403,456 바이트에서 확인) ─────────────
//   항로도 아이콘·판은 매 프레임 그리는 게 아니다. 게임이 항로도 페이지를 만들 때
//   (ROUTEICON build) 0x1ed50 이 GDI+ 비트맵(백버퍼 크기 W x H)에 아이콘과 판을 한 번 그려
//   d3d11 프록시의 ProxyLayerSet(pixels, W, H) 로 넘기고, 프록시가 게임 화면 위에 덮는다.
//
//   0x1ed50  BuildRouteOverlay(this, int a2) — 위 전체. 다시 부르면 다시 그려 다시 올린다
//   0x3300   DrawRegionPanel(ctx, int region, float x, float bottom, float s)
//              판. 너비 470*s, 높이 (세력치 켜짐 ? 430 : 210)*s, 아래쪽 기준(top = bottom - h).
//              배경 0xC81E160E, 테두리 0xFFBE9646(굵기 2s). *(GpGraphics**)ctx 가 그리는 대상
//   0x20490  RouteIconTick() — dh4mod 가 게임 프레임 함수(game 0x2a7120)에 건 후크
//              (RouteIconPump)에서 매 프레임, 게임 스레드로 불린다. 다른 창이 항로도를 덮으면
//              층을 숨기고 다시 보여 주는 일을 한다
//   0x24b70  DrawText(ctx, utf8, x, y, w, h, size, argb, align, bold) — 판 글씨 함수
//   전역: [0x16d3c8] 항로도 this(닫히면 0), [0x5f2fc] build 의 a2, [0x16d3d8]/[0x16d3dc] 층 W/H,
//         [0x6011c] 숨김, [0x16d1f0] 판 기능 켜짐, [0x102b38] 세력치 칸 있음(키 큰 판),
//         [0x47588] 지역 이름(char* x 7), [0x16d218]/[0x16d1f8] 지역별 찾은/전체 보물 수
//
// 판을 그릴 때 버튼 위치(층 좌표)를 기억해 두고, 매 프레임 틱에서 왼쪽 버튼이 눌리는 순간
// 커서가 버튼 위면(층 좌표 = 클라이언트 좌표 * W / 클라이언트 너비) 접기/펼치기를 바꾸고
// 0x1ed50 을 다시 불러 층을 새로 그린다. 둘 다 게임 스레드에서 일어나므로 dh4mod 가
// 스스로 다시 그릴 때와 같은 조건이다.

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "MinHook.h"
#include "dh4log.h"

#define TAG L"RoutePanel"

#define RVA_BUILD       0x1ed50
#define RVA_PANEL       0x3300
#define RVA_TICK        0x20490
#define RVA_DRAWTEXT    0x24b70
#define RVA_THIS        0x16d3c8
#define RVA_BUILD_A2    0x5f2fc
#define RVA_LAYER_W     0x16d3d8
#define RVA_LAYER_H     0x16d3dc
#define RVA_HIDDEN      0x6011c
#define RVA_PANEL_ON    0x16d1f0
#define RVA_TALL        0x102b38
#define RVA_NAMES       0x47588
#define RVA_FOUND       0x16d218
#define RVA_TOTAL       0x16d1f8
#define RVA_FIRSTFIND   0x4d470   // "첫 발견 : 이 지역 장비 효과 +%d"

// ── GDI+ flat API (헤더가 C++ 이라 필요한 것만 선언한다) ────────────────────────
typedef void GpGraphics;
typedef void GpBrush;
typedef void GpPen;
typedef int GpStatus;
GpStatus WINAPI GdipCreateSolidFill(DWORD argb, GpBrush** brush);
GpStatus WINAPI GdipDeleteBrush(GpBrush* brush);
GpStatus WINAPI GdipCreatePen1(DWORD argb, float width, int unit, GpPen** pen);
GpStatus WINAPI GdipDeletePen(GpPen* pen);
GpStatus WINAPI GdipFillRectangle(GpGraphics* g, GpBrush* b, float x, float y, float w, float h);
GpStatus WINAPI GdipDrawRectangle(GpGraphics* g, GpPen* p, float x, float y, float w, float h);
GpStatus WINAPI GdipDrawLine(GpGraphics* g, GpPen* p, float x1, float y1, float x2, float y2);

#define COL_BG     0xC81E160Eu
#define COL_BORDER 0xFFBE9646u
#define COL_TITLE  0xFFF5E8C8u
#define COL_BTN_BG 0x40BE9646u

typedef void(__fastcall* PFN_Build)(void* self, int a2);
typedef void(__fastcall* PFN_Panel)(void* ctx, int region, float x, float bottom, float s);
typedef void(__fastcall* PFN_Tick)(void);
typedef void(__fastcall* PFN_DrawText)(void* ctx, const char* utf8, float x, float y, float w,
                                       float h, float size, DWORD argb, int align, BOOL bold);
typedef SHORT(WINAPI* PFN_AsyncKey)(int);

static BYTE* g_mod;
static PFN_Build g_build;
static PFN_Panel g_origPanel;
static PFN_Tick g_origTick;
static PFN_DrawText g_drawText;
static PFN_AsyncKey g_rawKey;

static BOOL g_collapsed;
static BOOL g_btnValid;            // 지금 떠 있는 층에 버튼이 있는가
static float g_bx, g_by, g_bs;     // 버튼(층 좌표)
static BOOL g_wasDown = TRUE;      // 처음에 눌려 있던 것은 무시

#define MOD_INT(rva) (*(volatile int*)(g_mod + (rva)))
#define MOD_PTR(rva) (*(void* volatile*)(g_mod + (rva)))

// ── 설정 ─────────────────────────────────────────────────────────────────────

static void IniPath(wchar_t* out, size_t cch)
{
    wchar_t dir[MAX_PATH];
    Dh4UtilDir(dir, MAX_PATH);
    _snwprintf(out, cch, L"%s\\routepanel.ini", dir);
    out[cch - 1] = 0;
}

static void LoadState(void)
{
    wchar_t path[MAX_PATH];
    IniPath(path, MAX_PATH);
    g_collapsed = GetPrivateProfileIntW(L"RoutePanel", L"Collapsed", 0, path) != 0;
}

static void SaveState(void)
{
    wchar_t path[MAX_PATH];
    IniPath(path, MAX_PATH);
    WritePrivateProfileStringW(L"RoutePanel", L"Collapsed", g_collapsed ? L"1" : L"0", path);
}

// ── 유틸 ─────────────────────────────────────────────────────────────────────

/// KeyMapKR 의 GetAsyncKeyState 후크(게임 창이 앞이 아니면 0)를 거치지 않는 진짜 키 상태.
static SHORT RawKey(int vk)
{
    if (!g_rawKey)
    {
        HMODULE w = LoadLibraryW(L"win32u.dll");
        if (w)
            g_rawKey = (PFN_AsyncKey)GetProcAddress(w, "NtUserGetAsyncKeyState");
        if (!g_rawKey)
            g_rawKey = GetAsyncKeyState;
    }
    return g_rawKey(vk);
}

static HWND GameWindow(void)
{
    static HWND s_wnd;
    if (s_wnd && IsWindow(s_wnd))
        return s_wnd;
    s_wnd = NULL;
    HWND h = NULL;
    while ((h = FindWindowExW(NULL, h, L"KT_DK4_PK_HD_WINDOW_NAME", NULL)) != NULL)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId())
        {
            s_wnd = h;
            break;
        }
    }
    return s_wnd;
}

/// 커서가 버튼 위인가. 층(W x H)은 게임 클라이언트 영역 전체에 깔린다.
static BOOL CursorOnButton(void)
{
    HWND game = GameWindow();
    int lw = MOD_INT(RVA_LAYER_W), lh = MOD_INT(RVA_LAYER_H);
    if (!game || lw <= 0 || lh <= 0)
        return FALSE;
    POINT p;
    RECT rc;
    if (!GetCursorPos(&p) || !ScreenToClient(game, &p) || !GetClientRect(game, &rc))
        return FALSE;
    if (rc.right <= 0 || rc.bottom <= 0)
        return FALSE;
    float cx = (float)p.x * lw / rc.right;
    float cy = (float)p.y * lh / rc.bottom;
    // 손이 조금 빗나가도 눌리도록 한 칸(테두리 굵기) 여유를 둔다
    float pad = g_bs * 0.15f;
    return cx >= g_bx - pad && cx < g_bx + g_bs + pad && cy >= g_by - pad && cy < g_by + g_bs + pad;
}

static void FillBox(GpGraphics* g, DWORD argb, float x, float y, float w, float h)
{
    GpBrush* b = NULL;
    if (GdipCreateSolidFill(argb, &b) == 0 && b)
    {
        GdipFillRectangle(g, b, x, y, w, h);
        GdipDeleteBrush(b);
    }
}

static void DrawButton(GpGraphics* g, float s)
{
    FillBox(g, COL_BTN_BG, g_bx, g_by, g_bs, g_bs);
    GpPen* pen = NULL;
    if (GdipCreatePen1(COL_BORDER, 2 * s, 0, &pen) != 0 || !pen)
        return;
    GdipDrawRectangle(g, pen, g_bx, g_by, g_bs, g_bs);
    float m = g_bs * 0.26f, cx = g_bx + g_bs / 2, cy = g_by + g_bs / 2;
    GdipDrawLine(g, pen, g_bx + m, cy, g_bx + g_bs - m, cy);             // −
    if (g_collapsed)
        GdipDrawLine(g, pen, cx, g_by + m, cx, g_by + g_bs - m);         // +
    GdipDeletePen(pen);
}

// ── 후크 ─────────────────────────────────────────────────────────────────────

static void __fastcall HookedPanel(void* ctx, int region, float x, float bottom, float s)
{
    if (region < 0 || region >= 7 || !MOD_INT(RVA_PANEL_ON) || !ctx || s <= 0)
    {
        g_origPanel(ctx, region, x, bottom, s);
        return;
    }
    GpGraphics* g = *(GpGraphics**)ctx;

    // 접으면 아래로 접힌다: 판은 원래도 아래쪽 기준이라, 접힌 판은 펼친 판의 맨 아래 한 줄 자리.
    float w = 470 * s;
    float hFull = (MOD_INT(RVA_TALL) ? 430 : 210) * s;
    float h = 60 * s;
    float top = bottom - (g_collapsed ? h : hFull);

    g_bs = 32 * s;
    g_bx = x + w - 12 * s - g_bs;
    g_by = top + 14 * s;
    g_btnValid = TRUE;

    if (!g_collapsed)
    {
        g_origPanel(ctx, region, x, bottom, s);
        DrawButton(g, s);
        return;
    }

    // 접힌 상태: 제목 한 줄짜리 판(아래쪽 기준).
    FillBox(g, COL_BG, x, top, w, h);
    GpPen* pen = NULL;
    if (GdipCreatePen1(COL_BORDER, 2 * s, 0, &pen) == 0 && pen)
    {
        GdipDrawRectangle(g, pen, x, top, w, h);
        GdipDeletePen(pen);
    }

    const char* name = ((const char**)(g_mod + RVA_NAMES))[region];
    int found = ((int*)(g_mod + RVA_FOUND))[region];
    int total = ((int*)(g_mod + RVA_TOTAL))[region];
    char text[200];
    _snprintf(text, sizeof(text), "%s 보물  %d / %d  (%d%%)", name ? name : "",
              found, total, total ? found * 100 / total : 0);
    text[sizeof(text) - 1] = 0;
    // 원래 판 제목과 같은 자리·크기·색(x+14s, top+10s, 26s, 굵게)
    g_drawText(ctx, text, x + 14 * s, top + 10 * s, w - 40 * s - g_bs, 40 * s, 26 * s,
               COL_TITLE, 0, TRUE);
    DrawButton(g, s);
}

static void __fastcall HookedTick(void)
{
    g_origTick();

    void* self = MOD_PTR(RVA_THIS);
    if (!self)
    {
        g_btnValid = FALSE; // 항로도가 닫혔다
        return;
    }

    BOOL down = (RawKey(VK_LBUTTON) & 0x8000) != 0;
    BOOL edge = down && !g_wasDown;
    g_wasDown = down;
    if (!edge || !g_btnValid || *(volatile BYTE*)(g_mod + RVA_HIDDEN)
        || GetForegroundWindow() != GameWindow() || !CursorOnButton())
        return;

    g_collapsed = !g_collapsed;
    SaveState();
    Dh4Log(TAG, L"보물·세력치 판 %s", g_collapsed ? L"접음" : L"펼침");
    g_build(self, MOD_INT(RVA_BUILD_A2)); // 층을 새로 그려 올린다
}

// ── 시작 ─────────────────────────────────────────────────────────────────────

static BOOL BytesAt(DWORD rva, const char* hex)
{
    const BYTE* p = g_mod + rva;
    while (*hex)
    {
        while (*hex == ' ') hex++;
        if (!*hex) break;
        char b[3] = { hex[0], hex[1], 0 };
        if (*p++ != (BYTE)strtoul(b, NULL, 16))
            return FALSE;
        hex += 2;
    }
    return TRUE;
}

static BOOL Hook(DWORD rva, void* detour, void** orig)
{
    void* target = g_mod + rva;
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_OK)
        st = MH_EnableHook(target);
    if (st != MH_OK)
        Dh4Log(TAG, L"후킹 실패 RVA 0x%x (%S)", rva, MH_StatusToString(st));
    return st == MH_OK;
}

static DWORD WINAPI WorkerThread(LPVOID unused)
{
    (void)unused;

    // dh4mod.dll 은 d3d11 프록시가 게임 화면을 만들 때 올린다(우리보다 늦다).
    for (int i = 0; i < 1200 && !g_mod; i++) // 최대 2분
    {
        g_mod = (BYTE*)GetModuleHandleW(L"dh4mod.dll");
        if (!g_mod)
            Sleep(100);
    }
    if (!g_mod)
        return 0; // 1.0.2 패치를 안 쓰는 판. 조용히 물러난다

    static const char kFirstFind[] = "\xEC\xB2\xAB \xEB\xB0\x9C\xEA\xB2\xAC : "; // "첫 발견 : "
    if (!BytesAt(RVA_PANEL, "4c 8b dc 55 57 41 57 49 8d ab 08 fe ff ff 48 81 ec e0 02 00 00")
        || !BytesAt(RVA_BUILD, "40 55 53 48 8d ac 24 68 f4 ff ff 48 81 ec 98 0c")
        || !BytesAt(RVA_TICK, "40 53 48 83 ec 30 48 8b 05")
        || !BytesAt(RVA_DRAWTEXT, "40 55 53 56 57 41")
        || memcmp(g_mod + RVA_FIRSTFIND, kFirstFind, sizeof(kFirstFind) - 1) != 0)
    {
        Dh4Log(TAG, L"dh4mod.dll 버전이 다르다(패치가 바뀜) — 꺼 둔다");
        return 0;
    }

    LoadState();
    g_build = (PFN_Build)(g_mod + RVA_BUILD);
    g_drawText = (PFN_DrawText)(g_mod + RVA_DRAWTEXT);

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)
    {
        Dh4Log(TAG, L"MinHook 초기화 실패 (%S)", MH_StatusToString(st));
        return 0;
    }
    if (!Hook(RVA_PANEL, &HookedPanel, (void**)&g_origPanel)
        || !Hook(RVA_TICK, &HookedTick, (void**)&g_origTick))
        return 0;

    Dh4Log(TAG, L"준비 완료 — 항로도 보물·세력치 판 오른쪽 위 버튼으로 접기/펼치기 (지금 %s)",
           g_collapsed ? L"접힘" : L"펼침");
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(inst);
        HANDLE t = CreateThread(NULL, 0, WorkerThread, NULL, 0, NULL);
        if (t)
            CloseHandle(t);
    }
    return TRUE;
}
