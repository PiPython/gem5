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

#include <exception>
#include <iomanip>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "base/compiler.hh"
#include "base/debug.hh"
#include "base/logging.hh"
#include "cpu/o3/dyn_inst.hh"
#include "cpu/o3/inst_queue.hh"
#include "cpu/o3/limits.hh"
#include "cpu/o3/lsq.hh"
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
    : depCheckShift(0), iqPtr(NULL), lsqPtr(NULL), stats(nullptr)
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
      lsqPtr(NULL),
      stats(nullptr)
{
    DPRINTF(MemDepUnit, "Creating MemDepUnit object.\n");
    configureStoreSetOracle(params);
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
    configureStoreSetOracle(params);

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
               "Total ticks spent waiting on load-PC MDB LFST candidates."),
      ADD_STAT(storeSetOracleCandidates, statistics::units::Count::get(),
               "Number of StoreSet LFST candidates seen by oracle mode."),
      ADD_STAT(storeSetOracleRecorded, statistics::units::Count::get(),
               "Number of StoreSet oracle trace records written."),
      ADD_STAT(storeSetOracleReplayBypassed,
               statistics::units::Count::get(),
               "Number of StoreSet oracle replay candidates bypassed."),
      ADD_STAT(storeSetOracleReplayWaits,
               statistics::units::Count::get(),
               "Number of StoreSet oracle replay candidates that waited."),
      ADD_STAT(storeSetOracleReplayMisses,
               statistics::units::Count::get(),
               "Number of StoreSet oracle replay candidates missing from "
               "the trace or otherwise mismatched."),
      ADD_STAT(storeSetOracleFeedbackOverlap,
               statistics::units::Count::get(),
               "Number of StoreSet oracle waited edges with overlapping "
               "load/store addresses."),
      ADD_STAT(storeSetOracleFeedbackNoOverlap,
               statistics::units::Count::get(),
               "Number of StoreSet oracle waited edges with non-overlapping "
               "load/store addresses."),
      ADD_STAT(storeSetOracleFeedbackUnresolved,
               statistics::units::Count::get(),
               "Number of StoreSet oracle waited edges without enough "
               "address information."),
      ADD_STAT(storeSetOracleWaitTicks, statistics::units::Tick::get(),
               "Total ticks spent waiting on StoreSet oracle-tracked edges."),
      ADD_STAT(storeSetOracleViolationRepairRecords,
               statistics::units::Count::get(),
               "Number of replay-bypassed StoreSet oracle candidates that "
               "caused an actual memory-order violation."),
      ADD_STAT(storeSetOracleViolationRepairWaits,
               statistics::units::Count::get(),
               "Number of StoreSet oracle replay candidates forced to wait "
               "by violation-repair replay.")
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
    storeSetOracleCandidateId = 0;
    storeSetOraclePairOccurrences.clear();
    storeSetOracleCompletedStores.clear();
    storeSetOracleBypassedLoads.clear();
}

MemDepUnit::StoreSetOracleMode
MemDepUnit::parseStoreSetOracleMode(const std::string &mode) const
{
    if (mode == "off") {
        return StoreSetOracleMode::Off;
    }
    if (mode == "record") {
        return StoreSetOracleMode::Record;
    }
    if (mode == "replay") {
        return StoreSetOracleMode::Replay;
    }
    if (mode == "violation") {
        return StoreSetOracleMode::Violation;
    }

    fatal("Invalid store_set_oracle_mode '%s'; expected off, record, replay, "
          "or violation\n", mode.c_str());
}

bool
MemDepUnit::storeSetOracleEnabled() const
{
    return storeSetOracleMode != StoreSetOracleMode::Off;
}

bool
MemDepUnit::storeSetOracleRecording() const
{
    return storeSetOracleMode == StoreSetOracleMode::Record;
}

bool
MemDepUnit::storeSetOracleReplaying() const
{
    return storeSetOracleMode == StoreSetOracleMode::Replay;
}

bool
MemDepUnit::storeSetOracleViolating() const
{
    return storeSetOracleMode == StoreSetOracleMode::Violation;
}

