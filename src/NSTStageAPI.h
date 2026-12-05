// SPDX-License-Identifier: GPL-3.0-only
#ifndef NST_STAGE_API_H
#define NST_STAGE_API_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
#include <type_traits>
#define NST_DEFAULT(value) {value}
#define NST_NOEXCEPT noexcept
#else
#define NST_DEFAULT(value)
#define NST_NOEXCEPT
#endif
#if defined(_MSC_VER)
#define NST_CALL __cdecl
#else
#define NST_CALL
#endif
#define NST_STAGE_VERSION 1u
#define NST_STAGE_SIZE 96u
#define NST_STAGE_UNMANAGED 0u
#define NST_STAGE_READY 1u
#define NST_STAGE_PENDING 2u
#pragma pack(push, 8)
typedef struct NSTStage {
    uint32_t size NST_DEFAULT(sizeof(struct NSTStage));
    uint32_t version NST_DEFAULT(NST_STAGE_VERSION);
    uint32_t thread NST_DEFAULT(0);
    uint32_t status NST_DEFAULT(0);
    uint64_t epoch NST_DEFAULT(0);
    uint64_t revision NST_DEFAULT(0);
    float rotation[9] NST_DEFAULT(0);
    float pivot[3] NST_DEFAULT(0);
    float baselineLocal[3] NST_DEFAULT(0);
} NSTStage;
#pragma pack(pop)
typedef uint32_t (NST_CALL *NSTQueryActorTiltFn)(uint32_t) NST_NOEXCEPT;
typedef uint32_t (NST_CALL *NSTQueryStageFn)(uint32_t, NSTStage*) NST_NOEXCEPT;
typedef uint32_t (NST_CALL *NSTSetOffsetFn)(uint32_t, uint64_t, uint64_t, uint64_t, const float*) NST_NOEXCEPT;
typedef void (NST_CALL *NSTScopeFn)(void) NST_NOEXCEPT;
typedef uint32_t (NST_CALL *NSTWithdrawPreStageOffsetFn)(uint32_t, uint64_t, uint64_t, const float*, const float*) NST_NOEXCEPT;
#if defined(NST_STAGE_BUILD)
#define NST_EXPORT __declspec(dllexport)
#else
#define NST_EXPORT
#endif
#ifdef __cplusplus
extern "C" {
#endif
NST_EXPORT uint32_t NST_CALL NST_QueryActorTilt(uint32_t actorFormID) NST_NOEXCEPT;
NST_EXPORT uint32_t NST_CALL NST_QueryStage(uint32_t actorFormID, NSTStage* out) NST_NOEXCEPT;
NST_EXPORT uint32_t NST_CALL NST_SetStageOffset(uint32_t actorFormID, uint64_t epoch, uint64_t revision, uint64_t owner, const float* offset) NST_NOEXCEPT;
NST_EXPORT void NST_CALL NST_BeginStageScope(void) NST_NOEXCEPT;
NST_EXPORT void NST_CALL NST_EndStageScope(void) NST_NOEXCEPT;
NST_EXPORT uint32_t NST_CALL NST_WithdrawPreStageOffset(uint32_t actorFormID, uint64_t epoch, uint64_t revision, const float* lastWritten, const float* offset) NST_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#ifdef __cplusplus
static_assert(sizeof(NSTStage)==96 && alignof(NSTStage)==8);
static_assert(std::is_standard_layout_v<NSTStage> && std::is_trivially_copyable_v<NSTStage>);
static_assert(offsetof(NSTStage,epoch)==16 && offsetof(NSTStage,revision)==24);
static_assert(offsetof(NSTStage,rotation)==32 && offsetof(NSTStage,pivot)==68 && offsetof(NSTStage,baselineLocal)==80);
#else
_Static_assert(sizeof(NSTStage)==96, "NST requires Windows x64 layout");
_Static_assert(offsetof(NSTStage,epoch)==16 && offsetof(NSTStage,revision)==24, "NST token offsets");
_Static_assert(offsetof(NSTStage,rotation)==32 && offsetof(NSTStage,pivot)==68 && offsetof(NSTStage,baselineLocal)==80, "NST data offsets");
#endif
#undef NST_DEFAULT
#undef NST_NOEXCEPT
#undef NST_CALL
#undef NST_EXPORT
#endif
