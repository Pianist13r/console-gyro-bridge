#pragma once
#include <stdint.h>
typedef uint64_t u64;
typedef uint32_t Result;
typedef uint32_t Handle;
typedef struct { uint64_t name; } SmServiceName;
typedef struct { Handle session; } Service;
#define R_FAILED(r) ((r)!=0)
#define R_SUCCEEDED(r) ((r)==0)
#define INVALID_HANDLE 0
Result svcCloseHandle(Handle handle);