void
MemDepUnit::configureStoreSetOracle(const BaseO3CPUParams &params)
{
    storeSetOracleMode = parseStoreSetOracleMode(params.store_set_oracle_mode);
    storeSetOracleTracePath = params.store_set_oracle_trace;
    storeSetOracleViolationTracePath =
        params.store_set_oracle_violation_trace;
    storeSetOracleViolationReplay =
        params.store_set_oracle_violation_replay;
    storeSetOracleCandidateId = 0;
    storeSetOracleCompletedStoreLimit =
        params.store_set_oracle_completed_store_window;
    storeSetOraclePairOccurrences.clear();
    storeSetOracleReplay.clear();
    storeSetOracleViolationReplaySet.clear();
    storeSetOracleCompletedStores.clear();
    storeSetOracleBypassedLoads.clear();

    if (storeSetOracleTraceOut.is_open()) {
        storeSetOracleTraceOut.close();
    }
    if (storeSetOracleViolationTraceOut.is_open()) {
        storeSetOracleViolationTraceOut.close();
    }

    fatal_if(params.store_set_confidence_enable && storeSetOracleEnabled(),
             "StoreSet oracle mode and StoreSet confidence gating are "
             "mutually exclusive");
    fatal_if(params.store_set_mdb_confidence_enable && storeSetOracleEnabled(),
             "StoreSet oracle mode and StoreSet MDB confidence gating are "
             "mutually exclusive");

    if (!storeSetOracleEnabled()) {
        return;
    }

    fatal_if(!storeSetOracleViolating() && storeSetOracleTracePath.empty(),
             "store_set_oracle_trace must be set when "
             "store_set_oracle_mode is record or replay");
    fatal_if(storeSetOracleViolating() &&
             storeSetOracleViolationTracePath.empty(),
             "store_set_oracle_violation_trace must be set when "
             "store_set_oracle_mode is violation");
    fatal_if(storeSetOracleViolationReplay &&
             storeSetOracleViolationTracePath.empty(),
             "store_set_oracle_violation_trace must be set when "
             "store_set_oracle_violation_replay is true");

    if (storeSetOracleRecording()) {
        storeSetOracleTraceOut.open(storeSetOracleTracePath,
                                    std::ios::out | std::ios::trunc);
        fatal_if(!storeSetOracleTraceOut.is_open(),
                 "Could not open StoreSet oracle trace '%s' for writing",
                 storeSetOracleTracePath.c_str());
        storeSetOracleTraceOut
            << "candidate_id,pair_occurrence,store_pc,load_pc,"
            << "seq_distance,overlap,wait_ticks\n";
    } else if (storeSetOracleReplaying()) {
        loadStoreSetOracleTrace(storeSetOracleTracePath);
        if (!storeSetOracleViolationTracePath.empty()) {
            if (storeSetOracleViolationReplay) {
                loadStoreSetOracleViolationTrace(
                    storeSetOracleViolationTracePath);
                storeSetOracleViolationTraceOut.open(
                    storeSetOracleViolationTracePath,
                    std::ios::out | std::ios::app);
                fatal_if(!storeSetOracleViolationTraceOut.is_open(),
                         "Could not open StoreSet oracle violation trace "
                         "'%s' for appending",
                         storeSetOracleViolationTracePath.c_str());
            } else {
                storeSetOracleViolationTraceOut.open(
                    storeSetOracleViolationTracePath,
                    std::ios::out | std::ios::trunc);
                fatal_if(!storeSetOracleViolationTraceOut.is_open(),
                         "Could not open StoreSet oracle violation trace "
                         "'%s' for writing",
                         storeSetOracleViolationTracePath.c_str());
                storeSetOracleViolationTraceOut
                    << "candidate_id,pair_occurrence,store_pc,load_pc,"
                    << "violating_store_pc,seq_distance\n";
            }
        }
    } else if (storeSetOracleViolating()) {
        std::ifstream existing(storeSetOracleViolationTracePath);
        bool has_records = existing.is_open() &&
            existing.peek() != std::ifstream::traits_type::eof();
        existing.close();

        if (has_records) {
            loadStoreSetOracleViolationTrace(
                storeSetOracleViolationTracePath);
        }

        storeSetOracleViolationTraceOut.open(
            storeSetOracleViolationTracePath,
            std::ios::out | std::ios::app);
        fatal_if(!storeSetOracleViolationTraceOut.is_open(),
                 "Could not open StoreSet oracle violation trace '%s' for "
                 "appending", storeSetOracleViolationTracePath.c_str());
        if (!has_records) {
            storeSetOracleViolationTraceOut
                << "candidate_id,pair_occurrence,store_pc,load_pc,"
                << "violating_store_pc,seq_distance\n";
        }
    }
}

