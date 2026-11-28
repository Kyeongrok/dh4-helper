// WorldMapKR — 게임 중 R 키로 세계지도 창을 띄운다(대항해시대3 의 지도처럼).
//
// 게임 폴더의 World.dat(2500x1250 칸, 칸당 uint16 타일 번호)와 Chip.DK4(타일 아틀라스,
// G1T/BC3 512x2048 = 32px 타일 16열 x 64행)를 직접 읽어 실제 게임 타일로 그린다.
// 아틀라스의 바다 부분은 투명하고, 게임은 그 아래에 Chip.DK4 의 5번째 텍스처(512x512
// 바다, 16칸마다 반복)를 깐다. 여기서도 같은 방식으로 합성한다.
// 게임 렌더링(D3D11)에는 손대지 않고, 게임 창을 소유자로 하는 별도 창을 띄운다.
//
//   R            지도 열기/닫기 (게임 창이나 지도 창이 앞에 있을 때)
//   Esc          지도 닫기
//   휠           커서 기준 확대/축소
//   왼쪽 드래그  지도 이동 (동서는 이어져 있다)
//   더블클릭     전체 보기
//   Space        내 위치로 (가운데 고정이 켜져 있으면 다시 따라간다)
//   F            내 위치 가운데 고정 켜기/끄기 (기본 켜짐, worldmap.ini 에 저장)
//
// 내 위치: 게임 메모리의 함대 표(DK4HD_kr.exe v1.0.2, exe+0x42BAF58, 200바이트 x 63개)의
// 0번이 플레이어 함대다. 레코드 +0x58 에 int32 x, y (칸 x 16) 가 있다. 입항 중에도 그 항구
// 근처 좌표로 남아 있다. 다른 버전이면 항구 표(exe+0x42DB900) 첫 항목이 런던 좌표인지로
// 확인해서, 아니면 내 위치 표시만 끈다.
//
// 지도 창이 앞에 있는 동안 게임이 클릭/키를 받지 않도록 하는 일은 KeyMapKR 의
// GetAsyncKeyState 후크가 맡는다. 그래서 여기서 R 키를 볼 때는 그 후크를 거치지 않도록
// win32u!NtUserGetAsyncKeyState 를 직접 부른다.

#include <windows.h>
#include <windowsx.h>
#include <math.h>
#include <stdlib.h>
#include "dh4log.h"
#include "dh4menu.h"
#include "ports.h"
#include "autosail.h"

#define TAG L"WorldMap"

#define MAP_W 2500
#define MAP_H 1250
#define TILE 32
#define TILE_COUNT 1024
#define ATLAS_COLS 16

#define SEA_COLOR 0xFF2A94BDu   // 0xAARRGGBB, 바다 텍스처를 못 읽었을 때 바다색(텍스처 평균)
#define SEA_TEX_INDEX 4         // Chip.DK4 의 5번째 텍스처 = 512x512 바다(이음매 없이 반복)
#define SEA_CELLS 16            // 바다 텍스처 한 장이 덮는 칸 수(512px / 32px)
#define OUT_COLOR 0xFF10161Cu   // 지도 바깥(남북 끝 너머)

#define TOGGLE_VK 'R'
#define WM_APP_TOGGLE (WM_APP + 1)

static const wchar_t* kClass = L"Dh4WorldMapKR";
#define WM_APP_FOLLOW (WM_APP + 2)
#define WM_APP_STOPSAIL (WM_APP + 4)   // WM_APP + 3 = WM_APP_AUTOSAIL (autosail.h)
static const wchar_t* kTitleFmt = L"세계지도 [배율 %d%%]  —  휠: 확대/축소 · 드래그: 이동 · 더블클릭: 전체 · Space: 내 위치 · F: 내 위치 가운데 고정 [%s] · C: 구름 [%s] · R/Esc: 닫기";

// 내 위치 가운데 고정(기본 켜짐). 켜져 있으면 지도를 열 때와 배가 움직일 때 내 위치를
// 화면 가운데에 둔다. 드래그·더블클릭으로 직접 옮기면 잠시 멈추고, Space·F 나 지도를
// 다시 열면 이어서 따라간다. 설정은 DK4HDUtil\worldmap.ini [WorldMap] Follow=1/0.
static BOOL g_follow = TRUE;
static BOOL g_clouds = TRUE;     // 구름 효과(C 키, worldmap.ini Clouds=1/0)
static BOOL g_followPaused;

static HINSTANCE g_inst;
static HWND g_wnd;
static HWND g_game;

// 데이터
static BOOL g_loaded, g_loadFailed;
static UINT16* g_cells;        // MAP_W*MAP_H
static UINT32* g_tiles;        // TILE_COUNT * TILE*TILE, 알파를 곱한(premultiplied) ARGB
static UINT32 g_avg[TILE_COUNT]; // 타일 평균(premultiplied)
// 축소용 타일(밉맵): g_mip[k] = 한 변 (TILE >> k) px 타일들. k=0 은 g_tiles 원본.
#define MIP_LEVELS 5           // 32, 16, 8, 4, 2
static UINT32* g_mip[MIP_LEVELS];
// 바다 텍스처: 게임은 타일 아틀라스의 투명한 부분 아래에 이 텍스처를 깔아 바다를 그린다.
// g_sea[k] = 한 변 SEA_CELLS * (TILE >> k) px, 불투명.
static UINT32* g_sea[MIP_LEVELS];
static UINT32 g_seaAvg = SEA_COLOR;

// 뷰: 화면 (sx,sy) ↔ 지도 칸 (ox + sx/scale, oy + sy/scale)
static double g_scale, g_ox, g_oy;
static BOOL g_viewInit;

// 렌더 버퍼
static HDC g_memDC;
static HBITMAP g_dib;
static UINT32* g_px;
static int g_bw, g_bh;

static HFONT g_font;

static BOOL g_dragging;
static POINT g_dragLast;

// ── 키 상태(후크 우회) ───────────────────────────────────────────────────────

typedef SHORT(WINAPI* PFN_AsyncKey)(int);
static PFN_AsyncKey g_rawKey;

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

// ── 파일 읽기 ────────────────────────────────────────────────────────────────

static BYTE* ReadAll(const wchar_t* path, DWORD* size)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    DWORD n = GetFileSize(h, NULL), got = 0;
    BYTE* buf = (BYTE*)malloc(n ? n : 1);
    if (buf && !ReadFile(h, buf, n, &got, NULL))
        got = 0;
    CloseHandle(h);
    if (!buf || got != n)
    {
        free(buf);
        return NULL;
    }
    *size = n;
    return buf;
}

static void GameDir(wchar_t* out, size_t cch)
{
    GetModuleFileNameW(NULL, out, (DWORD)cch);
    wchar_t* s = wcsrchr(out, L'\\');
    if (s) *s = 0;
}

// ── BC3(DXT5) → BGRA ─────────────────────────────────────────────────────────

static void Rgb565(UINT16 c, int* r, int* g, int* b)
{
    *r = (((c >> 11) & 31) * 255 + 15) / 31;
    *g = (((c >> 5) & 63) * 255 + 31) / 63;
    *b = ((c & 31) * 255 + 15) / 31;
}

static void DecodeBc3(const BYTE* src, int w, int h, UINT32* dst /* 0xAARRGGBB */)
{
    const BYTE* p = src;
    for (int by = 0; by < h; by += 4)
        for (int bx = 0; bx < w; bx += 4, p += 16)
        {
            int at[8];
            at[0] = p[0]; at[1] = p[1];
            if (at[0] > at[1])
                for (int i = 1; i <= 6; i++) at[i + 1] = ((7 - i) * at[0] + i * at[1]) / 7;
            else
            {
                for (int i = 1; i <= 4; i++) at[i + 1] = ((5 - i) * at[0] + i * at[1]) / 5;
                at[6] = 0; at[7] = 255;
            }
            UINT64 ab = 0;
            for (int i = 0; i < 6; i++) ab |= (UINT64)p[2 + i] << (8 * i);

            UINT16 c0 = (UINT16)(p[8] | (p[9] << 8)), c1 = (UINT16)(p[10] | (p[11] << 8));
            int cr[4], cg[4], cb[4];
            Rgb565(c0, &cr[0], &cg[0], &cb[0]);
            Rgb565(c1, &cr[1], &cg[1], &cb[1]);
            cr[2] = (2 * cr[0] + cr[1]) / 3; cg[2] = (2 * cg[0] + cg[1]) / 3; cb[2] = (2 * cb[0] + cb[1]) / 3;
            cr[3] = (cr[0] + 2 * cr[1]) / 3; cg[3] = (cg[0] + 2 * cg[1]) / 3; cb[3] = (cb[0] + 2 * cb[1]) / 3;
            UINT32 bits = (UINT32)(p[12] | (p[13] << 8) | (p[14] << 16) | ((UINT32)p[15] << 24));

            for (int k = 0; k < 16; k++)
            {
                int x = bx + (k & 3), y = by + (k >> 2);
                int ci = (bits >> (2 * k)) & 3;
                int a = at[(ab >> (3 * k)) & 7];
                dst[y * w + x] = ((UINT32)a << 24) | (cr[ci] << 16) | (cg[ci] << 8) | cb[ci];
            }
        }
}

// ── 데이터 준비 ──────────────────────────────────────────────────────────────

