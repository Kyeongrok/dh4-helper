// 자동 항해 — 대항해시대3 처럼 지도에서 목적지를 고르면 배가 알아서 간다.
//
// 대항해시대4 에는 플레이어 함대용 자동 항해가 없다(NPC 함대는 Route.dk4 의 정해진
// 항로를 따른다). 그래서 사람이 하는 것과 똑같이 '넘패드 방향키를 누른 상태'를 게임에
// 넣어 준다. 넘패드 8/6/2/4(와 대각선 7/9/3/1)는 배를 그 방향으로 돌리는 키이고, 누르고
// 있으면 1~2초에 걸쳐 그쪽으로 선회한다(실측).
//
// ── DK4HD_kr.exe v1.0.2 에서 찾은 것 (RVA) ───────────────────────────────────
//   0x429a0   키 폴링 FUN_1400429a0(obj). GetAsyncKeyState 결과를 논리 버튼 비트로 바꿔
//             [obj+0x88] / [obj+0x8c] 에 OR 한다. 버튼 4=위(넘8·↑) 5=오른쪽(넘6)
//             6=아래(넘2·↓) 7=왼쪽(넘4), 8=← 9=→. 대각선은 두 비트를 같이 켠다.
//   0x195880  바다 씬 루프(COceanScene, 0x1aba70)가 '매 프레임' 부르는 함수(호출 지점
//             0x1abc3f 하나뿐). 메뉴·대화·전투 창이 뜨면 그 창이 자기 루프를 돌아서
//             이 함수가 불리지 않는다.
//   0x205370 / 0x95510  바다 씬 모드 = F95510(F205370(scene)). 0 이 평소 항해.
//
// 그래서 '지난 키 폴링 이후 바다 프레임이 한 번 돌았고 모드가 0' 일 때만 방향 비트를
// 넣는다. 대화 창이 뜬 프레임에는 넣지 않으므로 메뉴 커서가 움직이는 일이 없다.
// 사용자가 방향키(버튼 4~9)를 직접 누르면 그 즉시 자동 항해를 멈춘다.
//
// 경로: World.dat 칸 중 타일 평균 불투명도가 60% 이하인 칸을 바다로 보고 A* 로 찾는다
// (이 기준으로 항구 97곳이 모두 이어지고, 수에즈를 가로지르는 등의 샛길은 생기지
// 않는 것을 확인했다). 해안 가까운 칸은 비용을 올려 먼바다로 다니게 한다.
// 돛은 게임의 돛 자동 조종(FUN_1401bdae0)과 같은 식으로 바다 프레임마다 맞춘다(TrimSail).
// 조타 결정(어느 방향을 누를지)은 지도 창 스레드의 30ms 타이머가 하고, 게임 스레드의
// 후크는 그 비트를 OR 하기만 한다.

#include <windows.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "MinHook.h"
#include "dh4log.h"
#include "autosail.h"

#define TAG L"AutoSail"

#define MAP_W 2500
#define MAP_H 1250
#define N_CELLS (MAP_W * MAP_H)

#define RVA_POLL        0x429a0
#define RVA_SEAFRAME    0x195880
#define RVA_SCENE_SUB   0x205370
#define RVA_SCENE_MODE  0x95510
#define RVA_SEAFRAME_CALL 0x1abc3f  // E8 → thunk 0x10190 → 0x195880
#define RVA_SEAFRAME_THUNK 0x10190
#define RVA_POLL_CALL   0x42abc     // 0x429a0 안의 첫 버튼 호출: E8 → thunk 0x3fc6 → 0x427d0
#define RVA_BTN_THUNK   0x3fc6
#define RVA_BTN         0x427d0

