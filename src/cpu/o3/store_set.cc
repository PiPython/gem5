/*
 * Copyright (c) 2004-2006 The Regents of The University of Michigan
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met: redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer;
 * redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution;
 * neither the name of the copyright holders nor the names of its
 * contributors may be used to endorse or promote products derived from
 * this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "base/intmath.hh"
#include "base/logging.hh"
#include "base/trace.hh"
#include "cpu/o3/store_set.hh"
#include "debug/StoreSet.hh"
#include "mem/cache/tags/indexing_policies/base.hh"
#include "mem/cache/replacement_policies/base.hh"

namespace gem5
{

namespace o3
{

StoreSet::StoreSet(std::string_view name_, uint64_t clear_period,
                   size_t _SSIT_entries, int _SSIT_assoc,
                   replacement_policy::Base *_replPolicy,
                   BaseIndexingPolicy *_indexingPolicy, int _LFST_size,
                   bool confidence_enable, unsigned confidence_threshold,
                   unsigned confidence_sample_period,
                   unsigned confidence_violation_rate_threshold,
                   unsigned confidence_throttle_period,
                   unsigned confidence_min_accesses,
                   unsigned confidence_table_entries,
                   bool confidence_cost_gate_enable,
                   bool mdb_confidence_enable,
                   unsigned mdb_no_overlap_threshold)
  : Named(name_),
    SSIT("SSIT", _SSIT_entries, _SSIT_assoc,
	 _replPolicy, _indexingPolicy,
	 SSITEntry(genTagExtractor(_indexingPolicy))),
    clearPeriod(clear_period), SSITSize(_SSIT_entries),
    LFSTSize(_LFST_size), confidenceEnable(confidence_enable),
    confidenceThreshold(confidence_threshold),
    confidenceSamplePeriod(confidence_sample_period),
    confidenceViolationRateThreshold(confidence_violation_rate_threshold),
    confidenceThrottlePeriod(confidence_throttle_period),
    confidenceMinAccesses(confidence_min_accesses),
    confidenceTableEntries(confidence_table_entries),
    confidenceCostGateEnable(confidence_cost_gate_enable),
    mdbConfidenceEnable(mdb_confidence_enable),
    mdbNoOverlapThreshold(mdb_no_overlap_threshold)
{
    DPRINTF(StoreSet, "StoreSet: Creating store set object.\n");
    DPRINTF(StoreSet, "StoreSet: SSIT size: %i, LFST size: %i.\n",
            SSITSize, LFSTSize);

    if (!isPowerOf2(SSITSize)) {
        fatal("Invalid SSIT size!\n");
    }

    if (!isPowerOf2(LFSTSize)) {
        fatal("Invalid LFST size!\n");
    }

    fatal_if(confidenceEnable && confidenceThreshold == 0,
             "StoreSet confidence threshold must be greater than zero");
    fatal_if(confidenceEnable && confidenceSamplePeriod == 0,
             "StoreSet confidence sample period must be greater than zero");
    fatal_if(confidenceEnable && confidenceMinAccesses == 0,
             "StoreSet confidence min accesses must be greater than zero");
    fatal_if(confidenceEnable && confidenceTableEntries == 0,
             "StoreSet confidence table entries must be greater than zero");
    fatal_if(confidenceViolationRateThreshold > 100,
             "StoreSet confidence violation-rate threshold must be <= 100");
    fatal_if(mdbConfidenceEnable && mdbNoOverlapThreshold == 0,
             "StoreSet MDB no-overlap threshold must be greater than zero");
    fatal_if(confidenceEnable && mdbConfidenceEnable,
             "StoreSet pair and MDB confidence modes are mutually exclusive");

    LFST.resize(LFSTSize);

    validLFST.resize(LFSTSize);

    for (int i = 0; i < LFSTSize; ++i) {
        validLFST[i] = false;
        LFST[i] = 0;
    }

    memOpsPred = 0;
}

StoreSet::~StoreSet()
{
}

void
StoreSet::init(uint64_t clear_period, size_t _SSIT_entries,
               int _SSIT_assoc, replacement_policy::Base *_replPolicy,
               BaseIndexingPolicy *_indexingPolicy, int _LFST_size,
               bool confidence_enable, unsigned confidence_threshold,
               unsigned confidence_sample_period,
               unsigned confidence_violation_rate_threshold,
               unsigned confidence_throttle_period,
               unsigned confidence_min_accesses,
               unsigned confidence_table_entries,
               bool confidence_cost_gate_enable,
               bool mdb_confidence_enable,
               unsigned mdb_no_overlap_threshold)
{
    SSITSize = _SSIT_entries;
    LFSTSize = _LFST_size;
    clearPeriod = clear_period;
    confidenceEnable = confidence_enable;
    confidenceThreshold = confidence_threshold;
    confidenceSamplePeriod = confidence_sample_period;
    confidenceViolationRateThreshold = confidence_violation_rate_threshold;
    confidenceThrottlePeriod = confidence_throttle_period;
    confidenceMinAccesses = confidence_min_accesses;
    confidenceTableEntries = confidence_table_entries;
    confidenceCostGateEnable = confidence_cost_gate_enable;
    mdbConfidenceEnable = mdb_confidence_enable;
    mdbNoOverlapThreshold = mdb_no_overlap_threshold;

    DPRINTF(StoreSet, "StoreSet: Creating store set object.\n");
    DPRINTF(StoreSet, "StoreSet: SSIT size: %i, LFST size: %i.\n",
            SSITSize, LFSTSize);

    fatal_if(confidenceEnable && confidenceThreshold == 0,
             "StoreSet confidence threshold must be greater than zero");
    fatal_if(confidenceEnable && confidenceSamplePeriod == 0,
             "StoreSet confidence sample period must be greater than zero");
    fatal_if(confidenceEnable && confidenceMinAccesses == 0,
             "StoreSet confidence min accesses must be greater than zero");
    fatal_if(confidenceEnable && confidenceTableEntries == 0,
             "StoreSet confidence table entries must be greater than zero");
    fatal_if(confidenceViolationRateThreshold > 100,
             "StoreSet confidence violation-rate threshold must be <= 100");
    fatal_if(mdbConfidenceEnable && mdbNoOverlapThreshold == 0,
             "StoreSet MDB no-overlap threshold must be greater than zero");
    fatal_if(confidenceEnable && mdbConfidenceEnable,
             "StoreSet pair and MDB confidence modes are mutually exclusive");

    SSIT.init(SSITSize, _SSIT_assoc, _replPolicy, _indexingPolicy,
	      SSITEntry(genTagExtractor(_indexingPolicy)));

    LFST.resize(LFSTSize);

    validLFST.resize(LFSTSize);

    for (int i = 0; i < LFSTSize; ++i) {
        validLFST[i] = false;
        LFST[i] = 0;
    }

    memOpsPred = 0;
    pairConfidence.clear();
    pairTouchCounter = 0;
    pairEvictions = 0;
}


StoreSet::PairState &
StoreSet::pairState(Addr store_PC, Addr load_PC)
{
    PairKey key{store_PC, load_PC};
    auto it = pairConfidence.find(key);
    if (it != pairConfidence.end()) {
        it->second.lastTouch = ++pairTouchCounter;
        return it->second;
    }

    if (confidenceTableEntries != 0 &&
        pairConfidence.size() >= confidenceTableEntries) {
        auto victim = pairConfidence.end();
        for (auto candidate = pairConfidence.begin();
             candidate != pairConfidence.end(); ++candidate) {
            if (victim == pairConfidence.end() ||
                candidate->second.lastTouch < victim->second.lastTouch) {
                victim = candidate;
            }
        }
        assert(victim != pairConfidence.end());
        pairConfidence.erase(victim);
        ++pairEvictions;
    }

    auto result = pairConfidence.emplace(key, PairState{});
    result.first->second.lastTouch = ++pairTouchCounter;
    return result.first->second;
}

void
StoreSet::updateEwma(uint64_t &average, uint64_t sample)
{
    if (average == 0) {
        average = sample;
    } else {
        average = (average * 7 + sample) >> 3;
    }
}

void
StoreSet::recordPairAccess(PairState &state)
{
    if (state.windowAccesses >= confidenceSamplePeriod) {
        state.windowAccesses >>= 1;
        state.windowViolations >>= 1;
    }

    ++state.windowAccesses;
}

bool
StoreSet::recordPairViolation(Addr store_PC, Addr load_PC,
                              InstSeqNum seq_distance)
{
    PairState &state = pairState(store_PC, load_PC);

    state.mode = PairMode::Wait;
    state.noOverlapStreak = 0;
    state.bypassChecks = 0;
    if (seq_distance != 0) {
        updateEwma(state.violationDistanceEwma, seq_distance);
    }

    if (state.windowAccesses == 0) {
        state.windowAccesses = 1;
    }
    ++state.windowViolations;

    uint64_t violation_pct =
        static_cast<uint64_t>(state.windowViolations) * 100;
    uint64_t threshold_pct =
        static_cast<uint64_t>(state.windowAccesses) *
        confidenceViolationRateThreshold;

    bool throttle_activated = false;
    if (confidenceThrottlePeriod != 0 &&
        state.windowAccesses >= confidenceMinAccesses &&
        violation_pct >= threshold_pct) {
        throttle_activated = state.throttleRemaining == 0;
        state.throttleRemaining = confidenceThrottlePeriod;
    }

    DPRINTF(StoreSet, "StoreSet: violation for pair store %#x, load %#x, "
            "rate %u/%u, throttle remaining %u\n", store_PC, load_PC,
            state.windowViolations, state.windowAccesses,
            state.throttleRemaining);

    return throttle_activated;
}

bool
StoreSet::violation(Addr store_PC, Addr load_PC, InstSeqNum seq_distance)
{
    auto ld_entry = SSIT.findEntry({load_PC});
    auto st_entry = SSIT.findEntry({store_PC});

    bool valid_load_SSID  = ld_entry && ld_entry->isValid();
    bool valid_store_SSID = st_entry && st_entry->isValid();
    bool mdb_reset = mdbConfidenceEnable && valid_load_SSID &&
        ld_entry->noOverlapCount() != 0;

    if (!valid_load_SSID && !valid_store_SSID) {
        // Calculate a new SSID here.
        SSID new_set = calcSSID(load_PC);

        assert(new_set < LFSTSize);

        SSITEntry *ld_entry = SSIT.findVictim({load_PC});
        ld_entry->setSSID(new_set);
        SSIT.insertEntry({load_PC}, ld_entry);

        SSITEntry *st_entry = SSIT.findVictim({store_PC});
        st_entry->setSSID(new_set);
        SSIT.insertEntry({store_PC}, st_entry);

        DPRINTF(StoreSet, "StoreSet: Neither load nor store had a valid "
                "storeset, creating a new one: %i for load %#x, store %#x\n",
                new_set, load_PC, store_PC);
    } else if (valid_load_SSID && !valid_store_SSID) {
        SSID load_SSID = ld_entry->getSSID();
        SSITEntry *st_entry = SSIT.findVictim({store_PC});
        st_entry->setSSID(load_SSID);
        SSIT.insertEntry({store_PC}, st_entry);

        assert(load_SSID < LFSTSize);

        DPRINTF(StoreSet, "StoreSet: Load had a valid store set.  Adding "
                "store to that set: %i for load %#x, store %#x\n",
                load_SSID, load_PC, store_PC);
    } else if (!valid_load_SSID && valid_store_SSID) {
        SSID store_SSID = st_entry->getSSID();
        SSITEntry *ld_entry = SSIT.findVictim({load_PC});
        ld_entry->setSSID(store_SSID);
        SSIT.insertEntry({load_PC}, ld_entry);

        DPRINTF(StoreSet, "StoreSet: Store had a valid store set: %i for "
                "load %#x, store %#x\n",
                store_SSID, load_PC, store_PC);
    } else {
        SSID load_SSID = ld_entry->getSSID();
        SSID store_SSID = st_entry->getSSID();

        assert(load_SSID < LFSTSize && store_SSID < LFSTSize);

        // The store set with the lower number wins
        if (store_SSID > load_SSID) {
            st_entry->setSSID(load_SSID);

            DPRINTF(StoreSet, "StoreSet: Load had smaller store set: %i; "
                    "for load %#x, store %#x\n",
                    load_SSID, load_PC, store_PC);
        } else {
            ld_entry->setSSID(store_SSID);

            DPRINTF(StoreSet, "StoreSet: Store had smaller store set: %i; "
                    "for load %#x, store %#x\n",
                    store_SSID, load_PC, store_PC);
        }
    }

    if (mdbConfidenceEnable) {
        resetMdbPrediction(load_PC);
    }

    if (confidenceEnable) {
        return recordPairViolation(store_PC, load_PC, seq_distance);
    }

    return mdb_reset;
}

void
StoreSet::checkClear()
{
    memOpsPred++;
    if (memOpsPred > clearPeriod) {
        DPRINTF(StoreSet, "Wiping predictor state beacuse %d ld/st executed\n",
                clearPeriod);
        memOpsPred = 0;
        clear();
    }
}

void
StoreSet::insertLoad(Addr load_PC, InstSeqNum load_seq_num)
{
    checkClear();
    // Does nothing.
    return;
}

void
StoreSet::insertStore(Addr store_PC, InstSeqNum store_seq_num, ThreadID tid)
{
    auto st_entry = SSIT.findEntry({store_PC});

    bool valid_entry = st_entry && st_entry->isValid();

    int store_SSID;

    checkClear();

    if (!valid_entry) {
        // Do nothing if there's no valid entry.
        return;
    } else {
        store_SSID = st_entry->getSSID();

        assert(store_SSID < LFSTSize);

        // Update the last store that was fetched with the current one.
        LFST[store_SSID] = store_seq_num;

        validLFST[store_SSID] = 1;

        storeList[store_seq_num] = store_SSID;

        DPRINTF(StoreSet, "Store %#x updated the LFST, SSID: %i\n",
                store_PC, store_SSID);
    }
}

StoreSet::CheckInstResult
StoreSet::checkInst(Addr PC)
{
    CheckInstResult result;
    auto entry = SSIT.findEntry({PC});
    bool valid_ssit = entry && entry->isValid();

    int inst_SSID;

    if (!valid_ssit) {
        DPRINTF(StoreSet, "Inst %#x has no SSID\n", PC);

        result.reason = CheckInstReason::NoSSID;
        return result;
    } else {
        inst_SSID = entry->getSSID();

        assert(inst_SSID < LFSTSize);

        if (!validLFST[inst_SSID]) {

            DPRINTF(StoreSet, "Inst %#x with SSID %i had no "
                    "dependency\n", PC, inst_SSID);

            result.reason = CheckInstReason::NoLFST;
            return result;
        } else {
            DPRINTF(StoreSet, "Inst %#x with SSID %i had LFST "
                    "inum of %i\n", PC, inst_SSID, LFST[inst_SSID]);

            result.storeSeqNum = LFST[inst_SSID];
            result.reason = CheckInstReason::Predicted;
            return result;
        }
    }
}

StoreSet::PairDecision
StoreSet::checkPair(Addr store_PC, Addr load_PC)
{
    if (!confidenceEnable) {
        return {true, PairDecisionReason::Disabled};
    }

    PairState &state = pairState(store_PC, load_PC);
    recordPairAccess(state);

    if (state.throttleRemaining != 0) {
        --state.throttleRemaining;
        DPRINTF(StoreSet, "StoreSet: pair store %#x, load %#x forced to "
                "wait by throttle, remaining %u\n", store_PC, load_PC,
                state.throttleRemaining);
        return {true, PairDecisionReason::Throttled};
    }

    if (state.mode == PairMode::Wait) {
        DPRINTF(StoreSet, "StoreSet: pair store %#x, load %#x in wait mode, "
                "no-overlap streak %u/%u\n", store_PC, load_PC,
                state.noOverlapStreak, confidenceThreshold);
        return {true, PairDecisionReason::StrongWait};
    }

    if (confidenceCostGateEnable && state.violationDistanceEwma != 0 &&
        state.waitCostEwma <= state.violationDistanceEwma) {
        DPRINTF(StoreSet, "StoreSet: pair store %#x, load %#x kept waiting "
                "by cost gate, wait ewma %llu, violation-distance ewma %llu\n",
                store_PC, load_PC,
                static_cast<unsigned long long>(state.waitCostEwma),
                static_cast<unsigned long long>(state.violationDistanceEwma));
        return {true, PairDecisionReason::StrongWait};
    }

    ++state.bypassChecks;
    if (state.bypassChecks >= confidenceSamplePeriod) {
        state.bypassChecks = 0;
        DPRINTF(StoreSet, "StoreSet: pair store %#x, load %#x sampled after "
                "%u bypass candidates\n", store_PC, load_PC,
                confidenceSamplePeriod);
        return {true, PairDecisionReason::Sample};
    }

    DPRINTF(StoreSet, "StoreSet: pair store %#x, load %#x bypassed LFST "
            "candidate, bypass count %u/%u\n", store_PC, load_PC,
            state.bypassChecks, confidenceSamplePeriod);

    return {false, PairDecisionReason::Bypass};
}

void
StoreSet::resolvePrediction(Addr store_PC, Addr load_PC, bool overlap)
{
    if (!confidenceEnable) {
        return;
    }

    PairState &state = pairState(store_PC, load_PC);

    if (overlap) {
        state.mode = PairMode::Wait;
        state.noOverlapStreak = 0;
        state.bypassChecks = 0;

        DPRINTF(StoreSet, "StoreSet: pair store %#x, load %#x overlapped, "
                "returning to strong wait\n", store_PC, load_PC);
        return;
    }

    if (state.noOverlapStreak < confidenceThreshold) {
        ++state.noOverlapStreak;
    }

    if (state.noOverlapStreak >= confidenceThreshold) {
        state.mode = PairMode::Bypass;
    }

    DPRINTF(StoreSet, "StoreSet: pair store %#x, load %#x no-overlap, "
            "streak %u/%u, mode %s\n", store_PC, load_PC,
            state.noOverlapStreak, confidenceThreshold,
            state.mode == PairMode::Bypass ? "bypass" : "wait");
}

void
StoreSet::recordWaitCost(Addr store_PC, Addr load_PC, uint64_t wait_ticks)
{
    if (!confidenceEnable) {
        return;
    }

    PairState &state = pairState(store_PC, load_PC);
    updateEwma(state.waitCostEwma, wait_ticks);
}

bool
StoreSet::checkMdbBypass(Addr load_PC) const
{
    if (!mdbConfidenceEnable) {
        return false;
    }

    auto entry = SSIT.findEntry({load_PC});
    return entry && entry->isValid() &&
        entry->noOverlapCount() >= mdbNoOverlapThreshold;
}

bool
StoreSet::resolveMdbPrediction(Addr load_PC, bool overlap)
{
    if (!mdbConfidenceEnable) {
        return false;
    }

    auto entry = SSIT.findEntry({load_PC});
    if (!entry || !entry->isValid()) {
        return false;
    }

    if (overlap) {
        entry->resetNoOverlapCount();
        return false;
    }

    return entry->recordNoOverlap(mdbNoOverlapThreshold);
}

bool
StoreSet::resetMdbPrediction(Addr load_PC)
{
    if (!mdbConfidenceEnable) {
        return false;
    }

    auto entry = SSIT.findEntry({load_PC});
    if (!entry || !entry->isValid()) {
        return false;
    }

    bool had_confidence = entry->noOverlapCount() != 0;
    entry->resetNoOverlapCount();
    return had_confidence;
}

void
StoreSet::issued(Addr issued_PC, InstSeqNum issued_seq_num, bool is_store)
{
    // This only is updated upon a store being issued.
    if (!is_store) {
        return;
    }

    auto entry = SSIT.findEntry({issued_PC});
    bool valid_ssit = entry && entry->isValid();

    int store_SSID;

    SeqNumMapIt store_list_it = storeList.find(issued_seq_num);

    if (store_list_it != storeList.end()) {
        storeList.erase(store_list_it);
    }

    // Make sure the SSIT still has a valid entry for the issued store.
    if (!valid_ssit) {
        return;
    }

    store_SSID = entry->getSSID();

    assert(store_SSID < LFSTSize);

    // If the last fetched store in the store set refers to the store that
    // was just issued, then invalidate the entry.
    if (validLFST[store_SSID] && LFST[store_SSID] == issued_seq_num) {
        DPRINTF(StoreSet, "StoreSet: store invalidated itself in LFST.\n");
        validLFST[store_SSID] = false;
    }
}

void
StoreSet::squash(InstSeqNum squashed_num, ThreadID tid)
{
    DPRINTF(StoreSet, "StoreSet: Squashing until inum %i\n",
            squashed_num);

    int idx;
    SeqNumMapIt store_list_it = storeList.begin();

    //@todo:Fix to only delete from correct thread
    while (!storeList.empty()) {
        idx = (*store_list_it).second;

        if ((*store_list_it).first <= squashed_num) {
            break;
        }

        bool younger = LFST[idx] > squashed_num;

        if (validLFST[idx] && younger) {
            DPRINTF(StoreSet, "Squashed [sn:%lli]\n", LFST[idx]);
            validLFST[idx] = false;

            storeList.erase(store_list_it++);
        } else if (!validLFST[idx] && younger) {
            storeList.erase(store_list_it++);
        }
    }
}

void
StoreSet::clear()
{
    SSIT.clear();

    for (int i = 0; i < LFSTSize; ++i) {
        validLFST[i] = false;
    }

    storeList.clear();
    pairConfidence.clear();
}

void
StoreSet::dump()
{
    cprintf("storeList.size(): %i\n", storeList.size());
    SeqNumMapIt store_list_it = storeList.begin();

    int num = 0;

    while (store_list_it != storeList.end()) {
        cprintf("%i: [sn:%lli] SSID:%i\n",
                num, (*store_list_it).first, (*store_list_it).second);
        num++;
        store_list_it++;
    }
}

} // namespace o3
} // namespace gem5