// 네 픽셀 평균(알파 포함, 채널별)
static UINT32 Avg4(UINT32 a, UINT32 b, UINT32 c, UINT32 d)
{
    UINT32 out = 0;
    for (int sh = 0; sh < 32; sh += 8)
    {
        UINT32 v = (((a >> sh) & 255) + ((b >> sh) & 255) + ((c >> sh) & 255) + ((d >> sh) & 255)) / 4;
        out |= v << sh;
    }
    return out;
}

// premultiplied 타일 픽셀 t 를 불투명 바다 픽셀 위에 얹는다
static __forceinline UINT32 Over(UINT32 t, UINT32 sea)
{
    UINT32 a = t >> 24;
    if (a == 255) return t;
    UINT32 ia = 255 - a;
    UINT32 rb = ((sea & 0x00FF00FFu) * ia >> 8) & 0x00FF00FFu;
    UINT32 g = ((sea & 0x0000FF00u) * ia >> 8) & 0x0000FF00u;
    return 0xFF000000u | ((t & 0x00FFFFFFu) + rb + g);
}

/// Chip.DK4 의 바다 텍스처(SEA_TEX_INDEX, 512x512)를 읽어 밉맵까지 만든다. 실패하면 단색.
static void LoadSea(const BYTE* chip, DWORD n)
{
    const int full = SEA_CELLS * TILE;
    UINT32* tex = NULL;
    if (chip && n > 0x20)
    {
        UINT32 tableOff = *(const UINT32*)(chip + 0x0C);
        UINT32 count = *(const UINT32*)(chip + 0x10);
        if (count > SEA_TEX_INDEX && tableOff + 4 * (SEA_TEX_INDEX + 1) <= n)
        {
            UINT32 tb = tableOff + *(const UINT32*)(chip + tableOff + 4 * SEA_TEX_INDEX);
            if (tb + 0x14 < n)
            {
                BYTE dim = chip[tb + 2];
                int w = 1 << (dim & 15), h = 1 << ((dim >> 4) & 15);
                if (w == full && h == full && (UINT64)tb + 0x14 + (UINT64)w * h <= n
                    && (tex = (UINT32*)malloc(sizeof(UINT32) * w * h)) != NULL)
                {
                    DecodeBc3(chip + tb + 0x14, w, h, tex);
                    for (int i = 0; i < w * h; i++) tex[i] |= 0xFF000000u;
                }
            }
        }
    }
    if (!tex)
    {
        Dh4Log(TAG, L"Chip.DK4 바다 텍스처를 읽지 못해 단색 바다로 그린다");
        tex = (UINT32*)malloc(sizeof(UINT32) * full * full);
        if (!tex) return;
        for (int i = 0; i < full * full; i++) tex[i] = SEA_COLOR;
    }
    g_sea[0] = tex;
    for (int k = 1; k < MIP_LEVELS; k++)
    {
        int ps = full >> (k - 1), cs = full >> k;
        const UINT32* s = g_sea[k - 1];
        g_sea[k] = (UINT32*)malloc(sizeof(UINT32) * cs * cs);
        if (!g_sea[k]) { g_sea[k] = NULL; break; }
        for (int y = 0; y < cs; y++)
            for (int x = 0; x < cs; x++)
                g_sea[k][y * cs + x] = Avg4(s[2 * y * ps + 2 * x], s[2 * y * ps + 2 * x + 1],
                                            s[(2 * y + 1) * ps + 2 * x], s[(2 * y + 1) * ps + 2 * x + 1]);
    }
    UINT64 r = 0, g = 0, b = 0;
    for (int i = 0; i < full * full; i++)
    {
        r += (tex[i] >> 16) & 255; g += (tex[i] >> 8) & 255; b += tex[i] & 255;
    }
    UINT64 N = (UINT64)full * full;
    g_seaAvg = 0xFF000000u | ((UINT32)(r / N) << 16) | ((UINT32)(g / N) << 8) | (UINT32)(b / N);
}

static BOOL LoadData(void)
{
    if (g_loaded) return TRUE;
    if (g_loadFailed) return FALSE;

    wchar_t dir[MAX_PATH], path[MAX_PATH];
    GameDir(dir, MAX_PATH);

    DWORD n = 0;
    _snwprintf(path, MAX_PATH, L"%s\\World.dat", dir);
    BYTE* world = ReadAll(path, &n);
    if (!world || n != MAP_W * MAP_H * 2)
    {
        Dh4Log(TAG, L"World.dat 를 읽지 못했다 (%s, %lu 바이트)", path, n);
        free(world);
        g_loadFailed = TRUE;
        return FALSE;
    }
    g_cells = (UINT16*)world; // x64 = little-endian, 그대로 쓴다

    g_tiles = (UINT32*)malloc(sizeof(UINT32) * TILE_COUNT * TILE * TILE);
    if (!g_tiles) { g_loadFailed = TRUE; return FALSE; }

    _snwprintf(path, MAX_PATH, L"%s\\Chip.DK4", dir);
    BYTE* chip = ReadAll(path, &n);
    BOOL atlasOk = FALSE;
    if (chip && n > 0x20 && chip[0] == 'G' && chip[1] == 'T' && chip[2] == '1' && chip[3] == 'G')
    {
        UINT32 tableOff = *(UINT32*)(chip + 0x0C);
        UINT32 off0 = tableOff + 4 <= n ? *(UINT32*)(chip + tableOff) : 0;
        UINT32 tb = tableOff + off0;
        if (tb + 0x14 < n)
        {
            BYTE dim = chip[tb + 2];
            int w = 1 << (dim & 15), h = 1 << ((dim >> 4) & 15);
            if (w == ATLAS_COLS * TILE && (UINT64)tb + 0x14 + (UINT64)w * h <= n
                && h / TILE * ATLAS_COLS >= TILE_COUNT)
            {
                UINT32* atlas = (UINT32*)malloc(sizeof(UINT32) * w * h);
                if (atlas)
                {
                    DecodeBc3(chip + tb + 0x14, w, h, atlas);
                    for (int v = 0; v < TILE_COUNT; v++)
                    {
                        int ax = (v % ATLAS_COLS) * TILE, ay = (v / ATLAS_COLS) * TILE;
                        UINT32* t = g_tiles + (size_t)v * TILE * TILE;
                        for (int y = 0; y < TILE; y++)
                            for (int x = 0; x < TILE; x++)
                            {
                                UINT32 c = atlas[(ay + y) * w + ax + x];
                                UINT32 a = c >> 24;
                                UINT32 r = ((c >> 16) & 255) * a / 255;
                                UINT32 g = ((c >> 8) & 255) * a / 255;
                                UINT32 b = (c & 255) * a / 255;
                                t[y * TILE + x] = (a << 24) | (r << 16) | (g << 8) | b;
                            }
                    }
                    free(atlas);
                    atlasOk = TRUE;
                }
            }
        }
    }
    LoadSea(chip, atlasOk ? n : 0);
    free(chip);

    if (!atlasOk)
    {
        Dh4Log(TAG, L"Chip.DK4 를 읽지 못해 단색으로 그린다");
        for (int v = 0; v < TILE_COUNT; v++)
        {
            UINT32 c = (v == 0 || v == 1 || v == 16 || v == 17) ? 0 : 0xFF8A8F4Au; // 바다는 투명
            UINT32* t = g_tiles + (size_t)v * TILE * TILE;
            for (int i = 0; i < TILE * TILE; i++) t[i] = c;
        }
    }

    // 축소 화면용 타일 평균색
    for (int v = 0; v < TILE_COUNT; v++)
    {
        UINT32* t = g_tiles + (size_t)v * TILE * TILE;
        UINT64 a = 0, r = 0, g = 0, b = 0;
        for (int i = 0; i < TILE * TILE; i++)
        {
            a += t[i] >> 24; r += (t[i] >> 16) & 255; g += (t[i] >> 8) & 255; b += t[i] & 255;
        }
        int N = TILE * TILE;
        g_avg[v] = ((UINT32)(a / N) << 24) | ((UINT32)(r / N) << 16) | ((UINT32)(g / N) << 8) | (UINT32)(b / N);
    }

    // 밉맵: 한 단계마다 2x2 평균으로 반씩 줄인다
    g_mip[0] = g_tiles;
    for (int k = 1; k < MIP_LEVELS; k++)
    {
        int ps = TILE >> (k - 1), cs = TILE >> k;
        g_mip[k] = (UINT32*)malloc(sizeof(UINT32) * TILE_COUNT * cs * cs);
        if (!g_mip[k]) { g_loadFailed = TRUE; return FALSE; }
        for (int v = 0; v < TILE_COUNT; v++)
        {
            const UINT32* src = g_mip[k - 1] + (size_t)v * ps * ps;
            UINT32* dst = g_mip[k] + (size_t)v * cs * cs;
            for (int y = 0; y < cs; y++)
                for (int x = 0; x < cs; x++)
                {
                    UINT32 a = src[(2 * y) * ps + 2 * x], b = src[(2 * y) * ps + 2 * x + 1];
                    UINT32 c = src[(2 * y + 1) * ps + 2 * x], d = src[(2 * y + 1) * ps + 2 * x + 1];
                    dst[y * cs + x] = Avg4(a, b, c, d);
                }
        }
    }

    g_loaded = TRUE;
    Dh4Log(TAG, L"세계지도 데이터 준비 완료 (타일 %s)", atlasOk ? L"Chip.DK4" : L"단색");
    return TRUE;
}