// 돛 자동 조종 — 게임 자신의 돛 자동 조종 FUN_1401bdae0(&뱃머리, &풍향) 과 같은 계산.
//   배 이동 함수 FUN_1401b5d50 의 디버그 지역변수 이름표(_RTC 설명자 0x140582348:
//   cShipAngle, cWindAngle, iWindVelocity, cSailAngle, cSailToWindAngle ...)로 찾았다.
#define RVA_FLEET_OBJ   0x1b1530   // FUN_1401b1530() → 내 함대 객체, [+9] = 돛 각도(배 기준, 0~255)
#define RVA_SHIPS_OBJ   0x1b14f0   // FUN_1401b14f0() → 함대 배 목록
#define RVA_SHIP_AT     0xf5c80    // FUN_1400f5c80(목록, i) → 배, [+0x24] = 뱃머리 각도
#define RVA_WIND_GET    0x2b3cb0   // FUN_1402b3cb0(날씨, &풍향, &풍속)
#define RVA_WEATHER     0x42baf20  // 날씨 관리자(FUN_1402b0d10 이 돌려주는 전역)
#define RVA_GAME_TRIM   0x1bdae0   // 게임의 돛 자동 조종(주소 확인용)

#define BTN_UP    (1u << 4)
#define BTN_RIGHT (1u << 5)
#define BTN_DOWN  (1u << 6)
#define BTN_LEFT  (1u << 7)
#define BTN_USER_MASK 0x3F0u        // 버튼 4~9: 사용자가 누르면 자동 항해 중지

#define PASS_ALPHA 153              // 평균 불투명도 60% 이하 = 배가 다닐 수 있는 칸
#define OPEN_ALPHA 38               // 15% 이하 = 탁 트인 바다
#define COST_BASE 10

typedef void(__fastcall* PFN_Void1)(void*);
typedef void*(__fastcall* PFN_Sub)(void*);
typedef int(__fastcall* PFN_Mode)(void*);
typedef BYTE*(__fastcall* PFN_Obj0)(void);
typedef BYTE*(__fastcall* PFN_ShipAt)(void*, int);
typedef void(__fastcall* PFN_WindGet)(void*, BYTE*, int*);

static BYTE* g_base;
static PFN_Void1 g_origPoll, g_origSeaFrame;
static PFN_Sub g_sceneSub;
static PFN_Mode g_sceneMode;
static PFN_Obj0 g_fleetObj, g_shipsObj;
static PFN_ShipAt g_shipAt;
static PFN_WindGet g_windGet;
static BOOL g_usable;
static volatile LONG g_trimSail;     // 1 = 자동 항해 중이라 돛을 바람에 맞춘다

// 게임 스레드 ↔ 지도 스레드
static volatile LONG g_frameSeen;    // 지난 폴링 이후 바다 프레임이 돌았나(모드 0)
static volatile LONG g_wantBits;     // 지금 누를 버튼 비트(0 = 안 누름)
static volatile LONG g_userCancel;   // 사용자가 방향키를 눌렀다
static volatile LONGLONG g_lastSeaFrame; // 마지막 바다 프레임(GetTickCount64)

// 지도 데이터
static const UINT16* g_cells;
static BYTE g_tileAlpha[1024];
static BYTE* g_cost;                 // 칸별 이동 비용(0 = 못 감)
static HWND g_notify;

// 자동 항해 상태 (g_cs 로 보호)
static CRITICAL_SECTION g_cs;
static BOOL g_active, g_planning;
static LONG g_gen;                   // 출발할 때마다 1씩. 늦게 끝난 계산 결과를 버리는 데 쓴다
static POINT* g_path;                // 칸 좌표, x 는 0..MAP_W-1
static int g_pathLen, g_idx;
static double g_destX, g_destY;      // 최종 목적지(항구 칸이면 항구)
static wchar_t g_destName[64];
static wchar_t g_lastMsg[128];
static ULONGLONG g_lastMsgTime;
static int g_prevDir = -1;
static double g_stuckX, g_stuckY;
static ULONGLONG g_stuckTime, g_lastReplan;
static ULONGLONG g_sailMs;           // 실제로 바다 프레임이 돈 시간 누계(막힘 판정용)
static ULONGLONG g_lastTick;

// ── 게임 후크 ────────────────────────────────────────────────────────────────

