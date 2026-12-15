/*
 * Copyright 2019 Google Inc.
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "include/core/SkTypeface.h"
#include "include/private/SkOnce.h"
#include "SkRecordReplay.h"
#include "src/core/SkStrikeCache.h"

#ifndef _WIN32
#include <dlfcn.h>
#else
#include <windows.h>
#endif

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <string>


// ##########################################################################
// Driver/Linker API
// ##########################################################################
static bool gRecordingOrReplaying;
static bool gHasDisabledFeatures;

static void (*gRecordReplayPrint)(const char* format, va_list args);
static void (*gRecordReplayAssert)(const char*, va_list);
static void (*gRecordReplayDiagnostic)(const char*, va_list);
static void (*gRecordReplayRegisterPointer)(const void* ptr);
static void (*gRecordReplayUnregisterPointer)(const void* ptr);
static int (*gRecordReplayPointerId)(const void* ptr);

static bool (*gRecordReplayHasDisabledFeatures)();
static bool (*gRecordReplayFeatureEnabled)(const char* feature, const char* subfeature);
static bool (*gRecordReplayAreEventsDisallowed)();
static void (*gRecordReplayBeginDisallowEventsWithLabel)(const char* label);
static void (*gRecordReplayEndDisallowEvents)();
static void (*gRecordReplayBeginPassThroughEvents)();
static void (*gRecordReplayEndPassThroughEvents)();
static bool (*gRecordReplayIsReplaying)(void);
static bool (*gRecordReplayHasDivergedFromRecording)(void);
static uintptr_t (*gRecordReplayValue)(const char* why, uintptr_t v);

template <typename Src, typename Dst>
static inline void CastPointer(const Src src, Dst* dst) {
  static_assert(sizeof(Src) == sizeof(void*), "bad size");
  static_assert(sizeof(Dst) == sizeof(void*), "bad size");
  memcpy((void*)dst, (const void*)&src, sizeof(void*));
}

template <typename T>
static void RecordReplayLoadSymbol(const char* name, T& function) {
#ifndef _WIN32
  void* sym = dlsym(RTLD_DEFAULT, name);
#else
  HMODULE module = GetModuleHandleA("windows-recordreplay.dll");
  void* sym = module ? (void*)GetProcAddress(module, name) : nullptr;
#endif
  if (sym) {
    CastPointer(sym, &function);
  }
}

static inline bool EnsureInitialized() {
  static SkOnce once;
  once([]{
    RecordReplayLoadSymbol("RecordReplayPrint", gRecordReplayPrint);
    RecordReplayLoadSymbol("RecordReplayAssert", gRecordReplayAssert);
    RecordReplayLoadSymbol("RecordReplayDiagnostic", gRecordReplayDiagnostic);
    RecordReplayLoadSymbol("RecordReplayRegisterPointer", gRecordReplayRegisterPointer);
    RecordReplayLoadSymbol("RecordReplayUnregisterPointer", gRecordReplayUnregisterPointer);
    RecordReplayLoadSymbol("RecordReplayPointerId", gRecordReplayPointerId);

    RecordReplayLoadSymbol("RecordReplayHasDisabledFeatures", gRecordReplayHasDisabledFeatures);
    RecordReplayLoadSymbol("RecordReplayFeatureEnabled", gRecordReplayFeatureEnabled);
    RecordReplayLoadSymbol("RecordReplayAreEventsDisallowed", gRecordReplayAreEventsDisallowed);
    RecordReplayLoadSymbol("RecordReplayBeginDisallowEventsWithLabel", gRecordReplayBeginDisallowEventsWithLabel);
    RecordReplayLoadSymbol("RecordReplayEndDisallowEvents", gRecordReplayEndDisallowEvents);
    RecordReplayLoadSymbol("RecordReplayBeginPassThroughEvents", gRecordReplayBeginPassThroughEvents);
    RecordReplayLoadSymbol("RecordReplayEndPassThroughEvents", gRecordReplayEndPassThroughEvents);
    RecordReplayLoadSymbol("RecordReplayIsReplaying", gRecordReplayIsReplaying);
    RecordReplayLoadSymbol("RecordReplayHasDivergedFromRecording", gRecordReplayHasDivergedFromRecording);
    RecordReplayLoadSymbol("RecordReplayValue", gRecordReplayValue);

    gRecordingOrReplaying =
            gRecordReplayFeatureEnabled && gRecordReplayFeatureEnabled("record-replay", nullptr);
    gHasDisabledFeatures = gRecordingOrReplaying && gRecordReplayHasDisabledFeatures();
  });
  return !!gRecordReplayAssert;
}

void SkRecordReplayPrint(const char* format, ...) {
  if (SkRecordReplayIsRecordingOrReplaying()) {
    va_list args;
    va_start(args, format);
    gRecordReplayPrint(format, args);
    va_end(args);
  }
}


void SkRecordReplayAssert(const char* format, ...) {
  // As recordreplay::AssertMaybeEventsDisallowed in Chromium: code that runs with
  // recorded events disallowed, such as Replay's in-process draws, doesn't assert.
  if (EnsureInitialized() && !SkRecordReplayAreEventsDisallowedByDriver()) {
    va_list ap;
    va_start(ap, format);
    gRecordReplayAssert(format, ap);
    va_end(ap);
  }
}

void SkRecordReplayDiagnostic(const char* format, ...) {
  if (EnsureInitialized()) {
    va_list ap;
    va_start(ap, format);
    gRecordReplayDiagnostic(format, ap);
    va_end(ap);
  }
}

void SkRecordReplayRegisterPointer(const void* ptr) {
  if (EnsureInitialized()) {
    gRecordReplayRegisterPointer(ptr);
  }
}

void SkRecordReplayUnregisterPointer(const void* ptr) {
  if (EnsureInitialized()) {
    gRecordReplayUnregisterPointer(ptr);
  }
}

bool SkRecordReplayFeatureEnabled(const char* feature, const char* subfeature) {
  if (EnsureInitialized()) {
    if (!gHasDisabledFeatures) {
        return true;
    }
    return gRecordReplayFeatureEnabled(feature, subfeature);
  }
  return true;
}

bool SkRecordReplayIsRecordingOrReplaying(const char* feature, const char* subfeature) {
  return EnsureInitialized() && gRecordingOrReplaying &&
    (!feature || SkRecordReplayFeatureEnabled(feature, subfeature));
}

bool SkRecordReplayAreEventsDisallowed(const char* why) {
  if (EnsureInitialized()) {
    if (SkRecordReplayIsRecordingOrReplaying("disallow-events", why)) {
      return gRecordReplayAreEventsDisallowed();
    }
  }
  return false;
}

void SkRecordReplayBeginPassThroughEvents() {
  if (EnsureInitialized()) {
    gRecordReplayBeginPassThroughEvents();
  }
}

void SkRecordReplayEndPassThroughEvents() {
  if (EnsureInitialized()) {
    gRecordReplayEndPassThroughEvents();
  }
}

bool SkRecordReplayIsReplaying(void) {
  return EnsureInitialized() && gRecordReplayIsReplaying();
}

bool SkRecordReplayHasDivergedFromRecording(void) {
  return EnsureInitialized() && 
    gRecordReplayIsReplaying() && 
    gRecordReplayHasDivergedFromRecording();
}

bool SkRecordReplayAreEventsDisallowedByDriver() {
  return EnsureInitialized() && gRecordReplayAreEventsDisallowed &&
         gRecordReplayAreEventsDisallowed();
}

static thread_local int gRecordReplayIsolatedDrawDepth;

void SkRecordReplayBeginIsolatedDraw() {
  gRecordReplayIsolatedDrawDepth++;
}

void SkRecordReplayEndIsolatedDraw() {
  if (gRecordReplayIsolatedDrawDepth == 1) {
    SkStrikeCache::RecordReplayIsolatedStrikeCache()->recordReplayPurgeStrikesWithEffects();
  }
  gRecordReplayIsolatedDrawDepth--;
}

void SkRecordReplayPurgeIsolatedStrikes(const SkTypeface& typeface) {
  if (!EnsureInitialized()) {
    return;
  }
  gRecordReplayBeginDisallowEventsWithLabel("SkRecordReplayPurgeIsolatedStrikes");
  gRecordReplayIsolatedDrawDepth++;
  SkStrikeCache::RecordReplayIsolatedStrikeCache()->recordReplayPurgeTypeface(typeface.uniqueID());
  gRecordReplayIsolatedDrawDepth--;
  gRecordReplayEndDisallowEvents();
}

bool SkRecordReplayInIsolatedDraw() {
  return gRecordReplayIsolatedDrawDepth > 0;
}

static bool SkRecordReplayIsolatedDrawAssertsEnabled() {
  static const bool enabled = !!getenv("RECORD_REPLAY_ISOLATED_DRAW_ASSERTS");
  return enabled;
}

static bool SkRecordReplayNoteBudget() {
  static std::atomic<int> count;
  return count++ < 2000;
}

void SkRecordReplayIsolatedDrawAssert(const char* what, const void* address) {
  if (SkRecordReplayIsolatedDrawAssertsEnabled() && SkRecordReplayInIsolatedDraw()) {
    SkRecordReplayPrint("IsolatedDrawAssert failed: %s caller=%p", what, address);
    abort();
  }
}

void SkRecordReplayDisallowedIdNote(const char* what, const void* address) {
  if (SkRecordReplayIsolatedDrawAssertsEnabled() && !SkRecordReplayInIsolatedDraw() &&
      SkRecordReplayNoteBudget()) {
    SkRecordReplayPrint("IsolatedDrawNote %s outside an isolated draw caller=%p", what, address);
  }
}

bool SkRecordReplayAreEventsUnavailable(const char* why) {
  return SkRecordReplayAreEventsDisallowed(why) ||
    SkRecordReplayHasDivergedFromRecording();
}

uintptr_t SkRecordReplayValue(const char* why, uintptr_t v) {
  if (SkRecordReplayIsRecordingOrReplaying("values", why)) {
    return gRecordReplayValue(why, v);
  }
  return v;
}