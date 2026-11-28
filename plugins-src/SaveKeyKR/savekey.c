// SaveKeyKR — 게임 중 V 키(savekey.ini 로 변경 가능)로 '저장' 화면(슬롯 선택)을 바로 연다.
//
// 원래는 메뉴바 시스템 버튼 → 시스템 메뉴(저장한다/불러온다/게임 종료/옵션/뒤로) →
// '저장한다' 를 눌러야 한다. 그 '저장한다' 가 부르는 함수를 V 키로 직접 부른다.
//
// ── DK4HD_kr.exe v1.0.2(비스팀) 에서 찾은 주소 (RVA) ─────────────────────────
//   0x11d3d0  시스템 메뉴. 항목 0(저장한다) 을 고르면
//               if (Save(&G, &out) && out) ExitScene(&G);
//   0x115730  Save(G, int* out)  — 슬롯 선택 창 → 파일 쓰기까지 전부. 취소도 알아서 처리
//   0xe6e00   ExitScene(G)       — [G+0x88] = 0
//   0x42a9610 G                  — 게임 전역 객체
//   0x85060   IsRunning(G)       — return [G+0x88] == 1. 씬 루프가 한 바퀴마다 부른다
//
// 언제 불러도 되는가가 핵심이다. 마을 씬(CTownScene vtable[2] = 0x2743d0)과
// 바다 씬(COceanScene vtable[2] = 0x1aba70)은 씬을 떠날 때까지 도는 루프이고, 루프
// 맨 앞에서 IsRunning(&G) 를 한 번 부른다:
//   마을 0x2745bf  call IsRunning   (복귀 주소 0x2745c4)
//   바다 0x1abc4b  call IsRunning   (복귀 주소 0x1abc50)
// 메뉴·대화·전투 같은 창이 떠 있으면 그 창이 자기 루프를 돌고 있어서 이 두 지점에는
// 오지 않는다. 그래서 IsRunning 을 후킹하고 '복귀 주소가 이 두 곳일 때만' 저장 창을
// 띄우면, 사용자가 메뉴바에서 시스템 메뉴를 여는 것과 같은 상태에서만 동작한다.
//
// 1.0.2 팬 패치(dh4mod.dll)는 위 주소 어느 것도 건드리지 않는다(확인함). 저장 안쪽의
// PersonSave/ItemSave 후크는 그대로 타므로 .dh4mod 파일도 정상적으로 같이 써진다.

#include <windows.h>
#include <intrin.h>
#include <string.h>
#include <stdlib.h>
#include <wctype.h>
#include "MinHook.h"
#include "dh4log.h"
#include "dh4menu.h"

#define TAG L"SaveKey"
#define DEFAULT_VK 'V'

#define RVA_ISRUNNING   0x85060
#define RVA_SAVE        0x115730
#define RVA_EXITSCENE   0xe6e00
#define RVA_G           0x42a9610
#define RVA_TOWN_CALL   0x2745bf
#define RVA_SEA_CALL    0x1abc4b
#define RVA_THUNK_ISRUN 0x4ed0

typedef int(__fastcall* PFN_IsRunning)(void* g);
typedef int(__fastcall* PFN_Save)(void* g, int* out);
typedef void(__fastcall* PFN_ExitScene)(void* g);
typedef SHORT(WINAPI* PFN_AsyncKey)(int);

static BYTE* g_base;
static void* g_G;
static void* g_retTown;
static void* g_retSea;
static PFN_IsRunning g_origIsRunning;
static PFN_Save g_save;
static PFN_ExitScene g_exitScene;
static PFN_AsyncKey g_rawKey;
static int g_saveVk = DEFAULT_VK;

static volatile LONG g_menuRequest;   // ≡ 메뉴에서 '지금 저장' 을 누른 시각(GetTickCount)
static BOOL g_wasDown = TRUE;         // 시작할 때 눌려 있던 것은 무시
static BOOL g_inSave;

// ── 설정 ─────────────────────────────────────────────────────────────────────
//
// DK4HDUtil\savekey.ini (런처 키설정 탭이 쓴다. 없으면 V)
//   [SaveKey]
//   Key=V        ; A~Z, 0~9, F1~F24, 또는 0x56 같은 가상키 코드

static int ParseKey(const wchar_t* s)
{
    while (*s == L' ' || *s == L'\t') s++;
    if (s[0] == L'0' && (s[1] == L'x' || s[1] == L'X'))
    {
        long v = wcstol(s + 2, NULL, 16);
        return (v > 0 && v < 256) ? (int)v : 0;
    }
    if ((s[0] == L'F' || s[0] == L'f') && s[1] >= L'1' && s[1] <= L'9')
    {
        int n = _wtoi(s + 1);
        return (n >= 1 && n <= 24) ? VK_F1 + n - 1 : 0;
    }
    wchar_t c = towupper(s[0]);
    if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9'))
        return (s[1] == 0 || s[1] == L' ' || s[1] == L';') ? (int)c : 0;
    return 0;
}

static void KeyName(int vk, wchar_t* out, size_t cch)
{
    if (vk >= VK_F1 && vk <= VK_F24)
        _snwprintf(out, cch, L"F%d", vk - VK_F1 + 1);
    else if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
        _snwprintf(out, cch, L"%c", (wchar_t)vk);
    else
        _snwprintf(out, cch, L"0x%02X", vk);
    out[cch - 1] = 0;
}

