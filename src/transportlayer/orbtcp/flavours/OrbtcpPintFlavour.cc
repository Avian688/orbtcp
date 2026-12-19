//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//

#include "OrbtcpPintFlavour.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "../../../common/PintFlowCount.h"
#include "../../../common/PintQueueingDelay.h"

namespace inet {
namespace tcp {

Register_Class(OrbtcpPintFlavour);

namespace {

uint32_t clampWindow(double window)
{
    if (!std::isfinite(window) || window <= 0)
        return 0;

    return static_cast<uint32_t>(std::min(window,
            static_cast<double>(std::numeric_limits<uint32_t>::max())));
}

} // namespace

void OrbtcpPintFlavour::initialize()
{
    OrbtcpFlavour::initialize();

    pintFeedbackProbability =
            conn->getTcpMain()->par("pintFeedbackProbability").doubleValue();
    pintFlowCountBits =
            conn->getTcpMain()->par("pintFlowCountBits").intValue();
    pintMaxFlowCount =
            conn->getTcpMain()->par("pintMaxFlowCount").intValue();
    pintUseInitialPhase =
            conn->getTcpMain()->par("pintUseInitialPhase").boolValue();
    pintUseInitialPhaseFlowCount =
            conn->getTcpMain()->par("pintUseInitialPhaseFlowCount").boolValue();
    if (pintFeedbackProbability < 0 || pintFeedbackProbability > 1)
        throw cRuntimeError("pintFeedbackProbability must be in the range [0, 1]");
    if (!pint::isValidFlowCountBits(pintFlowCountBits))
        throw cRuntimeError("pintFlowCountBits must be 0 (exact) or in the range [2, 16]");
    if (pintMaxFlowCount <= 0 ||
            pintMaxFlowCount > static_cast<int>(pint::FLOW_COUNT_MAX))
        throw cRuntimeError("pintMaxFlowCount must be in the range [1, 65535]");

    lastPathDigest = 0;
    hasPathDigest = false;
    lastPintFeedback = SIMTIME_ZERO;

    if (!pintUseInitialPhase) {
        firstRTT = false;
        state->initialPhase = false;
        state->endInitialPhase = false;
    }
}

void OrbtcpPintFlavour::established(bool active)
{
    OrbtcpFlavour::established(active);
    state->prevWnd = state->snd_cwnd;
}

void OrbtcpPintFlavour::updateRttTelemetry(const IntDataVec& intData)
{
    state->queueingDelay = 0;
    if (intData.empty()) {
        conn->emit(queueingDelaySignal, state->queueingDelay);
        return;
    }

    state->queueingDelay =
            pint::decodeTotalQueueingDelay(intData.front());
    conn->emit(queueingDelaySignal, state->queueingDelay);
}

void OrbtcpPintFlavour::processRexmitTimer(TcpEventCode& event)
{
    state->initialPhase = false;
    state->endInitialPhase = false;
    OrbtcpFlavour::processRexmitTimer(event);
    if (event != TCP_E_ABORT)
        state->prevWnd = state->snd_cwnd;
}

void OrbtcpPintFlavour::rackLossDetected()
{
    state->initialPhase = false;
    state->endInitialPhase = false;
    // Rebase only when recovery itself changed cwnd. Rebasing on every loss
    // detection lets one congestion reading cut the window repeatedly.
    const uint32_t previousWindow = state->snd_cwnd;
    OrbtcpFlavour::rackLossDetected();
    if (state->snd_cwnd != previousWindow)
        state->prevWnd = state->snd_cwnd;
}

double OrbtcpPintFlavour::measureInflight(const IntDataVec& intData)
{
    if (intData.empty())
        return 0;

    const IntMetaData& pintData = intData.front();
    const double utilization = pintData.getPintUtilization();
    const double bottleneckBandwidth = pintData.getB();
    if (!std::isfinite(utilization) || utilization <= 0 ||
            !std::isfinite(bottleneckBandwidth) || bottleneckBandwidth <= 0)
        return 0;

    if (pintFeedbackProbability < 1 &&
            conn->getTcpMain()->getRNG(0)->doubleRand() >=
                    pintFeedbackProbability)
        return 0;

    const uint32_t currentPathDigest = pintData.getPathDigest();
    if (!hasPathDigest) {
        lastPathDigest = currentPathDigest;
        hasPathDigest = true;
    }
    else if (currentPathDigest != lastPathDigest) {
        lastPathDigest = currentPathDigest;
        pathChanged = true;
        bottleneckId = -1;
        pathHopMetrics.clear();
        lastPintFeedback = SIMTIME_ZERO;
        state->L = intData;
        return state->u;
    }

    const simtime_t feedbackInterval = lastPintFeedback > SIMTIME_ZERO ?
            simTime() - lastPintFeedback :
            (state->srtt > SIMTIME_ZERO ? state->srtt : state->T);
    lastPintFeedback = simTime();

    simtime_t startupDelay =
            state->srtt > SIMTIME_ZERO ? state->srtt : state->T;
    if (startupDelay <= SIMTIME_ZERO)
        startupDelay = SimTime(10, SIMTIME_MS);
    if (pintUseInitialPhase && !initReactTimer->isScheduled())
        conn->scheduleAt(simTime() + startupDelay, initReactTimer);

    const uint32_t totalFlowCount = pint::decodeFlowCount(
            pintData.getPintTotalFlowCountCode(), pintFlowCountBits,
            pintMaxFlowCount);
    if (totalFlowCount == 0)
        return 0;

    state->sharingFlows = totalFlowCount;
    const uint32_t initialPhaseFlowCount = pint::decodeFlowCount(
            pintData.getPintInitialFlowCountCode(), pintFlowCountBits,
            pintMaxFlowCount);
    state->initialPhaseSharingFlows = pintUseInitialPhaseFlowCount ?
            initialPhaseFlowCount : totalFlowCount;
    state->bottBW = static_cast<uint32_t>(bottleneckBandwidth);
    state->queueingDelay =
            pint::decodeTotalQueueingDelay(pintData);
    state->txRate = utilization * bottleneckBandwidth;
    state->u = utilization;
    state->alpha = 1;

    bottleneckId = pintData.getHopId();
    pathHopMetrics.clear();

    conn->emit(uSignal, utilization);
    conn->emit(USignal, state->u);
    conn->emit(tauSignal, feedbackInterval);
    conn->emit(alphaSignal, state->alpha);
    conn->emit(sharingFlowsSignal, state->sharingFlows);

    if (!firstRTT) {
        if (!state->initialPhase) {
            state->additiveIncrease =
                    ((bottleneckBandwidth / state->sharingFlows) *
                    rtt.dbl()) * state->additiveIncreasePercent;
            state->ssthresh = 0;
        }
        else {
            simtime_t startupRtt = smoothedEstimatedRtt;
            if (startupRtt <= SIMTIME_ZERO)
                startupRtt = rtt > SIMTIME_ZERO ? rtt : state->srtt;
            if (startupRtt <= SIMTIME_ZERO)
                startupRtt = state->T;

            const int initialPhaseFlows =
                    std::max(1, state->initialPhaseSharingFlows);
            // N sets the fair-rate ceiling; S divides one link-wide 5% startup budget.
            const double fairWindow = state->eta *
                    (bottleneckBandwidth / state->sharingFlows) *
                    startupRtt.dbl();
            const double committedWindow = state->prevWnd > 0 ?
                    state->prevWnd : state->snd_cwnd;
            const double remainingWindow = std::max(0.0,
                    fairWindow - committedWindow);
            const double startupIncreaseBudget =
                    (bottleneckBandwidth / initialPhaseFlows) *
                    startupRtt.dbl() * state->additiveIncreasePercent;

            state->ssthresh = clampWindow(fairWindow);
            state->additiveIncrease = clampWindow(std::min(remainingWindow,
                    startupIncreaseBudget));
        }
    }

    adjustAdditiveIncrease();

    conn->emit(testRttSignal, feedbackInterval);
    conn->emit(bottleneckBandwidthSignal, bottleneckBandwidth);
    conn->emit(additiveIncreaseSignal, state->additiveIncrease);
    conn->emit(ssthreshSignal, state->ssthresh);

    return state->u;
}

uint32_t OrbtcpPintFlavour::targetWindowForIncrease(double u, uint32_t increase, bool cwndLimited) const
{
    // Fast reactions use the last committed window, so repeated ACKs cannot
    // compound the per-RTT additive increase.
    const double committedWindow = state->prevWnd > 0 ?
            state->prevWnd : state->snd_cwnd;
    const bool inInitialPhase = state->initialPhase && state->ssthresh > 0;
    double targetWindow;
    if (inInitialPhase) {
        // Established flows account for aggregate U while the newcomer advances
        // by its share of the bounded startup budget toward the N-based cap.
        targetWindow = std::min(
                committedWindow + increase,
                static_cast<double>(state->ssthresh));
    }
    else {
        targetWindow = u >= state->eta ?
                committedWindow / (u / state->eta) + increase :
                committedWindow + increase;
    }

    // Match TcpPacedFamily::sendData's one-MSS floor before recording,
    // committing prevWnd or calculating pacing. The growth gate must not
    // preserve an old sub-MSS value that the sender would raise afterward.
    return std::max(limitCwndGrowth(clampWindow(targetWindow), cwndLimited), state->snd_mss);
}

uint32_t OrbtcpPintFlavour::computeWnd(double u, bool updateWc)
{
    const bool cwndLimited = isCwndLimited();
    const uint32_t targetWnd = targetWindowForIncrease(u, state->additiveIncrease, cwndLimited);
    conn->emit(cwndLimitedSignal, cwndLimited);

    if (updateWc) {
        updateWindow = false;
        state->prevWnd = targetWnd;
        if (state->initialPhase && state->ssthresh > 0 &&
                targetWnd >= state->ssthresh)
            state->endInitialPhase = true;
        if (state->endInitialPhase) {
            state->initialPhase = false;
            state->endInitialPhase = false;
        }
        conn->emit(txRateSignal, state->txRate);
    }

    return targetWnd;
}

bool OrbtcpPintFlavour::getInitialPhase()
{
    return pintUseInitialPhase && OrbtcpFlavour::getInitialPhase();
}

} // namespace tcp
} // namespace inet
