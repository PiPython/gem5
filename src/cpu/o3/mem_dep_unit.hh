/*
 * Copyright (c) 2012, 2014, 2020 ARM Limited
 * All rights reserved
 *
 * The license below extends only to copyright in the software and shall
 * not be construed as granting a license to any other intellectual
 * property including but not limited to intellectual property relating
 * to a hardware implementation of the functionality of the software
 * licensed hereunder.  You may use the software subject to the license
 * terms below provided that you ensure that this notice is replicated
 * unmodified and in its entirety in all distributions of the software,
 * modified or unmodified, in source code or in binary form.
 *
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

#ifndef __CPU_O3_MEM_DEP_UNIT_HH__
#define __CPU_O3_MEM_DEP_UNIT_HH__

#include <fstream>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "base/statistics.hh"
#include "cpu/inst_seq.hh"
#include "cpu/o3/dyn_inst_ptr.hh"
#include "cpu/o3/limits.hh"
#include "cpu/o3/store_set.hh"
#include "debug/MemDepUnit.hh"

namespace gem5
{

struct SNHash
{
    size_t
    operator()(const InstSeqNum &seq_num) const
    {
        unsigned a = (unsigned)seq_num;
        unsigned hash = (((a >> 14) ^ ((a >> 2) & 0xffff))) & 0x7FFFFFFF;
        return hash;
    }
};

struct BaseO3CPUParams;

namespace o3
{

class CPU;
class InstructionQueue;
class LSQ;

/**
 * Memory dependency unit class.  This holds the memory dependence predictor.
 * As memory operations are issued to the IQ, they are also issued to this
 * unit, which then looks up the prediction as to what they are dependent
 * upon.  This unit must be checked prior to a memory operation being able
 * to issue.  Although this is templated, it's somewhat hard to make a generic
 * memory dependence unit.  This one is mostly for store sets; it will be
 * quite limited in what other memory dependence predictions it can also
 * utilize.  Thus this class should be most likely be rewritten for other
 * dependence prediction schemes.
 */
class MemDepUnit
{
  protected:
    std::string _name;

  public:
    /** Empty constructor. Must call init() prior to using in this case. */
    MemDepUnit();

    /** Constructs a MemDepUnit with given parameters. */
    MemDepUnit(const BaseO3CPUParams &params);

    /** Frees up any memory allocated. */
    ~MemDepUnit();

    /** Returns the name of the memory dependence unit. */
    std::string name() const { return _name; }

    /** Initializes the unit with parameters and a thread id. */
    void init(const BaseO3CPUParams &params, ThreadID tid, CPU *cpu);

    /** Determine if we are drained. */
    bool isDrained() const;

    /** Perform sanity checks after a drain. */
    void drainSanityCheck() const;

    /** Takes over from another CPU's thread. */
    void takeOverFrom();

    /** Sets the pointer to the IQ. */
    void setIQ(InstructionQueue *iq_ptr);

    /** Sets the pointer to the LSQ. */
    void setLSQ(LSQ *lsq_ptr);

    /** Inserts a memory instruction. */
    void insert(const DynInstPtr &inst);

    /** Inserts a non-speculative memory instruction. */
    void insertNonSpec(const DynInstPtr &inst);

    /** Inserts a barrier instruction. */
    void insertBarrier(const DynInstPtr &barr_inst);

    /** Indicate that an instruction has its registers ready. */
    void regsReady(const DynInstPtr &inst);

    /** Indicate that a non-speculative instruction is ready. */
    void nonSpecInstReady(const DynInstPtr &inst);

    /** Reschedules an instruction to be re-executed. */
    void reschedule(const DynInstPtr &inst);

    /** Replays all instructions that have been rescheduled by moving them to
     *  the ready list.
     */
    void replay();

    /** Notifies completion of an instruction. */
    void completeInst(const DynInstPtr &inst);

    /** Discards oracle metadata for instructions that have committed. */
    void commit(const InstSeqNum &committed_num);