static BOOL PosSupported(void);

/// 자동 항해 준비(처음 지도를 열 때 한 번). 내 위치를 못 읽는 버전이면 하지 않는다.
static void InitAutoSail(void)
{
    static BOOL tried;
    if (tried || !g_loaded || !PosSupported()) return;
    tried = TRUE;
    BYTE alpha[TILE_COUNT];
    for (int v = 0; v < TILE_COUNT; v++) alpha[v] = (BYTE)(g_avg[v] >> 24);
    AutoSailInit(g_wnd, g_cells, alpha);
}

// 자동 항해 경로(노란 점선)와 목적지 표시
static void DrawRoute(int w, int h)
{
    static POINT pts[2048];
    int n = AutoSailCopyPath(pts, 2048);
    if (n < 2) return;
    (void)h;
    HPEN shadow = CreatePen(PS_SOLID, 4, RGB(30, 20, 10));
    HPEN pen = CreatePen(PS_DOT, 1, RGB(255, 225, 60));
    HGDIOBJ old = SelectObject(g_memDC, shadow);
    SetBkMode(g_memDC, TRANSPARENT);
    for (int pass = 0; pass < 2; pass++)
    {
        SelectObject(g_memDC, pass ? pen : shadow);
        // 동서가 이어져 있으니 앞 점 기준으로 x 를 풀어서 그린다. 화면 한 바퀴 앞뒤도 그린다.
        for (int wrap = -1; wrap <= 1; wrap++)
        {
            double ux = pts[0].x;
            MoveToEx(g_memDC, (int)((ux + 0.5 + wrap * MAP_W - g_ox) * g_scale),
                     (int)((pts[0].y + 0.5 - g_oy) * g_scale), NULL);
            for (int i = 1; i < n; i++)
            {
                double d = pts[i].x - pts[i - 1].x;
                if (d > MAP_W / 2) d -= MAP_W;
                if (d < -MAP_W / 2) d += MAP_W;
                ux += d;
                LineTo(g_memDC, (int)((ux + 0.5 + wrap * MAP_W - g_ox) * g_scale),
                       (int)((pts[i].y + 0.5 - g_oy) * g_scale));
            }
        }
    }
    (void)w;
    SelectObject(g_memDC, old);
    DeleteObject(shadow);
    DeleteObject(pen);
}

// 화면 아래 상태 줄(자동 항해 중이거나 방금 끝났을 때)
static void DrawStatus(int w, int h)
{
    wchar_t t[160];
    double dx, dy;
    if (!AutoSailStatus(t, 160, &dx, &dy)) return;
    HGDIOBJ oldFont = SelectObject(g_memDC, g_font);
    SIZE sz;
    int len = (int)wcslen(t);
    GetTextExtentPoint32W(g_memDC, t, len, &sz);
    RECT r = { 8, h - sz.cy - 16, 8 + sz.cx + 20, h - 6 };
    HBRUSH bg = CreateSolidBrush(RGB(30, 22, 12));
    FillRect(g_memDC, &r, bg);
    DeleteObject(bg);
    SetBkMode(g_memDC, TRANSPARENT);
    SetTextColor(g_memDC, RGB(255, 225, 90));
    TextOutW(g_memDC, r.left + 10, r.top + 5, t, len);
    SelectObject(g_memDC, oldFont);
    (void)w;
}

// ── 뷰 ───────────────────────────────────────────────────────────────────────

#define MAX_SCALE 128   // 칸당 최대 128px (타일 원본 32px 의 4배)

static double FitScale(int cw, int ch)
{
    double s = (double)cw / MAP_W;
    double s2 = (double)ch / MAP_H;
    return s < s2 ? s : s2;
}

static void ClampView(int cw, int ch)
{
    double fit = FitScale(cw, ch);
    if (g_scale < fit) g_scale = fit;
    if (g_scale > MAX_SCALE) g_scale = MAX_SCALE;

    // 동서는 이어지므로 ox 는 감기만 한다
    g_ox = fmod(g_ox, (double)MAP_W);
    if (g_ox < 0) g_ox += MAP_W;

    double viewH = ch / g_scale;
    if (viewH >= MAP_H)
        g_oy = -(viewH - MAP_H) / 2; // 위아래 여백을 가운데로
    else
    {
        if (g_oy < 0) g_oy = 0;
        if (g_oy > MAP_H - viewH) g_oy = MAP_H - viewH;
    }
}

static void FitAll(int cw, int ch)
{
    g_scale = FitScale(cw, ch);
    double viewW = cw / g_scale;
    g_ox = -(viewW - MAP_W) / 2;   // 가로가 남으면 가운데 정렬(감기 처리 전)
    if (g_ox < 0) g_ox += MAP_W;
    g_oy = 0;
    ClampView(cw, ch);
}

// ── 내 위치 ──────────────────────────────────────────────────────────────────

#define RVA_PORTS      0x42DB900   // 항구 표 132바이트 x 97, +0x14 = int32 x, y
#define RVA_FLEETS     0x42BAF58   // 함대 표 200바이트 x 63, +0x58 = int32 x, y
#define FLEET_STRIDE   0xC8
#define FLEET_POS      0x58

static BOOL g_posChecked, g_posOk;
static double g_lastPx = -1, g_lastPy = -1;

/// 지금 버전이 위 주소와 맞는지 한 번만 본다.
static BOOL PosSupported(void)
{
    if (g_posChecked)
        return g_posOk;

    BYTE* base = (BYTE*)GetModuleHandleW(NULL);
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->OptionalHeader.SizeOfImage < RVA_FLEETS + 63 * FLEET_STRIDE)
    {
        g_posChecked = TRUE;
        return FALSE;
    }
    const INT32* london = (const INT32*)(base + RVA_PORTS + 0x14);
    const INT32* fleet0 = (const INT32*)(base + RVA_FLEETS);
    // 타이틀 화면처럼 게임 데이터가 아직 안 올라왔으면(항구 좌표가 0) 판정을 미룬다.
    // 여기서 '버전이 다르다'로 굳혀 버리면 그 판은 끝까지 내 위치가 안 나온다.
    if (london[0] == 0 && london[1] == 0)
        return FALSE;
    g_posChecked = TRUE;
    g_posOk = london[0] == 20080 && london[1] == 4272 && fleet0[0] == 0;
    Dh4Log(TAG, g_posOk ? L"내 위치 표시 사용" : L"게임 버전이 달라 내 위치 표시는 끈다");
    return g_posOk;
}

/// 플레이어 함대 위치(칸 단위). 게임 시작 전(좌표가 0)이면 FALSE.
BOOL PlayerPos(double* x, double* y)
{
    if (!PosSupported())
        return FALSE;
    const INT32* p = (const INT32*)((BYTE*)GetModuleHandleW(NULL) + RVA_FLEETS + FLEET_POS);
    INT32 px = p[0], py = p[1];
    if (px <= 0 || py <= 0 || px >= MAP_W * 16 || py >= MAP_H * 16)
        return FALSE;
    *x = px / 16.0;
    *y = py / 16.0;
    return TRUE;
}

/// 내 위치를 화면 가운데로.
static BOOL CenterOnPlayer(int cw, int ch)
{
    double px, py;
    if (!PlayerPos(&px, &py))
        return FALSE;
    g_ox = px - cw / g_scale / 2;
    g_oy = py - ch / g_scale / 2;
    ClampView(cw, ch);
    return TRUE;
}

// ── 가운데 고정 설정 ─────────────────────────────────────────────────────────

static void IniPath(wchar_t* out, size_t cch)
{
    wchar_t dir[MAX_PATH];
    Dh4UtilDir(dir, MAX_PATH);
    _snwprintf(out, cch, L"%s\\worldmap.ini", dir);
    out[cch - 1] = 0;
}

static void LoadFollow(void)
{
    wchar_t path[MAX_PATH];
    IniPath(path, MAX_PATH);
    g_follow = GetPrivateProfileIntW(L"WorldMap", L"Follow", 1, path) != 0;
    g_clouds = GetPrivateProfileIntW(L"WorldMap", L"Clouds", 1, path) != 0;
}

static void SaveClouds(void)
{
    wchar_t path[MAX_PATH];
    IniPath(path, MAX_PATH);
    WritePrivateProfileStringW(L"WorldMap", L"Clouds", g_clouds ? L"1" : L"0", path);
}

static void SaveFollow(void)
{
    wchar_t path[MAX_PATH];
    IniPath(path, MAX_PATH);
    WritePrivateProfileStringW(L"WorldMap", L"Follow", g_follow ? L"1" : L"0", path);
}

static void UpdateTitle(void)
{
    // 배율 100% = 타일 원본 크기(칸당 32px)
    static wchar_t last[256];
    wchar_t t[256];
    _snwprintf(t, 256, kTitleFmt, (int)(g_scale * 100.0 / TILE + 0.5), g_follow ? L"켬" : L"끔",
               g_clouds ? L"켬" : L"끔");
    t[255] = 0;
    if (g_wnd && wcscmp(t, last) != 0)
    {
        SetWindowTextW(g_wnd, t);
        wcscpy(last, t);
    }
}

/// 지금 내 위치를 따라가야 하는가
static BOOL Following(void)
{
    return g_follow && !g_followPaused;
}