uint64_t
MemDepUnit::nextStoreSetOracleOccurrence(Addr store_pc, Addr load_pc)
{
    OraclePairKey key{store_pc, load_pc};
    uint64_t &occurrence = storeSetOraclePairOccurrences[key];
    ++occurrence;
    return occurrence;
}

const MemDepUnit::OracleTraceEntry *
MemDepUnit::findStoreSetOracleTrace(Addr store_pc, Addr load_pc,
                                    uint64_t pair_occurrence) const
{
    OracleTraceKey key{store_pc, load_pc, pair_occurrence};
    auto it = storeSetOracleReplay.find(key);
    if (it == storeSetOracleReplay.end()) {
        return nullptr;
    }
    return &it->second;
}

void
MemDepUnit::loadStoreSetOracleTrace(const std::string &path)
{
    std::ifstream trace(path);
    fatal_if(!trace.is_open(),
             "Could not open StoreSet oracle trace '%s' for replay",
             path.c_str());

    std::string line;
    uint64_t line_num = 0;
    while (std::getline(trace, line)) {
        ++line_num;
        if (line.empty()) {
            continue;
        }
        if (line.rfind("candidate_id,", 0) == 0) {
            continue;
        }

        std::stringstream ss(line);
        std::vector<std::string> columns;
        std::string column;
        while (std::getline(ss, column, ',')) {
            columns.push_back(column);
        }

        fatal_if(columns.size() != 7,
                 "Malformed StoreSet oracle trace line %llu in '%s'",
                 static_cast<unsigned long long>(line_num), path.c_str());

        OracleTraceEntry entry;
        try {
            entry.candidateId = std::stoull(columns[0], nullptr, 0);
            entry.pairOccurrence = std::stoull(columns[1], nullptr, 0);
            entry.storePC = std::stoull(columns[2], nullptr, 0);
            entry.loadPC = std::stoull(columns[3], nullptr, 0);
            entry.seqDistance = std::stoull(columns[4], nullptr, 0);
            fatal_if(columns[5].empty(),
                     "Missing overlap column in StoreSet oracle trace line "
                     "%llu in '%s'",
                     static_cast<unsigned long long>(line_num),
                     path.c_str());
            entry.overlap = columns[5][0];
            entry.waitTicks = std::stoull(columns[6], nullptr, 0);
        } catch (const std::exception &e) {
            fatal("Could not parse StoreSet oracle trace line %llu in '%s': "
                  "%s\n", static_cast<unsigned long long>(line_num),
                  path.c_str(), e.what());
        }

        fatal_if(entry.overlap != '0' && entry.overlap != '1' &&
                 entry.overlap != 'U',
                 "Invalid overlap value '%c' in StoreSet oracle trace line "
                 "%llu in '%s'",
                 entry.overlap, static_cast<unsigned long long>(line_num),
                 path.c_str());

        OracleTraceKey key{entry.storePC, entry.loadPC,
                           entry.pairOccurrence};
        auto inserted = storeSetOracleReplay.emplace(key, entry);
        fatal_if(!inserted.second,
                 "Duplicate StoreSet oracle trace entry for store %#x, "
                 "load %#x, occurrence %llu in '%s'",
                 entry.storePC, entry.loadPC,
                 static_cast<unsigned long long>(entry.pairOccurrence),
                 path.c_str());
    }
}

