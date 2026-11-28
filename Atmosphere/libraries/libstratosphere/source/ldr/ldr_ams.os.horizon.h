/**
 * @file ldr_ams.h
 * @brief Loader (ldr:*) IPC wrapper for Atmosphere extensions.
 * @author SciresM
 * @copyright libnx Authors
 */
#pragma once

#if defined(ATMOSPHERE_OS_HORIZON)
#include <switch.h>
#else
#if defined(__cplusplus)
#include <vapours/results.hpp>
#else
#include <stdint.h>
#include <stddef.h>
typedef uint32_t Result;
#define R_SUCCEED() ((Result)0)
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    u64 keys_down;
    u64 flags;
} CfgOverrideStatus;

#if defined(ATMOSPHERE_OS_HORIZON)
Result ldrPmAtmosphereHasLaunchedBootProgram(bool *out, u64 program_id);
Result ldrDmntAtmosphereHasLaunchedBootProgram(bool *out, u64 program_id);

Result ldrPmAtmosphereGetProgramInfo(LoaderProgramInfo *out, CfgOverrideStatus *out_status, const NcmProgramLocation *loc, const LoaderProgramAttributes *attr);
Result ldrPmAtmospherePinProgram(u64 *out, const NcmProgramLocation *loc, const CfgOverrideStatus *status);
#endif

#ifdef __cplusplus
}
#endif