// ── 구름 (게임의 Weather.dk4) ────────────────────────────────────────────────
//
// Weather.dk4(GT1G) 텍스처 5~10 이 바다 화면에 떠다니는 구름 그림이다(흰/회색 x 큰·중간·작은).
// 지도 위에 반투명으로 얹고 바다에 옅은 그림자를 드리운다. 구름은 화면 크기의 '하늘'에 떠 있고
// 바람에 천천히 흘러간다. 지도를 옮기면 지도보다 덜 움직여(칸당 몇 px) 높은 하늘처럼 보이고,
// 확대·축소해도 튀지 않는다. 지명·항로·내 배보다 아래에 그려 글씨를 가리지 않는다.

typedef struct { UINT32* px; int w, h; } Sprite;   // premultiplied ARGB

#define CLOUD_TEX_FIRST 5
#define CLOUD_KINDS     6
#define CLOUD_N         14
#define SKY_MARGIN      420

typedef struct { float x, y; int kind; int size; float alpha; Sprite img; } Cloud;

static Sprite g_cloudSrc[CLOUD_KINDS];
static BOOL g_cloudLoaded, g_cloudFailed;
static Cloud g_cloud[CLOUD_N];
static int g_skyW, g_skyH;

/// GT1G 파일 f 의 index 번째 BC3 텍스처를 premultiplied ARGB 로.
static BOOL LoadG1T(const BYTE* f, DWORD n, int index, Sprite* out)
{
    if (!f || n < 0x20 || memcmp(f, "GT1G", 4) != 0)
        return FALSE;
    UINT32 tableOff = *(const UINT32*)(f + 0x0C), count = *(const UINT32*)(f + 0x10);
    if ((UINT32)index >= count || tableOff + 4 * (index + 1) > n)
        return FALSE;
    UINT32 t = tableOff + *(const UINT32*)(f + tableOff + 4 * index);
    if (t + 0x20 >= n || f[t + 1] != 0x5B)
        return FALSE;
    UINT32 w, h, data;
    BYTE dim = f[t + 2];
    if (dim)
    {
        w = 1u << (dim & 15);
        h = 1u << (dim >> 4);
        data = t + 8;
    }
    else
    {
        UINT32 ext = *(const UINT32*)(f + t + 8);
        w = *(const UINT32*)(f + t + 8 + 0x0C);
        h = *(const UINT32*)(f + t + 8 + 0x10);
        data = t + 8 + ext;
    }
    if (!w || !h || (w & 3) || (h & 3) || w > 4096 || h > 4096 || (UINT64)data + (UINT64)w * h > n)
        return FALSE;
    UINT32* px = (UINT32*)malloc(sizeof(UINT32) * w * h);
    if (!px)
        return FALSE;
    DecodeBc3(f + data, (int)w, (int)h, px);
    for (UINT32 i = 0; i < w * h; i++)
    {
        UINT32 c = px[i], a = c >> 24;
        px[i] = (a << 24) | ((((c >> 16) & 255) * a / 255) << 16)
              | ((((c >> 8) & 255) * a / 255) << 8) | ((c & 255) * a / 255);
    }
    out->px = px;
    out->w = (int)w;
    out->h = (int)h;
    return TRUE;
}

/// src 를 너비 dw 로 줄인(늘린) 새 그림. 상자 평균이라 줄여도 부드럽다.
static BOOL ScaleSprite(const Sprite* src, int dw, Sprite* out)
{
    int dh = src->h * dw / src->w;
    if (dw < 4 || dh < 4)
        return FALSE;
    UINT32* px = (UINT32*)malloc(sizeof(UINT32) * dw * dh);
    if (!px)
        return FALSE;
    for (int y = 0; y < dh; y++)
    {
        int sy0 = y * src->h / dh, sy1 = (y + 1) * src->h / dh;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        for (int x = 0; x < dw; x++)
        {
            int sx0 = x * src->w / dw, sx1 = (x + 1) * src->w / dw;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            UINT32 a = 0, r = 0, g = 0, bb = 0, cnt = 0;
            for (int yy = sy0; yy < sy1; yy++)
                for (int xx = sx0; xx < sx1; xx++)
                {
                    UINT32 c = src->px[yy * src->w + xx];
                    a += c >> 24; r += (c >> 16) & 255; g += (c >> 8) & 255; bb += c & 255; cnt++;
                }
            px[y * dw + x] = ((a / cnt) << 24) | ((r / cnt) << 16) | ((g / cnt) << 8) | (bb / cnt);
        }
    }
    out->px = px;
    out->w = dw;
    out->h = dh;
    return TRUE;
}

static BOOL LoadClouds(void)
{
    if (g_cloudLoaded) return TRUE;
    if (g_cloudFailed) return FALSE;
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    GameDir(dir, MAX_PATH);
    _snwprintf(path, MAX_PATH, L"%s\\Weather.dk4", dir);
    path[MAX_PATH - 1] = 0;
    DWORD n = 0;
    BYTE* f = ReadAll(path, &n);
    BOOL ok = f != NULL;
    for (int k = 0; ok && k < CLOUD_KINDS; k++)
        ok = LoadG1T(f, n, CLOUD_TEX_FIRST + k, &g_cloudSrc[k]);
    free(f);
    if (!ok)
    {
        g_cloudFailed = TRUE;
        Dh4Log(TAG, L"Weather.dk4 구름 그림을 읽지 못했다 — 구름 효과는 끈다");
        return FALSE;
    }
    g_cloudLoaded = TRUE;
    return TRUE;
}

/// 하늘(화면 + 여백) 크기가 바뀌면 구름을 새로 흩뿌린다. 같은 크기면 같은 배치(고정 시드).
static void LayoutClouds(int w, int h)
{
    int sw = w + 2 * SKY_MARGIN, sh = h + 2 * SKY_MARGIN;
    if (sw == g_skyW && sh == g_skyH)
        return;
    g_skyW = sw;
    g_skyH = sh;
    UINT32 seed = 0x1234567u;
#define RND() (seed = seed * 1103515245u + 12345u, (seed >> 8) & 0xFFFF)
    for (int i = 0; i < CLOUD_N; i++)
    {
        Cloud* c = &g_cloud[i];
        free(c->img.px);
        c->img.px = NULL;
        c->x = (float)(RND() % sw);
        c->y = (float)(RND() % sh);
        // 흰 구름이 더 많게: 0,2,4 = 흰색, 1,3,5 = 회색
        int big = RND() % 3;                  // 0 큰, 1 중간, 2 작은
        int gray = (RND() % 3) == 0;
        c->kind = big * 2 + gray;
        int base = big == 0 ? 300 : big == 1 ? 240 : 120;
        c->size = base + (int)(RND() % (base / 2));
        c->alpha = 0.68f + (RND() % 18) / 100.0f;
        ScaleSprite(&g_cloudSrc[c->kind], c->size, &c->img);
    }
#undef RND
}

static void DrawClouds(int w, int h)
{
    if (!g_clouds || !g_px || !LoadClouds())
        return;
    LayoutClouds(w, h);

    double t = GetTickCount64() / 1000.0;
    // 바람(px/초)과 시차: 지도 가운데가 한 칸 움직일 때 구름은 6px 움직인다
    double cxCells = g_ox + w / g_scale / 2, cyCells = g_oy + h / g_scale / 2;
    double shiftX = t * 14.0 - cxCells * 6.0, shiftY = t * 3.0 - cyCells * 6.0;

    for (int pass = 0; pass < 2; pass++)   // 0 = 그림자, 1 = 구름
    {
        for (int i = 0; i < CLOUD_N; i++)
        {
            const Cloud* c = &g_cloud[i];
            if (!c->img.px) continue;
            double fx = fmod(c->x + shiftX, (double)g_skyW), fy = fmod(c->y + shiftY, (double)g_skyH);
            if (fx < 0) fx += g_skyW;
            if (fy < 0) fy += g_skyH;
            int x0 = (int)fx - SKY_MARGIN, y0 = (int)fy - SKY_MARGIN;
            if (pass == 0) { x0 += c->size / 8; y0 += c->size / 5; }   // 그림자는 오른쪽 아래로
            int am = (int)(c->alpha * 256);
            for (int y = 0; y < c->img.h; y++)
            {
                int dy = y0 + y;
                if (dy < 0 || dy >= h) continue;
                const UINT32* srow = c->img.px + (size_t)y * c->img.w;
                UINT32* drow = g_px + (size_t)dy * w;
                for (int x = 0; x < c->img.w; x++)
                {
                    int dx = x0 + x;
                    if (dx < 0 || dx >= w) continue;
                    UINT32 sp = srow[x], a = sp >> 24;
                    if (!a) continue;
                    UINT32 d = drow[dx];
                    if (pass == 0)
                    {
                        // 그림자: 최대 20% 어둡게
                        UINT32 k = 256 - (a * am / 256) * 52 / 256;
                        UINT32 rb = ((d & 0x00FF00FFu) * k >> 8) & 0x00FF00FFu;
                        UINT32 g = ((d & 0x0000FF00u) * k >> 8) & 0x0000FF00u;
                        drow[dx] = rb | g;
                    }
                    else
                    {
                        UINT32 sa = a * am >> 8;   // 투명도까지 곱한 알파
                        UINT32 sr = ((sp >> 16) & 255) * am >> 8, sg = ((sp >> 8) & 255) * am >> 8,
                               sb = (sp & 255) * am >> 8;
                        UINT32 ia = 255 - sa;
                        UINT32 r = sr + ((d >> 16) & 255) * ia / 255;
                        UINT32 g = sg + ((d >> 8) & 255) * ia / 255;
                        UINT32 bl = sb + (d & 255) * ia / 255;
                        drow[dx] = (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (bl > 255 ? 255 : bl);
                    }
                }
            }
        }
    }
}

// ── 렌더 ─────────────────────────────────────────────────────────────────────

static void EnsureBuffer(HDC ref, int w, int h)
{
    if (g_dib && g_bw == w && g_bh == h)
        return;
    if (g_dib) DeleteObject(g_dib);
    if (!g_memDC) g_memDC = CreateCompatibleDC(ref);

    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // 위에서 아래로
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g_dib = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, (void**)&g_px, NULL, 0);
    SelectObject(g_memDC, g_dib);
    g_bw = w;
    g_bh = h;
}