/// 돛을 바람에 맞춘다(게임 스레드). 게임의 FUN_1401bdae0 과 같은 식:
///   상대각 = 풍향 - 뱃머리, 돛 = 상대각 < 0x81 ? 상대각/2 : 0x100 - (0x100-상대각)/2
static void TrimSail(void)
{
    BYTE* fleet = g_fleetObj();
    BYTE* ships = g_shipsObj();
    BYTE* ship = ships ? g_shipAt(ships, 0) : NULL;
    if (!fleet || !ship) return;
    BYTE wind = 0;
    int vel = 0;
    g_windGet(g_base + RVA_WEATHER, &wind, &vel);
    int rel = (BYTE)(wind - ship[0x24]);
    BYTE sail = (BYTE)(rel < 0x81 ? rel / 2 : 0x100 - (0x100 - rel) / 2);
    fleet[9] = sail;
}

static void __fastcall HookSeaFrame(void* scene)
{
    g_origSeaFrame(scene);
    int mode = -1;
    __try
    {
        mode = g_sceneMode(g_sceneSub(scene));
        if (mode == 0 && g_trimSail)
            TrimSail();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        mode = -1;
    }
    if (mode == 0)
    {
        InterlockedExchange(&g_frameSeen, 1);
        InterlockedExchange64(&g_lastSeaFrame, (LONGLONG)GetTickCount64());
    }
}

static void __fastcall HookPoll(void* obj)
{
    g_origPoll(obj);
    UINT32* held = (UINT32*)((BYTE*)obj + 0x8c);
    UINT32* any = (UINT32*)((BYTE*)obj + 0x88);
    LONG want = g_wantBits;
    if (want && (*held & BTN_USER_MASK))
        InterlockedExchange(&g_userCancel, 1);   // 사람이 키를 잡으면 사람에게 넘긴다
    else if (want && InterlockedExchange(&g_frameSeen, 0))
    {
        *held |= (UINT32)want;
        *any |= (UINT32)want;
        return;
    }
    InterlockedExchange(&g_frameSeen, 0);
}

static BOOL RelTarget(DWORD rva, BYTE op, DWORD* target)
{
    const BYTE* p = g_base + rva;
    if (p[0] != op) return FALSE;
    *target = (DWORD)(rva + 5 + *(const INT32*)(p + 1));
    return TRUE;
}

/// 주소가 v1.0.2 와 맞는지 호출 지점의 기계어로 확인한다.
static BOOL VerifyAddresses(void)
{
    DWORD t;
    if (!RelTarget(RVA_SEAFRAME_CALL, 0xE8, &t) || t != RVA_SEAFRAME_THUNK) return FALSE;
    if (!RelTarget(RVA_SEAFRAME_THUNK, 0xE9, &t) || t != RVA_SEAFRAME) return FALSE;
    if (!RelTarget(RVA_POLL_CALL, 0xE8, &t) || t != RVA_BTN_THUNK) return FALSE;
    if (!RelTarget(RVA_BTN_THUNK, 0xE9, &t) || t != RVA_BTN) return FALSE;
    return TRUE;
}

static BOOL InstallHooks(void)
{
    g_base = (BYTE*)GetModuleHandleW(NULL);
    __try
    {
        if (!VerifyAddresses())
        {
            Dh4Log(TAG, L"게임 버전이 달라 자동 항해는 끈다");
            return FALSE;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Dh4Log(TAG, L"주소 확인 중 예외 — 자동 항해는 끈다");
        return FALSE;
    }
    g_sceneSub = (PFN_Sub)(g_base + RVA_SCENE_SUB);
    g_sceneMode = (PFN_Mode)(g_base + RVA_SCENE_MODE);
    g_fleetObj = (PFN_Obj0)(g_base + RVA_FLEET_OBJ);
    g_shipsObj = (PFN_Obj0)(g_base + RVA_SHIPS_OBJ);
    g_shipAt = (PFN_ShipAt)(g_base + RVA_SHIP_AT);
    g_windGet = (PFN_WindGet)(g_base + RVA_WIND_GET);

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)
    {
        Dh4Log(TAG, L"MinHook 초기화 실패 (%d)", st);
        return FALSE;
    }
    if (MH_CreateHook(g_base + RVA_SEAFRAME, &HookSeaFrame, (LPVOID*)&g_origSeaFrame) != MH_OK
        || MH_CreateHook(g_base + RVA_POLL, &HookPoll, (LPVOID*)&g_origPoll) != MH_OK
        || MH_EnableHook(g_base + RVA_SEAFRAME) != MH_OK
        || MH_EnableHook(g_base + RVA_POLL) != MH_OK)
    {
        Dh4Log(TAG, L"후킹 실패 — 자동 항해는 끈다");
        MH_RemoveHook(g_base + RVA_SEAFRAME);
        MH_RemoveHook(g_base + RVA_POLL);
        return FALSE;
    }
    return TRUE;
}

