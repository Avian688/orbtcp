//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
// 
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Lesser General Public License for more details.
// 
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see http://www.gnu.org/licenses/.
// 

#ifndef TRANSPORTLAYER_ORBTCP_FLAVOURS_ORBTCPFLAVOUR_H_
#define TRANSPORTLAYER_ORBTCP_FLAVOURS_ORBTCPFLAVOUR_H_

#include <vector>

#include "../../../common/IntTag_m.h"
#include "../OrbtcpConnection.h"
#include "OrbtcpFamily.h"

namespace inet {
namespace tcp {

/**
 * State variables for Orbtcp.
 */
typedef OrbtcpFamilyStateVariables OrbtcpStateVariables;

/**
 * Implements OrbTCP.
 */
class OrbtcpFlavour : public OrbtcpFamily
{
  protected:
    struct IntHopMetrics {
        int hopId = -1;
        double utilization = 0.0;
        double fairRate = 0.0;
        double sampleInterval = 0.0;
        double averageRtt = 0.0;
        double bandwidth = 0.0;
    };

    OrbtcpStateVariables *& state;

    static simsignal_t txRateSignal; // will record load
    static simsignal_t tauSignal; // will record total number of RTOs
    static simsignal_t uSignal;
    static simsignal_t USignal;
    static simsignal_t additiveIncreaseSignal;
    static simsignal_t cwndLimitedSignal;
    static simsignal_t sharingFlowsSignal;
    static simsignal_t bottleneckBandwidthSignal;
    static simsignal_t avgRttSignal;
    static simsignal_t queueingDelaySignal;
    static simsignal_t estimatedRttSignal;
    static simsignal_t smoothedEstimatedRttSignal;
    static simsignal_t avgEstimatedRttSignal;
    static simsignal_t alphaSignal;
    static simsignal_t measuringInflightSignal;
    static simsignal_t testRttSignal;
    static simsignal_t recoveryPointSignal;
    static simsignal_t sndUnaSignal;
    static simsignal_t sndMaxSignal;
    static simsignal_t txBytesSignal;

    size_t connId;
    simtime_t rtt;
    simtime_t estimatedRtt;
    simtime_t smoothedEstimatedRtt;
    int bottleneckId = -1;
    std::vector<IntHopMetrics> pathHopMetrics;

    cMessage *reactTimer;
    cMessage *initReactTimer;
    bool updateWindow;

    bool pathChanged;

    std::vector<bool> pathId;

    bool firstRTT;
    bool initPackets;
    /** Create and return a OrbtcpStateVariables object. */
    virtual TcpStateVariables *createStateVariables() override
    {
        return new OrbtcpStateVariables();
    }

    /** Read OrbCC parameters and create the control timers. */
    virtual void initialize() override;

    /** Redefine what should happen on retransmission */
    virtual void processRexmitTimer(TcpEventCode& event) override;

    /** Enter or continue recovery after the connection's RACK detector marks loss. */
    virtual void rackLossDetected() override;

    /** Allows subclasses to adjust the computed OrbCC additive increase before it is emitted and applied. */
    virtual void adjustAdditiveIncrease() {}

    /** Whether queued demand is currently filling this connection's congestion window. */
    virtual bool isCwndLimited() const;

    /** Congestion window rounded down to the number of complete MSS-sized packets it can send. */
    virtual uint32_t getSendableCwnd() const;

    /** Prevent application- or scheduler-limited ACKs from growing the congestion window. */
    virtual uint32_t limitCwndGrowth(uint32_t targetWnd, bool cwndLimited) const;

    /** Update pacing only when the window and RTT define a finite positive rate. */
    virtual void updatePacingInterval();

    /** Calculate the congestion window from utilization and commit it when requested. */
    virtual uint32_t computeWnd(double u, bool updateWc);

    /** Process INT feedback and return the smoothed bottleneck utilization. */
    virtual double measureInflight(const IntDataVec& intData);

  public:
    /** Constructor */
    OrbtcpFlavour();

    /** Cancel and release the control timers. */
    ~OrbtcpFlavour();

    /** Set the initial congestion window and finish connection setup. */
    virtual void established(bool active) override;

    /** Update RTT estimates and the retransmission timeout from a new sample. */
    virtual void rttMeasurementComplete(simtime_t tSent, simtime_t tAcked) override;

    /** Process an advancing ACK and update the congestion window and pacing. */
    virtual void receivedDataAck(uint32_t firstSeqAcked, const IntDataVec& intData) override;

    /** Return the connection ID used by INT. */
    virtual size_t getConnId() override;

    /** Return the selected bottleneck ID, or -1 if unknown. */
    virtual int getBottleneckId() const;

    /** Return the smoothed round-trip time. */
    virtual simtime_t getRtt() override;

    /** Return the smoothed estimate of RTT excluding queueing delay. */
    virtual simtime_t getEstimatedRtt() override;

    /** Redefine what should happen when dupAck was received, to add congestion window management */

    virtual void receivedDuplicateAck(uint32_t firstSeqAcked, const IntDataVec& intData) override;

    /** Handle congestion-control and TCP timers. */
    virtual void processTimer(cMessage *timer, TcpEventCode& event) override;

    /** Report whether the sender is waiting for its first RTT or in the initial phase. */
    virtual bool getInitialPhase() override;

    };

} // namespace tcp
} // namespace inet

#endif