static void Render(int w, int h)
{
    if (!g_px || w <= 0 || h <= 0)
        return;

    // 배율에 맞는 타일 크기 고르기: 화면상 칸 크기 이상인 가장 작은 밉(없으면 평균색)
    int level = -1, ts = 0;
    for (int k = MIP_LEVELS - 1; k >= 0; k--)
    {
        int size = TILE >> k;
        if (size >= g_scale || k == 0) { level = k; ts = size; break; }
    }
    if (g_scale < 1.5) level = -1; // 칸이 1px 남짓이면 무늬가 안 보이니 평균색
    const UINT32* mip = level >= 0 ? g_mip[level] : NULL;

    // 열마다 지도 x 칸과 타일 안 x 픽셀을 미리 구한다
    int* colCell = (int*)malloc(sizeof(int) * w);
    int* colSub = (int*)malloc(sizeof(int) * w);
    int* colSea = (int*)malloc(sizeof(int) * w);
    if (!colCell || !colSub || !colSea) { free(colCell); free(colSub); free(colSea); return; }
    for (int sx = 0; sx < w; sx++)
    {
        double wx = g_ox + (sx + 0.5) / g_scale;
        double fx = floor(wx);
        int cx = (int)fx % MAP_W;
        if (cx < 0) cx += MAP_W;
        colCell[sx] = cx;
        int sub = (int)((wx - fx) * (ts ? ts : 1));
        colSub[sx] = sub < 0 ? 0 : (ts && sub > ts - 1 ? ts - 1 : sub);
        colSea[sx] = (cx % SEA_CELLS) * ts + colSub[sx]; // 바다 텍스처 안 x
    }
    // 바다 텍스처는 지도 좌표에 붙어 SEA_CELLS 칸마다 반복된다(게임과 같은 방식)
    int seaSize = SEA_CELLS * ts;
    const UINT32* sea = level >= 0 ? g_sea[level] : NULL;

    for (int sy = 0; sy < h; sy++)
    {
        UINT32* row = g_px + (size_t)sy * w;
        double wy = g_oy + (sy + 0.5) / g_scale;
        if (wy < 0 || wy >= MAP_H)
        {
            for (int sx = 0; sx < w; sx++) row[sx] = OUT_COLOR;
            continue;
        }
        double fy = floor(wy);
        int cy = (int)fy;
        int suby = (int)((wy - fy) * (ts ? ts : 1));
        if (ts && suby > ts - 1) suby = ts - 1;
        const UINT16* cells = g_cells + (size_t)cy * MAP_W;

        if (mip)
        {
            size_t tsz = (size_t)ts * ts;
            int rowOff = suby * ts;
            const UINT32* seaRow = sea ? sea + (size_t)((cy % SEA_CELLS) * ts + suby) * seaSize : NULL;
            for (int sx = 0; sx < w; sx++)
            {
                UINT32 s = seaRow ? seaRow[colSea[sx]] : g_seaAvg;
                UINT16 v = cells[colCell[sx]];
                row[sx] = v < TILE_COUNT ? Over(mip[v * tsz + rowOff + colSub[sx]], s) : s;
            }
        }
        else
        {
            for (int sx = 0; sx < w; sx++)
            {
                UINT16 v = cells[colCell[sx]];
                row[sx] = v < TILE_COUNT ? Over(g_avg[v], g_seaAvg) : g_seaAvg;
            }
        }
    }
    free(colCell);
    free(colSub);
    free(colSea);
}

// 항구 점과 이름을 렌더 버퍼(g_memDC) 위에 그린다
static void DrawPorts(int w, int h)
{
    if (!g_font)
        g_font = CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                             DEFAULT_PITCH, L"Malgun Gothic");

    BOOL names = g_scale >= 0.9;                 // 너무 작으면 이름은 빼고 점만
    int r = g_scale >= 4 ? 5 : (g_scale >= 1.5 ? 4 : 3);

    HGDIOBJ oldFont = SelectObject(g_memDC, g_font);
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
    HBRUSH brush = CreateSolidBrush(RGB(230, 50, 40));
    HGDIOBJ oldPen = SelectObject(g_memDC, pen);
    HGDIOBJ oldBrush = SelectObject(g_memDC, brush);
    SetBkMode(g_memDC, TRANSPARENT);

    for (int i = 0; i < PORT_COUNT; i++)
    {
        double sy = (kPorts[i].y + 0.5 - g_oy) * g_scale;
        if (sy < -20 || sy > h + 20)
            continue;
        // 동서가 이어져 있으니 한 바퀴 앞뒤도 본다
        for (int wrap = -1; wrap <= 1; wrap++)
        {
            double sx = (kPorts[i].x + 0.5 + wrap * MAP_W - g_ox) * g_scale;
            if (sx < -100 || sx > w + 20)
                continue;
            int x = (int)sx, y = (int)sy;
            Ellipse(g_memDC, x - r, y - r, x + r + 1, y + r + 1);
            if (names)
            {
                const wchar_t* t = kPorts[i].name;
                int len = (int)wcslen(t), tx = x + r + 3, ty = y - 8;
                SetTextColor(g_memDC, RGB(20, 14, 8));
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++)
                        if (dx || dy) TextOutW(g_memDC, tx + dx, ty + dy, t, len);
                SetTextColor(g_memDC, RGB(255, 244, 214));
                TextOutW(g_memDC, tx, ty, t, len);
            }
        }
    }

    SelectObject(g_memDC, oldPen);
    SelectObject(g_memDC, oldBrush);
    SelectObject(g_memDC, oldFont);
    DeleteObject(pen);
    DeleteObject(brush);
}

// 내 위치: 노란 원 + 흰 테두리 + '내 위치' 글자
// ── 기함 배 그림 ─────────────────────────────────────────────────────────────
//
// 함대 표(RVA_FLEETS) 0번 = 플레이어 함대. +0x10 부터 0x10 간격으로 배 칸 5개, 각 칸 첫 바이트가
// 배 번호(0~206, 그 이상은 빈 칸). 첫 칸이 기함.
// 배 표 RVA 0x42cb8b0, 배 하나 128바이트, +0x49 = 배 종류(0~33, 빈 배는 40).
// ship.dk4(GT1G) 의 텍스처 0~33 이 배 종류 순서와 같은 바다 스프라이트(128 x 1536, BC3).
// 한 장에 128x128 프레임이 세로로 12개: 0 = 뱃머리 북쪽, 4 = 서쪽, 8 = 남쪽(22.5도 간격),
// 9~11 = 침몰. 동쪽 반은 좌우를 뒤집어 쓴다.
#define RVA_SHIPS      0x42cb8b0
#define SHIP_STRIDE    0x80
#define SHIP_COUNT     207
#define SHIP_TYPE_OFF  0x49
#define SHIP_TYPES     34
#define SPR            128      // 프레임 한 변
#define SPR_FRAMES     9        // 방향 프레임 수(0~8)

static UINT32* g_shipSpr;        // SPR x (SPR*SPR_FRAMES), premultiplied ARGB
static int g_shipSprType = -1;   // g_shipSpr 에 들어 있는 배 종류
static BOOL g_shipSprFailed[SHIP_TYPES];

/// 지금 기함의 배 종류(0~33). 못 읽으면 -1.
static int FlagshipType(void)
{
    if (!PosSupported())
        return -1;
    BYTE* base = (BYTE*)GetModuleHandleW(NULL);
    int id = base[RVA_FLEETS + 0x10];
    if (id >= SHIP_COUNT)
        return -1;
    BYTE* rec = base + RVA_SHIPS + (size_t)id * SHIP_STRIDE;
    // 배 표가 맞는지: 모든 배 레코드는 같은 vtable 로 시작한다
    if (*(UINT64*)rec == 0 || *(UINT64*)rec != *(UINT64*)(base + RVA_SHIPS))
        return -1;
    int type = rec[SHIP_TYPE_OFF];
    return type < SHIP_TYPES ? type : -1;
}

