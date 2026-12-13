
#include "OrbtcpFamily.h"

namespace inet {
namespace tcp {

std::string OrbtcpFamilyStateVariables::str() const
{
    std::stringstream out;
    out << TcpTahoeRenoFamilyStateVariables::str();
    return out.str();
}

std::string OrbtcpFamilyStateVariables::detailedInfo() const
{
    std::stringstream out;
    out << TcpTahoeRenoFamilyStateVariables::detailedInfo();
    return out.str();
}

// ---

OrbtcpFamily::OrbtcpFamily() : TcpPacedFamily(),
    state((OrbtcpFamilyStateVariables *&)TcpPacedFamily::state)
{
}

void OrbtcpFamily::receivedDataAck(uint32_t firstSeqAcked, const IntDataVec&)
{
    TcpPacedFamily::receivedDataAck(firstSeqAcked);
}

void OrbtcpFamily::receiveSeqChanged(const IntDataVec& intData)
{
    // If we send a data segment already (with the updated seqNo) there is no need to send an additional ACK
    if (state->full_sized_segment_counter == 0 && !state->ack_now && state->last_ack_sent == state->rcv_nxt && !delayedAckTimer->isScheduled()) { // ackSent?
//        tcpEV << "ACK has already been sent (possibly piggybacked on data)\n";
    }
    else {
        // RFC 2581, page 6:
        // "3.2 Fast Retransmit/Fast Recovery
        // (...)
        // In addition, a TCP receiver SHOULD send an immediate ACK
        // when the incoming segment fills in all or part of a gap in the
        // sequence space."
        if (state->lossRecovery)
            state->ack_now = true; // although not mentioned in [Stevens, W.R.: TCP/IP Illustrated, Volume 2, page 861] seems like we have to set ack_now

        if (!state->delayed_acks_enabled) { // delayed ACK disabled
            EV_INFO << "rcv_nxt changed to " << state->rcv_nxt << ", (delayed ACK disabled) sending ACK now\n";
            dynamic_cast<OrbtcpConnection*>(conn)->sendIntAck(intData);
        }
        else { // delayed ACK enabled
            if (state->ack_now) {
                EV_INFO << "rcv_nxt changed to " << state->rcv_nxt << ", (delayed ACK enabled, but ack_now is set) sending ACK now\n";
                dynamic_cast<OrbtcpConnection*>(conn)->sendIntAck(intData);
            }
            // RFC 1122, page 96: "in a stream of full-sized segments there SHOULD be an ACK for at least every second segment."
            else if (state->full_sized_segment_counter >= 2) {
                EV_INFO << "rcv_nxt changed to " << state->rcv_nxt << ", (delayed ACK enabled, but full_sized_segment_counter=" << state->full_sized_segment_counter << ") sending ACK now\n";
                dynamic_cast<OrbtcpConnection*>(conn)->sendIntAck(intData);
            }
            else {
                EV_INFO << "rcv_nxt changed to " << state->rcv_nxt << ", (delayed ACK enabled and full_sized_segment_counter=" << state->full_sized_segment_counter << ") scheduling ACK\n";
                if (!delayedAckTimer->isScheduled()) // schedule delayed ACK timer if not already running
                    conn->scheduleAfter(0.2, delayedAckTimer); //TODO 0.2 s is default delayed ack timout, potentially increase for higher BDP
            }
        }
    }
}

void OrbtcpFamily::receivedDuplicateAck(uint32_t, const IntDataVec&) {

}

void OrbtcpFamily::updateRttTelemetry(const IntDataVec&)
{
}

simtime_t OrbtcpFamily::getRtt()
{
    return state->srtt;
}

simtime_t OrbtcpFamily::getEstimatedRtt()
{
    return state->srtt;
}

size_t OrbtcpFamily::getConnId()
{
    return 0;
}

bool OrbtcpFamily::getInitialPhase()
{
    return state->initialPhase;
}

bool OrbtcpFamily::usesPintTelemetry() const
{
    return false;
}

void OrbtcpFamily::receivedOutOfOrderSegment(const IntDataVec& intData)
{
    state->ack_now = true;
    EV_INFO << "Out-of-order segment, sending immediate ACK\n";
    dynamic_cast<OrbtcpConnection*>(conn)->sendIntAck(intData);
}

} // namespace tcp
} // namespace inet
