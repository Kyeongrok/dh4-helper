#pragma once
#include <windows.h>

// 자동 항해 — 세계지도에서 항구(또는 바다)를 우클릭해 고르면 배를 그곳까지 몰고 간다.
// 자세한 원리는 autosail.c 머리말.

#define WM_APP_AUTOSAIL (WM_APP + 3)   // 지도 창으로 보내는 상태 변경 알림(다시 그리기용)

/// worldmap.c 가 제공: 플레이어 함대 위치(칸 단위). 모르면 FALSE.
BOOL PlayerPos(double* x, double* y);

/// 지도 데이터가 준비된 뒤 한 번. tileAlpha = 타일별 평균 불투명도(0~255).
/// 게임 함수 후킹까지 한다. 실패하면 FALSE(자동 항해만 못 쓴다).
BOOL AutoSailInit(HWND notify, const UINT16* cells, const BYTE* tileAlpha);

/// 목적지로 출발(경로 계산은 백그라운드). name 은 표시용(NULL 이면 '지정한 곳').
/// portX/portY 는 항구면 항구 칸, 바다 지점이면 그 지점.
void AutoSailStart(double x, double y, const wchar_t* name);
void AutoSailStop(const wchar_t* reason);
BOOL AutoSailActive(void);
BOOL AutoSailUsable(void);

/// 지도 창 타이머(30ms)에서 부른다: 조타 결정, 도착·막힘 판정.
void AutoSailTick(void);

/// 지도에 그릴 남은 경로(칸 좌표, 일부만 추린 것). 반환 = 점 개수.
int AutoSailCopyPath(POINT* out, int max);
/// 상태 한 줄(지도 아래에 표시). 자동 항해 중이 아니면 FALSE.
BOOL AutoSailStatus(wchar_t* out, size_t cch, double* destX, double* destY);
