/*
 * Copyright 2018 Google LLC
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "src/core/SkStrikeCache.h"

#include "include/core/SkGraphics.h"
#include "include/core/SkRefCnt.h"
#include "include/core/SkTraceMemoryDump.h"
#include "include/private/SkAPI.h"
#include "include/private/SkAssert.h"
#include "include/private/SkDebug.h"
#include "include/private/SkMutex.h"
#include "src/core/SkDescriptor.h"
#include "src/core/SkScalerContext.h"
#include "src/core/SkStrike.h"
#include "src/core/SkStrikeSpec.h"

#include <algorithm>
#include <utility>
#include <vector>

class SkScalerContext;
struct SkFontMetrics;

using namespace sktext;

#include "src/core/SkRecordReplay.h"

SkStrikeCache* SkStrikeCache::GlobalStrikeCache() {
    // Replay's isolated draws, which run with recorded events disallowed, find
    // and make glyphs in a cache of their own, so what they cache never
    // changes what recorded threads find in the global cache.
    if (SkRecordReplayInIsolatedDraw()) {
        return RecordReplayIsolatedStrikeCache();
    }
#if defined(SK_ENABLE_THREADLOCAL_STRIKECACHE)
    static thread_local auto* cache = new SkStrikeCache;
    return cache;
#else
    static auto* cache = new SkStrikeCache;
    return cache;
#endif
}

SkStrikeCache* SkStrikeCache::RecordReplayIsolatedStrikeCache() {
    static auto* cache = new SkStrikeCache(SkStrikeCache::RecordReplayIsolated());
    return cache;
}

auto SkStrikeCache::findOrCreateStrike(const SkStrikeSpec& strikeSpec) -> sk_sp<SkStrike> {
    // A descriptor has an effects entry when the strike is made with effects.
    if (fRecordReplayIsolated &&
        strikeSpec.descriptor().findEntry(kEffects_SkDescriptorTag, nullptr)) {
        return this->recordReplayFindOrCreateDrawStrike(strikeSpec);
    }
    SkAutoMutexExclusive ac(fLock);
    sk_sp<SkStrike> strike = this->internalFindStrikeOrNull(strikeSpec.descriptor());

    // https://linear.app/replay/issue/RUN-845
    SkRecordReplayAssert("SkStrikeCache::findOrCreateStrike.1 %u %d", strikeSpec.descriptor().getChecksum(), !!strike);

    if (strike == nullptr) {
        strike = this->internalCreateStrike(strikeSpec);
    }
    this->internalPurge();
    return strike;
}

sk_sp<StrikeForGPU> SkStrikeCache::findOrCreateScopedStrike(const SkStrikeSpec& strikeSpec) {
    return this->findOrCreateStrike(strikeSpec);
}

void SkStrikeCache::PurgeAll() {
    GlobalStrikeCache()->purgeAll();
}

void SkStrikeCache::Dump() {
    SkDebugf("GlyphCache [     used    budget ]\n");
    SkDebugf("    bytes  [ %8zu  %8zu ]\n",
             SkGraphics::GetFontCacheUsed(), SkGraphics::GetFontCacheLimit());
    SkDebugf("    count  [ %8d  %8d ]\n",
             SkGraphics::GetFontCacheCountUsed(), SkGraphics::GetFontCacheCountLimit());

    auto visitor = [](const SkStrike& strike) {
        strike.dump();
    };

    GlobalStrikeCache()->forEachStrike(visitor);
}

void SkStrikeCache::DumpMemoryStatistics(SkTraceMemoryDump* dump) {
    dump->dumpNumericValue(kGlyphCacheDumpName, "size", "bytes", SkGraphics::GetFontCacheUsed());
    dump->dumpNumericValue(kGlyphCacheDumpName, "budget_size", "bytes",
                           SkGraphics::GetFontCacheLimit());
    dump->dumpNumericValue(kGlyphCacheDumpName, "glyph_count", "objects",
                           SkGraphics::GetFontCacheCountUsed());
    dump->dumpNumericValue(kGlyphCacheDumpName, "budget_glyph_count", "objects",
                           SkGraphics::GetFontCacheCountLimit());

    if (dump->getRequestedDetails() == SkTraceMemoryDump::kLight_LevelOfDetail) {
        dump->setMemoryBacking(kGlyphCacheDumpName, "malloc", nullptr);
        return;
    }

    auto visitor = [&](const SkStrike& strike) {
        strike.dumpMemoryStatistics(dump);
    };

    GlobalStrikeCache()->forEachStrike(visitor);
}

sk_sp<SkStrike> SkStrikeCache::findStrike(const SkDescriptor& desc) {
    SkAutoMutexExclusive ac(fLock);
    sk_sp<SkStrike> result = this->internalFindStrikeOrNull(desc);
    this->internalPurge();
    return result;
}

auto SkStrikeCache::internalFindStrikeOrNull(const SkDescriptor& desc) -> sk_sp<SkStrike> {

    // Check head because it is likely the strike we are looking for.
    if (fHead != nullptr && fHead->getDescriptor() == desc) { return sk_ref_sp(fHead); }

    // Do the heavy search looking for the strike.
    sk_sp<SkStrike>* strikeHandle = fStrikeLookup.find(desc);
    if (strikeHandle == nullptr) { return nullptr; }
    SkStrike* strikePtr = strikeHandle->get();
    SkASSERT(strikePtr != nullptr);
    if (fHead != strikePtr) {
        // Make most recently used
        strikePtr->fPrev->fNext = strikePtr->fNext;
        if (strikePtr->fNext != nullptr) {
            strikePtr->fNext->fPrev = strikePtr->fPrev;
        } else {
            fTail = strikePtr->fPrev;
        }
        fHead->fPrev = strikePtr;
        strikePtr->fNext = fHead;
        strikePtr->fPrev = nullptr;
        fHead = strikePtr;
    }
    return sk_ref_sp(strikePtr);
}

sk_sp<SkStrike> SkStrikeCache::createStrike(
        const SkStrikeSpec& strikeSpec,
        SkFontMetrics* maybeMetrics,
        std::unique_ptr<SkStrikePinner> pinner) {
    SkAutoMutexExclusive ac(fLock);
    return this->internalCreateStrike(strikeSpec, maybeMetrics, std::move(pinner));
}

auto SkStrikeCache::internalCreateStrike(
        const SkStrikeSpec& strikeSpec,
        SkFontMetrics* maybeMetrics,
        std::unique_ptr<SkStrikePinner> pinner) -> sk_sp<SkStrike> {
    if (fRecordReplayIsolated) {
        // Strikes with effects are made by recordReplayFindOrCreateDrawStrike(). The only
        // other caller, createStrike(), serves the remote glyph cache, which isolated draws
        // don't use.
        SkASSERT(!strikeSpec.descriptor().findEntry(kEffects_SkDescriptorTag, nullptr));
        auto strike =
                this->recordReplayMakeIsolatedStrike(strikeSpec, maybeMetrics, std::move(pinner));
        this->internalAttachToHead(strike);
        return strike;
    }
    std::unique_ptr<SkScalerContext> scaler = strikeSpec.createScalerContext();
    auto strike =
        sk_make_sp<SkStrike>(this, strikeSpec, std::move(scaler), maybeMetrics, std::move(pinner));
    this->internalAttachToHead(strike);
    return strike;
}

// The isolated cache keeps its strikes between draws, but a strike must not decide
// when, or on which thread, its typeface is destroyed: what is cached depends on
// which draws ran, which differs between recording and replaying, and a FreeType
// typeface takes a recorded lock when destroyed. So these strikes hold their
// typeface only weakly, through their scaler context, and SkTypeface::weak_dispose()
// drops them at the typeface's last unref, so its destructor runs where it would
// if nothing were cached.
//
// Every draw that uses a strike holds the typeface itself, through the font it
// draws with, so no draw uses a strike that is dropped there. If one did, the
// destructor would run when that draw releases the strike, on a raster thread and
// so at a point that differs between runs: the weak reference only keeps that
// from being a use after free.
sk_sp<SkStrike> SkStrikeCache::recordReplayMakeIsolatedStrike(
        const SkStrikeSpec& strikeSpec,
        SkFontMetrics* maybeMetrics,
        std::unique_ptr<SkStrikePinner> pinner) {
    std::unique_ptr<SkScalerContext> scaler = strikeSpec.createScalerContext();
    scaler->recordReplayHoldTypefaceWeakly();
    // Only GPU text reads a strike's spec, and isolated draws are drawn in software.
    return sk_make_sp<SkStrike>(this,
                                SkStrikeSpec(strikeSpec.descriptor(), nullptr),
                                std::move(scaler),
                                maybeMetrics,
                                std::move(pinner));
}

// A path effect or mask filter (a blurred text shadow, say) can hold images and
// pictures, whose lifetime a cached strike would decide, and that can't drop their
// strikes when they die. So strikes made with them aren't shared between threads:
// a thread's isolated draws keep them in this list, so that a draw's glyph runs share
// them, until its outermost isolated draw ends. The draw holds its fonts while it
// draws, so releasing a strike before then destroys no typeface. It can destroy an
// effect the draw made during playback, such as cc::DrawLooper's blur mask filters,
// but those hold nothing recorded. Effects whose lifetime matters are held by the
// record. The least recently used strikes are released early to bring the list back
// within a budget of its own. The budget is a target for eviction rather than a hard
// bound: the strike a lookup returns is always kept, even if it alone is over the byte
// target, and glyph runs grow strikes between lookups.
static thread_local std::vector<sk_sp<SkStrike>>* tRecordReplayDrawStrikes;
static constexpr size_t kRecordReplayMaxDrawStrikes = 16;
static constexpr size_t kRecordReplayMaxDrawStrikeBytes = 256 * 1024;

sk_sp<SkStrike> SkStrikeCache::recordReplayFindOrCreateDrawStrike(const SkStrikeSpec& strikeSpec) {
    if (!tRecordReplayDrawStrikes) {
        tRecordReplayDrawStrikes = new std::vector<sk_sp<SkStrike>>;
    }
    std::vector<sk_sp<SkStrike>>& strikes = *tRecordReplayDrawStrikes;
    auto found = std::find_if(strikes.begin(), strikes.end(), [&](const sk_sp<SkStrike>& strike) {
        return strike->getDescriptor() == strikeSpec.descriptor();
    });
    if (found != strikes.end()) {
        std::rotate(found, found + 1, strikes.end());
    } else {
        sk_sp<SkStrike> strike =
                this->recordReplayMakeIsolatedStrike(strikeSpec, nullptr, nullptr);
        // Not in the cache's list, so its memory isn't counted in the cache's total.
        strike->fRemoved = true;
        strikes.push_back(std::move(strike));
    }
    sk_sp<SkStrike> strike = strikes.back();

    // The budget is checked on every lookup, hits included, as strikes grow while glyph
    // runs draw with them. A strike's memory use is updated under fLock. The strikes are
    // released after unlocking it, as the effects they hold could release a typeface whose
    // weak_dispose() takes fLock.
    size_t released = 0;
    {
        SkAutoMutexExclusive ac(fLock);
        size_t bytes = 0;
        for (const sk_sp<SkStrike>& s : strikes) {
            bytes += s->fMemoryUsed;
        }
        while (released + 1 < strikes.size() &&
               (strikes.size() - released > kRecordReplayMaxDrawStrikes ||
                bytes > kRecordReplayMaxDrawStrikeBytes)) {
            bytes -= strikes[released++]->fMemoryUsed;
        }
    }
    strikes.erase(strikes.begin(), strikes.begin() + released);
    return strike;
}

void SkStrikeCache::RecordReplayEndIsolatedDraw() {
    delete std::exchange(tRecordReplayDrawStrikes, nullptr);
}

void SkStrikeCache::recordReplayPurgeTypeface(uint32_t typefaceID) {
    // Declared before the lock, so the strikes are released after unlocking it:
    // destroying a strike can release the last reference to another typeface, through
    // its glyphs' drawables, and that typeface's weak_dispose() takes fLock again.
    std::vector<sk_sp<SkStrike>> removed;
    SkAutoMutexExclusive ac(fLock);
    SkStrike* strike = fHead;
    while (strike != nullptr) {
        SkStrike* next = strike->fNext;
        const auto* rec = static_cast<const SkScalerContextRec*>(
                strike->getDescriptor().findEntry(kRec_SkDescriptorTag, nullptr));
        if (rec->fTypefaceID == typefaceID) {
            removed.push_back(sk_ref_sp(strike));
            this->internalRemoveStrike(strike);
        }
        strike = next;
    }
}

void SkStrikeCache::purgePinned(size_t minBytesNeeded) {
    SkAutoMutexExclusive ac(fLock);
    this->internalPurge(minBytesNeeded, /* checkPinners= */ true);
}

