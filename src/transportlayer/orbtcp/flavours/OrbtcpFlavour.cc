//
// Copyright (C) 2020 Marcel Marek
//
// SPDX-License-Identifier: LGPL-3.0-or-later
//

#include <algorithm> // Algorithms for comparing, searching, and sorting
#include <cmath>     // Mathematical functions and floating-point checks
#include <limits>    // Limits and properties of numeric types
#include <utility>   // General-purpose tools such as move, swap, and pair

#include "inet/transportlayer/tcp/Tcp.h"
#include "OrbtcpFlavour.h"

namespace inet {
namespace tcp {

#define MIN_REXMIT_TIMEOUT     0.2   // 1s
#define MAX_REXMIT_TIMEOUT     240   // 2 * MSL (RFC 1122)

Register_Class(OrbtcpFlavour);

namespace {

// Keep the value in the uint32_t range to make the conversion safe.
uint32_t clampWindow(double window)
{
    if (!std::isfinite(window) || window <= 0)
        return 0;

    const double maxWindow = std::numeric_limits<uint32_t>::max();
    return static_cast<uint32_t>(std::min(window, maxWindow));
}

} // namespace

simsignal_t OrbtcpFlavour::txRateSignal = cComponent::registerSignal("txRate");
simsignal_t OrbtcpFlavour::tauSignal = cComponent::registerSignal("tau");
simsignal_t OrbtcpFlavour::uSignal = cComponent::registerSignal("u");
simsignal_t OrbtcpFlavour::USignal = cComponent::registerSignal("U");
simsignal_t OrbtcpFlavour::additiveIncreaseSignal = cComponent::registerSignal("additiveIncrease");
simsignal_t OrbtcpFlavour::cwndLimitedSignal = cComponent::registerSignal("cwndLimited");
simsignal_t OrbtcpFlavour::sharingFlowsSignal = cComponent::registerSignal("sharingFlows");
simsignal_t OrbtcpFlavour::bottleneckBandwidthSignal = cComponent::registerSignal("bottleneckBandwidth");
simsignal_t OrbtcpFlavour::avgRttSignal = cComponent::registerSignal("avgRtt");
simsignal_t OrbtcpFlavour::queueingDelaySignal = cComponent::registerSignal("queueingDelay");
simsignal_t OrbtcpFlavour::estimatedRttSignal = cComponent::registerSignal("estimatedRtt");
simsignal_t OrbtcpFlavour::smoothedEstimatedRttSignal = cComponent::registerSignal("smoothedEstimatedRtt");
simsignal_t OrbtcpFlavour::avgEstimatedRttSignal = cComponent::registerSignal("avgEstimatedRtt");
simsignal_t OrbtcpFlavour::alphaSignal = cComponent::registerSignal("alpha");
simsignal_t OrbtcpFlavour::measuringInflightSignal = cComponent::registerSignal("measuringInflight");
simsignal_t OrbtcpFlavour::txBytesSignal = cComponent::registerSignal("txBytes");

simsignal_t OrbtcpFlavour::testRttSignal = cComponent::registerSignal("testRtt");

simsignal_t OrbtcpFlavour::sndUnaSignal = cComponent::registerSignal("sndUna");
simsignal_t OrbtcpFlavour::sndMaxSignal = cComponent::registerSignal("sndMax");

simsignal_t OrbtcpFlavour::recoveryPointSignal = cComponent::registerSignal("recoveryPoint");

OrbtcpFlavour::OrbtcpFlavour() : OrbtcpFamily(), state((OrbtcpStateVariables *&)TcpAlgorithm::state)
{
}

OrbtcpFlavour::~OrbtcpFlavour() {
    cancelEvent(reactTimer);
    delete reactTimer;

    cancelEvent(initReactTimer);
    delete initReactTimer;
}

void OrbtcpFlavour::initialize()
{
    OrbtcpFamily::initialize();
    state->B = conn->getTcpMain()->par("bandwidth");
    state->subFlows = conn->getTcpMain()->par("subFlows");
    state->sharingFlows = conn->getTcpMain()->par("sharingFlows");
    state->initialPhaseSharingFlows = 1;
    state->additiveIncreasePercent = conn->getTcpMain()->par("additiveIncreasePercent");
    state->eta = conn->getTcpMain()->par("eta");
    state->T = conn->getTcpMain()->par("basePropagationRTT");
    state->queueingDelay = 0;
    state->additiveIncrease = 1;
    state->prevWnd = 0;
    state->initialPhase = false;
    state->endInitialPhase = false;
    state->L.clear();
    firstRTT = true;
    initPackets = false;
    pathChanged = false;
    pathId.clear();
    bottleneckId = -1;
    pathHopMetrics.clear();

    state->alpha = conn->getTcpMain()->par("alpha");
    if(state->alpha > 0){
        state->useHpccAlpha = false;
    }
    else{
        state->useHpccAlpha = true;
    }
    reactTimer = new cMessage("React Timer");
    initReactTimer = new cMessage("Init React Timer");
    updateWindow = false;
    //updateNext = false;
}

void OrbtcpFlavour::established(bool active)
{
    //state->snd_cwnd = state->B * state->T.dbl();
    state->snd_cwnd = 7300; //5 packets
    state->prevWnd = state->snd_cwnd;
    // Start with a short pacing interval while RTT is unknown.
    dynamic_cast<OrbtcpConnection *>(conn)->changeIntersendingTime(0.000001);
    state->ssthresh = 73000;
    const std::string localEndpoint = conn->localAddr.str() + "/" + std::to_string(conn->localPort);
    const std::string remoteEndpoint = conn->remoteAddr.str() + "/" + std::to_string(conn->remotePort);
    connId = std::hash<std::string>{}(localEndpoint + "/" + remoteEndpoint);
    initPackets = true;
    EV_DETAIL << "OrbTCP initial CWND is set to " << state->snd_cwnd << "\n";
    conn->emit(cwndLimitedSignal, false);
    if (active) {
        // finish connection setup with ACK (possibly piggybacked on data)
        EV_INFO << "Completing connection setup by sending ACK (possibly piggybacked on data)\n";
        sendData(false);
        conn->sendAck();
    }
}

void OrbtcpFlavour::rttMeasurementComplete(simtime_t tSent, simtime_t tAcked)
{
    //
    // Jacobson's algorithm for estimating RTT and adaptively setting RTO.
    //
    // Note: this implementation calculates in doubles. An impl. which uses
    // 500ms ticks is available from old tcpmodule.cc:calcRetransTimer().
    //

    // update smoothed RTT estimate (srtt) and variance (rttvar)
    const double g = 0.125; // 1 / 8; (1 - alpha) where alpha == 7 / 8;
    simtime_t newRTT = tAcked - tSent;
    estimatedRtt = newRTT - state->queueingDelay;

    if(state->srtt == 0){
        state->srtt = newRTT;
    }

    if(smoothedEstimatedRtt == 0){
        smoothedEstimatedRtt = newRTT;
    }

    simtime_t& srtt = state->srtt;
    simtime_t& rttvar = state->rttvar;

    simtime_t estErr = estimatedRtt - smoothedEstimatedRtt;
    simtime_t err = newRTT - srtt;

    srtt += g * err;
    rttvar += g * (fabs(err) - rttvar);

    smoothedEstimatedRtt += g * estErr;

    // assign RTO (here: rexmit_timeout) a new value
    simtime_t rto = srtt + 4 * rttvar;

    if (rto > MAX_REXMIT_TIMEOUT)
        rto = MAX_REXMIT_TIMEOUT;
    else if (rto < MIN_REXMIT_TIMEOUT)
        rto = MIN_REXMIT_TIMEOUT;

    state->rexmit_timeout = rto;

    auto *pacedConnection = dynamic_cast<TcpPacedConnection *>(conn);
    pacedConnection->setMinRtt(std::min(srtt, pacedConnection->getMinRtt()));

    // record statistics
    const char *srttLabel = "ms, updated SRTT=";
    const char *rtoLabel = "ms, new RTO=";
    EV_DETAIL << "Measured RTT=" << newRTT * 1000 << srttLabel << srtt * 1000 << rtoLabel << rto * 1000 << "ms\n";

    rtt = newRTT;

    if(estimatedRtt <= 0 || smoothedEstimatedRtt <= 0){
        estimatedRtt = rtt;
        smoothedEstimatedRtt = srtt;
    }

    conn->emit(rttSignal, newRTT);
    conn->emit(estimatedRttSignal, estimatedRtt);
    conn->emit(smoothedEstimatedRttSignal, smoothedEstimatedRtt);
    conn->emit(srttSignal, srtt);
    conn->emit(rttvarSignal, rttvar);
    conn->emit(rtoSignal, rto);
}

void OrbtcpFlavour::receivedDataAck(uint32_t firstSeqAcked, const IntDataVec& intData)
{
    TcpTahoeRenoFamily::receivedDataAck(firstSeqAcked);
    EV_INFO << "\nORBTCPInfo ___________________________________________" << endl;
    EV_INFO << "\nORBTCPInfo - Received Data Ack" << endl;
    bool wasInLossRecovery = state->lossRecovery && state->sack_enabled;
    if (wasInLossRecovery) {
        // RFC 3517, page 7: "Once a TCP is in the loss recovery phase the following procedure MUST
        // be used for each arriving ACK:
        //
        // (A) An incoming cumulative ACK for a sequence number greater than
        // RecoveryPoint signals the end of loss recovery and the loss
        // recovery phase MUST be terminated.  Any information contained in
        // the scoreboard for sequence numbers greater than the new value of
        // HighACK SHOULD NOT be cleared when leaving the loss recovery
        // phase."

        if (seqGE(state->snd_una, state->recoveryPoint)) {
            EV_INFO << "Loss Recovery terminated.\n";
            state->lossRecovery = false;
        }
        // RFC 3517, page 7: "(B) Upon receipt of an ACK that does not cover RecoveryPoint the
        // following actions MUST be taken:
        // (B.1) Use Update () to record the new SACK information conveyed
        // by the incoming ACK.
        //
        // (B.2) Use SetPipe () to re-calculate the number of octets still
        // in the network."
        else {
            // update of scoreboard (B.1) has already be done in readHeaderOptions()
            //conn->setPipe();
        }
        conn->emit(recoveryPointSignal, state->recoveryPoint);
        // Route changes can trigger recovery; still consume INT feedback so
        // OrbCC can install the new path state instead of freezing cwnd.
    }

    double uVal = measureInflight(intData);

    if(uVal > 0) {
        state->snd_cwnd = computeWnd(uVal, updateWindow);
        state->L = intData;
    }

    state->lastUpdateSeq = state->snd_nxt;
    conn->emit(cwndSignal, state->snd_cwnd);

    updatePacingInterval();
    // Check if recovery phase has ended
    sendData(false);

    if(!reactTimer->isScheduled() && state->srtt > SIMTIME_ZERO){
        conn->scheduleAt(simTime() + state->srtt, reactTimer);
    }

    conn->emit(sndUnaSignal, state->snd_una);
    conn->emit(sndMaxSignal, state->snd_max);
}

void OrbtcpFlavour::receivedDuplicateAck(uint32_t firstSeqAcked, const IntDataVec& intData)
{
    state->initialPhase = false;
    auto pacedConn = dynamic_cast<TcpPacedConnection*>(conn);

    if (shouldEnterLossRecoveryOnDuplicateAck()) {
        const char *action = ": perform Fast Retransmit, and enter Fast Recovery:";
        EV_INFO << "Reno on dupAcks == DUPTHRESH(=" << state->dupthresh << action;

        if (state->sack_enabled) {
            // RFC 3517, page 6: "When a TCP sender receives the duplicate ACK corresponding to
            // DupThresh ACKs, the scoreboard MUST be updated with the new SACK
            // information (via Update ()).  If no previous loss event has occurred
            // on the connection or the cumulative acknowledgment point is beyond
            // the last value of RecoveryPoint, a loss recovery phase SHOULD be
            // initiated, per the fast retransmit algorithm outlined in [RFC2581].
            // The following steps MUST be taken:
            //
            // (1) RecoveryPoint = HighData
            //
            // When the TCP sender receives a cumulative ACK for this data octet
            // the loss recovery phase is terminated."

            // RFC 3517, page 8: "If an RTO occurs during loss recovery as specified in this document,
            // RecoveryPoint MUST be set to HighData.  Further, the new value of
            // RecoveryPoint MUST be preserved and the loss recovery algorithm
            // outlined in this document MUST be terminated.  In addition, a new
            // recovery phase (as described in section 5) MUST NOT be initiated
            // until HighACK is greater than or equal to the new value of
            // RecoveryPoint."
            const uint32_t recoveryPoint = state->recoveryPoint;
            const bool canStartRecovery = recoveryPoint == 0 || seqGE(state->snd_una, recoveryPoint);
            if (canStartRecovery && !state->lossRecovery) {
                state->recoveryPoint = state->snd_max; // HighData = snd_max
                state->lossRecovery = true;
                conn->emit(recoveryPointSignal, state->recoveryPoint);
                pacedConn->setSackedHeadLostIfRackDisabled();
                pacedConn->updateInFlight();
                //setRecoveryCongestionWindow();
                //std::cout << "\n Entering Loss recovery - dup acks > dupthresh at simTime: " << simTime().dbl() << endl;
                EV_DETAIL << " recoveryPoint=" << state->recoveryPoint;
                //conn->rescheduleAt(simTime() + state->srtt.dbl(), reactTimer);

                //sendData(false);
            }
        }

        // Fast Retransmission: retransmit missing segment without waiting
        // for the REXMIT timer to expire
        // Do not restart REXMIT timer.
        // RFC 3517 makes restarting the REXMIT timer during recovery optional.
        // Resetting the REXMIT timer is discussed in RFC 2582/3782 (NewReno) and RFC 2988.

    }
    else if (state->lossRecovery && state->dupacks > state->dupthresh)
        EV_DETAIL << "Additional duplicate ACK during RACK recovery; cwnd remains " << state->snd_cwnd << "\n";

    if (state->lossRecovery) {
        conn->emit(cwndSignal, state->snd_cwnd);
        updatePacingInterval();
        if (!reactTimer->isScheduled() && state->srtt > SIMTIME_ZERO)
            conn->scheduleAt(simTime() + state->srtt, reactTimer);
        // Continue into OrbCC feedback handling as in the original flavour.
    }

    double uVal = measureInflight(intData);
    if(uVal > 0) {
        state->snd_cwnd = computeWnd(uVal, updateWindow);
        state->L = intData;
    }
    conn->emit(cwndSignal, state->snd_cwnd);
    //state->lastUpdateSeq = state->snd_nxt;
    updatePacingInterval();

    sendData(false);

    if(!reactTimer->isScheduled() && state->srtt > SIMTIME_ZERO){
        conn->scheduleAt(simTime() + state->srtt, reactTimer);
    }
}

double OrbtcpFlavour::measureInflight(const IntDataVec& intData)
{
    if(intData.empty())
        return 0;

    // The first INT sample is only a baseline: a rate requires two queue
    // counter/timestamp observations. Store it explicitly instead of relying
    // on the initial U value to make the caller retain it.
    if(state->L.size() != intData.size()){
        state->L = intData;
        return 0;
    }

    double u = 0;
    double tau = 0;
    double bottleneckAverageRtt = 0;
    double bottleneckBandwidth = 0;
    double bottleneckTxRate = 0;
    double totalQueueingDelay = 0;
    std::vector<IntHopMetrics> measuredPathHopMetrics;
    measuredPathHopMetrics.reserve(intData.size());

    uint32_t bottleneckTxBytes = 0;
    double bottleneckRtt = 0;
    double bottleneckSharingFlows = 1;
    int bottleneckInitialPhaseFlows = 0;
    double bottleneckFairRate = 0;
    int currentBottleneckId = -1;
    bool foundBottleneck = false;
    uint16_t currentPathId = 0;

    if(intData.size() == state->L.size()){
        for(size_t i = 0; i < intData.size(); i++){
            const IntMetaData& intDataEntry = intData.at(i);
            double uPrime = 0;
            int hopId = intDataEntry.getHopId();
            currentPathId ^= static_cast<uint16_t>(hopId);
            if(i < state->L.size()) {
                const IntMetaData& previousHop = state->L.at(i);
                const double averageRtt = intDataEntry.getAverageRtt();
                if (hopId == previousHop.getHopId() && averageRtt > 0) {
                    const double interval = intDataEntry.getTs().dbl() - previousHop.getTs().dbl();
                    const double bandwidth = intDataEntry.getB();
                    if (interval <= 0 || bandwidth <= 0)
                        continue;

                    //std::bitset<1> b = (a1 ^= a2);
                    totalQueueingDelay +=(double)intDataEntry.getRxQlen()/bandwidth;
                    const auto txBytes = intDataEntry.getTxBytes() - previousHop.getTxBytes();
                    const double hopTxRate = txBytes / interval;
                    const auto queuedBytes = std::min(intDataEntry.getQLen(), previousHop.getQLen());
                    const double queueUtilization = queuedBytes / (bandwidth * averageRtt);
                    uPrime = queueUtilization + hopTxRate / bandwidth;

                    const double reportedFlows = intDataEntry.getNumOfFlows();
                    const double connectionCount = std::max(1.0, reportedFlows);
                    const double fairRate = bandwidth / connectionCount;
                    const double controlledFairRate = state->eta * fairRate;
                    const bool positiveRate = state->eta > 0 && controlledFairRate > 0;
                    const bool validUtilization = std::isfinite(uPrime);
                    if (positiveRate && std::isfinite(controlledFairRate) && validUtilization) {
                        IntHopMetrics metrics{hopId, uPrime, controlledFairRate, interval, averageRtt, bandwidth};
                        measuredPathHopMetrics.push_back(metrics);
                    }

                    // Pick the most utilized hop, breaking ties by the smaller fair rate.
                    const bool tiedUtilization = foundBottleneck && uPrime == u;
                    const bool betterTie = tiedUtilization && fairRate < bottleneckFairRate;
                    const bool betterHop = uPrime > u || betterTie;
                    if (validUtilization && std::isfinite(fairRate) && betterHop) {
                        u = uPrime;
                        tau = interval;

                        bottleneckSharingFlows = reportedFlows;
                        bottleneckAverageRtt = averageRtt;
                        bottleneckRtt = interval;
                        bottleneckTxRate = hopTxRate;
                        bottleneckTxBytes = txBytes;
                        bottleneckBandwidth = bandwidth;
                        bottleneckInitialPhaseFlows = std::max(0, intDataEntry.getNumOfFlowsInInitialPhase());
                        bottleneckFairRate = fairRate;
                        currentBottleneckId = hopId;
                        foundBottleneck = true;
                    }
                }
            }
        }
    }

    std::vector<bool> currPathId(16);
    for (size_t bit = 0; bit < currPathId.size(); ++bit)
        currPathId[currPathId.size() - 1 - bit] = (currentPathId >> bit) & 1U;

    if(pathId.empty()) {
        pathId = currPathId;
    }
    else if((pathId != currPathId)){
        // Install the first sample from the new route as the next baseline.
        // The previous U keeps the control loop alive for this transition ACK.
        pathId = currPathId;
        pathChanged = true;
        bottleneckId = -1;
        pathHopMetrics.clear();
        state->L = intData;
        return 0;
        //return state->u;
    }

    // A first or stale INT sample cannot define a rate interval yet. Do not
    // commit uninitialized bottleneck state; the caller retains this sample
    // as the baseline for the next ACK.
    if(!foundBottleneck)
        return 0;

    if(!initReactTimer->isScheduled()){
        conn->scheduleAt(simTime() + bottleneckAverageRtt, initReactTimer);
    }

    state->sharingFlows = std::max(1.0, bottleneckSharingFlows);
    state->initialPhaseSharingFlows = bottleneckInitialPhaseFlows;
    bottleneckId = currentBottleneckId;


    state->txRate = bottleneckTxRate;
    state->bottBW = bottleneckBandwidth;
    state->queueingDelay = totalQueueingDelay;
    pathHopMetrics = std::move(measuredPathHopMetrics);

    conn->emit(queueingDelaySignal, state->queueingDelay);
    conn->emit(avgEstimatedRttSignal, bottleneckAverageRtt);
    conn->emit(uSignal, u);
    conn->emit(tauSignal, tau);
    conn->emit(sharingFlowsSignal, state->sharingFlows);
    conn->emit(txBytesSignal, bottleneckTxBytes);

    if(state->useHpccAlpha){
        state->alpha = std::clamp(tau/bottleneckAverageRtt, 0.0, 1.0);
    }

    if(state->u == 0 || !std::isfinite(state->u)){
        state->u = u;
    }

    // Smooth bottleneck utilization across successive feedback samples.
    state->u = (1-state->alpha)*state->u+state->alpha*u;
    conn->emit(alphaSignal, state->alpha);
    conn->emit(USignal, state->u);

    if(!firstRTT){
        if(!state->initialPhase){
            // After startup, base additive increase on the bottleneck fair-share window.
            const double fairWindow = (bottleneckBandwidth / state->sharingFlows) * rtt.dbl();
            state->additiveIncrease = fairWindow * state->additiveIncreasePercent;
            state->ssthresh = 0;
        }
        else{
            simtime_t startupRtt = smoothedEstimatedRtt;
            if (startupRtt <= SIMTIME_ZERO)
                startupRtt = rtt > SIMTIME_ZERO ? rtt : state->srtt;
            if (startupRtt <= SIMTIME_ZERO)
                startupRtt = state->T;

            const int initialPhaseFlows = std::max(1, state->initialPhaseSharingFlows);
            // N sets the fair-rate ceiling; S divides one link-wide 5% startup budget.
            const double targetRate = state->eta * (bottleneckBandwidth / state->sharingFlows);
            const double fairWindow = targetRate * startupRtt.dbl();
            const double committedWindow = state->prevWnd > 0 ? state->prevWnd : state->snd_cwnd;
            const double remainingWindow = std::max(0.0, fairWindow - committedWindow);
            const double startupRate = bottleneckBandwidth / initialPhaseFlows;
            const double startupIncreaseBudget = startupRate * startupRtt.dbl() * state->additiveIncreasePercent;
            const double startupIncrease = std::min(remainingWindow, startupIncreaseBudget);

            state->ssthresh = clampWindow(fairWindow);
            state->additiveIncrease = state->u >= state->eta ? 0 : clampWindow(startupIncrease);
        }
    }

    adjustAdditiveIncrease();

    conn->emit(testRttSignal, bottleneckRtt);
    conn->emit(bottleneckBandwidthSignal, bottleneckBandwidth);
    conn->emit(avgRttSignal, bottleneckAverageRtt);
    conn->emit(additiveIncreaseSignal, state->additiveIncrease);
    conn->emit(ssthreshSignal, state->ssthresh);

    return state->u;
}

uint32_t OrbtcpFlavour::computeWnd(double u, bool updateWc)
{
    // Fast reactions use the last committed window, so repeated ACKs cannot
    // compound the per-RTT additive increase.
    double targetWindow = state->snd_cwnd;
    if (state->prevWnd > 0) {
        targetWindow = state->prevWnd;
    }

    if (u >= state->eta) {
        // Multiplicative decrease scales the window by eta / u.
        targetWindow = targetWindow / (u / state->eta);
    }

    // Apply additive increase in both cases.
    targetWindow += state->additiveIncrease;

    if (state->initialPhase && state->ssthresh > 0) {
        targetWindow = std::min(targetWindow, static_cast<double>(state->ssthresh));
    }

    uint32_t targetW = clampWindow(targetWindow);

    const bool cwndLimited = isCwndLimited();
    targetW = limitCwndGrowth(targetW, cwndLimited);
    // Match TcpPacedFamily::sendData's one-MSS floor before recording,
    // committing prevWnd or calculating pacing. The growth gate must not
    // preserve an old sub-MSS value that the sender would raise afterward.
    targetW = std::max(targetW, state->snd_mss);
    conn->emit(cwndLimitedSignal, cwndLimited);

    if(updateWc) {
        updateWindow = false;
        state->prevWnd = targetW;
        const bool reachedStartupWindow = state->ssthresh > 0 && targetW >= state->ssthresh;
        if (state->initialPhase && (u >= state->eta || reachedStartupWindow))
            state->endInitialPhase = true;
        if(state->endInitialPhase){
            state->initialPhase = false;
            state->endInitialPhase = false;
        }
        conn->emit(txRateSignal, state->txRate);
    }

    return targetW;
}

bool OrbtcpFlavour::isCwndLimited() const
{
    const uint32_t sendableCwnd = getSendableCwnd();
    if (sendableCwnd == 0)
        return false;

    auto *pacedConnection = dynamic_cast<TcpPacedConnection *>(conn);
    return pacedConnection != nullptr && pacedConnection->isCwndLimited(sendableCwnd);
}

uint32_t OrbtcpFlavour::getSendableCwnd() const
{
    if (state == nullptr || state->snd_mss == 0 || state->snd_cwnd == 0)
        return 0;

    const uint32_t cwndPackets = std::max(state->snd_cwnd / state->snd_mss, 1U);
    return cwndPackets * state->snd_mss;
}

uint32_t OrbtcpFlavour::limitCwndGrowth(uint32_t targetWnd, bool cwndLimited) const
{
    if (state == nullptr || cwndLimited)
        return targetWnd;

    // Allow the window to shrink even when the sender has spare window space.
    return std::min(targetWnd, state->snd_cwnd);
}

void OrbtcpFlavour::updatePacingInterval()
{
    auto *pacedConnection = dynamic_cast<TcpPacedConnection *>(conn);
    if (state == nullptr || pacedConnection == nullptr)
        return;
    if (state->snd_cwnd == 0 || state->snd_mss == 0 || state->srtt <= SIMTIME_ZERO)
        return;

    const double maxWindow = std::max<double>(state->snd_cwnd, pacedConnection->getBytesInFlight());
    const double nominalBandwidth = maxWindow / state->srtt.dbl();
    if (!std::isfinite(nominalBandwidth) || nominalBandwidth <= 0)
        return;

    // Space full-sized segments at 1.2 times the nominal rate.
    const double paceSeconds = state->snd_mss / (1.2 * nominalBandwidth);
    if (!std::isfinite(paceSeconds) || paceSeconds <= 0 || paceSeconds > SimTime::getMaxTime().dbl())
        return;

    simtime_t paceInterval = SimTime(paceSeconds);
    if (paceInterval <= SIMTIME_ZERO)
        paceInterval = SimTime::fromRaw(1);
    pacedConnection->changeIntersendingTime(paceInterval);
}

size_t OrbtcpFlavour::getConnId()
{
    return connId;
}

int OrbtcpFlavour::getBottleneckId() const
{
    return bottleneckId;
}

simtime_t OrbtcpFlavour::getRtt()
{
    return state->srtt;
}

simtime_t OrbtcpFlavour::getEstimatedRtt()
{
    return smoothedEstimatedRtt;
}

void OrbtcpFlavour::rackLossDetected()
{
    bool wasInRecovery = state->lossRecovery;
    TcpPacedFamily::rackLossDetected();
    if (!wasInRecovery && state->lossRecovery) {
        conn->emit(recoveryPointSignal, state->recoveryPoint);
        conn->emit(cwndSignal, state->snd_cwnd);
    }
}

void OrbtcpFlavour::processRexmitTimer(TcpEventCode &event) {
    TcpPacedFamily::processRexmitTimer(event);
    if (event == TCP_E_ABORT)
        return;

    EV_INFO << "Begin Slow Start: resetting cwnd to " << state->snd_cwnd << ", ssthresh=" << state->ssthresh << "\n";

    state->afterRto = true;
    dynamic_cast<OrbtcpConnection*>(conn)->cancelPaceTimer();
    sendData(false);
}

void OrbtcpFlavour::processTimer(cMessage *timer, TcpEventCode& event)
{
    if(timer == reactTimer){
        // Allow the next feedback update to commit a new window.
        updateWindow = true;
        pathChanged = false;
        if (state->srtt > SIMTIME_ZERO)
            conn->scheduleAt(simTime() + state->srtt, reactTimer);
    }
    else if(timer == initReactTimer){
        if(firstRTT == true){
            firstRTT = false;
            state->initialPhase = true;
        }
    }
    else if (timer == rexmitTimer)
        processRexmitTimer(event);
    else if (timer == persistTimer)
        processPersistTimer(event);
    else if (timer == delayedAckTimer)
        processDelayedAckTimer(event);
    else if (timer == keepAliveTimer)
        processKeepAliveTimer(event);
    else
        throw cRuntimeError(timer, "unrecognized timer");
}

bool OrbtcpFlavour::getInitialPhase()
{
    if(state->initialPhase || firstRTT){
        return true;
    }
    return false;
}

} // namespace tcp
} // namespace inet