    /** Squashes all instructions up until a given sequence number for a
     *  specific thread.
     */
    void squash(const InstSeqNum &squashed_num, ThreadID tid);

    /** Indicates an ordering violation between a store and a younger load. */
    void violation(const DynInstPtr &store_inst,
                   const DynInstPtr &violating_load);

    /** Issues the given instruction */
    void issue(const DynInstPtr &inst);

    /** Debugging function to dump the lists of instructions. */
    void dumpLists();

  private:

    /** Completes a memory instruction. */
    void completed(const DynInstPtr &inst);

    /** Wakes any dependents of a memory instruction. */
    void wakeDependents(const DynInstPtr &inst);

    typedef typename std::list<DynInstPtr>::iterator ListIt;

    class MemDepEntry;

    typedef std::shared_ptr<MemDepEntry> MemDepEntryPtr;

    /** Memory dependence entries that track memory operations, marking
     *  when the instruction is ready to execute and what instructions depend
     *  upon it.
     */
    class MemDepEntry
    {
      public:
        /** Constructs a memory dependence entry. */
        MemDepEntry(const DynInstPtr &new_inst);

        /** Frees any pointers. */
        ~MemDepEntry();

        /** Returns the name of the memory dependence entry. */
        std::string name() const { return "memdepentry"; }

        /** The instruction being tracked. */
        DynInstPtr inst;

        /** The iterator to the instruction's location inside the list. */
        ListIt listIt;

        /** A vector of any dependent instructions. */
        std::vector<MemDepEntryPtr> dependInsts;

        struct StoreSetPrediction
        {
            struct OracleOlderStore
            {
                InstSeqNum seqNum = 0;
                Addr storePC = 0;
                bool addrValid = false;
                Addr effAddr = 0;
                unsigned effSize = 0;
            };

            bool valid = false;
            InstSeqNum storeSeqNum = 0;
            Addr storePC = 0;
            StoreSet::PairDecisionReason reason =
                StoreSet::PairDecisionReason::Disabled;
            Tick waitStartTick = 0;
            Tick waitTicks = 0;
            bool waitCostRecorded = false;
            bool storeAddrValid = false;
            Addr storeEffAddr = 0;
            unsigned storeEffSize = 0;
            bool mdb = false;
            bool oracle = false;
            bool oracleBypassed = false;
            uint64_t oracleCandidateId = 0;
            uint64_t oraclePairOccurrence = 0;
            std::vector<OracleOlderStore> oracleOlderStores;
        };

        /** StoreSet pair edge used for confidence feedback. */
        StoreSetPrediction storeSetPrediction;

        /** If the registers are ready or not. */
        bool regsReady = false;
        /** Number of memory dependencies that need to be satisfied. */
        int memDeps = 0;
        /** If the instruction is completed. */
        bool completed = false;
        /** If the instruction is squashed. */
        bool squashed = false;

        /** For debugging. */
#ifdef GEM5_DEBUG
        static int memdep_count;
        static int memdep_insert;
        static int memdep_erase;
#endif
    };

    /** Finds the memory dependence entry in the hash map. */
    MemDepEntryPtr &findInHash(const DynInstConstPtr& inst);

    /** Moves an entry to the ready list. */
    void moveToReady(MemDepEntryPtr &ready_inst_entry);

    /** Resolves a previously predicted StoreSet wait edge for a load. */
    void resolveStoreSetPrediction(const MemDepEntryPtr &entry);

    /** Returns whether the predicted producer store overlaps the load. */
    bool storeSetPredictionOverlaps(const MemDepEntryPtr &entry) const;

    /** Records elapsed wait ticks for a predicted StoreSet dependency. */
    void recordStoreSetWaitCost(const MemDepEntryPtr &entry);

    /** Resolves a waited load-PC MDB prediction. */
    void resolveMdbPrediction(const MemDepEntryPtr &entry);