void SkStrikeCache::purgeAll() {
    SkAutoMutexExclusive ac(fLock);
    this->internalPurge(fTotalMemoryUsed, /* checkPinners= */ true);
}

size_t SkStrikeCache::getTotalMemoryUsed() const {
    SkAutoMutexExclusive ac(fLock);
    return fTotalMemoryUsed;
}

int SkStrikeCache::getCacheCountUsed() const {
    SkAutoMutexExclusive ac(fLock);
    return fCacheCount;
}

int SkStrikeCache::getCacheCountLimit() const {
    SkAutoMutexExclusive ac(fLock);
    return fCacheCountLimit;
}

size_t SkStrikeCache::setCacheSizeLimit(size_t newLimit) {
    SkAutoMutexExclusive ac(fLock);

    size_t prevLimit = fCacheSizeLimit;
    fCacheSizeLimit = newLimit;
    this->internalPurge();
    return prevLimit;
}

size_t  SkStrikeCache::getCacheSizeLimit() const {
    SkAutoMutexExclusive ac(fLock);
    return fCacheSizeLimit;
}

int SkStrikeCache::setCacheCountLimit(int newCount) {
    if (newCount < 0) {
        newCount = 0;
    }

    SkAutoMutexExclusive ac(fLock);

    int prevCount = fCacheCountLimit;
    fCacheCountLimit = newCount;
    this->internalPurge();
    return prevCount;
}

