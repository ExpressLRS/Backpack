#if defined(MAVLINK_ENABLED)
#include <Arduino.h>
#include "MAVLink.h"
#include <config.h>

void
MAVLink::ProcessMAVLinkFromTX(uint8_t c)
{
    mavlink_status_t status;
    mavlink_message_t msg;

    if (mavlink_frame_char(MAVLINK_COMM_0, c, &msg, &status) != MAVLINK_FRAMING_INCOMPLETE)
    {
        if (mavlink_to_gcs_buf_count >= MAVLINK_BUF_SIZE)
        {
            // Cant fit any more msgs in the queue,
            // drop the oldest msg and start overwriting
            mavlink_stats.overflows_downlink++;
            mavlink_to_gcs_buf_count = 0;
        }
        
        // Track gaps in the sequence number, add to a dropped counter
        uint8_t seq = msg.seq;
        if (expectedSeqSet && seq != expectedSeq)
        {
            // account for rollovers
            if (seq < expectedSeq)
            {
                mavlink_stats.drops_downlink += (UINT8_MAX - expectedSeq) + seq;
            }
            else
            {
                mavlink_stats.drops_downlink += seq - expectedSeq;
            }
        }
        expectedSeq = seq + 1;
        expectedSeqSet = true;

        // Queue the msgs, to forward to peers
        mavlink_to_gcs_buf[mavlink_to_gcs_buf_count] = msg;
        mavlink_to_gcs_buf_count++;
        mavlink_stats.packets_downlink++;
        lastDownlinkMs = millis();
        hasDownlink = true;
    }
}

bool
MAVLink::ProcessMAVLinkFromGCS(uint8_t *data, uint16_t len)
{
    mavlink_status_t status;
    mavlink_message_t msg;
    bool receivedPacket = false;

    for (uint16_t i = 0; i < len; i++)
    {
        if (mavlink_frame_char(MAVLINK_COMM_1, data[i], &msg, &status) != MAVLINK_FRAMING_INCOMPLETE)
        {
            // Send the message to the tx uart
            uint8_t buf[MAVLINK_MAX_PACKET_LEN];
            uint16_t msgLen = mavlink_msg_to_send_buffer(buf, &msg);
            Serial.write(buf, msgLen);
            mavlink_stats.packets_uplink++;
            receivedPacket = true;
        }
    }
    return receivedPacket;
}

uint16_t
MAVLink::BuildRadioStatusBeacon(uint8_t *buf)
{
    mavlink_radio_status_t radio_status = {};
    radio_status.rxerrors = (uint16_t)min(mavlink_stats.drops_downlink, (uint32_t)UINT16_MAX);
    radio_status.fixed = (uint16_t)min(mavlink_stats.overflows_downlink, (uint32_t)UINT16_MAX);
    radio_status.rssi = 0;
    radio_status.remrssi = 0;
    radio_status.txbuf = (uint8_t)(((MAVLINK_BUF_SIZE - mavlink_to_gcs_buf_count) * 100U) / MAVLINK_BUF_SIZE);
    radio_status.noise = 0;
    radio_status.remnoise = 0;

    mavlink_message_t msg;
    mavlink_msg_radio_status_encode_chan(255, MAV_COMP_ID_UDP_BRIDGE, MAVLINK_COMM_0, &msg, &radio_status);
    return mavlink_msg_to_send_buffer(buf, &msg);
}
#endif
