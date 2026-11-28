/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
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
Result amsMitmPmInitialize(void);
void amsMitmPmExit(void);
Service *amsMitmPmGetServiceSession(void);

Result amsMitmPmPrepareLaunchProgram(u64 *out, u64 program_id, const CfgOverrideStatus *status, bool is_application);
#else
static inline Result amsMitmPmInitialize(void) { return R_SUCCEED(); }
static inline void amsMitmPmExit(void) {}
static inline Result amsMitmPmPrepareLaunchProgram(u64 *out, u64 program_id, const CfgOverrideStatus *status, bool is_application) { (void)out; (void)program_id; (void)status; (void)is_application; return R_SUCCEED(); }
#endif

#ifdef __cplusplus
}
#endif