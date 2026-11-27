/*
 * Copyright (c) 2004-2005 The Regents of The University of Michigan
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

#ifndef __CPU_O3_STORE_SET_HH__
#define __CPU_O3_STORE_SET_HH__

#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/cache/associative_cache.hh"
#include "base/cache/cache_entry.hh"
#include "base/named.hh"
#include "base/types.hh"
#include "cpu/inst_seq.hh"

class BaseIndexingPolicy;

namespace replacement_policy {
class Base;
}

namespace gem5
{

namespace o3
{

struct ltseqnum
{
    bool
    operator()(const InstSeqNum &lhs, const InstSeqNum &rhs) const
    {
        return lhs > rhs;
    }
};


/**
 * Implements a store set predictor for determining if memory
 * instructions are dependent upon each other.  See paper "Memory
 * Dependence Prediction using Store Sets" by Chrysos and Emer.  SSID
 * stands for Store Set ID, SSIT stands for Store Set ID Table, and
 * LFST is Last Fetched Store Table.
 */
class StoreSet : public Named
{
  public:
    typedef Addr SSID;

    class SSITEntry : public CacheEntry
    {
      private:
        SSID _ssid;
        unsigned _noOverlapCount = 0;
      public:
        using TagExtractor = std::function<Addr(Addr)>;

        SSITEntry(TagExtractor ext) : CacheEntry(ext), _ssid(MaxAddr) {}

        void setSSID(SSID id)
        {
            _ssid = id;
            _noOverlapCount = 0;
        }
        SSID getSSID(void) const { return _ssid; }
        unsigned noOverlapCount(void) const { return _noOverlapCount; }
        void resetNoOverlapCount(void) { _noOverlapCount = 0; }
        bool recordNoOverlap(unsigned threshold)
        {
            if (_noOverlapCount >= threshold) {
                return false;
            }
            ++_noOverlapCount;
            return _noOverlapCount == threshold;
        }
    };

    enum class CheckInstReason
    {
        NoSSID,
        NoLFST,
        Predicted,
    };

    struct CheckInstResult
    {
        InstSeqNum storeSeqNum = 0;
        CheckInstReason reason = CheckInstReason::NoSSID;

        bool candidate(void) const { return reason == CheckInstReason::Predicted; }
    };

    enum class PairDecisionReason
    {
        Disabled,
        StrongWait,
        Bypass,
        Sample,
        Throttled,
    };

    struct PairDecision
    {
        bool wait = true;
        PairDecisionReason reason = PairDecisionReason::Disabled;

        bool bypassed(void) const { return !wait; }
    };

    /** Default constructor.  init() must be called prior to use. */
    StoreSet() : Named("StoreSets"), SSIT("SSIT") {};

    /** Creates store set predictor with given table sizes. */
    StoreSet(std::string_view name, uint64_t clear_period,
             size_t SSIT_entries, int SSIT_assoc,
             replacement_policy::Base *replPolicy,
             BaseIndexingPolicy *indexingPolicy, int LFST_size,
             bool confidence_enable, unsigned confidence_threshold,
             unsigned confidence_sample_period,
             unsigned confidence_violation_rate_threshold,
             unsigned confidence_throttle_period,
             unsigned confidence_min_accesses,
             unsigned confidence_table_entries,
             bool confidence_cost_gate_enable,
             bool mdb_confidence_enable,
             unsigned mdb_no_overlap_threshold);

    /** Default destructor. */
    ~StoreSet();

    /** Initializes the store set predictor with the given table sizes. */
    void init(uint64_t clear_period,
              size_t SSIT_entries, int SSIT_assoc,
              replacement_policy::Base *_replPolicy,
              BaseIndexingPolicy *_indexingPolicy, int LFST_size,
              bool confidence_enable, unsigned confidence_threshold,
              unsigned confidence_sample_period,
              unsigned confidence_violation_rate_threshold,
              unsigned confidence_throttle_period,
              unsigned confidence_min_accesses,
              unsigned confidence_table_entries,
              bool confidence_cost_gate_enable,
              bool mdb_confidence_enable,
              unsigned mdb_no_overlap_threshold);

    /** Records a memory ordering violation between the younger load
     * and the older store. */
    bool violation(Addr store_PC, Addr load_PC, InstSeqNum seq_distance = 0);

    /** Clears the store set predictor every so often so that all the
     * entries aren't used and stores are constantly predicted as
     * conflicting.
     */
    void checkClear();

    /** Inserts a load into the store set predictor.  This does nothing but
     * is included in case other predictors require a similar function.
     */
    void insertLoad(Addr load_PC, InstSeqNum load_seq_num);

    /** Inserts a store into the store set predictor.  Updates the
     * LFST if the store has a valid SSID. */
    void insertStore(Addr store_PC, InstSeqNum store_seq_num, ThreadID tid);

    /** Checks if the instruction with the given PC is dependent upon
     * any store.  @return Returns the sequence number of the store
     * instruction this PC is dependent upon.  Returns 0 if none.
     */
    CheckInstResult checkInst(Addr PC);

    /** Returns whether a store/load PC pair should wait on the LFST edge. */
    PairDecision checkPair(Addr store_PC, Addr load_PC);

    /** Updates pair confidence after a sampled/predicted wait resolves. */
    void resolvePrediction(Addr store_PC, Addr load_PC, bool overlap);

    /** Updates pair cost state after a predicted wait releases. */
    void recordWaitCost(Addr store_PC, Addr load_PC, uint64_t wait_ticks);

    /** Returns whether a load-PC MDB entry bypasses its LFST candidate. */
    bool checkMdbBypass(Addr load_PC) const;

