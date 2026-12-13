#if defined(MAVLINK_ENABLED)
#include "common/mavlink.h"

// Size of the buffer that we will use to store mavlink packets in units of mavlink_message_t
constexpr size_t MAVLINK_BUF_SIZE = 16;
// Threshold at which we will flush the buffer
constexpr size_t MAVLINK_BUF_THRESHOLD = MAVLINK_BUF_SIZE / 2;
// Timeout for flushing the buffer in ms
constexpr size_t MAVLINK_BUF_TIMEOUT = 100;
// Interval for broadcasting RADIO_STATUS discovery beacon when downlink is idle (ms)
constexpr uint32_t MAVLINK_BEACON_INTERVAL_MS = 1000;
// Duration without TX downlink before treating the RF link as idle (ms)
constexpr uint32_t MAVLINK_DOWNLINK_IDLE_MS = 2000;
// Duration without GCS uplink before reverting to UDP broadcast (ms)
constexpr uint32_t MAVLINK_GCS_TIMEOUT_MS = 10000;

typedef struct {
  uint32_t packets_downlink; // packets from the aircraft
  uint32_t packets_uplink; // packets to the aircraft
  uint32_t drops_downlink; // dropped packets from the aircraft
  //uint32_t drops_uplink; // framing in the uplink direction cost too much time
  uint32_t overflows_downlink; // buffer overflows from the aircraft
} mavlink_stats_t;

class MAVLink
{
public:
    MAVLink() : mavlink_stats{}, mavlink_to_gcs_buf_count(0), expectedSeq(0), expectedSeqSet(false), lastDownlinkMs(0), hasDownlink(false) {}
    void ProcessMAVLinkFromTX(uint8_t c);
    bool ProcessMAVLinkFromGCS(uint8_t *data, uint16_t len);
    uint16_t BuildRadioStatusBeacon(uint8_t *buf);

    // Getters
    mavlink_stats_t* GetMavlinkStats() { return &mavlink_stats; }
    mavlink_message_t* GetQueuedMsgs() { return mavlink_to_gcs_buf; }
    uint8_t GetQueuedMsgCount() { return mavlink_to_gcs_buf_count; }
    bool HasReceivedDownlink() const { return hasDownlink; }
    uint32_t GetLastDownlinkMs() const { return lastDownlinkMs; }

    // Setters
    void ResetQueuedMsgCount() { mavlink_to_gcs_buf_count = 0; }

private:
    mavlink_stats_t     mavlink_stats;
    mavlink_message_t   mavlink_to_gcs_buf[MAVLINK_BUF_SIZE]; // Buffer for storing mavlink packets from the aircraft so that we can send them to the GCS efficiently
    uint8_t             mavlink_to_gcs_buf_count; // Count of the number of messages in the buffer
    uint8_t             expectedSeq;
    bool                expectedSeqSet;
    uint32_t            lastDownlinkMs;
    bool                hasDownlink;
};
#endif
