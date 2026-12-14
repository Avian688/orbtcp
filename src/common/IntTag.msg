
import inet.common.INETDefs;
import inet.common.TagBase;
import inet.common.Units;

namespace inet;

cplusplus{{
typedef std::vector<IntMetaData> IntDataVec;
}}

class IntDataVec { @existingClass; }
//
// This tag specifies In-Network Telemetry (INT) information. It can be attatched to a specific
// region of a packet as a simplified implementation of INT.
//

class IntMetaData extends cObject
{
    int hopId; //may
	simtime_t ts; // Timestamp
	long qLen; // TX Queue Length
	long txBytes; // Transmitted Bytes
	long b; //Link bandwidth capacity
	double averageRtt;
	int numOfFlows; // Legacy full-INT active-flow estimate
	double effectiveNumOfFlows;
	long rxQlen; // RX Queue Length
	int numOfFlowsInInitialPhase; // Legacy full-INT startup-flow estimate
	int pintPower; // Configurable-width utilization code; zero in exact mode
	double pintUtilization; // Decoded simulation value, not additional modeled wire overhead
	unsigned int pathDigest; // 32-bit order-sensitive OrbCC path fingerprint
	bool pintUseOutputLinkId = false; // Simulator format discriminator for directed queue IDs
	unsigned int queueingDelayCode; // 12-bit forward queue residence; legacy ACKs accumulate both directions here
	unsigned int reverseQueueingDelayCode; // Additional 12-bit accumulator, present on split-delay MpORB ACKs only
	bool separateQueueingDelay = false; // Simulator format discriminator, not another modeled wire field
	unsigned int pintTotalFlowCountCode; // Configurable-width N, present in every PINT record
	unsigned int pintInitialFlowCountCode; // Optional configurable-width S during startup
	uint16_t pintShuffleGrantCode = 0; // Optional signed rate grant from the current PINT winner
	double pintMeanConnectionRate = 0; // OmegaStartup, previous shared round in payload B/s. Zero if unavailable.
	uint32_t pintShuffleSerial; // Sender's transmission serial, echoed with the grant
	bool pintShuffleBudgetClipped = false; // Opt-in simulator diagnostic, no modeled wire field
}

class IntTag extends TagBase
{
    long connId;
    IntDataVec intData;
    simtime_t rtt;
    unsigned int cwnd;
	unsigned int pintBaseRttCode; // 24-bit value in microseconds
	unsigned int pintCwndCode; // 16-bit floating-point congestion window in bytes
	bool initialPhase = false; // Set explicitly by the data sender
	bool retrans = false;
}