// ── 지도/비용 ────────────────────────────────────────────────────────────────

static int WrapX(int x)
{
    x %= MAP_W;
    return x < 0 ? x + MAP_W : x;
}

/// 동서가 이어진 지도에서 a→b 의 x 차이(-MAP_W/2 .. MAP_W/2)
static double DX(double a, double b)
{
    double d = fmod(b - a, (double)MAP_W);
    if (d > MAP_W / 2) d -= MAP_W;
    if (d < -MAP_W / 2) d += MAP_W;
    return d;
}

static double Dist(double ax, double ay, double bx, double by)
{
    double dx = DX(ax, bx), dy = by - ay;
    return sqrt(dx * dx + dy * dy);
}

static BYTE CellAlpha(int x, int y)
{
    UINT16 v = g_cells[(size_t)y * MAP_W + WrapX(x)];
    return v < 1024 ? g_tileAlpha[v] : 0;
}

static BOOL BuildCost(void)
{
    g_cost = (BYTE*)malloc(N_CELLS);
    if (!g_cost) return FALSE;
    for (int y = 0; y < MAP_H; y++)
        for (int x = 0; x < MAP_W; x++)
        {
            BYTE a = CellAlpha(x, y);
            BYTE c = 0;
            if (a <= PASS_ALPHA)
            {
                c = COST_BASE;
                if (a > OPEN_ALPHA) c += 40;          // 해안 칸 자체
                else
                {
                    int nearLand = 0;                 // 1 = 바로 옆, 2 = 두 칸 안
                    for (int dy = -2; dy <= 2 && nearLand != 1; dy++)
                        for (int dx = -2; dx <= 2; dx++)
                        {
                            int yy = y + dy;
                            if (yy < 0 || yy >= MAP_H || CellAlpha(x + dx, yy) > OPEN_ALPHA)
                            {
                                int r = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
                                if (r == 1) { nearLand = 1; break; }
                                nearLand = 2;
                            }
                        }
                    if (nearLand == 1) c += 15;
                    else if (nearLand == 2) c += 6;
                }
            }
            g_cost[(size_t)y * MAP_W + x] = c;
        }
    return TRUE;
}

static BOOL NearestPassable(double fx, double fy, int* ox, int* oy)
{
    int cx = (int)floor(fx), cy = (int)floor(fy);
    for (int r = 0; r <= 16; r++)
    {
        double best = 1e9;
        for (int dy = -r; dy <= r; dy++)
            for (int dx = -r; dx <= r; dx++)
            {
                if (abs(dx) != r && abs(dy) != r) continue; // 테두리만
                int x = WrapX(cx + dx), y = cy + dy;
                if (y < 0 || y >= MAP_H || !g_cost[(size_t)y * MAP_W + x]) continue;
                double d = (double)dx * dx + (double)dy * dy;
                if (d < best) { best = d; *ox = x; *oy = y; }
            }
        if (best < 1e9) return TRUE;
    }
    return FALSE;
}

// ── A* ───────────────────────────────────────────────────────────────────────

typedef struct { UINT32 f, i; } HeapItem;

static void HeapPush(HeapItem** h, size_t* n, size_t* cap, HeapItem it)
{
    if (*n == *cap)
    {
        size_t nc = *cap ? *cap * 2 : 65536;
        HeapItem* p = (HeapItem*)realloc(*h, nc * sizeof(HeapItem));
        if (!p) return;
        *h = p; *cap = nc;
    }
    size_t k = (*n)++;
    while (k)
    {
        size_t parent = (k - 1) / 2;
        if ((*h)[parent].f <= it.f) break;
        (*h)[k] = (*h)[parent];
        k = parent;
    }
    (*h)[k] = it;
}