/// ship.dk4 에서 배 종류 type 의 방향 프레임 9장을 읽는다.
static BOOL LoadShipSprite(int type)
{
    if (type == g_shipSprType && g_shipSpr)
        return TRUE;
    if (type < 0 || type >= SHIP_TYPES || g_shipSprFailed[type])
        return FALSE;

    wchar_t dir[MAX_PATH], path[MAX_PATH];
    GameDir(dir, MAX_PATH);
    _snwprintf(path, MAX_PATH, L"%s\\ship.dk4", dir);
    path[MAX_PATH - 1] = 0;
    DWORD n = 0;
    BYTE* f = ReadAll(path, &n);
    BOOL ok = FALSE;
    if (f && n > 0x20 && memcmp(f, "GT1G", 4) == 0)
    {
        UINT32 tableOff = *(UINT32*)(f + 0x0C), count = *(UINT32*)(f + 0x10);
        if ((UINT32)type < count && tableOff + 4 * (type + 1) <= n)
        {
            UINT32 t = tableOff + *(UINT32*)(f + tableOff + 4 * type);
            // 헤더 8바이트 + 확장 헤더(크기, ..., +0x0C 너비, +0x10 높이)
            if (t + 0x20 < n && f[t + 1] == 0x5B && f[t + 2] == 0)
            {
                UINT32 ext = *(UINT32*)(f + t + 8);
                UINT32 w = *(UINT32*)(f + t + 8 + 0x0C), h = *(UINT32*)(f + t + 8 + 0x10);
                UINT32 data = t + 8 + ext;
                UINT64 need = (UINT64)w * SPR * SPR_FRAMES; // BC3 = 1바이트/픽셀
                if (w == SPR && h >= SPR * SPR_FRAMES && data + need <= n)
                {
                    UINT32* px = (UINT32*)malloc(sizeof(UINT32) * SPR * SPR * SPR_FRAMES);
                    if (px)
                    {
                        DecodeBc3(f + data, SPR, SPR * SPR_FRAMES, px);
                        for (int i = 0; i < SPR * SPR * SPR_FRAMES; i++) // premultiply
                        {
                            UINT32 c = px[i], a = c >> 24;
                            px[i] = (a << 24) | ((((c >> 16) & 255) * a / 255) << 16)
                                  | ((((c >> 8) & 255) * a / 255) << 8) | ((c & 255) * a / 255);
                        }
                        free(g_shipSpr);
                        g_shipSpr = px;
                        g_shipSprType = type;
                        ok = TRUE;
                    }
                }
            }
        }
    }
    free(f);
    if (!ok)
    {
        g_shipSprFailed[type] = TRUE;
        Dh4Log(TAG, L"ship.dk4 에서 배 종류 %d 그림을 못 읽었다 — 그린 배 모양으로 대신한다", type);
    }
    return ok;
}

/// 방향(라디안) → 프레임 번호와 좌우 뒤집기.
static int ShipFrame(double heading, BOOL* mirror)
{
    double deg = heading * 180.0 / 3.14159265358979;   // 0 = 동, 90 = 남, ±180 = 서, -90 = 북
    int frame;
    if (deg >= 90 || deg <= -90)
    {
        double psi = deg < 0 ? deg + 360 : deg;          // 90(남) ~ 270(북)
        frame = (int)floor((270 - psi) / 22.5 + 0.5);
        *mirror = FALSE;
    }
    else
    {
        frame = (int)floor((90 + deg) / 22.5 + 0.5);     // 동쪽 반: 서쪽 그림을 뒤집는다
        *mirror = TRUE;
    }
    return frame < 0 ? 0 : frame > 8 ? 8 : frame;
}

