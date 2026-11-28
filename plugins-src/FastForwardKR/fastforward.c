// FastForwardKR — 누르고 있는 동안 게임 전체를 빨리 감는다(컷신·이벤트·항해·전투 모두).
//
//   * 게임 화면 오른쪽 아래 구석에서 마우스 왼쪽 버튼을 누르고 있거나
//   * Ctrl 을 누르고 있으면
//   게임 시계가 Speed 배(기본 4배)로 흐른다. 창 제목에 '▶▶ 빨리 감기 x4' 가 뜬다.
//
// ── 원리 (DK4HD_kr.exe v1.0.2 RVA) ───────────────────────────────────────────
//   0xd8b10   GameTime() = (DWORD)GetTickCount64()   — 게임이 쓰는 유일한 ms 시계(18곳)
//   0x2a7120  프레임 함수: 메시지를 돌리며 Elapsed(지난 프레임 시각) > 0x21(33ms) 가 될 때까지
//             기다렸다가 한 프레임을 진행한다 → 30fps. 이벤트의 'N 프레임 기다리기'(0x2a7750)도
//             이 함수를 한 번씩 부른다.
//   GameTime 을 가로채 '가상 시계'를 돌려준다. 빨리 감기 중에는 실제 시간의 Speed 배로 흐르므로
//   33ms 대기가 33/Speed ms 로 줄고, 시간 기준 연출도 같은 배율로 빨라진다. 시계는 끊김 없이
//   이어지므로(배율만 바뀜) 켜고 끌 때 튀지 않는다.
//
//   구석 클릭은 게임에 넘기지 않는다: 누르는 순간부터 뗄 때까지 GetAsyncKeyState(VK_LBUTTON) 을
//   0 으로 돌려준다(KeyMapKR 과 같은 함수를 MinHook 으로 한 번 더 가로챈다. 순서는 상관없다).
//
// 설정: DK4HDUtil\fastforward.ini
//   [FastForward]
//   Speed=4        ; 2~10
//   Ctrl=1         ; Ctrl 누르고 있기
//   Corner=1       ; 오른쪽 아래 구석 누르고 있기

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "MinHook.h"
#include "dh4log.h"

#define TAG L"FastForward"

#define RVA_GAMETIME    0xd8b10
#define CORNER_X        0.94f   // 클라이언트 너비의 94% 오른쪽
#define CORNER_Y        0.92f   // 높이의 92% 아래

typedef DWORD(__fastcall* PFN_GameTime)(void* self);
typedef SHORT(WINAPI* PFN_AsyncKey)(int);

static BYTE* g_base;
static PFN_GameTime g_origTime;
static PFN_AsyncKey g_origAsync;   // 후크 체인의 다음(KeyMapKR 또는 원본)
static PFN_AsyncKey g_rawKey;      // 후크를 거치지 않는 진짜 키 상태

static int g_speed = 4;
static BOOL g_useCtrl = TRUE, g_useCorner = TRUE;

static volatile LONG g_ff;          // 지금 빨리 감기 중
static volatile LONG g_cornerHeld;  // 구석에서 누른 왼쪽 버튼을 아직 안 뗐다(게임에 숨긴다)
static SRWLOCK g_clockLock = SRWLOCK_INIT;
static ULONGLONG g_realLast, g_virt;
static BOOL g_clockInit;

// ── 설정 ─────────────────────────────────────────────────────────────────────

static void LoadConfig(void)
{
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    Dh4UtilDir(dir, MAX_PATH);
    _snwprintf(path, MAX_PATH, L"%s\\fastforward.ini", dir);
    path[MAX_PATH - 1] = 0;
    int s = GetPrivateProfileIntW(L"FastForward", L"Speed", 4, path);
    g_speed = s < 2 ? 2 : s > 10 ? 10 : s;
    g_useCtrl = GetPrivateProfileIntW(L"FastForward", L"Ctrl", 1, path) != 0;
    g_useCorner = GetPrivateProfileIntW(L"FastForward", L"Corner", 1, path) != 0;
}

// ── 유틸 ─────────────────────────────────────────────────────────────────────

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

static BOOL CursorInCorner(HWND game)
{
    POINT p;
    RECT rc;
    if (!GetCursorPos(&p) || !ScreenToClient(game, &p) || !GetClientRect(game, &rc))
        return FALSE;
    return rc.right > 0 && rc.bottom > 0
        && p.x >= rc.right * CORNER_X && p.x < rc.right
        && p.y >= rc.bottom * CORNER_Y && p.y < rc.bottom;
}

// ── 후크 ─────────────────────────────────────────────────────────────────────

/// 게임 시계. 빨리 감기 중에는 실제 시간의 g_speed 배로 흐른다.
static DWORD __fastcall HookedGameTime(void* self)
{
    ULONGLONG real = GetTickCount64();
    AcquireSRWLockExclusive(&g_clockLock);
    if (!g_clockInit)
    {
        g_realLast = real;
        g_virt = real;
        g_clockInit = TRUE;
    }
    ULONGLONG dt = real - g_realLast;
    g_realLast = real;
    g_virt += g_ff ? dt * (ULONGLONG)g_speed : dt;
    DWORD v = (DWORD)g_virt; // 원래 함수처럼 하위 32비트
    ReleaseSRWLockExclusive(&g_clockLock);
    (void)self;
    return v;
}