    /** Records elapsed wait ticks for a waited load-PC MDB prediction. */
    void recordMdbWaitCost(const MemDepEntryPtr &entry);

    /** Refreshes instantaneous/cumulative StoreSet table stats. */
    void updateStoreSetTableStats();

    enum class StoreSetOracleMode
    {
        Off,
        Record,
        Replay,
        Violation,
    };

    struct OraclePairKey
    {
        Addr storePC = 0;
        Addr loadPC = 0;

        bool operator==(const OraclePairKey &other) const
        {
            return storePC == other.storePC && loadPC == other.loadPC;
        }
    };

    struct OraclePairKeyHash
    {
        size_t operator()(const OraclePairKey &key) const
        {
            size_t store_hash = std::hash<Addr>{}(key.storePC);
            size_t load_hash = std::hash<Addr>{}(key.loadPC);
            return store_hash ^ (load_hash + 0x9e3779b97f4a7c15ULL +
                                 (store_hash << 6) + (store_hash >> 2));
        }
    };

    struct OracleTraceKey
    {
        Addr storePC = 0;
        Addr loadPC = 0;
        uint64_t pairOccurrence = 0;

        bool operator==(const OracleTraceKey &other) const
        {
            return storePC == other.storePC && loadPC == other.loadPC &&
                   pairOccurrence == other.pairOccurrence;
        }
    };

    struct OracleTraceKeyHash
    {
        size_t operator()(const OracleTraceKey &key) const
        {
            size_t store_hash = std::hash<Addr>{}(key.storePC);
            size_t load_hash = std::hash<Addr>{}(key.loadPC);
            size_t occurrence_hash =
                std::hash<uint64_t>{}(key.pairOccurrence);
            size_t pair_hash = store_hash ^
                (load_hash + 0x9e3779b97f4a7c15ULL +
                 (store_hash << 6) + (store_hash >> 2));
            return pair_hash ^ (occurrence_hash + 0x9e3779b97f4a7c15ULL +
                                (pair_hash << 6) + (pair_hash >> 2));
        }
    };

    struct OracleTraceEntry
    {
        uint64_t candidateId = 0;
        uint64_t pairOccurrence = 0;
        Addr storePC = 0;
        Addr loadPC = 0;
        InstSeqNum seqDistance = 0;
        char overlap = 'U';
        Tick waitTicks = 0;
    };

    struct OracleBypassRecord
    {
        uint64_t candidateId = 0;
        uint64_t pairOccurrence = 0;
        Addr storePC = 0;
        Addr loadPC = 0;
    };

    void configureStoreSetOracle(const BaseO3CPUParams &params);
    StoreSetOracleMode parseStoreSetOracleMode(const std::string &mode) const;
    bool storeSetOracleEnabled() const;
    bool storeSetOracleRecording() const;
    bool storeSetOracleReplaying() const;
    bool storeSetOracleViolating() const;
    uint64_t nextStoreSetOracleOccurrence(Addr store_pc, Addr load_pc);
    const OracleTraceEntry *findStoreSetOracleTrace(
        Addr store_pc, Addr load_pc, uint64_t pair_occurrence) const;
    void loadStoreSetOracleTrace(const std::string &path);
    void loadStoreSetOracleViolationTrace(const std::string &path);
    void recordStoreSetOracleTrace(const MemDepEntryPtr &entry, char overlap);
    void recordStoreSetOracleViolation(
        const DynInstPtr &store_inst, const DynInstPtr &violating_load);
    void resolveStoreSetOraclePrediction(const MemDepEntryPtr &entry);
    void recordStoreSetOracleWaitCost(const MemDepEntryPtr &entry);
    void captureStoreSetOracleOlderStores(
        const MemDepEntryPtr &entry, ThreadID tid);
    void updateStoreSetOracleStoreAddress(const DynInstPtr &store_inst);
    bool storeSetOraclePredictionOverlaps(
        const MemDepEntryPtr &entry, bool &resolved) const;