void
MemDepUnit::loadStoreSetOracleViolationTrace(const std::string &path)
{
    std::ifstream trace(path);
    fatal_if(!trace.is_open(),
             "Could not open StoreSet oracle violation trace '%s' for replay",
             path.c_str());

    std::string line;
    uint64_t line_num = 0;
    while (std::getline(trace, line)) {
        ++line_num;
        if (line.empty()) {
            continue;
        }
        if (line.rfind("candidate_id,", 0) == 0) {
            continue;
        }

        std::stringstream ss(line);
        std::vector<std::string> columns;
        std::string column;
        while (std::getline(ss, column, ',')) {
            columns.push_back(column);
        }

        fatal_if(columns.size() != 6,
                 "Malformed StoreSet oracle violation trace line %llu "
                 "in '%s'",
                 static_cast<unsigned long long>(line_num), path.c_str());

        OracleTraceKey key;
        try {
            key.pairOccurrence = std::stoull(columns[1], nullptr, 0);
            key.storePC = std::stoull(columns[2], nullptr, 0);
            key.loadPC = std::stoull(columns[3], nullptr, 0);
        } catch (const std::exception &e) {
            fatal("Could not parse StoreSet oracle violation trace line "
                  "%llu in '%s': %s\n",
                  static_cast<unsigned long long>(line_num),
                  path.c_str(), e.what());
        }

        storeSetOracleViolationReplaySet.insert(key);
    }
}

void
MemDepUnit::recordStoreSetOracleTrace(const MemDepEntryPtr &entry,
                                      char overlap)
{
    if (!storeSetOracleRecording()) {
        return;
    }

    auto &prediction = entry->storeSetPrediction;
    if (!prediction.valid || !prediction.oracle) {
        return;
    }

    InstSeqNum seq_distance = 0;
    if (entry->inst && entry->inst->seqNum > prediction.storeSeqNum) {
        seq_distance = entry->inst->seqNum - prediction.storeSeqNum;
    }

    storeSetOracleTraceOut << prediction.oracleCandidateId << ','
        << prediction.oraclePairOccurrence << ",0x" << std::hex
        << prediction.storePC << ",0x" << entry->inst->pcState().instAddr()
        << std::dec << ',' << seq_distance << ',' << overlap << ','
        << prediction.waitTicks << '\n';
    storeSetOracleTraceOut.flush();
    ++stats.storeSetOracleRecorded;
}

void
MemDepUnit::recordStoreSetOracleViolation(
    const DynInstPtr &store_inst, const DynInstPtr &violating_load)
{
    if (!storeSetOracleViolationTraceOut.is_open()) {
        return;
    }

    auto it = storeSetOracleBypassedLoads.find(violating_load->seqNum);
    if (it == storeSetOracleBypassedLoads.end()) {
        return;
    }

    const auto &record = it->second;
    OracleTraceKey key{record.storePC, record.loadPC,
                       record.pairOccurrence};
    if (!storeSetOracleViolationReplaySet.insert(key).second) {
        storeSetOracleBypassedLoads.erase(it);
        return;
    }

    InstSeqNum seq_distance = 0;
    if (violating_load->seqNum > store_inst->seqNum) {
        seq_distance = violating_load->seqNum - store_inst->seqNum;
    }

    storeSetOracleViolationTraceOut << record.candidateId << ','
        << record.pairOccurrence << ",0x" << std::hex
        << record.storePC << ",0x" << record.loadPC << ",0x"
        << store_inst->pcState().instAddr() << std::dec << ','
        << seq_distance << '\n';
    storeSetOracleViolationTraceOut.flush();
    ++stats.storeSetOracleViolationRepairRecords;

    storeSetOracleBypassedLoads.erase(it);
}

void
MemDepUnit::recordStoreSetOracleWaitCost(const MemDepEntryPtr &entry)
{
    auto &prediction = entry->storeSetPrediction;
    if (!prediction.valid || !prediction.oracle ||
        prediction.waitCostRecorded) {
        return;
    }

    prediction.waitTicks = curTick() - prediction.waitStartTick;
    stats.storeSetOracleWaitTicks += prediction.waitTicks;
    prediction.waitCostRecorded = true;
}

void
MemDepUnit::resolveStoreSetOraclePrediction(const MemDepEntryPtr &entry)
{
    auto &prediction = entry->storeSetPrediction;
    if (!prediction.valid || !prediction.oracle) {
        return;
    }

    bool resolved = false;
    bool overlap = storeSetOraclePredictionOverlaps(entry, resolved);
    if (!resolved) {
        ++stats.storeSetOracleFeedbackUnresolved;
        recordStoreSetOracleTrace(entry, 'U');
        prediction.valid = false;
        return;
    }

    if (overlap) {
        ++stats.storeSetOracleFeedbackOverlap;
        recordStoreSetOracleTrace(entry, '1');
    } else {
        ++stats.storeSetOracleFeedbackNoOverlap;
        recordStoreSetOracleTrace(entry, '0');
    }

    prediction.valid = false;
}