void SkStrikeCache::forEachStrike(std::function<void(const SkStrike&)> visitor) const {
    SkAutoMutexExclusive ac(fLock);

    this->validate();

    for (SkStrike* strike = fHead; strike != nullptr; strike = strike->fNext) {
        visitor(*strike);
    }
}

// In Replay's isolated cache this destroys evicted strikes under fLock, which would
// deadlock if one held the last reference to a typeface, whose weak_dispose() takes
// fLock. Only a custom typeface whose glyph drawables own pictures of text can do that.
size_t SkStrikeCache::internalPurge(size_t minBytesNeeded, bool checkPinners) {
#ifndef SK_STRIKE_CACHE_DOESNT_AUTO_CHECK_PINNERS
    // Temporarily default to checking pinners, for staging.
    checkPinners = true;
#endif

    if (fPinnerCount == fCacheCount && !checkPinners)
        return 0;

    size_t bytesNeeded = 0;
    if (fTotalMemoryUsed > fCacheSizeLimit) {
        bytesNeeded = fTotalMemoryUsed - fCacheSizeLimit;
    }
    bytesNeeded = std::max(bytesNeeded, minBytesNeeded);
    if (bytesNeeded) {
        // no small purges!
        bytesNeeded = std::max(bytesNeeded, fTotalMemoryUsed >> 2);
    }

    int countNeeded = 0;
    if (fCacheCount > fCacheCountLimit) {
        countNeeded = fCacheCount - fCacheCountLimit;
        // no small purges!
        countNeeded = std::max(countNeeded, fCacheCount >> 2);
    }

    // early exit
    if (!countNeeded && !bytesNeeded) {
        return 0;
    }

    size_t  bytesFreed = 0;
    int     countFreed = 0;

    // Start at the tail and proceed backwards deleting; the list is in LRU
    // order, with unimportant entries at the tail.
    SkStrike* strike = fTail;
    while (strike != nullptr && (bytesFreed < bytesNeeded || countFreed < countNeeded)) {
        SkStrike* prev = strike->fPrev;

        // Only delete if the strike is not pinned.
        if (strike->fPinner == nullptr || (checkPinners && strike->fPinner->canDelete())) {
            bytesFreed += strike->fMemoryUsed;
            countFreed += 1;
            this->internalRemoveStrike(strike);
        }
        strike = prev;
    }

    this->validate();

#ifdef SPEW_PURGE_STATUS
    if (countFreed) {
        SkDebugf("purging %dK from font cache [%d entries]\n",
                 (int)(bytesFreed >> 10), countFreed);
    }
#endif

    return bytesFreed;
}