    typedef std::unordered_map<InstSeqNum, MemDepEntryPtr, SNHash> MemDepHash;

    typedef typename MemDepHash::iterator MemDepHashIt;

    /** A hash map of all memory dependence entries. */
    MemDepHash memDepHash;

    /** A list of all instructions in the memory dependence unit. */
    std::list<DynInstPtr> instList[MaxThreads];

    /** A list of all instructions that are going to be replayed. */
    std::list<DynInstPtr> instsToReplay;

    /** The memory dependence predictor.  It is accessed upon new
     *  instructions being added to the IQ, and responds by telling
     *  this unit what instruction the newly added instruction is dependent
     *  upon.
     */
    StoreSet depPred;

    /** Address shift used to match LSQ dependency overlap granularity. */
    unsigned depCheckShift;

    StoreSetOracleMode storeSetOracleMode = StoreSetOracleMode::Off;
    std::string storeSetOracleTracePath;
    std::string storeSetOracleViolationTracePath;
    std::ofstream storeSetOracleTraceOut;
    std::ofstream storeSetOracleViolationTraceOut;
    bool storeSetOracleViolationReplay = false;
    uint64_t storeSetOracleCandidateId = 0;
    std::unordered_map<OraclePairKey, uint64_t, OraclePairKeyHash>
        storeSetOraclePairOccurrences;
    std::unordered_map<OracleTraceKey, OracleTraceEntry, OracleTraceKeyHash>
        storeSetOracleReplay;
    std::unordered_set<OracleTraceKey, OracleTraceKeyHash>
        storeSetOracleViolationReplaySet;
    std::map<InstSeqNum, OracleBypassRecord> storeSetOracleBypassedLoads;
    size_t storeSetOracleCompletedStoreLimit = 0;
    std::deque<MemDepEntry::StoreSetPrediction::OracleOlderStore>
        storeSetOracleCompletedStores;

    /** Sequence numbers of outstanding load barriers. */
    std::unordered_set<InstSeqNum> loadBarrierSNs;

    /** Sequence numbers of outstanding store barriers. */
    std::unordered_set<InstSeqNum> storeBarrierSNs;

    /** Is there an outstanding load barrier that loads must wait on. */
    bool hasLoadBarrier() const { return !loadBarrierSNs.empty(); }

    /** Is there an outstanding store barrier that loads must wait on. */
    bool hasStoreBarrier() const { return !storeBarrierSNs.empty(); }

    /** Inserts the SN of a barrier inst. to the list of tracked barriers */
    void insertBarrierSN(const DynInstPtr &barr_inst);

    /** Pointer to the IQ. */
    InstructionQueue *iqPtr;

    /** Pointer to the LSQ for oracle-only older-store inspection. */
    LSQ *lsqPtr;