/// 배 그림을 (cx, cy) 에 size px 로 얹는다(쌍선형 보간, 알파 합성).
static void BlitShip(int frame, BOOL mirror, int cx, int cy, int size, int w, int h)
{
    const UINT32* src = g_shipSpr + (size_t)frame * SPR * SPR;
    // 배 몸통이 프레임 가운데보다 조금 아래에 있어 기준점을 (64, 76) 으로 둔다
    int x0 = cx - size / 2, y0 = cy - size * 76 / SPR;
    double k = (double)SPR / size;
    for (int y = 0; y < size; y++)
    {
        int dy = y0 + y;
        if (dy < 0 || dy >= h) continue;
        double sy = (y + 0.5) * k - 0.5;
        int iy = (int)floor(sy);
        double fy = sy - iy;
        for (int x = 0; x < size; x++)
        {
            int dx = x0 + x;
            if (dx < 0 || dx >= w) continue;
            double sx = (x + 0.5) * k - 0.5;
            if (mirror) sx = SPR - 1 - sx;
            int ix = (int)floor(sx);
            double fx = sx - ix;
            double wts[4] = { (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy };
            double ch[4] = { 0, 0, 0, 0 };
            for (int q = 0; q < 4; q++)
            {
                int qx = ix + (q & 1), qy = iy + (q >> 1);
                if (qx < 0 || qx >= SPR || qy < 0 || qy >= SPR) continue;
                UINT32 c = src[qy * SPR + qx];
                ch[0] += (c >> 24) * wts[q];
                ch[1] += ((c >> 16) & 255) * wts[q];
                ch[2] += ((c >> 8) & 255) * wts[q];
                ch[3] += (c & 255) * wts[q];
            }
            UINT32 a = (UINT32)(ch[0] + 0.5);
            if (a == 0) continue;
            UINT32 t = (a << 24) | ((UINT32)(ch[1] + 0.5) << 16) | ((UINT32)(ch[2] + 0.5) << 8)
                     | (UINT32)(ch[3] + 0.5);
            UINT32* d = &g_px[(size_t)dy * w + dx];
            *d = Over(t, *d | 0xFF000000u) & 0x00FFFFFFu;
        }
    }
}

// 배가 나아가는 방향(라디안, 0 = 동쪽). 위치가 0.6칸 이상 바뀔 때마다 갱신한다.
static double g_heading;
static double g_headRefX = -1, g_headRefY = -1;

static void UpdateHeading(double px, double py)
{
    if (g_headRefX < 0)
    {
        g_headRefX = px;
        g_headRefY = py;
        return;
    }
    double dx = px - g_headRefX, dy = py - g_headRefY;
    if (dx > MAP_W / 2) dx -= MAP_W;        // 지도 좌우가 이어져 있다
    else if (dx < -MAP_W / 2) dx += MAP_W;
    double d2 = dx * dx + dy * dy;
    if (d2 > 50 * 50)                        // 항구 출항 등으로 순간이동했으면 방향은 그대로
    {
        g_headRefX = px;
        g_headRefY = py;
    }
    else if (d2 >= 0.6 * 0.6)
    {
        g_heading = atan2(dy, dx);
        g_headRefX = px;
        g_headRefY = py;
    }
}

/// 위에서 본 배 모양(뱃머리가 +x). 점들을 heading 만큼 돌려 (x, y) 에 놓는다.
static void ShipPoly(const double (*pts)[2], int n, double len, int x, int y, POINT* out)
{
    double c = cos(g_heading), s = sin(g_heading);
    for (int i = 0; i < n; i++)
    {
        double lx = pts[i][0] * len, ly = pts[i][1] * len;
        out[i].x = x + (LONG)floor(lx * c - ly * s + 0.5);
        out[i].y = y + (LONG)floor(lx * s + ly * c + 0.5);
    }
}

static void DrawPlayer(int w, int h)
{
    double px, py;
    if (!PlayerPos(&px, &py))
        return;
    g_lastPx = px;
    g_lastPy = py;
    UpdateHeading(px, py);

    double len = g_scale >= 16 ? 24 : g_scale >= 4 ? 18 : (g_scale >= 1.5 ? 14 : 12); // 배 반 길이(px)
    double sy = (py - g_oy) * g_scale;
    if (sy < -30 || sy > h + 30)
        return;

    // 선체(뱃머리 뾰족, 고물 각짐)와 돛 두 장(선체를 가로지르는 막대)
    static const double hull[][2] = {
        { 1.00, 0.00 }, { 0.55, 0.42 }, { -0.75, 0.42 }, { -0.95, 0.26 },
        { -0.95, -0.26 }, { -0.75, -0.42 }, { 0.55, -0.42 },
    };
    static const double sail1[][2] = { { 0.22, -0.66 }, { 0.42, -0.60 }, { 0.42, 0.60 }, { 0.22, 0.66 } };
    static const double sail2[][2] = { { -0.46, -0.76 }, { -0.22, -0.70 }, { -0.22, 0.70 }, { -0.46, 0.76 } };
    POINT pt[8];

    HGDIOBJ oldFont = SelectObject(g_memDC, g_font);
    HPEN outline = CreatePen(PS_SOLID, 3, RGB(20, 14, 8));
    HPEN thin = CreatePen(PS_SOLID, 1, RGB(20, 14, 8));
    HBRUSH hullBrush = CreateSolidBrush(RGB(255, 200, 0));
    HBRUSH sailBrush = CreateSolidBrush(RGB(255, 255, 255));
    HGDIOBJ oldPen = SelectObject(g_memDC, outline);
    HGDIOBJ oldBrush = SelectObject(g_memDC, hullBrush);
    SetBkMode(g_memDC, TRANSPARENT);

    int type = FlagshipType();
    BOOL sprite = type >= 0 && LoadShipSprite(type);
    int size = g_scale >= 16 ? 84 : g_scale >= 4 ? 64 : 52;   // 배 그림 크기(px)
    BOOL mirror = FALSE;
    int frame = ShipFrame(g_heading, &mirror);

    for (int wrap = -1; wrap <= 1; wrap++)
    {
        double sx = (px + wrap * MAP_W - g_ox) * g_scale;
        if (sx < -100 || sx > w + 30)
            continue;
        int x = (int)sx, y = (int)sy;

        if (sprite)
        {
            // 바닥에 노란 고리(어디 있는지 눈에 띄게) → 배 그림 → 이름표
            HPEN ring = CreatePen(PS_SOLID, 2, RGB(255, 210, 0));
            SelectObject(g_memDC, ring);
            SelectObject(g_memDC, GetStockObject(NULL_BRUSH));
            int rx = size * 30 / 100, ry = size * 14 / 100;
            Ellipse(g_memDC, x - rx, y - ry, x + rx, y + ry);
            SelectObject(g_memDC, outline);
            DeleteObject(ring);
            GdiFlush();
            BlitShip(frame, mirror, x, y, size, w, h);

            const wchar_t* t = L"내 위치";
            int tl = (int)wcslen(t), tx = x + size * 40 / 100, ty = y - 8;
            SetTextColor(g_memDC, RGB(20, 14, 8));
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if (dx || dy) TextOutW(g_memDC, tx + dx, ty + dy, t, tl);
            SetTextColor(g_memDC, RGB(255, 220, 40));
            TextOutW(g_memDC, tx, ty, t, tl);
            continue;
        }

        SelectObject(g_memDC, outline);
        SelectObject(g_memDC, hullBrush);
        ShipPoly(hull, 7, len, x, y, pt);
        Polygon(g_memDC, pt, 7);

        SelectObject(g_memDC, thin);
        SelectObject(g_memDC, sailBrush);
        ShipPoly(sail1, 4, len, x, y, pt);
        Polygon(g_memDC, pt, 4);
        ShipPoly(sail2, 4, len, x, y, pt);
        Polygon(g_memDC, pt, 4);

        const wchar_t* t = L"내 위치";
        int tl = (int)wcslen(t), tx = x + (int)len + 6, ty = y - 8;
        SetTextColor(g_memDC, RGB(20, 14, 8));
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
                if (dx || dy) TextOutW(g_memDC, tx + dx, ty + dy, t, tl);
        SetTextColor(g_memDC, RGB(255, 220, 40));
        TextOutW(g_memDC, tx, ty, t, tl);
    }

    SelectObject(g_memDC, oldPen);
    SelectObject(g_memDC, oldBrush);
    SelectObject(g_memDC, oldFont);
    DeleteObject(outline);
    DeleteObject(thin);
    DeleteObject(hullBrush);
    DeleteObject(sailBrush);
}

static void Redraw(HWND hwnd)
{
    UpdateTitle(); // 배율이 바뀌었으면 제목 표시줄도
    InvalidateRect(hwnd, NULL, FALSE);
}

// ── 창 ───────────────────────────────────────────────────────────────────────

static void ShowMap(void)
{
    static BOOL firstOpen = TRUE;
    ULONGLONG t0 = GetTickCount64();
    if (!LoadData())
    {
        MessageBoxW(g_game, L"World.dat 를 읽지 못했습니다.\n게임 폴더에 World.dat 가 있는지 확인하세요.",
                    L"세계지도", MB_OK | MB_ICONWARNING);
        return;
    }

    InitAutoSail(); // 처음 열 때 한 번(게임이 시작된 뒤라야 버전 확인이 된다)

    HWND game = Dh4MenuGameWindow();
    // 지도 창은 게임 창의 '소유' 창으로 만들지 않는다. 소유 창은 항상 소유자 위에 떠서
    // 게임 화면을 계속 덮기 때문이다. 게임 창을 누르면 게임이 앞으로 오고, R 을 누르면
    // 지도가 다시 앞으로 온다.
    if (game != g_game)
        g_game = game;

    // 게임 창의 85% 크기로 가운데
    RECT gr;
    if (game && GetWindowRect(game, &gr))
    {
        int gw = gr.right - gr.left, gh = gr.bottom - gr.top;
        int w = gw * 85 / 100, h = gh * 85 / 100;
        if (w < 640) w = 640;
        if (h < 400) h = 400;
        SetWindowPos(g_wnd, NULL, gr.left + (gw - w) / 2, gr.top + (gh - h) / 2, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }

    RECT cr;
    GetClientRect(g_wnd, &cr);
    if (!g_viewInit)
    {
        // 처음에는 타일 원본 크기(칸당 32px, 배율 100%)로 내 주변을 보여 준다.
        // 내 위치를 못 읽으면 런던 근처. 전체는 더블클릭, 휠로 축소.
        g_scale = TILE;
        g_ox = 1255 - cr.right / g_scale / 2;
        g_oy = 267 - cr.bottom / g_scale / 2;
        ClampView(cr.right, cr.bottom);
        g_viewInit = TRUE;
    }
    else
        ClampView(cr.right, cr.bottom);
    g_followPaused = FALSE;
    CenterOnPlayer(cr.right, cr.bottom); // R 로 열 때마다 내 위치를 가운데로(배율은 그대로)
    UpdateTitle();

    ShowWindow(g_wnd, SW_SHOW);
    SetForegroundWindow(g_wnd);
    Redraw(g_wnd);
    if (firstOpen)
    {
        firstOpen = FALSE;
        UpdateWindow(g_wnd); // 첫 화면까지 그린 시간을 재려고 바로 그린다
        Dh4Log(TAG, L"처음 열기 %llu ms (데이터·자동 항해 준비·첫 그림 포함)", GetTickCount64() - t0);
    }
}

static void HideMap(void)
{
    if (!IsWindowVisible(g_wnd))
        return;
    g_dragging = FALSE;
    ReleaseCapture();
    ShowWindow(g_wnd, SW_HIDE);
    if (g_game && IsWindow(g_game))
        SetForegroundWindow(g_game);
}

static void ToggleMap(void)
{
    if (!IsWindowVisible(g_wnd))
        ShowMap();
    else if (GetForegroundWindow() == g_wnd)
        HideMap();
    else
    {
        // 열려 있지만 게임 뒤에 가려져 있으면 닫지 말고 앞으로 가져온다(내 위치를 가운데로)
        RECT cr;
        GetClientRect(g_wnd, &cr);
        g_followPaused = FALSE;
        CenterOnPlayer(cr.right, cr.bottom);
        SetForegroundWindow(g_wnd);
        Redraw(g_wnd);
    }
}

static void ZoomAt(HWND hwnd, double factor, int sx, int sy)
{
    RECT cr;
    GetClientRect(hwnd, &cr);
    double wx = g_ox + sx / g_scale, wy = g_oy + sy / g_scale;
    g_scale *= factor;
    ClampView(cr.right, cr.bottom);
    g_ox = wx - sx / g_scale;
    g_oy = wy - sy / g_scale;
    ClampView(cr.right, cr.bottom);
    if (Following())
        CenterOnPlayer(cr.right, cr.bottom); // 고정 중이면 내 위치 기준으로 확대/축소
    Redraw(hwnd);
}

// 우클릭: 근처 항구(없으면 그 바다 지점)로 자동 항해 / 자동 항해 중지
static void OnRightClick(HWND hwnd, int sx, int sy)
{
    double wx = g_ox + sx / g_scale, wy = g_oy + sy / g_scale;
    int port = -1;
    double bestPx = 18 * 18; // 화면에서 18px 안의 항구
    for (int i = 0; i < PORT_COUNT; i++)
        for (int wrap = -1; wrap <= 1; wrap++)
        {
            double px = (kPorts[i].x + 0.5 + wrap * MAP_W - g_ox) * g_scale;
            double py = (kPorts[i].y + 0.5 - g_oy) * g_scale;
            double d = (px - sx) * (px - sx) + (py - sy) * (py - sy);
            if (d < bestPx) { bestPx = d; port = i; }
        }

    enum { ID_GO = 1, ID_STOP = 2 };
    HMENU m = CreatePopupMenu();
    wchar_t text[96];
    BOOL usable = AutoSailUsable();

    // 맨 위 줄: 위도·경도(게임과 같은 계산 — 0x143250, 월드 좌표 = 칸 * 16)
    //   경도 = (x - 20000) * 18 / 2000   (+ 동경, - 서경)
    //   위도 = (y - 10000) * 9 / 1000    (- 북위, + 남위), 둘 다 정수로 버림
    if (wy >= 0 && wy < MAP_H)
    {
        double cx = port >= 0 ? kPorts[port].x + 0.5 : fmod(wx, (double)MAP_W);
        double cy = port >= 0 ? kPorts[port].y + 0.5 : wy;
        if (cx < 0) cx += MAP_W;
        int ux = (int)(cx * 16), uy = (int)(cy * 16);
        int lon = (ux >= 20000 ? ux - 20000 : 20000 - ux) * 18 / 2000;
        int lat = (uy >= 10000 ? uy - 10000 : 10000 - uy) * 9 / 1000;
        wchar_t coord[96];
        _snwprintf(coord, 96, L"%s%s%s위 %d도 · %s경 %d도",
                   port >= 0 ? kPorts[port].name : L"", port >= 0 ? L"  " : L"",
                   uy < 10000 ? L"북" : L"남", lat, ux >= 20000 ? L"동" : L"서", lon);
        coord[95] = 0;
        AppendMenuW(m, MF_STRING | MF_DISABLED, 0, coord);
        AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    }
    if (port >= 0)
        _snwprintf(text, 96, L"%s (으)로 자동 항해", kPorts[port].name);
    else
        _snwprintf(text, 96, L"여기로 자동 항해");
    text[95] = 0;
    AppendMenuW(m, MF_STRING | (usable && wy >= 0 && wy < MAP_H ? 0 : MF_GRAYED), ID_GO, text);
    if (AutoSailActive())
        AppendMenuW(m, MF_STRING, ID_STOP, L"자동 항해 중지");
    if (!usable)
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"(이 게임 버전에서는 자동 항해를 쓸 수 없습니다)");

    POINT pt = { sx, sy };
    ClientToScreen(hwnd, &pt);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);

    if (cmd == ID_GO)
    {
        if (port >= 0)
            AutoSailStart(kPorts[port].x, kPorts[port].y, kPorts[port].name);
        else
        {
            double x = fmod(wx, (double)MAP_W);
            if (x < 0) x += MAP_W;
            AutoSailStart(x, wy, NULL);
        }
    }
    else if (cmd == ID_STOP)
        AutoSailStop(L"직접 중지");
    Redraw(hwnd);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_APP_TOGGLE:
        ToggleMap();
        return 0;

    case WM_APP_AUTOSAIL:
        Redraw(hwnd);
        return 0;

    case WM_APP_STOPSAIL:
        AutoSailStop(L"메뉴에서 중지");
        return 0;

    case WM_RBUTTONUP:
        OnRightClick(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;

    case WM_APP_FOLLOW: // F 키 / ≡ 메뉴
    {
        g_follow = !g_follow;
        g_followPaused = FALSE;
        SaveFollow();
        UpdateTitle();
        Dh4Log(TAG, L"내 위치 가운데 고정: %s", g_follow ? L"켬" : L"끔");
        RECT cr;
        GetClientRect(hwnd, &cr);
        if (g_follow && IsWindowVisible(hwnd) && CenterOnPlayer(cr.right, cr.bottom))
            Redraw(hwnd);
        return 0;
    }

    case WM_CLOSE:
        HideMap(); // 닫기 버튼은 숨기기만 한다
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE)
            HideMap();
        else if (wp == VK_SPACE)
        {
            RECT cr;
            GetClientRect(hwnd, &cr);
            g_followPaused = FALSE; // 고정이 켜져 있으면 다시 따라간다
            if (CenterOnPlayer(cr.right, cr.bottom))
                Redraw(hwnd);
        }
        else if (wp == 'F')
            PostMessageW(hwnd, WM_APP_FOLLOW, 0, 0);
        else if (wp == 'C')
        {
            g_clouds = !g_clouds;
            SaveClouds();
            Redraw(hwnd);
        }
        return 0;

    case WM_SIZE:
    {
        RECT cr;
        GetClientRect(hwnd, &cr);
        if (g_viewInit) ClampView(cr.right, cr.bottom);
        Redraw(hwnd);
        return 0;
    }

    case WM_MOUSEWHEEL:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &p);
        int d = GET_WHEEL_DELTA_WPARAM(wp);
        ZoomAt(hwnd, d > 0 ? 1.25 : 0.8, p.x, p.y);
        return 0;
    }

    case WM_LBUTTONDOWN:
        g_dragging = TRUE;
        g_dragLast.x = GET_X_LPARAM(lp);
        g_dragLast.y = GET_Y_LPARAM(lp);
        SetCapture(hwnd);
        return 0;

    case WM_MOUSEMOVE:
        if (g_dragging)
        {
            int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            RECT cr;
            GetClientRect(hwnd, &cr);
            if (x != g_dragLast.x || y != g_dragLast.y)
                g_followPaused = TRUE; // 직접 옮기면 따라가기를 잠시 멈춘다(Space 로 다시)
            g_ox -= (x - g_dragLast.x) / g_scale;
            g_oy -= (y - g_dragLast.y) / g_scale;
            g_dragLast.x = x;
            g_dragLast.y = y;
            ClampView(cr.right, cr.bottom);
            Redraw(hwnd);
        }
        return 0;

    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        g_dragging = FALSE;
        if (msg == WM_LBUTTONUP) ReleaseCapture();
        return 0;

    case WM_LBUTTONDBLCLK:
    {
        RECT cr;
        GetClientRect(hwnd, &cr);
        g_followPaused = TRUE; // 전체 보기 중에는 따라가지 않는다
        FitAll(cr.right, cr.bottom);
        Redraw(hwnd);
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT)
        {
            SetCursor(LoadCursor(NULL, g_dragging ? IDC_SIZEALL : IDC_HAND));
            return TRUE;
        }
        break;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT cr;
        GetClientRect(hwnd, &cr);
        if (g_loaded && cr.right > 0 && cr.bottom > 0)
        {
            EnsureBuffer(dc, cr.right, cr.bottom);
            Render(cr.right, cr.bottom);
            DrawClouds(cr.right, cr.bottom);
            GdiFlush();
            DrawPorts(cr.right, cr.bottom);
            DrawRoute(cr.right, cr.bottom);
            DrawPlayer(cr.right, cr.bottom);
            DrawStatus(cr.right, cr.bottom);
            BitBlt(dc, 0, 0, cr.right, cr.bottom, g_memDC, 0, 0, SRCCOPY);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ── 단축키 감시 ──────────────────────────────────────────────────────────────

static BOOL ForegroundIsOurs(void)
{
    HWND fg = GetForegroundWindow();
    if (!fg) return FALSE;
    if (fg == g_wnd) return TRUE;
    HWND game = Dh4MenuGameWindow();
    return game && fg == game;
}

static VOID CALLBACK HotkeyTimer(HWND hwnd, UINT msg, UINT_PTR id, DWORD t)
{
    (void)msg; (void)id; (void)t;
    static BOOL wasDown = TRUE; // 시작할 때 눌려 있던 것은 무시
    BOOL down = (RawKey(TOGGLE_VK) & 0x8000) != 0;
    if (down && !wasDown && ForegroundIsOurs())
        PostMessageW(hwnd, WM_APP_TOGGLE, 0, 0);
    wasDown = down;

    AutoSailTick(); // 자동 항해 조타(30ms 마다)

    static int cloudTick;
    if (g_clouds && !g_cloudFailed && IsWindowVisible(hwnd) && !IsIconic(hwnd) && (++cloudTick & 1))
        InvalidateRect(hwnd, NULL, FALSE); // 구름이 흘러가게(약 16fps)

    // 지도가 열려 있는 동안 배가 움직이면 다시 그린다(0.3초마다 확인)
    static int tick;
    if (++tick >= 10)
    {
        tick = 0;
        static BOOL statusShown;
        wchar_t st[160];
        double sdx, sdy;
        BOOL showStatus = AutoSailStatus(st, 160, &sdx, &sdy);
        if (IsWindowVisible(hwnd) && (showStatus || statusShown))
            Redraw(hwnd); // 상태 줄 갱신·지우기
        statusShown = showStatus;
        double px, py;
        if (IsWindowVisible(hwnd) && PlayerPos(&px, &py) && (px != g_lastPx || py != g_lastPy))
        {
            if (Following() && !g_dragging)
            {
                RECT cr;
                GetClientRect(hwnd, &cr);
                CenterOnPlayer(cr.right, cr.bottom);
            }
            Redraw(hwnd);
        }
    }
}

static void WINAPI OnMenuOpen(void* user)
{
    (void)user;
    if (g_wnd)
        PostMessageW(g_wnd, WM_APP_TOGGLE, 0, 0);
}

static void WINAPI OnMenuStopSail(void* user)
{
    (void)user;
    if (g_wnd)
        PostMessageW(g_wnd, WM_APP_STOPSAIL, 0, 0);
}

static void WINAPI OnMenuFollow(void* user)
{
    (void)user;
    if (g_wnd)
        PostMessageW(g_wnd, WM_APP_FOLLOW, 0, 0);
}

static DWORD WINAPI WorkerThread(LPVOID unused)
{
    (void)unused;

    // 게임 창이 생길 때까지 기다린다. 런처 스텁 프로세스에는 창이 없으니 조용히 물러난다.
    HWND game = NULL;
    for (int i = 0; i < 600 && !game; i++) // 최대 60초
    {
        game = Dh4MenuGameWindow();
        if (!game) Sleep(100);
    }
    if (!game)
        return 0;
    g_game = game;

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursor(NULL, IDC_HAND);
    wc.lpszClassName = kClass;
    wc.hIcon = (HICON)GetClassLongPtrW(game, GCLP_HICON);
    RegisterClassExW(&wc);

    g_wnd = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"세계지도",
                            WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME,
                            CW_USEDEFAULT, CW_USEDEFAULT, 1280, 720,
                            NULL, NULL, wc.hInstance, NULL); // 소유자 없음(게임 위에 고정되지 않게)
    if (!g_wnd)
    {
        Dh4Log(TAG, L"지도 창을 만들지 못했다 (%lu)", GetLastError());
        return 0;
    }

    LoadFollow();
    UpdateTitle();
    SetTimer(g_wnd, 1, 30, HotkeyTimer);
    Dh4MenuAdd(L"세계지도 (R)", OnMenuOpen, NULL);
    Dh4MenuAdd(L"세계지도: 내 위치 가운데 고정 켜기/끄기 (F)", OnMenuFollow, NULL);
    Dh4MenuAdd(L"자동 항해 중지", OnMenuStopSail, NULL);
    Dh4Log(TAG, L"준비 완료 — 게임 중 R 키로 세계지도");

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0)
    {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_inst = inst;
        DisableThreadLibraryCalls(inst);
        HANDLE t = CreateThread(NULL, 0, WorkerThread, NULL, 0, NULL);
        if (t)
            CloseHandle(t);
    }
    return TRUE;
}
