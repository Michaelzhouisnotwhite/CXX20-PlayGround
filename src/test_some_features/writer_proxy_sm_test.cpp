#include "writer_proxy_sm.hpp"

#include <cassert>
#include <iostream>

int main()
{
    ReaderHistoryCache rhc;

    std::vector<SequenceNumber> sent_nacks;
    auto send_fn = [&](const std::set<SequenceNumber>& missing) {
        for (auto sn : missing) sent_nacks.push_back(sn);
        std::cout << "ACKNACK sent, missing count=" << missing.size() << "\n";
    };

    WriterProxy wp(&rhc, std::chrono::milliseconds(200), send_fn);

    // --- Scenario 1: DATA arrives normally ---
    wp.on_data(CacheChange{1});
    wp.on_data(CacheChange{2});
    assert(wp.missing_changes_empty());

    // --- Scenario 2: HEARTBEAT(FinalFlag=NOT_SET) → must_send_ack ---
    // Writer says lastSN=4, but we only received 1 and 2, so 3 and 4 are missing
    wp.on_heartbeat(HeartbeatMsg{false /*NOT_SET*/, 1, 4});
    // evaluate_ack_state should have fired send_acknack and returned to Waiting
    assert(wp.ack_state() == AckState::Waiting);
    assert(!sent_nacks.empty());   // NACK for 3,4
    sent_nacks.clear();

    // --- Scenario 3: HEARTBEAT(FinalFlag=SET) + missing changes → sends NACK ---
    wp.on_heartbeat(HeartbeatMsg{true /*SET*/, 1, 4});
    assert(wp.ack_state() == AckState::Waiting);
    assert(!sent_nacks.empty());   // missing 3,4 → still NACKs
    sent_nacks.clear();

    // --- Scenario 4: receive missing, then HEARTBEAT(FinalFlag=SET) → no NACK ---
    wp.on_data(CacheChange{3});
    wp.on_data(CacheChange{4});
    wp.on_heartbeat(HeartbeatMsg{true /*SET*/, 1, 4});
    assert(wp.ack_state() == AckState::Waiting);
    assert(sent_nacks.empty());    // nothing missing → silent ACK

    // --- Scenario 5: GAP marks SN 5 as not available ---
    wp.on_heartbeat(HeartbeatMsg{false, 1, 6});  // 5,6 become missing
    wp.on_gap(GapMsg{{5}, 0});                   // 5 is a GAP
    // missing is now {6}, so NACK was sent for 6
    assert(wp.ack_state() == AckState::Waiting);

    // --- Scenario 6: heartbeat-response timer fires in Waiting ---
    sent_nacks.clear();
    wp.on_heartbeat_response_timeout();   // should send ACKNACK from Waiting
    assert(!sent_nacks.empty());

    std::cout << "All assertions passed.\n";
    return 0;
}