void SkStrikeCache::internalAttachToHead(sk_sp<SkStrike> strike) {
    SkASSERT(fStrikeLookup.find(strike->getDescriptor()) == nullptr);
    SkStrike* strikePtr = strike.get();
    fStrikeLookup.set(std::move(strike));
    SkASSERT(nullptr == strikePtr->fPrev && nullptr == strikePtr->fNext);

    fCacheCount += 1;
    fPinnerCount += strikePtr->fPinner != nullptr ? 1 : 0;
    fTotalMemoryUsed += strikePtr->fMemoryUsed;

    if (fHead != nullptr) {
        fHead->fPrev = strikePtr;
        strikePtr->fNext = fHead;
    }

    if (fTail == nullptr) {
        fTail = strikePtr;
    }

    fHead = strikePtr; // Transfer ownership of strike to the cache list.
}

void SkStrikeCache::internalRemoveStrike(SkStrike* strike) {
    SkASSERT(fCacheCount > 0);
    fCacheCount -= 1;
    fPinnerCount -= strike->fPinner != nullptr ? 1 : 0;
    fTotalMemoryUsed -= strike->fMemoryUsed;

    if (strike->fPrev) {
        strike->fPrev->fNext = strike->fNext;
    } else {
        fHead = strike->fNext;
    }
    if (strike->fNext) {
        strike->fNext->fPrev = strike->fPrev;
    } else {
        fTail = strike->fPrev;
    }

    strike->fPrev = strike->fNext = nullptr;
    strike->fRemoved = true;
    fStrikeLookup.remove(strike->getDescriptor());
}

void SkStrikeCache::validate() const {
#ifdef SK_DEBUG
    size_t computedBytes = 0;
    int computedCount = 0;

    const SkStrike* strike = fHead;
    while (strike != nullptr) {
        computedBytes += strike->fMemoryUsed;
        computedCount += 1;
        SkASSERT(fStrikeLookup.findOrNull(strike->getDescriptor()) != nullptr);
        strike = strike->fNext;
    }

    if (fCacheCount != computedCount) {
        SkDebugf("fCacheCount: %d, computedCount: %d", fCacheCount, computedCount);
        SK_ABORT("fCacheCount != computedCount");
    }
    if (fTotalMemoryUsed != computedBytes) {
        SkDebugf("fTotalMemoryUsed: %zu, computedBytes: %zu", fTotalMemoryUsed, computedBytes);
        SK_ABORT("fTotalMemoryUsed == computedBytes");
    }
#endif
}

const SkDescriptor& SkStrikeCache::StrikeTraits::GetKey(const sk_sp<SkStrike>& strike) {
    return strike->getDescriptor();
}

uint32_t SkStrikeCache::StrikeTraits::Hash(const SkDescriptor& descriptor) {
    return descriptor.getChecksum();
}