static HeapItem HeapPop(HeapItem* h, size_t* n)
{
    HeapItem top = h[0], last = h[--(*n)];
    size_t k = 0;
    for (;;)
    {
        size_t c = 2 * k + 1;
        if (c >= *n) break;
        if (c + 1 < *n && h[c + 1].f < h[c].f) c++;
        if (h[c].f >= last.f) break;
        h[k] = h[c];
        k = c;
    }
    if (*n) h[k] = last;
    return top;
}

static UINT32 Heur(int x, int y, int gx, int gy)
{
    int dx = abs(x - gx);
    if (dx > MAP_W / 2) dx = MAP_W - dx;
    int dy = abs(y - gy);
    int mn = dx < dy ? dx : dy, mx = dx < dy ? dy : dx;
    // 한 칸 최소 비용 COST_BASE*10(대각 x1.41). 1.2 배로 살짝 욕심내 계산을 빠르게 한다.
    return (UINT32)(((mx - mn) * 100 + mn * 141) * 12 / 10);
}

/// 경로를 찾아 *out 에 넣는다(시작 → 목표). 실패하면 0.
static int FindPath(int sx, int sy, int gx, int gy, POINT** out)
{
    UINT32* g = (UINT32*)malloc(sizeof(UINT32) * N_CELLS);
    INT32* par = (INT32*)malloc(sizeof(INT32) * N_CELLS);
    HeapItem* heap = NULL;
    size_t hn = 0, hcap = 0;
    int len = 0;
    *out = NULL;
    if (!g || !par) goto done;
    memset(g, 0xFF, sizeof(UINT32) * N_CELLS);

    UINT32 s = (UINT32)(sy * MAP_W + sx), goal = (UINT32)(gy * MAP_W + gx);
    g[s] = 0;
    par[s] = -1;
    HeapItem first = { Heur(sx, sy, gx, gy), s };
    HeapPush(&heap, &hn, &hcap, first);
    static const int ddx[8] = { 1, -1, 0, 0, 1, 1, -1, -1 };
    static const int ddy[8] = { 0, 0, 1, -1, 1, -1, 1, -1 };
    BOOL found = FALSE;

    while (hn)
    {
        HeapItem it = HeapPop(heap, &hn);
        UINT32 cur = it.i;
        if (cur == goal) { found = TRUE; break; }
        int cx = (int)(cur % MAP_W), cy = (int)(cur / MAP_W);
        if (it.f > g[cur] + Heur(cx, cy, gx, gy)) continue; // 이미 더 싸게 처리한 칸
        for (int k = 0; k < 8; k++)
        {
            int nx = WrapX(cx + ddx[k]), ny = cy + ddy[k];
            if (ny < 0 || ny >= MAP_H) continue;
            UINT32 ni = (UINT32)(ny * MAP_W + nx);
            BYTE c = g_cost[ni];
            if (!c) continue;
            if (k >= 4) // 대각선은 양옆이 다 뚫려 있어야(모서리 넘지 않기)
            {
                if (!g_cost[(size_t)cy * MAP_W + nx] || !g_cost[(size_t)ny * MAP_W + cx]) continue;
            }
            UINT32 ng = g[cur] + (UINT32)c * (k >= 4 ? 14 : 10);
            if (ng < g[ni])
            {
                g[ni] = ng;
                par[ni] = (INT32)cur;
                HeapItem nit = { ng + Heur(nx, ny, gx, gy), ni };
                HeapPush(&heap, &hn, &hcap, nit);
            }
        }
    }

    if (found)
    {
        for (INT32 i = (INT32)goal; i >= 0; i = par[i]) len++;
        *out = (POINT*)malloc(sizeof(POINT) * len);
        if (!*out) { len = 0; goto done; }
        int k = len;
        for (INT32 i = (INT32)goal; i >= 0; i = par[i])
        {
            k--;
            (*out)[k].x = i % MAP_W;
            (*out)[k].y = i / MAP_W;
        }
    }
done:
    free(g);
    free(par);
    free(heap);
    return len;
}

// ── 경로 계산 스레드 ─────────────────────────────────────────────────────────

typedef struct { LONG gen; double sx, sy, gx, gy; } PlanJob;