/// 구석에서 누른 왼쪽 버튼은 게임에 보이지 않게 한다.
static SHORT WINAPI HookedAsyncKey(int vk)
{
    if (vk == VK_LBUTTON && g_cornerHeld)
    {
        g_origAsync(vk); // '눌렸음' 비트를 비워 둔다
        return 0;
    }
    return g_origAsync(vk);
}

// ── 감시 스레드 ──────────────────────────────────────────────────────────────

static void SetTitleMark(HWND game, BOOL on)
{
    static wchar_t s_orig[256];
    wchar_t t[320];
    if (on)
    {
        if (!GetWindowTextW(game, s_orig, 256))
            s_orig[0] = 0;
        _snwprintf(t, 320, L"%s   ▶▶ 빨리 감기 x%d", s_orig, g_speed);
        t[319] = 0;
        SetWindowTextW(game, t);
    }
    else if (s_orig[0])
        SetWindowTextW(game, s_orig);
}

static DWORD WINAPI WatchThread(LPVOID unused)
{
    (void)unused;
    BOOL wasDown = TRUE; // 시작할 때 눌려 있던 것은 무시
    ULONGLONG ffStart = 0;
    for (;;)
    {
        Sleep(15);
        HWND game = GameWindow();
        BOOL front = game && GetForegroundWindow() == game;

        BOOL down = (RawKey(VK_LBUTTON) & 0x8000) != 0;
        if (down && !wasDown && front && g_useCorner && CursorInCorner(game))
            InterlockedExchange(&g_cornerHeld, 1);
        if (!down)
            InterlockedExchange(&g_cornerHeld, 0);
        wasDown = down;

        BOOL ctrl = g_useCtrl && front && (RawKey(VK_CONTROL) & 0x8000) != 0;
        BOOL ff = (g_cornerHeld && front) || ctrl;
        if (ff != (BOOL)g_ff)
        {
            InterlockedExchange(&g_ff, ff);
            if (game)
                SetTitleMark(game, ff);
            if (ff)
                ffStart = GetTickCount64();
            else
                Dh4Log(TAG, L"빨리 감기 %llu ms (x%d)", GetTickCount64() - ffStart, g_speed);
        }
    }
}

// ── 시작 ─────────────────────────────────────────────────────────────────────

static BOOL BytesAt(DWORD rva, const char* hex)
{
    const BYTE* p = g_base + rva;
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

static DWORD WINAPI StartThread(LPVOID unused)
{
    (void)unused;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    const wchar_t* name = wcsrchr(exe, L'\\');
    name = name ? name + 1 : exe;
    if (_wcsicmp(name, L"DK4HD_kr.exe") != 0)
    {
        Dh4Log(TAG, L"%s 는 지원하지 않는다(주소가 DK4HD_kr.exe v1.0.2 기준) — 꺼 둔다", name);
        return 0;
    }
    g_base = (BYTE*)GetModuleHandleW(NULL);

    // GameTime: mov [rsp+8],rcx / push rdi / sub rsp,20h / ... / call [GetTickCount64]
    if (!BytesAt(RVA_GAMETIME, "48 89 4c 24 08 57 48 83 ec 20 48 8b fc")
        || !BytesAt(RVA_GAMETIME + 0x1e, "ff 15"))
    {
        Dh4Log(TAG, L"게임 코드가 예상과 다르다(버전이 다르거나 스팀판) — 꺼 둔다");
        return 0;
    }
    LoadConfig();

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)
    {
        Dh4Log(TAG, L"MinHook 초기화 실패 (%S)", MH_StatusToString(st));
        return 0;
    }
    void* target = g_base + RVA_GAMETIME;
    st = MH_CreateHook(target, &HookedGameTime, (LPVOID*)&g_origTime);
    if (st == MH_OK)
        st = MH_EnableHook(target);
    if (st != MH_OK)
    {
        Dh4Log(TAG, L"GameTime 후킹 실패 (%S)", MH_StatusToString(st));
        return 0;
    }
    if (g_useCorner)
    {
        LPVOID api = NULL;
        st = MH_CreateHookApiEx(L"user32", "GetAsyncKeyState", &HookedAsyncKey,
                                (LPVOID*)&g_origAsync, &api);
        if (st == MH_OK)
            st = MH_EnableHook(api);
        if (st != MH_OK)
        {
            Dh4Log(TAG, L"GetAsyncKeyState 후킹 실패 (%S) — 구석 누르기는 끈다", MH_StatusToString(st));
            g_useCorner = FALSE;
        }
    }

    HANDLE t = CreateThread(NULL, 0, WatchThread, NULL, 0, NULL);
    if (t)
        CloseHandle(t);
    Dh4Log(TAG, L"준비 완료 — %s%s%s 누르고 있으면 x%d 빨리 감기",
           g_useCorner ? L"오른쪽 아래 구석 마우스" : L"",
           g_useCorner && g_useCtrl ? L" 또는 " : L"",
           g_useCtrl ? L"Ctrl" : L"", g_speed);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(inst);
        HANDLE t = CreateThread(NULL, 0, StartThread, NULL, 0, NULL);
        if (t)
            CloseHandle(t);
    }
    return TRUE;
}
