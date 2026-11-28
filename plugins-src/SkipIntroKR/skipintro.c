// SkipIntroKR — 게임을 켤 때 나오는 회사 로고와 오프닝 애니메이션을 건너뛴다.
//
// ── 찾은 흐름 (DK4HD_kr.exe v1.0.2 RVA) ──────────────────────────────────────
//   0x32eb0   WinMain 쯤. 초기화 뒤 0x335a3 에서 인트로 루프를, 0x335ce 에서 타이틀 메뉴를 부른다
//   0x1cd6c0  인트로 루프
//               do {
//                   if (Running()) Logo(0);        // 0x1cd743  call 0x1cce80
//                   if (Running()) Opening();      // 0x1cd75d  call 0x1cd800
//               } while (Running() && !PressStart());   // 0x1cd290
//   0x1cce80  Logo     — TitleKR.dk4 6·7번 그림을 페이드 인/60프레임/페이드 아웃
//   0x1cd800  Opening  — CEventAnimOP(애니메이션 9번) 재생. '오프닝 동영상'이 이것
//   0x1cd290  타이틀 'PRESS START' 화면. 15초(900프레임) 안에 키를 누르면 1 → 루프 탈출,
//             아니면 0 → 로고·오프닝을 다시 튼다(데모 반복)
//
// 두 call(각 5바이트)을 NOP 으로 덮으면 바로 타이틀 화면이 뜬다. 둘 다 반환값을 쓰지
// 않고 전역 상태도 남기지 않는 '보여 주기만 하는' 함수라 건너뛰어도 안전하다.
//
// 주소를 박지 않고 루프의 바이트 패턴으로 찾는다. call 상대 주소만 다르고 나머지는
// jp/kr/sc/tc 네 언어 exe 에서 한 군데씩 똑같이 나온다(확인함). 스팀판은 SteamStub 이
// .text 를 실행 직후에 풀기 때문에 처음엔 못 찾을 수 있어 잠깐 다시 찾는다.

#include <windows.h>
#include <string.h>
#include "dh4log.h"

#define TAG L"SkipIntro"

// 83 7C 24 48 00       cmp  dword [rsp+48h], 0
// 75 18                jne
// E8 ?? ?? ?? ??       call Running
// 85 C0 / 74 0F        test eax,eax / je
// 0F B6 4C 24 44       movzx ecx, byte [rsp+44h]
// E8 ?? ?? ?? ??       call Logo            ← +0x15
// C6 44 24 44 00       mov  byte [rsp+44h], 0
// 83 7C 24 48 00 / 75 0E
// E8 ?? ?? ?? ??       call Running
// 85 C0 / 74 05
// E8 ?? ?? ?? ??       call Opening         ← +0x2F
static const char INTRO_PATTERN[] =
    "83 7C 24 48 00 75 18 E8 ?? ?? ?? ?? 85 C0 74 0F 0F B6 4C 24 44 E8 ?? ?? ?? ?? "
    "C6 44 24 44 00 83 7C 24 48 00 75 0E E8 ?? ?? ?? ?? 85 C0 74 05 E8 ?? ?? ?? ??";
#define OFF_LOGO    0x15
#define OFF_OPENING 0x2F

static BOOL g_skipLogo;
static BOOL g_skipOpening;

static void LoadConfig(void)
{
    // DK4HDUtil\skipintro.ini (런처가 쓴다. 없으면 아무것도 건너뛰지 않는다)
    //   [SkipIntro]
    //   Logo=1
    //   Opening=1
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    Dh4UtilDir(dir, MAX_PATH);
    _snwprintf(path, MAX_PATH, L"%s\\skipintro.ini", dir);
    path[MAX_PATH - 1] = 0;
    g_skipLogo = GetPrivateProfileIntW(L"SkipIntro", L"Logo", 0, path) != 0;
    g_skipOpening = GetPrivateProfileIntW(L"SkipIntro", L"Opening", 0, path) != 0;
}