void
MemDepUnit::captureStoreSetOracleOlderStores(const MemDepEntryPtr &entry,
                                             ThreadID tid)
{
    auto &prediction = entry->storeSetPrediction;
    if (!prediction.valid || !prediction.oracle) {
        return;
    }

    prediction.oracleOlderStores.clear();
    fatal_if(!lsqPtr,
             "StoreSet oracle requires an LSQ pointer before inserting "
             "memory instructions");

    std::vector<LSQ::StoreSetOracleStoreInfo> older_stores;
    lsqPtr->collectStoreSetOracleOlderStores(entry->inst, older_stores);

    for (const auto &older_store : older_stores) {
        if (older_store.seqNum == prediction.storeSeqNum) {
            continue;
        }
        MemDepEntry::StoreSetPrediction::OracleOlderStore store;
        store.seqNum = older_store.seqNum;
        store.storePC = older_store.storePC;
        store.addrValid = older_store.addrValid;
        store.effAddr = older_store.effAddr;
        store.effSize = older_store.effSize;
        prediction.oracleOlderStores.push_back(store);
    }

    if (storeSetOracleCompletedStoreLimit == 0) {
        return;
    }

    for (const auto &store : storeSetOracleCompletedStores) {
        if (store.seqNum < entry->inst->seqNum) {
            prediction.oracleOlderStores.push_back(store);
        }
    }
}

void
MemDepUnit::updateStoreSetOracleStoreAddress(const DynInstPtr &store_inst)
{
    if (!storeSetOracleEnabled() ||
        (!store_inst->isStore() && !store_inst->isAtomic()) ||
        !store_inst->effAddrValid() || store_inst->effSize == 0) {
        return;
    }

    MemDepEntry::StoreSetPrediction::OracleOlderStore completed_store;
    completed_store.seqNum = store_inst->seqNum;
    completed_store.storePC = store_inst->pcState().instAddr();
    completed_store.addrValid = true;
    completed_store.effAddr = store_inst->effAddr;
    completed_store.effSize = store_inst->effSize;
    storeSetOracleCompletedStores.push_back(completed_store);
    while (storeSetOracleCompletedStores.size() >
           storeSetOracleCompletedStoreLimit) {
        storeSetOracleCompletedStores.pop_front();
    }

    for (auto &hash_entry : memDepHash) {
        auto &entry = hash_entry.second;
        if (!entry || !entry->inst || !entry->inst->isLoad()) {
            continue;
        }
        auto &prediction = entry->storeSetPrediction;
        if (!prediction.valid || !prediction.oracle) {
            continue;
        }

        for (auto &older_store : prediction.oracleOlderStores) {
            if (older_store.seqNum == store_inst->seqNum) {
                older_store.addrValid = true;
                older_store.effAddr = store_inst->effAddr;
                older_store.effSize = store_inst->effSize;
                break;
            }
        }
    }
}

bool
MemDepUnit::storeSetOraclePredictionOverlaps(const MemDepEntryPtr &entry,
                                             bool &resolved) const
{
    const auto &prediction = entry->storeSetPrediction;
    resolved = false;

    if (!entry->inst->effAddrValid() || entry->inst->effSize == 0) {
        return true;
    }

    Addr load_addr1 = entry->inst->effAddr >> depCheckShift;
    Addr load_addr2 = (entry->inst->effAddr + entry->inst->effSize - 1) >>
        depCheckShift;

    if (!prediction.storeAddrValid || prediction.storeEffSize == 0) {
        return true;
    }

    Addr store_addr1 = prediction.storeEffAddr >> depCheckShift;
    Addr store_addr2 = (prediction.storeEffAddr + prediction.storeEffSize -
        1) >> depCheckShift;
    if (store_addr1 <= load_addr2 && store_addr2 >= load_addr1) {
        resolved = true;
        return true;
    }

    bool unresolved_store = false;
    for (const auto &store : prediction.oracleOlderStores) {
        if (!store.addrValid || store.effSize == 0) {
            unresolved_store = true;
            continue;
        }

        store_addr1 = store.effAddr >> depCheckShift;
        store_addr2 = (store.effAddr + store.effSize - 1) >>
            depCheckShift;
        if (store_addr1 <= load_addr2 && store_addr2 >= load_addr1) {
            resolved = true;
            return true;
        }
    }

    if (unresolved_store) {
        return true;
    }

    resolved = true;
    return false;
}