static void SetMsg(const wchar_t* fmt, const wchar_t* arg)
{
    _snwprintf(g_lastMsg, 128, fmt, arg);
    g_lastMsg[127] = 0;
    g_lastMsgTime = GetTickCount64();
}

static void Notify(void)
{
    if (g_notify) PostMessageW(g_notify, WM_APP_AUTOSAIL, 0, 0);
}

static DWORD WINAPI PlanThread(LPVOID p)
{
    PlanJob job = *(PlanJob*)p;
    free(p);

    int sx, sy, gx, gy;
    POINT* path = NULL;
    int len = 0;
    ULONGLONG t0 = GetTickCount64();
    if (NearestPassable(job.sx, job.sy, &sx, &sy) && NearestPassable(job.gx, job.gy, &gx, &gy))
        len = FindPath(sx, sy, gx, gy, &path);

    EnterCriticalSection(&g_cs);
    if (job.gen == g_gen && g_active)
    {
        g_planning = FALSE;
        if (len > 0)
        {
            free(g_path);
            g_path = path;
            g_pathLen = len;
            g_idx = 0;
            path = NULL;
            Dh4Log(TAG, L"경로 %d칸 (%llu ms) → %s", len, GetTickCount64() - t0, g_destName);
        }
        else
        {
            g_active = FALSE;
            InterlockedExchange(&g_wantBits, 0);
            InterlockedExchange(&g_trimSail, 0);
            SetMsg(L"%s 까지 가는 뱃길을 찾지 못했습니다", g_destName);
            Dh4Log(TAG, L"경로를 찾지 못했다 → %s", g_destName);
        }
    }
    LeaveCriticalSection(&g_cs);
    free(path);
    Notify();
    return 0;
}

static void StartPlanLocked(double sx, double sy)
{
    PlanJob* job = (PlanJob*)malloc(sizeof(PlanJob));
    if (!job) return;
    job->gen = g_gen;
    job->sx = sx; job->sy = sy;
    job->gx = g_destX; job->gy = g_destY;
    g_planning = TRUE;
    g_lastReplan = GetTickCount64();
    HANDLE t = CreateThread(NULL, 0, PlanThread, job, 0, NULL);
    if (t) CloseHandle(t);
    else { free(job); g_planning = FALSE; }
}

// ── 공개 함수 ────────────────────────────────────────────────────────────────

BOOL AutoSailInit(HWND notify, const UINT16* cells, const BYTE* tileAlpha)
{
    static BOOL done;
    if (done) return g_usable;
    done = TRUE;
    InitializeCriticalSection(&g_cs);
    g_notify = notify;
    g_cells = cells;
    memcpy(g_tileAlpha, tileAlpha, sizeof(g_tileAlpha));
    if (!BuildCost()) return FALSE;
    g_usable = InstallHooks();
    if (g_usable) Dh4Log(TAG, L"자동 항해 준비 완료 — 세계지도에서 항구를 우클릭");
    return g_usable;
}

BOOL AutoSailUsable(void) { return g_usable; }

BOOL AutoSailActive(void)
{
    return g_active;
}

void AutoSailStart(double x, double y, const wchar_t* name)
{
    if (!g_usable) return;
    double px, py;
    if (!PlayerPos(&px, &py))
    {
        SetMsg(L"%s지금 위치를 알 수 없어 자동 항해를 할 수 없습니다", L"");
        Notify();
        return;
    }
    EnterCriticalSection(&g_cs);
    g_gen++;
    g_active = TRUE;
    free(g_path);
    g_path = NULL;
    g_pathLen = g_idx = 0;
    g_destX = x;
    g_destY = y;
    wcsncpy(g_destName, name ? name : L"지정한 곳", 63);
    g_destName[63] = 0;
    g_prevDir = -1;
    g_stuckX = px; g_stuckY = py;
    g_stuckTime = 0;
    g_sailMs = 0;
    g_lastTick = GetTickCount64();
    g_lastMsg[0] = 0;
    InterlockedExchange(&g_userCancel, 0);
    InterlockedExchange(&g_wantBits, 0);
    StartPlanLocked(px, py);
    LeaveCriticalSection(&g_cs);
    Dh4Log(TAG, L"자동 항해 시작 → %s (%.0f, %.0f)", g_destName, x, y);
    Notify();
}

