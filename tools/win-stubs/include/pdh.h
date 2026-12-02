// pdh.h stub — real signatures (Performance Data Helper, pdh.lib).
#pragma once
#include <windows.h>
typedef HANDLE PDH_HQUERY;
typedef HANDLE PDH_HCOUNTER;
typedef LONG   PDH_STATUS;
#define PDH_FMT_DOUBLE ((DWORD)0x00000200)
#define PDH_MORE_DATA  ((PDH_STATUS)0x800007D2L)
typedef struct _PDH_FMT_COUNTERVALUE {
    DWORD CStatus;
    union { LONG longValue; double doubleValue; long long largeValue; const char* AnsiStringValue; const wchar_t* WideStringValue; };
} PDH_FMT_COUNTERVALUE;
typedef struct _PDH_FMT_COUNTERVALUE_ITEM_W { LPWSTR szName; PDH_FMT_COUNTERVALUE FmtValue; } PDH_FMT_COUNTERVALUE_ITEM_W;
inline PDH_STATUS PdhOpenQueryW(LPCWSTR, DWORD_PTR, PDH_HQUERY*) { return -1; }
inline PDH_STATUS PdhAddEnglishCounterW(PDH_HQUERY, LPCWSTR, DWORD_PTR, PDH_HCOUNTER*) { return -1; }
inline PDH_STATUS PdhCollectQueryData(PDH_HQUERY) { return -1; }
inline PDH_STATUS PdhGetFormattedCounterArrayW(PDH_HCOUNTER, DWORD, LPDWORD, LPDWORD, PDH_FMT_COUNTERVALUE_ITEM_W*) { return -1; }
inline PDH_STATUS PdhCloseQuery(PDH_HQUERY) { return 0; }