// "AA BB ?? CC" → 바이트/마스크
static int ParsePattern(const char* s, BYTE* bytes, BYTE* mask, int cap)
{
    int n = 0;
    while (*s && n < cap)
    {
        while (*s == ' ') s++;
        if (!*s) break;
        if (s[0] == '?')
        {
            bytes[n] = 0;
            mask[n] = 0;
            s += (s[1] == '?') ? 2 : 1;
        }
        else
        {
            char hex[3] = { s[0], s[1], 0 };
            bytes[n] = (BYTE)strtoul(hex, NULL, 16);
            mask[n] = 1;
            s += 2;
        }
        n++;
    }
    return n;
}

/// 메인 모듈 .text 에서 패턴이 정확히 한 번 나오면 그 주소, 아니면 NULL.
static BYTE* FindUnique(const char* pattern, int* count)
{
    BYTE bytes[128], mask[128];
    int len = ParsePattern(pattern, bytes, mask, 128);
    *count = 0;

    BYTE* base = (BYTE*)GetModuleHandleW(NULL);
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);

    BYTE* found = NULL;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
    {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE))
            continue;
        BYTE* p = base + sec->VirtualAddress;
        SIZE_T size = sec->Misc.VirtualSize;
        if (size < (SIZE_T)len)
            continue;
        for (SIZE_T k = 0; k <= size - len; k++)
        {
            if (p[k] != bytes[0])
                continue;
            int j = 1;
            while (j < len && (!mask[j] || p[k + j] == bytes[j]))
                j++;
            if (j == len)
            {
                if (++*count == 1)
                    found = p + k;
            }
        }
    }
    return *count == 1 ? found : NULL;
}

static BOOL NopCall(BYTE* at)
{
    static const BYTE nop5[5] = { 0x0F, 0x1F, 0x44, 0x00, 0x00 };
    if (at[0] != 0xE8)
        return FALSE;
    DWORD old;
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old))
        return FALSE;
    memcpy(at, nop5, 5);
    VirtualProtect(at, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    return TRUE;
}

/// 찾아서 덮는다. 0 = 아직 못 찾음, 1 = 끝(성공이든 포기든).
static int TryPatch(BOOL log)
{
    int count;
    BYTE* loop = FindUnique(INTRO_PATTERN, &count);
    if (!loop)
    {
        if (log)
            Dh4Log(TAG, L"인트로 코드를 못 찾았다(%d곳) — 지원하지 않는 버전", count);
        return count > 1;  // 여러 곳이면 더 기다려도 소용없다
    }

    BYTE* base = (BYTE*)GetModuleHandleW(NULL);
    BOOL okLogo = !g_skipLogo || NopCall(loop + OFF_LOGO);
    BOOL okOpening = !g_skipOpening || NopCall(loop + OFF_OPENING);
    Dh4Log(TAG, L"인트로 루프 RVA 0x%llx — 로고 %s, 오프닝 %s",
           (unsigned long long)(loop - base),
           !g_skipLogo ? L"그대로" : okLogo ? L"건너뜀" : L"패치 실패",
           !g_skipOpening ? L"그대로" : okOpening ? L"건너뜀" : L"패치 실패");
    return 1;
}

static DWORD WINAPI RetryThread(LPVOID unused)
{
    (void)unused;
    // 스팀판: SteamStub 이 코드를 풀 때까지 잠깐(최대 10초) 기다린다.
    for (int i = 0; i < 200; i++)
    {
        Sleep(50);
        if (TryPatch(FALSE))
            return 0;
    }
    TryPatch(TRUE);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    DisableThreadLibraryCalls(inst);

    LoadConfig();
    if (!g_skipLogo && !g_skipOpening)
    {
        Dh4Log(TAG, L"skipintro.ini 에서 꺼 둠 — 아무것도 하지 않는다");
        return TRUE;
    }

    // 인트로는 창·D3D 초기화가 끝난 뒤에야 돈다. 그보다 먼저 덮으려고 DllMain 에서 바로 한다.
    if (!TryPatch(FALSE))
    {
        HANDLE t = CreateThread(NULL, 0, RetryThread, NULL, 0, NULL);
        if (t)
            CloseHandle(t);
    }
    return TRUE;
}