static void LoadConfig(void)
{
    wchar_t dir[MAX_PATH], path[MAX_PATH], buf[32];
    Dh4UtilDir(dir, MAX_PATH);
    _snwprintf(path, MAX_PATH, L"%s\\savekey.ini", dir);
    path[MAX_PATH - 1] = 0;
    GetPrivateProfileStringW(L"SaveKey", L"Key", L"V", buf, 32, path);
    int vk = ParseKey(buf);
    if (!vk)
        Dh4Log(TAG, L"savekey.ini 의 Key=%s 를 알 수 없다 — V 로 둔다", buf);
    g_saveVk = vk ? vk : DEFAULT_VK;
}

// ── 유틸 ─────────────────────────────────────────────────────────────────────

/// KeyMapKR 이 GetAsyncKeyState 를 후킹해도 영향받지 않는 '진짜' 키 상태.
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

static BOOL GameInFront(void)
{
    HWND fg = GetForegroundWindow();
    if (!fg)
        return FALSE;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid != GetCurrentProcessId())
        return FALSE;
    wchar_t cls[64];
    return GetClassNameW(fg, cls, 64) && wcscmp(cls, L"KT_DK4_PK_HD_WINDOW_NAME") == 0;
}

static BOOL BytesAt(DWORD rva, const char* hex)
{
    const BYTE* p = g_base + rva;
    for (int i = 0; hex[i] && hex[i + 1]; i += 3)
    {
        char h[3] = { hex[i], hex[i + 1], 0 };
        if (p[i / 3] != (BYTE)strtoul(h, NULL, 16))
            return FALSE;
    }
    return TRUE;
}

/// site 의 'call rel32' 가 target 을 부르는지.
static BOOL CallsTo(DWORD site, DWORD target)
{
    const BYTE* p = g_base + site;
    if (p[0] != 0xE8)
        return FALSE;
    INT32 rel;
    memcpy(&rel, p + 1, 4);
    return (DWORD)(site + 5 + rel) == target;
}

// ── 저장 ─────────────────────────────────────────────────────────────────────

static void DoSave(void)
{
    g_inSave = TRUE;
    Dh4Log(TAG, L"저장 창 열기");
    __try
    {
        int out = 0;
        // 시스템 메뉴의 '저장한다' 와 똑같이 부른다.
        if (g_save(g_G, &out) && out)
            g_exitScene(g_G);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        Dh4Log(TAG, L"저장 중 예외 0x%08lX", GetExceptionCode());
    }
    g_inSave = FALSE;
}

static BOOL WantSave(void)
{
    BOOL down = (RawKey(g_saveVk) & 0x8000) != 0;
    BOOL edge = down && !g_wasDown;
    g_wasDown = down;
    if (edge && GameInFront())
        return TRUE;

    // ≡ 메뉴에서 요청한 것. 메뉴를 닫고 게임으로 돌아올 시간을 넉넉히 준다.
    LONG req = InterlockedExchange(&g_menuRequest, 0);
    if (req && GetTickCount() - (DWORD)req < 3000)
        return TRUE;
    return FALSE;
}

static int __fastcall HookedIsRunning(void* g)
{
    void* ret = _ReturnAddress();
    if ((ret == g_retTown || ret == g_retSea) && g == g_G && !g_inSave && WantSave())
        DoSave();
    return g_origIsRunning(g);
}

static void WINAPI OnMenuSave(void* user)
{
    (void)user;
    LONG now = (LONG)GetTickCount();
    InterlockedExchange(&g_menuRequest, now ? now : 1);
    HWND game = Dh4MenuGameWindow();
    if (game)
        SetForegroundWindow(game);
}

// ── 시작 ─────────────────────────────────────────────────────────────────────

static DWORD WINAPI WorkerThread(LPVOID unused)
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
    LoadConfig();

    // 주소가 맞는지 바이트로 확인한다. 다른 버전(스팀판 등)이면 아무것도 하지 않는다.
    if (!BytesAt(RVA_ISRUNNING, "48 89 4c 24 08 57 48 83 ec 10")
        || !BytesAt(RVA_SAVE, "48 89 54 24 10 48 89 4c 24 08 57")
        || !BytesAt(RVA_EXITSCENE, "48 89 4c 24 08 57 48 8b 44 24")
        || !CallsTo(RVA_TOWN_CALL, RVA_THUNK_ISRUN)
        || !CallsTo(RVA_SEA_CALL, RVA_THUNK_ISRUN))
    {
        Dh4Log(TAG, L"게임 코드가 예상과 다르다(버전이 다르거나 스팀판) — 꺼 둔다");
        return 0;
    }

    g_G = g_base + RVA_G;
    g_retTown = g_base + RVA_TOWN_CALL + 5;
    g_retSea = g_base + RVA_SEA_CALL + 5;
    g_save = (PFN_Save)(g_base + RVA_SAVE);
    g_exitScene = (PFN_ExitScene)(g_base + RVA_EXITSCENE);

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)
    {
        Dh4Log(TAG, L"MinHook 초기화 실패 (%S)", MH_StatusToString(st));
        return 0;
    }
    void* target = g_base + RVA_ISRUNNING;
    st = MH_CreateHook(target, &HookedIsRunning, (LPVOID*)&g_origIsRunning);
    if (st == MH_OK)
        st = MH_EnableHook(target);
    if (st != MH_OK)
    {
        Dh4Log(TAG, L"후킹 실패 (%S)", MH_StatusToString(st));
        return 0;
    }

    wchar_t key[16], label[64];
    KeyName(g_saveVk, key, 16);
    Dh4Log(TAG, L"준비 완료 — 마을·바다에서 %s 키로 저장 창", key);
    _snwprintf(label, 64, L"지금 저장 (%s)", key);
    label[63] = 0;
    Dh4MenuAdd(label, OnMenuSave, NULL);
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
