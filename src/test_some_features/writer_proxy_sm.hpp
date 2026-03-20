#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <set>
#include <vector>

// ---------------------------------------------------------------------------
// Domain types
// ---------------------------------------------------------------------------
using SequenceNumber = int64_t;

struct CacheChange {
    SequenceNumber sequenceNumber{0};
    std::vector<uint8_t> data;
};

struct HeartbeatMsg {
    bool           finalFlag{false};   // FinalFlag: SET → may_send_ack, NOT_SET → must_send_ack
    SequenceNumber firstSN{0};         // firstSN for lost_changes_update
    SequenceNumber lastSN{0};          // lastSN  for missing_changes_update
};

struct GapMsg {
    std::set<SequenceNumber> seqNumSet;
    int filteredCount{0};
};

// Minimal stub – replace with real implementation
class ReaderHistoryCache {
public:
    void add_change(const CacheChange& change) { (void)change; }
};

// ---------------------------------------------------------------------------
// State enum – upper (ACK) region only.
// Lower region is always "ready"; no enum needed.
// ---------------------------------------------------------------------------
enum class AckState {
    Waiting,      // Idle, heartbeat-response timer may fire
    MaySendAck,   // Received HB with FinalFlag=SET
    MustSendAck,  // Received HB with FinalFlag=NOT_SET
};

// ---------------------------------------------------------------------------
// WriterProxy
//
// Implements the two-region state machine from RTPS spec §8.4.12.2:
//
//   Region 1 (upper): Ack state machine
//     waiting ──HEARTBEAT──▶ [FinalFlag?] ──SET──▶ may_send_ack
//                                          ──NOT_SET──▶ must_send_ack
//     may_send_ack  ──[missing==∅]──▶ waiting          (no ACKNACK)
//     may_send_ack  ──[missing≠∅]──▶ waiting + ACKNACK  (NACK needed)
//     must_send_ack ──────────────▶ waiting + ACKNACK   (always NACK)
//     waiting       ──timer──▶ send ACKNACK, stay waiting
//
//   Region 2 (lower): always "ready"
//     HEARTBEAT ──▶ missing_changes_update + lost_changes_update
//     DATA      ──▶ RHC::add_change + received_change_set
//     GAP       ──▶ not_available_change_set (foreach seq_num in GAP)
// ---------------------------------------------------------------------------
class WriterProxy {
public:
    using SendAcknackFn = std::function<void(const std::set<SequenceNumber>& missing)>;

    explicit WriterProxy(
        ReaderHistoryCache*          rhc,
        std::chrono::milliseconds    heartbeat_response_delay,
        SendAcknackFn                send_fn = nullptr)
        : rhc_(rhc)
        , heartbeat_response_delay_(heartbeat_response_delay)
        , send_fn_(std::move(send_fn))
    {}

    // ------------------------------------------------------------------
    // Events – called by the transport / scheduler layer
    // ------------------------------------------------------------------

    // HEARTBEAT received from remote writer
    void on_heartbeat(const HeartbeatMsg& hb)
    {
        // Region 2 (ready): always update change sets
        missing_changes_update(hb.lastSN);
        lost_changes_update(hb.firstSN);

        // Region 1 (ack): only transition from Waiting
        if (ack_state_ == AckState::Waiting) {
            ack_state_ = hb.finalFlag ? AckState::MaySendAck
                                      : AckState::MustSendAck;
            evaluate_ack_state();
        }
    }

    // DATA received from remote writer
    void on_data(const CacheChange& change)
    {
        // Region 2 (ready)
        rhc_->add_change(change);
        received_change_set(change.sequenceNumber);
    }

    // GAP received from remote writer
    void on_gap(const GapMsg& gap)
    {
        // Region 2 (ready)
        for (SequenceNumber sn : gap.seqNumSet) {
            not_available_change_set(sn, gap.filteredCount);
        }
    }

    // Heartbeat-response timer fired (R::heartbeatResponseDelay elapsed)
    void on_heartbeat_response_timeout()
    {
        if (ack_state_ == AckState::Waiting) {
            send_acknack();   // send ACKNACK, remain in Waiting
        }
    }

    // ------------------------------------------------------------------
    // Observers
    // ------------------------------------------------------------------
    AckState ack_state() const { return ack_state_; }

    bool missing_changes_empty() const { return missing_changes_.empty(); }

    const std::set<SequenceNumber>& missing_changes() const { return missing_changes_; }

private:
    // ------------------------------------------------------------------
    // Region 1 guard evaluation (called right after entering may/must states)
    // ------------------------------------------------------------------
    void evaluate_ack_state()
    {
        switch (ack_state_) {
        case AckState::MaySendAck:
            if (!missing_changes_empty()) {
                // Has gaps – still need to NACK even though FinalFlag was SET
                send_acknack();
            }
            // [missing==∅] → silent transition; no ACKNACK needed
            ack_state_ = AckState::Waiting;
            break;

        case AckState::MustSendAck:
            send_acknack();   // unconditional
            ack_state_ = AckState::Waiting;
            break;

        default:
            break;
        }
    }

    // ------------------------------------------------------------------
    // Actions (stub implementations – replace with real logic)
    // ------------------------------------------------------------------

    void send_acknack()
    {
        if (send_fn_) {
            send_fn_(missing_changes_);
        }
    }

    // Mark all SNs up to lastSN that haven't arrived as missing
    void missing_changes_update(SequenceNumber lastSN)
    {
        for (SequenceNumber sn = highest_received_sn_ + 1; sn <= lastSN; ++sn) {
            missing_changes_.insert(sn);
        }
    }

    // Anything below firstSN that is still "missing" is now considered lost
    void lost_changes_update(SequenceNumber firstSN)
    {
        auto it = missing_changes_.begin();
        while (it != missing_changes_.end() && *it < firstSN) {
            it = missing_changes_.erase(it);
        }
    }

    void received_change_set(SequenceNumber sn)
    {
        missing_changes_.erase(sn);
        if (sn > highest_received_sn_) {
            highest_received_sn_ = sn;
        }
    }

    void not_available_change_set(SequenceNumber sn, int /*filteredCount*/)
    {
        missing_changes_.erase(sn);   // GAP means writer won't send it; remove from NACK list
    }

    // ------------------------------------------------------------------
    // State
    // ------------------------------------------------------------------
    AckState                  ack_state_{AckState::Waiting};
    ReaderHistoryCache*       rhc_{nullptr};
    std::chrono::milliseconds heartbeat_response_delay_{};
    SendAcknackFn             send_fn_;
    std::set<SequenceNumber>  missing_changes_;
    SequenceNumber            highest_received_sn_{0};
};