    /** The thread id of this memory dependence unit. */
    int id;
    struct MemDepUnitStats : public statistics::Group
    {
        MemDepUnitStats(statistics::Group *parent);
        /** Stat for number of inserted loads. */
        statistics::Scalar insertedLoads;
        /** Stat for number of inserted stores. */
        statistics::Scalar insertedStores;
        /** Stat for number of conflicting loads that had to wait for a
         *  store. */
        statistics::Scalar conflictingLoads;
        /** Stat for number of conflicting stores that had to wait for a
         *  store. */
        statistics::Scalar conflictingStores;
        /** StoreSet-predicted loads that actually waited on a tracked store. */
        statistics::Scalar storeSetPredictedLoads;
        /** StoreSet pair LFST candidates bypassed by confidence gating. */
        statistics::Scalar storeSetConfidenceBypassed;
        /** Bypass-state StoreSet pair candidates forced to wait for sampling. */
        statistics::Scalar storeSetConfidenceSamples;
        /** StoreSet pair candidates forced to wait by violation throttling. */
        statistics::Scalar storeSetConfidenceThrottleWaits;
        /** Predicted waits whose resolved load/store ranges overlapped. */
        statistics::Scalar storeSetFeedbackOverlap;
        /** Predicted waits whose resolved load/store ranges did not overlap. */
        statistics::Scalar storeSetFeedbackNoOverlap;
        /** Predicted waits without enough address information for feedback. */
        statistics::Scalar storeSetFeedbackUnresolved;
        /** Real memory-order violations attributed to StoreSet pairs. */
        statistics::Scalar storeSetConfidenceViolations;
        /** Total ticks spent waiting in strong-wait pair state. */
        statistics::Scalar storeSetConfidenceStrongWaitTicks;
        /** Total ticks spent waiting for bypass-mode pair samples. */
        statistics::Scalar storeSetConfidenceSampleWaitTicks;
        /** Total ticks spent waiting due to pair violation throttling. */
        statistics::Scalar storeSetConfidenceThrottleWaitTicks;
        /** Sum of sequence distance for StoreSet-attributed violations. */
        statistics::Scalar storeSetViolationSeqDistance;
        /** Number of StoreSet pair violations that activated throttling. */
        statistics::Scalar storeSetViolationThrottleActivations;
        /** Current number of live StoreSet pair confidence entries. */
        statistics::Scalar storeSetPairTableEntries;
        /** Cumulative StoreSet pair confidence table evictions. */
        statistics::Scalar storeSetPairTableEvictions;
        /** Load-PC MDB LFST candidates seen. */
        statistics::Scalar storeSetMdbCandidates;
        /** Load-PC MDB LFST candidates that waited. */
        statistics::Scalar storeSetMdbWaits;
        /** Load-PC MDB LFST candidates bypassed at threshold. */
        statistics::Scalar storeSetMdbBypassed;
        /** MDB candidates with resolved overlapping addresses. */
        statistics::Scalar storeSetMdbFeedbackOverlap;
        /** MDB candidates with resolved non-overlapping addresses. */
        statistics::Scalar storeSetMdbFeedbackNoOverlap;
        /** MDB candidates without resolved address feedback. */
        statistics::Scalar storeSetMdbFeedbackUnresolved;
        /** MDB counters that reached the bypass threshold. */
        statistics::Scalar storeSetMdbThresholdActivations;
        /** Real violations that reset nonzero MDB confidence. */
        statistics::Scalar storeSetMdbViolationResets;
        /** Total ticks spent waiting on MDB LFST candidates. */
        statistics::Scalar storeSetMdbWaitTicks;
        /** StoreSet oracle LFST candidates seen. */
        statistics::Scalar storeSetOracleCandidates;
        /** StoreSet oracle trace records written. */
        statistics::Scalar storeSetOracleRecorded;
        /** StoreSet oracle replay candidates bypassed. */
        statistics::Scalar storeSetOracleReplayBypassed;
        /** StoreSet oracle replay candidates forced to wait. */
        statistics::Scalar storeSetOracleReplayWaits;
        /** StoreSet oracle replay trace misses or mismatches. */
        statistics::Scalar storeSetOracleReplayMisses;
        /** StoreSet oracle waited edges with overlapping addresses. */
        statistics::Scalar storeSetOracleFeedbackOverlap;
        /** StoreSet oracle waited edges with non-overlapping addresses. */
        statistics::Scalar storeSetOracleFeedbackNoOverlap;
        /** StoreSet oracle waited edges with unresolved addresses. */
        statistics::Scalar storeSetOracleFeedbackUnresolved;
        /** Total ticks spent waiting on StoreSet oracle-tracked edges. */
        statistics::Scalar storeSetOracleWaitTicks;
        /** Dynamic oracle candidates recorded as actual violations. */
        statistics::Scalar storeSetOracleViolationRepairRecords;
        /** Dynamic oracle candidates forced to wait by violation repair. */
        statistics::Scalar storeSetOracleViolationRepairWaits;
    } stats;
};

} // namespace o3
} // namespace gem5

#endif // __CPU_O3_MEM_DEP_UNIT_HH__