void
MemDepUnit::setIQ(InstructionQueue *iq_ptr)
{
    iqPtr = iq_ptr;
}

void
MemDepUnit::setLSQ(LSQ *lsq_ptr)
{
    lsqPtr = lsq_ptr;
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
    bool has_store_set_oracle = false;
    uint64_t store_set_oracle_candidate_id = 0;
    uint64_t store_set_oracle_pair_occurrence = 0;

    // If there is a producing store, try to find the entry.
    for (auto producing_store : producing_stores) {
        DPRINTF(MemDepUnit, "Searching for producer [sn:%lli]\n",
                            producing_store);
        MemDepHashIt hash_it = memDepHash.find(producing_store);

        if (hash_it != memDepHash.end()) {
            if (!barrier_dependency && store_set_prediction.candidate() &&
                    producing_store == store_set_prediction.storeSeqNum &&
                    inst->isLoad() && storeSetOracleEnabled()) {
                const Addr store_pc =
                    hash_it->second->inst->pcState().instAddr();
                const Addr load_pc = inst->pcState().instAddr();
                const uint64_t pair_occurrence =
                    nextStoreSetOracleOccurrence(store_pc, load_pc);
                const uint64_t candidate_id = ++storeSetOracleCandidateId;
                ++stats.storeSetOracleCandidates;

                if (storeSetOracleViolating()) {
                    OracleTraceKey key{store_pc, load_pc, pair_occurrence};
                    if (storeSetOracleViolationReplaySet.find(key) !=
                        storeSetOracleViolationReplaySet.end()) {
                        ++stats.storeSetOracleViolationRepairWaits;
                        ++stats.storeSetOracleReplayWaits;
                    } else {
                        ++stats.storeSetOracleReplayBypassed;
                        inst_entry->storeSetPrediction.oracle = true;
                        inst_entry->storeSetPrediction.oracleBypassed = true;
                        inst_entry->storeSetPrediction.storeSeqNum =
                            producing_store;
                        inst_entry->storeSetPrediction.storePC = store_pc;
                        inst_entry->storeSetPrediction.oracleCandidateId =
                            candidate_id;
                        inst_entry->storeSetPrediction.oraclePairOccurrence =
                            pair_occurrence;
                        storeSetOracleBypassedLoads[inst->seqNum] =
                            OracleBypassRecord{candidate_id, pair_occurrence,
                                               store_pc, load_pc};
                        DPRINTF(MemDepUnit,
                                "Producer [sn:%lli] bypassed by StoreSet "
                                "violation oracle\n", producing_store);
                        continue;
                    }
                } else if (storeSetOracleReplaying()) {
                    const OracleTraceEntry *trace =
                        findStoreSetOracleTrace(store_pc, load_pc,
                                                pair_occurrence);
                    if (!trace || trace->candidateId != candidate_id) {
                        ++stats.storeSetOracleReplayMisses;
                        ++stats.storeSetOracleReplayWaits;
                    } else if (trace->overlap == '0') {
                        OracleTraceKey key{store_pc, load_pc,
                                           pair_occurrence};
                        if (storeSetOracleViolationReplaySet.find(key) !=
                            storeSetOracleViolationReplaySet.end()) {
                            ++stats.storeSetOracleViolationRepairWaits;
                            ++stats.storeSetOracleReplayWaits;
                        } else {
                            ++stats.storeSetOracleReplayBypassed;
                            ++stats.storeSetOracleFeedbackNoOverlap;
                            inst_entry->storeSetPrediction.oracle = true;
                            inst_entry->storeSetPrediction.oracleBypassed =
                                true;
                            inst_entry->storeSetPrediction.storeSeqNum =
                                producing_store;
                            inst_entry->storeSetPrediction.storePC = store_pc;
                            inst_entry->storeSetPrediction.oracleCandidateId =
                                candidate_id;
                            inst_entry->storeSetPrediction
                                .oraclePairOccurrence = pair_occurrence;
                            storeSetOracleBypassedLoads[inst->seqNum] =
                                OracleBypassRecord{candidate_id,
                                                   pair_occurrence,
                                                   store_pc, load_pc};
                            DPRINTF(MemDepUnit,
                                    "Producer [sn:%lli] bypassed by "
                                    "StoreSet oracle replay\n",
                                    producing_store);
                            continue;
                        }
                    } else {
                        ++stats.storeSetOracleReplayWaits;
                    }
                }

                store_set_entry = hash_it->second;
                has_store_set_oracle = true;
                store_set_oracle_candidate_id = candidate_id;
                store_set_oracle_pair_occurrence = pair_occurrence;
            } else if (!barrier_dependency && store_set_prediction.candidate() &&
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

        if ((depPred.confidenceEnabled() || depPred.mdbConfidenceEnabled() ||
             storeSetOracleEnabled()) &&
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
            if (has_store_set_oracle) {
                inst_entry->storeSetPrediction.oracle = true;
                inst_entry->storeSetPrediction.oracleCandidateId =
                    store_set_oracle_candidate_id;
                inst_entry->storeSetPrediction.oraclePairOccurrence =
                    store_set_oracle_pair_occurrence;
            }
            inst_entry->storeSetPrediction.waitStartTick = curTick();
            if (has_store_set_oracle) {
                captureStoreSetOracleOlderStores(inst_entry, tid);
            }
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
    if (storeSetOracleEnabled() && (inst->isStore() || inst->isAtomic())) {
        updateStoreSetOracleStoreAddress(inst);
    }

    if ((depPred.confidenceEnabled() || depPred.mdbConfidenceEnabled() ||
         storeSetOracleEnabled()) &&
        inst->isLoad()) {
        MemDepHashIt hash_it = memDepHash.find(inst->seqNum);
        if (hash_it != memDepHash.end()) {
            if (depPred.confidenceEnabled()) {
                resolveStoreSetPrediction(hash_it->second);
            }
            if (depPred.mdbConfidenceEnabled()) {
                resolveMdbPrediction(hash_it->second);
            }
            if (storeSetOracleEnabled()) {
                resolveStoreSetOraclePrediction(hash_it->second);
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
MemDepUnit::commit(const InstSeqNum &committed_num)
{
    auto it = storeSetOracleBypassedLoads.begin();
    while (it != storeSetOracleBypassedLoads.end() &&
           it->first <= committed_num) {
        it = storeSetOracleBypassedLoads.erase(it);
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
        if ((depPred.confidenceEnabled() || depPred.mdbConfidenceEnabled() ||
             storeSetOracleEnabled()) &&
            prediction.valid &&
            prediction.storeSeqNum == inst->seqNum) {
            if (prediction.oracle) {
                recordStoreSetOracleWaitCost(woken_inst);
            } else if (prediction.mdb) {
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
        storeSetOracleBypassedLoads.erase((*squash_it)->seqNum);

        hash_it = memDepHash.find((*squash_it)->seqNum);

        assert(hash_it != memDepHash.end());

        if (storeSetOracleRecording()) {
            auto &prediction = hash_it->second->storeSetPrediction;
            if (prediction.valid && prediction.oracle) {
                recordStoreSetOracleTrace(hash_it->second, 'U');
                ++stats.storeSetOracleFeedbackUnresolved;
                prediction.valid = false;
            }
        }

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

    if (storeSetOracleReplaying() || storeSetOracleViolating()) {
        recordStoreSetOracleViolation(store_inst, violating_load);
    }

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

    if (!prediction.storeAddrValid && lsqPtr) {
        std::vector<LSQ::StoreSetOracleStoreInfo> older_stores;
        lsqPtr->collectStoreSetOracleOlderStores(entry->inst, older_stores);
        for (const auto &store : older_stores) {
            if (store.seqNum == prediction.storeSeqNum && store.addrValid &&
                store.effSize != 0) {
                prediction.storeAddrValid = true;
                prediction.storeEffAddr = store.effAddr;
                prediction.storeEffSize = store.effSize;
                break;
            }
        }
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