void AutoSailStop(const wchar_t* reason)
{
    if (!g_usable) return;
    EnterCriticalSection(&g_cs);
    BOOL was = g_active;
    g_active = FALSE;
    g_planning = FALSE;
    g_gen++;
    InterlockedExchange(&g_wantBits, 0);
    InterlockedExchange(&g_trimSail, 0);
    if (was && reason)
    {
        _snwprintf(g_lastMsg, 128, L"자동 항해 끝: %s", reason);
        g_lastMsg[127] = 0;
        g_lastMsgTime = GetTickCount64();
        Dh4Log(TAG, L"자동 항해 끝: %s", reason);
    }
    LeaveCriticalSection(&g_cs);
    Notify();
}

/// pos 에서 경로점 (tx,ty) 까지 탁 트인 바다로만 곧장 갈 수 있나
static BOOL ClearLine(double px, double py, double tx, double ty)
{
    double dx = DX(px, tx), dy = ty - py;
    double len = sqrt(dx * dx + dy * dy);
    int steps = (int)(len * 2) + 1;
    for (int i = 1; i <= steps; i++)
    {
        double t = (double)i / steps;
        int x = WrapX((int)floor(px + dx * t)), y = (int)floor(py + dy * t);
        if (y < 0 || y >= MAP_H) return FALSE;
        BYTE c = g_cost[(size_t)y * MAP_W + x];
        if (!c || c > COST_BASE + 6) return FALSE;
    }
    return TRUE;
}

/// 8방향 번호(0=동, 1=남동, 2=남, ... 6=북, 7=북동; y 는 아래로 증가) → 버튼 비트
static LONG DirBits(int d)
{
    static const LONG bits[8] = {
        BTN_RIGHT, BTN_RIGHT | BTN_DOWN, BTN_DOWN, BTN_DOWN | BTN_LEFT,
        BTN_LEFT, BTN_LEFT | BTN_UP, BTN_UP, BTN_UP | BTN_RIGHT };
    return bits[d & 7];
}

