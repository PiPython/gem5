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

#include <map>
#include <memory>
#include <vector>

#include "base/compiler.hh"
#include "base/debug.hh"
#include "cpu/o3/dyn_inst.hh"
#include "cpu/o3/inst_queue.hh"
#include "cpu/o3/limits.hh"
#include "cpu/o3/mem_dep_unit.hh"
#include "debug/MemDepUnit.hh"
#include "params/BaseO3CPU.hh"
#include "sim/cur_tick.hh"

namespace gem5
{

namespace o3
{

#ifdef GEM5_DEBUG
int MemDepUnit::MemDepEntry::memdep_count = 0;
int MemDepUnit::MemDepEntry::memdep_insert = 0;
int MemDepUnit::MemDepEntry::memdep_erase = 0;
#endif

MemDepUnit::MemDepUnit()
    : depCheckShift(0), iqPtr(NULL), stats(nullptr)
{}

MemDepUnit::MemDepUnit(const BaseO3CPUParams &params)
    : _name(params.name + ".memdepunit"),
      depPred(_name + ".storesets", params.store_set_clear_period,
              params.SSITSize, params.SSITAssoc, params.SSITReplPolicy,
              params.SSITIndexingPolicy, params.LFSTSize,
              params.store_set_confidence_enable,
              params.store_set_confidence_threshold,
              params.store_set_confidence_sample_period,
              params.store_set_confidence_violation_rate_threshold,
              params.store_set_confidence_throttle_period,
              params.store_set_confidence_min_accesses,
              params.store_set_confidence_table_entries,
              params.store_set_confidence_cost_gate_enable,
              params.store_set_mdb_confidence_enable,
              params.store_set_mdb_no_overlap_threshold),
      depCheckShift(params.LSQDepCheckShift),
      iqPtr(NULL),
      stats(nullptr)
{
    DPRINTF(MemDepUnit, "Creating MemDepUnit object.\n");
}

MemDepUnit::~MemDepUnit()
{
    for (ThreadID tid = 0; tid < MaxThreads; tid++) {

        ListIt inst_list_it = instList[tid].begin();

        MemDepHashIt hash_it;

        while (!instList[tid].empty()) {
            hash_it = memDepHash.find((*inst_list_it)->seqNum);

            assert(hash_it != memDepHash.end());

            memDepHash.erase(hash_it);

            instList[tid].erase(inst_list_it++);
        }
    }

#ifdef GEM5_DEBUG
    assert(MemDepEntry::memdep_count == 0);
#endif
}

void
MemDepUnit::init(const BaseO3CPUParams &params, ThreadID tid, CPU *cpu)
{
    _name = csprintf("%s.memDep%d", params.name, tid);

    DPRINTF(MemDepUnit, "Creating MemDepUnit %i object.\n",tid);

    id = tid;

    depPred.init(params.store_set_clear_period,
                 params.SSITSize, params.SSITAssoc, params.SSITReplPolicy,
                 params.SSITIndexingPolicy, params.LFSTSize,
                 params.store_set_confidence_enable,
                 params.store_set_confidence_threshold,
                 params.store_set_confidence_sample_period,
                 params.store_set_confidence_violation_rate_threshold,
                 params.store_set_confidence_throttle_period,
                 params.store_set_confidence_min_accesses,
                 params.store_set_confidence_table_entries,
                 params.store_set_confidence_cost_gate_enable,
                 params.store_set_mdb_confidence_enable,
                 params.store_set_mdb_no_overlap_threshold);

    depCheckShift = params.LSQDepCheckShift;

    std::string stats_group_name = csprintf("MemDepUnit__%i", tid);
    cpu->addStatGroup(stats_group_name.c_str(), &stats);
}

MemDepUnit::MemDepUnitStats::MemDepUnitStats(statistics::Group *parent)
    : statistics::Group(parent),
      ADD_STAT(insertedLoads, statistics::units::Count::get(),
               "Number of loads inserted to the mem dependence unit."),
      ADD_STAT(insertedStores, statistics::units::Count::get(),
               "Number of stores inserted to the mem dependence unit."),
      ADD_STAT(conflictingLoads, statistics::units::Count::get(),
               "Number of conflicting loads."),
      ADD_STAT(conflictingStores, statistics::units::Count::get(),
               "Number of conflicting stores."),
      ADD_STAT(storeSetPredictedLoads, statistics::units::Count::get(),
               "Number of loads blocked by a tracked StoreSet prediction."),
      ADD_STAT(storeSetConfidenceBypassed, statistics::units::Count::get(),
               "Number of loads that bypassed an LFST candidate due to "
               "StoreSet pair confidence."),
      ADD_STAT(storeSetConfidenceSamples, statistics::units::Count::get(),
               "Number of bypass-mode StoreSet pair candidates sampled by "
               "forcing a wait."),
      ADD_STAT(storeSetConfidenceThrottleWaits,
               statistics::units::Count::get(),
               "Number of StoreSet pair candidates forced to wait by "
               "violation throttling."),
      ADD_STAT(storeSetFeedbackOverlap, statistics::units::Count::get(),
               "Number of StoreSet predicted waits with overlapping "
               "load/store addresses."),
      ADD_STAT(storeSetFeedbackNoOverlap, statistics::units::Count::get(),
               "Number of StoreSet predicted waits with non-overlapping "
               "load/store addresses."),
      ADD_STAT(storeSetFeedbackUnresolved, statistics::units::Count::get(),
               "Number of StoreSet predicted waits without enough address "
               "information for feedback."),
      ADD_STAT(storeSetConfidenceViolations, statistics::units::Count::get(),
               "Number of real memory-order violations attributed to "
               "StoreSet pairs."),
      ADD_STAT(storeSetConfidenceStrongWaitTicks,
               statistics::units::Tick::get(),
               "Total ticks spent waiting in StoreSet pair strong-wait "
               "state."),
      ADD_STAT(storeSetConfidenceSampleWaitTicks,
               statistics::units::Tick::get(),
               "Total ticks spent waiting for StoreSet pair confidence "
               "samples."),
      ADD_STAT(storeSetConfidenceThrottleWaitTicks,
               statistics::units::Tick::get(),
               "Total ticks spent waiting due to StoreSet pair violation "
               "throttling."),
      ADD_STAT(storeSetViolationSeqDistance,
               statistics::units::Count::get(),
               "Sum of dynamic sequence distance for real StoreSet pair "
               "violations."),
      ADD_STAT(storeSetViolationThrottleActivations,
               statistics::units::Count::get(),
               "Number of StoreSet pair violations that activated "
               "throttling."),
      ADD_STAT(storeSetPairTableEntries, statistics::units::Count::get(),
               "Current number of live StoreSet pair confidence entries."),
      ADD_STAT(storeSetPairTableEvictions, statistics::units::Count::get(),
               "Cumulative StoreSet pair confidence table evictions."),
      ADD_STAT(storeSetMdbCandidates, statistics::units::Count::get(),
               "Number of load-PC MDB LFST candidates."),
      ADD_STAT(storeSetMdbWaits, statistics::units::Count::get(),
               "Number of load-PC MDB LFST candidates that waited."),
      ADD_STAT(storeSetMdbBypassed, statistics::units::Count::get(),
               "Number of load-PC MDB LFST candidates bypassed."),
      ADD_STAT(storeSetMdbFeedbackOverlap, statistics::units::Count::get(),
               "Number of MDB candidates with overlapping addresses."),
      ADD_STAT(storeSetMdbFeedbackNoOverlap,
               statistics::units::Count::get(),
               "Number of MDB candidates with non-overlapping "
               "addresses."),
      ADD_STAT(storeSetMdbFeedbackUnresolved,
               statistics::units::Count::get(),
               "Number of MDB candidates without resolved address "
               "feedback."),
      ADD_STAT(storeSetMdbThresholdActivations,
               statistics::units::Count::get(),
               "Number of MDB counters that reached the bypass threshold."),
      ADD_STAT(storeSetMdbViolationResets,
               statistics::units::Count::get(),
               "Number of real violations that reset nonzero MDB confidence."),
      ADD_STAT(storeSetMdbWaitTicks, statistics::units::Tick::get(),
               "Total ticks spent waiting on load-PC MDB LFST candidates.")
{
}

bool
MemDepUnit::isDrained() const
{
    bool drained = instsToReplay.empty()
                 && memDepHash.empty()
                 && instsToReplay.empty();
    for (int i = 0; i < MaxThreads; ++i)
        drained = drained && instList[i].empty();

    return drained;
}

void
MemDepUnit::drainSanityCheck() const
{
    assert(instsToReplay.empty());
    assert(memDepHash.empty());
    for (int i = 0; i < MaxThreads; ++i)
        assert(instList[i].empty());
    assert(instsToReplay.empty());
    assert(memDepHash.empty());
}

void
MemDepUnit::takeOverFrom()
{
    // Be sure to reset all state.
    loadBarrierSNs.clear();
    storeBarrierSNs.clear();
    depPred.clear();
}

void
MemDepUnit::setIQ(InstructionQueue *iq_ptr)
{
    iqPtr = iq_ptr;
}

void
MemDepUnit::insertBarrierSN(const DynInstPtr &barr_inst)
{
    InstSeqNum barr_sn = barr_inst->seqNum;

    if (barr_inst->isReadBarrier() || barr_inst->isHtmCmd())
        loadBarrierSNs.insert(barr_sn);
    if (barr_inst->isWriteBarrier() || barr_inst->isHtmCmd())
        storeBarrierSNs.insert(barr_sn);

    if (debug::MemDepUnit) {
        const char *barrier_type = nullptr;
        if (barr_inst->isReadBarrier() && barr_inst->isWriteBarrier())
            barrier_type = "memory";
        else if (barr_inst->isReadBarrier())
            barrier_type = "read";
        else if (barr_inst->isWriteBarrier())
            barrier_type = "write";

        if (barrier_type) {
            DPRINTF(MemDepUnit, "Inserted a %s barrier %s SN:%lli\n",
                    barrier_type, barr_inst->pcState(), barr_sn);
        }

        if (loadBarrierSNs.size() || storeBarrierSNs.size()) {
            DPRINTF(MemDepUnit, "Outstanding load barriers = %d; "
                                "store barriers = %d\n",
                    loadBarrierSNs.size(), storeBarrierSNs.size());
        }
    }
}

void
MemDepUnit::insert(const DynInstPtr &inst)
{
    ThreadID tid = inst->threadNumber;

    MemDepEntryPtr inst_entry = std::make_shared<MemDepEntry>(inst);

    // Add the MemDepEntry to the hash.
    memDepHash.insert(
        std::pair<InstSeqNum, MemDepEntryPtr>(inst->seqNum, inst_entry));
#ifdef GEM5_DEBUG
    MemDepEntry::memdep_insert++;
#endif

    instList[tid].push_back(inst);

    inst_entry->listIt = --(instList[tid].end());

    // Check any barriers and the dependence predictor for any
    // producing memrefs/stores.
    std::vector<InstSeqNum>  producing_stores;
    bool barrier_dependency = false;
    StoreSet::CheckInstResult store_set_prediction;
    if ((inst->isLoad() || inst->isAtomic()) && hasLoadBarrier()) {
        DPRINTF(MemDepUnit, "%d load barriers in flight\n",
                loadBarrierSNs.size());
        barrier_dependency = true;
        producing_stores.insert(std::end(producing_stores),
                                std::begin(loadBarrierSNs),
                                std::end(loadBarrierSNs));
    } else if ((inst->isStore() || inst->isAtomic()) && hasStoreBarrier()) {
        DPRINTF(MemDepUnit, "%d store barriers in flight\n",
                storeBarrierSNs.size());
        barrier_dependency = true;
        producing_stores.insert(std::end(producing_stores),
                                std::begin(storeBarrierSNs),
                                std::end(storeBarrierSNs));
    } else {
        store_set_prediction = depPred.checkInst(inst->pcState().instAddr());
        if (store_set_prediction.candidate()) {
            producing_stores.push_back(store_set_prediction.storeSeqNum);
        }
    }

    std::vector<MemDepEntryPtr> store_entries;
    std::vector<InstSeqNum> actual_producing_stores;
    MemDepEntryPtr store_set_entry;
    StoreSet::PairDecision store_set_decision;
    bool has_store_set_decision = false;
    bool has_store_set_mdb = false;

    // If there is a producing store, try to find the entry.
    for (auto producing_store : producing_stores) {
        DPRINTF(MemDepUnit, "Searching for producer [sn:%lli]\n",
                            producing_store);
        MemDepHashIt hash_it = memDepHash.find(producing_store);

        if (hash_it != memDepHash.end()) {
            if (!barrier_dependency && store_set_prediction.candidate() &&
                    producing_store == store_set_prediction.storeSeqNum &&
                    depPred.confidenceEnabled() && inst->isLoad()) {
                const Addr store_pc =
                    hash_it->second->inst->pcState().instAddr();
                auto decision = depPred.checkPair(store_pc,
                    inst->pcState().instAddr());
                updateStoreSetTableStats();

                if (decision.reason ==
                        StoreSet::PairDecisionReason::Sample) {
                    ++stats.storeSetConfidenceSamples;
                } else if (decision.reason ==
                        StoreSet::PairDecisionReason::Throttled) {
                    ++stats.storeSetConfidenceThrottleWaits;
                } else if (decision.bypassed()) {
                    ++stats.storeSetConfidenceBypassed;
                    DPRINTF(MemDepUnit, "Producer [sn:%lli] bypassed by "
                            "StoreSet pair confidence\n", producing_store);
                    continue;
                }

                store_set_entry = hash_it->second;
                store_set_decision = decision;
                has_store_set_decision = true;
            } else if (!barrier_dependency &&
                    store_set_prediction.candidate() &&
                    producing_store == store_set_prediction.storeSeqNum &&
                    depPred.mdbConfidenceEnabled() && inst->isLoad()) {
                ++stats.storeSetMdbCandidates;
                if (depPred.checkMdbBypass(
                        inst->pcState().instAddr())) {
                    ++stats.storeSetMdbBypassed;
                    auto &prediction = inst_entry->storeSetPrediction;
                    prediction.valid = true;
                    prediction.mdb = true;
                    prediction.storeSeqNum = producing_store;
                    prediction.storePC =
                        hash_it->second->inst->pcState().instAddr();
                    if (hash_it->second->inst->effAddrValid() &&
                        hash_it->second->inst->effSize != 0) {
                        prediction.storeAddrValid = true;
                        prediction.storeEffAddr =
                            hash_it->second->inst->effAddr;
                        prediction.storeEffSize =
                            hash_it->second->inst->effSize;
                    }
                    DPRINTF(MemDepUnit, "Producer [sn:%lli] bypassed by "
                            "load-PC MDB confidence\n", producing_store);
                    continue;
                }

                ++stats.storeSetMdbWaits;
                store_set_entry = hash_it->second;
                has_store_set_mdb = true;
            }

            store_entries.push_back((*hash_it).second);
            actual_producing_stores.push_back(producing_store);
            DPRINTF(MemDepUnit, "Producer found\n");
        }
    }

    // If no store entry, then instruction can issue as soon as the registers
    // are ready.
    if (store_entries.empty()) {
        DPRINTF(MemDepUnit, "No dependency for inst PC "
                "%s [sn:%lli].\n", inst->pcState(), inst->seqNum);

        assert(inst_entry->memDeps == 0);

        if (inst->readyToIssue()) {
            inst_entry->regsReady = true;

            moveToReady(inst_entry);
        }
    } else {
        // Otherwise make the instruction dependent on the store/barrier.
        DPRINTF(MemDepUnit, "Adding to dependency list\n");
        for ([[maybe_unused]] auto producing_store : actual_producing_stores)
            DPRINTF(MemDepUnit, "\tinst PC %s is dependent on [sn:%lli].\n",
                inst->pcState(), producing_store);

        if (inst->readyToIssue()) {
            inst_entry->regsReady = true;
        }

        // Clear the bit saying this instruction can issue.
        inst->clearCanIssue();

        // Add this instruction to the list of dependents.
        for (auto store_entry : store_entries)
            store_entry->dependInsts.push_back(inst_entry);

        inst_entry->memDeps = store_entries.size();

        if ((depPred.confidenceEnabled() || depPred.mdbConfidenceEnabled()) &&
            inst->isLoad() && store_set_entry) {
            inst_entry->storeSetPrediction.valid = true;
            inst_entry->storeSetPrediction.storeSeqNum =
                store_set_entry->inst->seqNum;
            inst_entry->storeSetPrediction.storePC =
                store_set_entry->inst->pcState().instAddr();
            if (has_store_set_decision) {
                inst_entry->storeSetPrediction.reason =
                    store_set_decision.reason;
            }
            if (has_store_set_mdb) {
                inst_entry->storeSetPrediction.mdb = true;
            }
            inst_entry->storeSetPrediction.waitStartTick = curTick();
            ++stats.storeSetPredictedLoads;
        }

        if (inst->isLoad()) {
            ++stats.conflictingLoads;
        } else {
            ++stats.conflictingStores;
        }
    }

    // for load-acquire store-release that could also be a barrier
    insertBarrierSN(inst);

    if (inst->isStore() || inst->isAtomic()) {
        DPRINTF(MemDepUnit, "Inserting store/atomic PC %s [sn:%lli].\n",
                inst->pcState(), inst->seqNum);

        depPred.insertStore(inst->pcState().instAddr(), inst->seqNum,
                inst->threadNumber);
        updateStoreSetTableStats();

        ++stats.insertedStores;
    } else if (inst->isLoad()) {
        ++stats.insertedLoads;
    } else {
        panic("Unknown type! (most likely a barrier).");
    }
}

void
MemDepUnit::insertNonSpec(const DynInstPtr &inst)
{
    insertBarrier(inst);

    // Might want to turn this part into an inline function or something.
    // It's shared between both insert functions.
    if (inst->isStore() || inst->isAtomic()) {
        DPRINTF(MemDepUnit, "Inserting store/atomic PC %s [sn:%lli].\n",
                inst->pcState(), inst->seqNum);

        depPred.insertStore(inst->pcState().instAddr(), inst->seqNum,
                inst->threadNumber);
        updateStoreSetTableStats();

        ++stats.insertedStores;
    } else if (inst->isLoad()) {
        ++stats.insertedLoads;
    } else {
        panic("Unknown type! (most likely a barrier).");
    }
}

void
MemDepUnit::insertBarrier(const DynInstPtr &barr_inst)
{
    ThreadID tid = barr_inst->threadNumber;

    MemDepEntryPtr inst_entry = std::make_shared<MemDepEntry>(barr_inst);

    // Add the MemDepEntry to the hash.
    memDepHash.insert(
        std::pair<InstSeqNum, MemDepEntryPtr>(barr_inst->seqNum, inst_entry));
#ifdef GEM5_DEBUG
    MemDepEntry::memdep_insert++;
#endif

    // Add the instruction to the instruction list.
    instList[tid].push_back(barr_inst);

    inst_entry->listIt = --(instList[tid].end());

    insertBarrierSN(barr_inst);
}

void
MemDepUnit::regsReady(const DynInstPtr &inst)
{
    DPRINTF(MemDepUnit, "Marking registers as ready for "
            "instruction PC %s [sn:%lli].\n",
            inst->pcState(), inst->seqNum);

    MemDepEntryPtr inst_entry = findInHash(inst);

    inst_entry->regsReady = true;

    if (inst_entry->memDeps == 0) {
        DPRINTF(MemDepUnit, "Instruction has its memory "
                "dependencies resolved, adding it to the ready list.\n");

        moveToReady(inst_entry);
    } else {
        DPRINTF(MemDepUnit, "Instruction still waiting on "
                "memory dependency.\n");
    }
}

void
MemDepUnit::nonSpecInstReady(const DynInstPtr &inst)
{
    DPRINTF(MemDepUnit, "Marking non speculative "
            "instruction PC %s as ready [sn:%lli].\n",
            inst->pcState(), inst->seqNum);

    MemDepEntryPtr inst_entry = findInHash(inst);

    moveToReady(inst_entry);
}

void
MemDepUnit::reschedule(const DynInstPtr &inst)
{
    instsToReplay.push_back(inst);
}

void
MemDepUnit::replay()
{
    DynInstPtr temp_inst;

    // For now this replay function replays all waiting memory ops.
    while (!instsToReplay.empty()) {
        temp_inst = instsToReplay.front();

        MemDepEntryPtr inst_entry = findInHash(temp_inst);

        DPRINTF(MemDepUnit, "Replaying mem instruction PC %s [sn:%lli].\n",
                temp_inst->pcState(), temp_inst->seqNum);

        moveToReady(inst_entry);

        instsToReplay.pop_front();
    }
}

void
MemDepUnit::completed(const DynInstPtr &inst)
{
    DPRINTF(MemDepUnit, "Completed mem instruction PC %s [sn:%lli].\n",
            inst->pcState(), inst->seqNum);

    ThreadID tid = inst->threadNumber;

    // Remove the instruction from the hash and the list.
    MemDepHashIt hash_it = memDepHash.find(inst->seqNum);

    assert(hash_it != memDepHash.end());

    instList[tid].erase((*hash_it).second->listIt);

    (*hash_it).second = NULL;

    memDepHash.erase(hash_it);
#ifdef GEM5_DEBUG
    MemDepEntry::memdep_erase++;
#endif
}

void
MemDepUnit::completeInst(const DynInstPtr &inst)
{
    if ((depPred.confidenceEnabled() || depPred.mdbConfidenceEnabled()) &&
        inst->isLoad()) {
        MemDepHashIt hash_it = memDepHash.find(inst->seqNum);
        if (hash_it != memDepHash.end()) {
            if (depPred.confidenceEnabled()) {
                resolveStoreSetPrediction(hash_it->second);
            }
            if (depPred.mdbConfidenceEnabled()) {
                resolveMdbPrediction(hash_it->second);
            }
        }
    }

    wakeDependents(inst);
    completed(inst);
    InstSeqNum barr_sn = inst->seqNum;

    if (inst->isWriteBarrier() || inst->isHtmCmd()) {
        assert(hasStoreBarrier());
        storeBarrierSNs.erase(barr_sn);
    }
    if (inst->isReadBarrier() || inst->isHtmCmd()) {
        assert(hasLoadBarrier());
        loadBarrierSNs.erase(barr_sn);
    }
    if (debug::MemDepUnit) {
        const char *barrier_type = nullptr;
        if (inst->isWriteBarrier() && inst->isReadBarrier())
            barrier_type = "Memory";
        else if (inst->isWriteBarrier())
            barrier_type = "Write";
        else if (inst->isReadBarrier())
            barrier_type = "Read";

        if (barrier_type) {
            DPRINTF(MemDepUnit, "%s barrier completed: %s SN:%lli\n",
                                barrier_type, inst->pcState(), inst->seqNum);
        }
    }
}

void
MemDepUnit::wakeDependents(const DynInstPtr &inst)
{
    // Only stores, atomics and barriers have dependents.
    if (!inst->isStore() && !inst->isAtomic() && !inst->isReadBarrier() &&
        !inst->isWriteBarrier() && !inst->isHtmCmd()) {
        return;
    }

    MemDepEntryPtr inst_entry = findInHash(inst);

    for (int i = 0; i < inst_entry->dependInsts.size(); ++i ) {
        MemDepEntryPtr woken_inst = inst_entry->dependInsts[i];

        if (!woken_inst->inst) {
            // Potentially removed mem dep entries could be on this list
            continue;
        }

        DPRINTF(MemDepUnit, "Waking up a dependent inst, "
                "[sn:%lli].\n",
                woken_inst->inst->seqNum);

        auto &prediction = woken_inst->storeSetPrediction;
        if ((depPred.confidenceEnabled() || depPred.mdbConfidenceEnabled()) &&
            prediction.valid &&
            prediction.storeSeqNum == inst->seqNum) {
            if (prediction.mdb) {
                recordMdbWaitCost(woken_inst);
            } else {
                recordStoreSetWaitCost(woken_inst);
            }
            if (inst->effAddrValid() && inst->effSize != 0) {
                prediction.storeAddrValid = true;
                prediction.storeEffAddr = inst->effAddr;
                prediction.storeEffSize = inst->effSize;
            }
        }

        assert(woken_inst->memDeps > 0);
        woken_inst->memDeps -= 1;

        if ((woken_inst->memDeps == 0) &&
            woken_inst->regsReady &&
            !woken_inst->squashed) {
            moveToReady(woken_inst);
        }
    }

    inst_entry->dependInsts.clear();
}

MemDepUnit::MemDepEntry::MemDepEntry(const DynInstPtr &new_inst) :
    inst(new_inst)
{
#ifdef GEM5_DEBUG
    ++memdep_count;

    DPRINTF(MemDepUnit,
            "Memory dependency entry created. memdep_count=%i %s\n",
            memdep_count, inst->pcState());
#endif
}

MemDepUnit::MemDepEntry::~MemDepEntry()
{
    for (int i = 0; i < dependInsts.size(); ++i) {
        dependInsts[i] = NULL;
    }
#ifdef GEM5_DEBUG
    --memdep_count;

    DPRINTF(MemDepUnit,
            "Memory dependency entry deleted. memdep_count=%i %s\n",
            memdep_count, inst->pcState());
#endif
}

void
MemDepUnit::squash(const InstSeqNum &squashed_num, ThreadID tid)
{
    if (!instsToReplay.empty()) {
        ListIt replay_it = instsToReplay.begin();
        while (replay_it != instsToReplay.end()) {
            if ((*replay_it)->threadNumber == tid &&
                (*replay_it)->seqNum > squashed_num) {
                instsToReplay.erase(replay_it++);
            } else {
                ++replay_it;
            }
        }
    }

    ListIt squash_it = instList[tid].end();
    --squash_it;

    MemDepHashIt hash_it;

    while (!instList[tid].empty() &&
           (*squash_it)->seqNum > squashed_num) {

        DPRINTF(MemDepUnit, "Squashing inst [sn:%lli]\n",
                (*squash_it)->seqNum);

        loadBarrierSNs.erase((*squash_it)->seqNum);

        storeBarrierSNs.erase((*squash_it)->seqNum);

        hash_it = memDepHash.find((*squash_it)->seqNum);

        assert(hash_it != memDepHash.end());

        (*hash_it).second->squashed = true;

        (*hash_it).second = NULL;

        memDepHash.erase(hash_it);
#ifdef GEM5_DEBUG
        MemDepEntry::memdep_erase++;
#endif

        instList[tid].erase(squash_it--);
    }

    // Tell the dependency predictor to squash as well.
    depPred.squash(squashed_num, tid);
}

void
MemDepUnit::violation(const DynInstPtr &store_inst,
        const DynInstPtr &violating_load)
{
    DPRINTF(MemDepUnit, "Passing violating PCs to store sets,"
            " load: %#x, store: %#x\n", violating_load->pcState().instAddr(),
            store_inst->pcState().instAddr());

    // Tell the memory dependence unit of the violation.
    InstSeqNum seq_distance = 0;
    if (violating_load->seqNum > store_inst->seqNum) {
        seq_distance = violating_load->seqNum - store_inst->seqNum;
    }
    bool predictor_event = depPred.violation(
        store_inst->pcState().instAddr(),
        violating_load->pcState().instAddr(), seq_distance);
    if (depPred.confidenceEnabled()) {
        ++stats.storeSetConfidenceViolations;
        stats.storeSetViolationSeqDistance += seq_distance;
        if (predictor_event) {
            ++stats.storeSetViolationThrottleActivations;
        }
        updateStoreSetTableStats();
    } else if (depPred.mdbConfidenceEnabled() && predictor_event) {
        ++stats.storeSetMdbViolationResets;
    }
}

void
MemDepUnit::issue(const DynInstPtr &inst)
{
    DPRINTF(MemDepUnit, "Issuing instruction PC %#x [sn:%lli].\n",
            inst->pcState().instAddr(), inst->seqNum);

    depPred.issued(inst->pcState().instAddr(), inst->seqNum, inst->isStore());
}

MemDepUnit::MemDepEntryPtr &
MemDepUnit::findInHash(const DynInstConstPtr &inst)
{
    MemDepHashIt hash_it = memDepHash.find(inst->seqNum);

    assert(hash_it != memDepHash.end());

    return (*hash_it).second;
}

void
MemDepUnit::resolveStoreSetPrediction(const MemDepEntryPtr &entry)
{
    auto &prediction = entry->storeSetPrediction;
    if (!prediction.valid) {
        return;
    }

    if (!entry->inst->effAddrValid() || entry->inst->effSize == 0 ||
        !prediction.storeAddrValid || prediction.storeEffSize == 0) {
        ++stats.storeSetFeedbackUnresolved;
        prediction.valid = false;
        return;
    }

    bool overlap = storeSetPredictionOverlaps(entry);
    depPred.resolvePrediction(prediction.storePC,
                              entry->inst->pcState().instAddr(), overlap);
    updateStoreSetTableStats();

    if (overlap) {
        ++stats.storeSetFeedbackOverlap;
    } else {
        ++stats.storeSetFeedbackNoOverlap;
    }

    prediction.valid = false;
}

void
MemDepUnit::resolveMdbPrediction(const MemDepEntryPtr &entry)
{
    auto &prediction = entry->storeSetPrediction;
    if (!prediction.valid || !prediction.mdb) {
        return;
    }

    if (!entry->inst->effAddrValid() || entry->inst->effSize == 0 ||
        !prediction.storeAddrValid || prediction.storeEffSize == 0) {
        ++stats.storeSetMdbFeedbackUnresolved;
        prediction.valid = false;
        return;
    }

    bool overlap = storeSetPredictionOverlaps(entry);
    bool threshold_activated = depPred.resolveMdbPrediction(
        entry->inst->pcState().instAddr(), overlap);

    if (overlap) {
        ++stats.storeSetMdbFeedbackOverlap;
    } else {
        ++stats.storeSetMdbFeedbackNoOverlap;
    }
    if (threshold_activated) {
        ++stats.storeSetMdbThresholdActivations;
    }

    prediction.valid = false;
}

bool
MemDepUnit::storeSetPredictionOverlaps(const MemDepEntryPtr &entry) const
{
    const auto &prediction = entry->storeSetPrediction;

    Addr store_addr1 = prediction.storeEffAddr >> depCheckShift;
    Addr store_addr2 = (prediction.storeEffAddr +
        prediction.storeEffSize - 1) >> depCheckShift;
    Addr load_addr1 = entry->inst->effAddr >> depCheckShift;
    Addr load_addr2 = (entry->inst->effAddr + entry->inst->effSize - 1) >>
        depCheckShift;

    return store_addr1 <= load_addr2 && store_addr2 >= load_addr1;
}

void
MemDepUnit::recordStoreSetWaitCost(const MemDepEntryPtr &entry)
{
    auto &prediction = entry->storeSetPrediction;
    if (!prediction.valid || prediction.waitCostRecorded) {
        return;
    }

    Tick wait_ticks = curTick() - prediction.waitStartTick;
    prediction.waitTicks = wait_ticks;
    switch (prediction.reason) {
      case StoreSet::PairDecisionReason::Sample:
        stats.storeSetConfidenceSampleWaitTicks += wait_ticks;
        break;
      case StoreSet::PairDecisionReason::Throttled:
        stats.storeSetConfidenceThrottleWaitTicks += wait_ticks;
        break;
      case StoreSet::PairDecisionReason::StrongWait:
      case StoreSet::PairDecisionReason::Disabled:
      case StoreSet::PairDecisionReason::Bypass:
        stats.storeSetConfidenceStrongWaitTicks += wait_ticks;
        break;
    }

    depPred.recordWaitCost(prediction.storePC,
                           entry->inst->pcState().instAddr(), wait_ticks);
    prediction.waitCostRecorded = true;
    updateStoreSetTableStats();
}

void
MemDepUnit::recordMdbWaitCost(const MemDepEntryPtr &entry)
{
    auto &prediction = entry->storeSetPrediction;
    if (!prediction.valid || !prediction.mdb ||
        prediction.waitCostRecorded) {
        return;
    }

    Tick wait_ticks = curTick() - prediction.waitStartTick;
    prediction.waitTicks = wait_ticks;
    stats.storeSetMdbWaitTicks += wait_ticks;
    prediction.waitCostRecorded = true;
}

void
MemDepUnit::updateStoreSetTableStats()
{
    if (!depPred.confidenceEnabled()) {
        return;
    }

    stats.storeSetPairTableEntries = depPred.pairTableSize();
    stats.storeSetPairTableEvictions = depPred.pairTableEvictions();
}

void
MemDepUnit::moveToReady(MemDepEntryPtr &woken_inst_entry)
{
    DPRINTF(MemDepUnit, "Adding instruction [sn:%lli] "
            "to the ready list.\n", woken_inst_entry->inst->seqNum);

    assert(!woken_inst_entry->squashed);

    iqPtr->addReadyMemInst(woken_inst_entry->inst);
}


void
MemDepUnit::dumpLists()
{
    for (ThreadID tid = 0; tid < MaxThreads; tid++) {
        cprintf("Instruction list %i size: %i\n",
                tid, instList[tid].size());

        ListIt inst_list_it = instList[tid].begin();
        int num = 0;

        while (inst_list_it != instList[tid].end()) {
            cprintf("Instruction:%i\nPC: %s\n[sn:%llu]\n[tid:%i]\nIssued:%i\n"
                    "Squashed:%i\n\n",
                    num, (*inst_list_it)->pcState(),
                    (*inst_list_it)->seqNum,
                    (*inst_list_it)->threadNumber,
                    (*inst_list_it)->isIssued(),
                    (*inst_list_it)->isSquashed());
            inst_list_it++;
            ++num;
        }
    }

    cprintf("Memory dependence hash size: %i\n", memDepHash.size());

#ifdef GEM5_DEBUG
    cprintf("Memory dependence entries: %i\n", MemDepEntry::memdep_count);
#endif
}

} // namespace o3
} // namespace gem5