    /** Updates load-PC MDB confidence after a waited candidate resolves. */
    bool resolveMdbPrediction(Addr load_PC, bool overlap);

    /** Resets load-PC MDB confidence after a real ordering violation. */
    bool resetMdbPrediction(Addr load_PC);

    /** Records this PC/sequence number as issued. */
    void issued(Addr issued_PC, InstSeqNum issued_seq_num, bool is_store);

    /** Squashes for a specific thread until the given sequence number. */
    void squash(InstSeqNum squashed_num, ThreadID tid);

    /** Resets all tables. */
    void clear();

    /** Returns whether store/load pair confidence gates LFST predictions. */
    bool confidenceEnabled(void) const { return confidenceEnable; }

    /** Returns whether load-PC MDB confidence gates LFST predictions. */
    bool mdbConfidenceEnabled(void) const { return mdbConfidenceEnable; }

    /** Returns the number of live store/load pair confidence entries. */
    size_t pairTableSize(void) const { return pairConfidence.size(); }

    /** Returns cumulative store/load pair confidence table evictions. */
    uint64_t pairTableEvictions(void) const { return pairEvictions; }

    /** Debug function to dump the contents of the store list. */
    void dump();

  private:
    enum class PairMode
    {
        Wait,
        Bypass,
    };

    struct PairKey
    {
        Addr storePC = 0;
        Addr loadPC = 0;

        bool operator==(const PairKey &other) const
        {
            return storePC == other.storePC && loadPC == other.loadPC;
        }
    };

    struct PairKeyHash
    {
        std::size_t operator()(const PairKey &key) const
        {
            std::size_t store_hash = std::hash<Addr>{}(key.storePC);
            std::size_t load_hash = std::hash<Addr>{}(key.loadPC);
            return store_hash ^ (load_hash + 0x9e3779b97f4a7c15ULL +
                                 (store_hash << 6) + (store_hash >> 2));
        }
    };

    struct PairState
    {
        PairMode mode = PairMode::Wait;
        unsigned noOverlapStreak = 0;
        unsigned bypassChecks = 0;
        unsigned windowAccesses = 0;
        unsigned windowViolations = 0;
        unsigned throttleRemaining = 0;
        uint64_t lastTouch = 0;
        uint64_t waitCostEwma = 0;
        uint64_t violationDistanceEwma = 0;
    };

    PairState &pairState(Addr store_PC, Addr load_PC);

    /** Records a pair LFST candidate for violation-rate accounting. */
    void recordPairAccess(PairState &state);

    /** Records a real ordering violation and applies pair throttling. */
    bool recordPairViolation(Addr store_PC, Addr load_PC,
                             InstSeqNum seq_distance);

    /** Updates a fixed-point EWMA with alpha 1/8. */
    static void updateEwma(uint64_t &average, uint64_t sample);

    /** Calculates a Store Set ID based on the PC. */
    inline SSID calcSSID(Addr PC)
    { return ((PC ^ (PC >> 10)) % LFSTSize); }

    /** The Store Set ID Table. */
    AssociativeCache<SSITEntry> SSIT;

    /** Last Fetched Store Table. */
    std::vector<InstSeqNum> LFST;

    /** Bit vector to tell if the LFST has a valid entry. */
    std::vector<bool> validLFST;

    /** Map of stores that have been inserted into the store set, but
     * not yet issued or squashed.
     */
    std::map<InstSeqNum, int, ltseqnum> storeList;

    typedef std::map<InstSeqNum, int, ltseqnum>::iterator SeqNumMapIt;

    /** Number of loads/stores to process before wiping predictor so all
     * entries don't get saturated
     */
    uint64_t clearPeriod;

    /** Store Set ID Table size, in entries. */
    int SSITSize;

    /** Last Fetched Store Table size, in entries. */
    int LFSTSize;

    /** Number of memory operations predicted since last clear of predictor */
    int memOpsPred;

    using PairConfidenceTable =
        std::unordered_map<PairKey, PairState, PairKeyHash>;

    /** Per storePC/loadPC confidence state used only to gate LFST waits. */
    PairConfidenceTable pairConfidence;

    /** Monotonic touch counter used for approximate LRU replacement. */
    uint64_t pairTouchCounter = 0;

    /** Cumulative confidence-table replacement count. */
    uint64_t pairEvictions = 0;

    /** Whether store/load pair confidence gates LFST predictions. */
    bool confidenceEnable = false;

    /** Consecutive no-overlap samples required to enter bypass mode. */
    unsigned confidenceThreshold = 2;

    /** Bypass candidates between forced wait samples. */
    unsigned confidenceSamplePeriod = 16;

    /** Violation-rate percentage that disables bypass temporarily. */
    unsigned confidenceViolationRateThreshold = 25;

    /** Pair candidates forced to wait after the violation threshold trips. */
    unsigned confidenceThrottlePeriod = 64;

    /** Minimum pair candidates before violation-rate throttling activates. */
    unsigned confidenceMinAccesses = 8;

    /** Maximum live store/load pair confidence entries. */
    unsigned confidenceTableEntries = 256;

    /** Whether bypass also requires a favorable pair cost estimate. */
    bool confidenceCostGateEnable = false;

    /** Whether load-PC SSIT/MDB entries carry no-overlap confidence. */
    bool mdbConfidenceEnable = false;

    /** Consecutive no-overlap waits required before MDB bypass. */
    unsigned mdbNoOverlapThreshold = 3;
};

} // namespace o3

} // namespace gem5

#endif // __CPU_O3_STORE_SET_HH__