void AutoSailTick(void)
{
    if (!g_usable || !g_active) return;
    if (InterlockedExchange(&g_userCancel, 0))
    {
        AutoSailStop(L"방향키를 눌러 직접 조종");
        return;
    }

    double px, py;
    if (!PlayerPos(&px, &py))
    {
        InterlockedExchange(&g_wantBits, 0);
        return;
    }
    ULONGLONG now = GetTickCount64();
    BOOL sailing = now - (ULONGLONG)g_lastSeaFrame < 500;
    const wchar_t* stopReason = NULL;

    EnterCriticalSection(&g_cs);
    ULONGLONG dt = now - g_lastTick;
    g_lastTick = now;
    if (!g_active || g_planning || !g_path)
    {
        LeaveCriticalSection(&g_cs);
        InterlockedExchange(&g_wantBits, 0);
        return;
    }

    // 도착: 목적지(항구) 가까이 오면 끝. 항구로 들어가 바다 화면이 멈춘 경우도 도착으로 본다.
    double dDest = Dist(px, py, g_destX, g_destY);
    if (dDest < 1.5 || (!sailing && dDest < 4.5 && now - (ULONGLONG)g_lastSeaFrame > 1500))
        stopReason = L"도착";

    // 경로에서 지금 위치와 가장 가까운 점으로 진행도를 옮긴다
    int best = g_idx;
    double bestD = 1e9;
    int lim = g_idx + 80 < g_pathLen ? g_idx + 80 : g_pathLen;
    for (int i = g_idx; i < lim; i++)
    {
        double d = Dist(px, py, g_path[i].x + 0.5, g_path[i].y + 0.5);
        if (d < bestD) { bestD = d; best = i; }
    }
    g_idx = best;

    // 경로에서 많이 벗어나면(바람·충돌·사람 조작) 지금 자리에서 다시 계산
    if (!stopReason && bestD > 10 && now - g_lastReplan > 4000)
    {
        g_path = (free(g_path), NULL);
        g_pathLen = g_idx = 0;
        StartPlanLocked(px, py);
        LeaveCriticalSection(&g_cs);
        InterlockedExchange(&g_wantBits, 0);
        Notify();
        return;
    }

    // 조준점: 탁 트인 바다로 곧장 갈 수 있는 가장 먼 경로점(최대 24칸 앞). 경로 끝이면 항구.
    double tx, ty;
    if (g_idx >= g_pathLen - 2)
    {
        tx = g_destX + 0.5;
        ty = g_destY + 0.5;
    }
    else
    {
        int j = g_idx + 24 < g_pathLen - 1 ? g_idx + 24 : g_pathLen - 1;
        for (; j > g_idx + 1; j--)
            if (ClearLine(px, py, g_path[j].x + 0.5, g_path[j].y + 0.5))
                break;
        tx = g_path[j].x + 0.5;
        ty = g_path[j].y + 0.5;
    }

    // 막힘: 바다 화면이 도는데 10초 동안 거의 안 움직이면 포기
    if (!stopReason && sailing)
    {
        g_sailMs += dt;
        if (Dist(px, py, g_stuckX, g_stuckY) > 0.5)
        {
            g_stuckX = px; g_stuckY = py;
            g_stuckTime = g_sailMs;
        }
        else if (g_sailMs - g_stuckTime > 10000)
            stopReason = dDest < 6 ? L"도착" : L"배가 움직이지 않음(막힘·무풍)";
    }

    // 8방향 중 가장 가까운 쪽. 경계에서 왔다 갔다 하지 않게 15도 여유를 둔다.
    double ang = atan2(ty - py, DX(px, tx)) * 180.0 / 3.14159265358979;
    if (ang < 0) ang += 360;
    int dir = (int)floor(ang / 45.0 + 0.5) & 7;
    if (g_prevDir >= 0)
    {
        double diff = fabs(fmod(ang - g_prevDir * 45.0 + 540.0, 360.0) - 180.0);
        if (diff < 22.5 + 15) dir = g_prevDir;
    }
    g_prevDir = dir;
    LeaveCriticalSection(&g_cs);

    if (stopReason)
    {
        AutoSailStop(stopReason);
        return;
    }
    InterlockedExchange(&g_wantBits, DirBits(dir));
    InterlockedExchange(&g_trimSail, 1); // 자동 항해 중에는 돛도 바람에 맞춘다
}

int AutoSailCopyPath(POINT* out, int max)
{
    int n = 0;
    if (!g_usable) return 0;
    EnterCriticalSection(&g_cs);
    if (g_active && g_path)
    {
        // 너무 촘촘하면 그리기 느리니 몇 칸씩 건너뛴다(끝점은 꼭 넣는다)
        int step = (g_pathLen - g_idx) / max + 1;
        if (step < 2) step = 2;
        for (int i = g_idx; i < g_pathLen && n < max - 1; i += step) out[n++] = g_path[i];
        out[n++] = g_path[g_pathLen - 1];
    }
    LeaveCriticalSection(&g_cs);
    return n;
}

BOOL AutoSailStatus(wchar_t* out, size_t cch, double* destX, double* destY)
{
    if (!g_usable) return FALSE;
    BOOL show = FALSE;
    EnterCriticalSection(&g_cs);
    if (g_active)
    {
        double px, py;
        if (g_planning || !g_path)
            _snwprintf(out, cch, L"자동 항해: %s — 뱃길 계산 중…", g_destName);
        else if (PlayerPos(&px, &py))
            _snwprintf(out, cch, L"자동 항해: %s 까지 약 %d칸 · 방향키를 누르거나 우클릭 → 중지",
                       g_destName, (int)(g_pathLen - g_idx));
        else
            _snwprintf(out, cch, L"자동 항해: %s", g_destName);
        *destX = g_destX;
        *destY = g_destY;
        show = TRUE;
    }
    else if (g_lastMsg[0] && GetTickCount64() - g_lastMsgTime < 6000)
    {
        wcsncpy(out, g_lastMsg, cch);
        *destX = *destY = -1;
        show = TRUE;
    }
    if (show) out[cch - 1] = 0;
    LeaveCriticalSection(&g_cs);
    return show;
}
