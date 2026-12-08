/*
 * Copyright 2026 Record Replay Inc.
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#ifndef SkRecordReplayDraw_DEFINED
#define SkRecordReplayDraw_DEFINED

#include "include/core/SkTypes.h"

// Draws that run with recorded events disallowed and only in one mode, or at
// different points in each: replay's in-process draws of compositor frames
// (components/viz/service/display/record_replay_render.cc in Chromium) and
// event-free tile raster (cc/paint/record_replay_raster_notes.h). Caches that
// recorded threads share are kept apart from such draws, so drawing or not
// never changes what recorded threads find in them.
SK_API void SkRecordReplayBeginIsolatedDraw();
SK_API void SkRecordReplayEndIsolatedDraw();

// Whether this thread is in an isolated draw, which uses caches of its own.
SK_API bool SkRecordReplayInIsolatedDraw();

// Whether the driver disallows recorded events on this thread, regardless of
// the disallow-events feature. Code that runs with events disallowed takes
// IDs from ranges of its own (in Skia and in Chromium's cc).
SK_API bool SkRecordReplayAreEventsDisallowedByDriver();

#endif
