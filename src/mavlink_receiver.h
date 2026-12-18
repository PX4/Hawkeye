#ifndef MAVLINK_RECEIVER_H
#define MAVLINK_RECEIVER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef _WIN32
typedef uintptr_t sock_t;
#define SOCK_INVALID (~(sock_t)0)
#else
typedef int sock_t;
#define SOCK_INVALID (-1)
#endif

typedef struct {
    float quaternion[4]; // w, x, y, z
    int32_t lat;         // degE7
    int32_t lon;         // degE7
    int32_t alt;         // mm (AMSL)
    int32_t relative_alt;        // mm above home (GLOBAL_POSITION_INT); valid only if relative_alt_valid
    bool relative_alt_valid;     // true when relative_alt carries a real "above home" height
    int16_t vx, vy, vz;          // cm/s, NED
    uint16_t ind_airspeed;       // cm/s
    uint16_t true_airspeed;      // cm/s
    uint64_t time_usec;          // timestamp (time since boot), microseconds
    bool valid;
} hil_state_t;

typedef struct {
    int32_t lat;         // degE7
    int32_t lon;         // degE7
    int32_t alt;         // mm (AMSL)
    bool valid;
} home_position_t;

#define LIVE_INTERP_MAX_DELAY_S 0.1f

#define LIVE_TRACK_N 4

// The last few samples, for drawing between two of them.
typedef struct {
    hil_state_t s[LIVE_TRACK_N];   // oldest first
    double t[LIVE_TRACK_N];        // wall-clock time each was taken
    int n;
    int seg;                       // draw between s[seg] and s[seg + 1], -1 with fewer than two samples
    float frac;                    // 0 to 1 along that pair, as of the last poll
    float delay;                   // seconds behind the newest sample the vehicle is drawn, eased
    int polls;                     // frames since the buffer started, capped
} live_track_t;

typedef struct {
    sock_t sockfd;
    uint16_t port;
    uint8_t channel;
    bool connected;
    bool debug;
    uint8_t sysid;
    uint8_t mav_type;            // MAV_TYPE from heartbeat
    uint8_t vtol_state;          // MAV_VTOL_STATE from EXTENDED_SYS_STATE
    double last_msg_time;        // wall-clock time of last received message
    hil_state_t state;
    home_position_t home;
    bool interp;                 // buffer samples for drawing between them, set by the data source
    live_track_t pos, att;       // position and attitude arrive on their own clocks outside SIH
    double clock_off;            // wall clock minus the vehicle's clock, low passed
    bool clock_known;
    double last_poll_time;
    float poll_dt;               // seconds between polls, low passed
    bool sender_known;           // true once we've seen a packet
    uint8_t sender_addr[16];     // sockaddr_in stored as opaque bytes
    bool logged_rx_error;        // socket errors are logged once, not once per frame
    bool logged_tx_error;
    // One pose source at a time. A SIH sim sends both, and mixing them makes the vehicle jitter.
    bool hil_seen;               // HIL_STATE_QUATERNION is drawing the vehicle
    bool ekf_pose;               // GLOBAL_POSITION_INT has arrived, HIL is ignored from here on
} mavlink_receiver_t;

// Initialize UDP socket on given port with MAVLink parse channel. Returns 0 on success.
int mavlink_receiver_init(mavlink_receiver_t *recv, uint16_t port, uint8_t channel);

// Poll for new messages (non-blocking). Call once per frame.
void mavlink_receiver_poll(mavlink_receiver_t *recv);

// Cleanup socket.
void mavlink_receiver_close(mavlink_receiver_t *recv);

#endif
