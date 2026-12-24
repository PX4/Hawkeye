#include "mavlink_receiver.h"

#include <stdio.h>
#include <string.h>
#include <errno.h>
#ifndef _WIN32
#include <time.h>
#include <math.h>
#endif

#ifdef _WIN32
#include <ws2tcpip.h>
#define SOCK_CLOSE(s) closesocket(s)
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#define SOCK_CLOSE(s) close(s)
#endif

// MAVLink config: use common message set
// MAVLINK_COMM_NUM_BUFFERS=256 set via CMake, one parse channel per vehicle
#include <mavlink.h>

#define DISCONNECT_TIMEOUT_S 2.0

// Socket errors have to reach a log the platform actually collects. Android discards
// stdout and stderr from a NativeActivity, which is the one platform where these errors
// are expected (see below), so it gets liblog; everyone else gets stderr.
#if defined(__ANDROID__)
#include <android/log.h>
#define MAVLINK_LOG_ERR(...) __android_log_print(ANDROID_LOG_ERROR, "Hawkeye", __VA_ARGS__)
#else
#define MAVLINK_LOG_ERR(...) fprintf(stderr, __VA_ARGS__)
#endif

#ifdef _WIN32
#define SOCK_LAST_ERROR() WSAGetLastError()
#define SOCK_WOULD_BLOCK(e) ((e) == WSAEWOULDBLOCK)
#else
#define SOCK_LAST_ERROR() errno
#define SOCK_WOULD_BLOCK(e) ((e) == EAGAIN || (e) == EWOULDBLOCK)
#endif

// Report a socket failure once per receiver. The motivating case is Android 17 and newer:
// local network access is a runtime permission there, bind() is not covered by it, so the
// socket opens normally and only the data path fails, with EPERM. Without this the refusal
// is indistinguishable from a vehicle that is simply not transmitting.
static void log_socket_error(const char *what, int err) {
#ifdef _WIN32
    MAVLINK_LOG_ERR("MAVLink %s failed: winsock error %d\n", what, err);
#else
    MAVLINK_LOG_ERR("MAVLink %s failed: %s (errno %d)\n", what, strerror(err), err);
#endif
}

// Requested interval for the standard pose stream, in microseconds (50 Hz). Passed as
// param2 of SET_MESSAGE_INTERVAL; -1 disables, 0 means the vehicle's default rate.
#define STREAM_INTERVAL_US 20000.0f
#define VTOL_STATE_INTERVAL_US 100000.0f   // the VTOL state at 10 Hz

// Sends a COMMAND_LONG to the connected system. No-op until we've seen a packet
// (sender address learned). param3-7 are unused for the commands we issue.
static void send_command_long(mavlink_receiver_t *recv, uint16_t command,
                              float param1, float param2) {
    if (!recv->sender_known) return;

    mavlink_message_t msg;
    uint8_t buf[MAVLINK_MAX_PACKET_LEN];

    mavlink_msg_command_long_pack(255, 0, &msg,
        recv->sysid, 1,               // target system, component
        command,
        0,                            // confirmation
        param1, param2, 0, 0, 0, 0, 0);

    uint16_t len = mavlink_msg_to_send_buffer(buf, &msg);
    if (sendto(recv->sockfd, (char *)buf, len, 0,
               (struct sockaddr *)recv->sender_addr, sizeof(struct sockaddr_in)) < 0) {
        int err = SOCK_LAST_ERROR();
        if (!recv->logged_tx_error) {
            recv->logged_tx_error = true;
            log_socket_error("sendto", err);
        }
    }
}

// On connect, ask the vehicle for everything Hawkeye renders. HOME_POSITION is a
// one-shot (the origin). ATTITUDE_QUATERNION + GLOBAL_POSITION_INT are the standard
// pose stream a real vehicle (and non-SIH SITL) emits; we request them at a fixed
// rate so they arrive without GCS-side config. A SIH sim pushes HIL_STATE_QUATERNION
// unprompted and sends this EKF pose stream only when asked, so the request is always made.
static void request_telemetry(mavlink_receiver_t *recv) {
    send_command_long(recv, MAV_CMD_REQUEST_MESSAGE,
                      MAVLINK_MSG_ID_HOME_POSITION, 0);
    send_command_long(recv, MAV_CMD_SET_MESSAGE_INTERVAL,
                      MAVLINK_MSG_ID_ATTITUDE_QUATERNION, STREAM_INTERVAL_US);
    send_command_long(recv, MAV_CMD_SET_MESSAGE_INTERVAL,
                      MAVLINK_MSG_ID_GLOBAL_POSITION_INT, STREAM_INTERVAL_US);
    send_command_long(recv, MAV_CMD_SET_MESSAGE_INTERVAL,
                      MAVLINK_MSG_ID_EXTENDED_SYS_STATE, VTOL_STATE_INTERVAL_US);
    printf("Requested HOME_POSITION + attitude/position streams from system %u\n", recv->sysid);
}

static double get_wall_time(void) {
#ifdef _WIN32
    LARGE_INTEGER freq, count;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&count);
    return (double)count.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

static int set_nonblocking(sock_t s) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(s, FIONBIO, &mode);
#else
    int flags = fcntl(s, F_GETFL, 0);
    return fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
}

// Wall time a sample was taken, from its own timestamp, so polling once a frame adds no timing noise.
static double sample_wall_time(mavlink_receiver_t *recv, uint64_t usec) {
    double t = usec * 1e-6, raw = get_wall_time() - t;
    if (!recv->clock_known || fabs(raw - recv->clock_off) > 0.5) recv->clock_off = raw;
    else recv->clock_off += (raw - recv->clock_off) * 0.05;
    recv->clock_known = true;
    return t + recv->clock_off;
}

// Call after a new sample is written to recv->state.
static void push_sample(mavlink_receiver_t *recv, live_track_t *k, uint64_t usec) {
    if (!recv->interp) return;
    if (k->n == LIVE_TRACK_N) {
        memmove(&k->s[0], &k->s[1], sizeof(k->s[0]) * (LIVE_TRACK_N - 1));
        memmove(&k->t[0], &k->t[1], sizeof(k->t[0]) * (LIVE_TRACK_N - 1));
        k->n--;
    }
    k->s[k->n] = recv->state;
    k->t[k->n++] = sample_wall_time(recv, usec);
}

// Pick the two samples around the drawn time. That time is 1.2 sample intervals plus one poll
// behind, so the next sample is in hand, LIVE_INTERP_MAX_DELAY_S at most. The delay is eased,
// since a delay that follows each uneven interval moves the vehicle with it.
static void track_resolve(live_track_t *k, double now, float poll_dt) {
    k->seg = -1;
    if (k->n < 2) return;
    float want = 1.2f * (float)(k->t[k->n - 1] - k->t[0]) / (k->n - 1) + poll_dt;
    if (want > LIVE_INTERP_MAX_DELAY_S) want = LIVE_INTERP_MAX_DELAY_S;
    // a plain average at first, so the delay is right within a few samples, then a slow ease
    if (k->polls < 50) k->polls++;
    k->delay += (want - k->delay) * (1.0f / k->polls);
    double target = now - k->delay;
    k->seg = 0;
    k->frac = 0.0f;
    for (int i = k->n - 2; i >= 0; i--) {
        if (target < k->t[i]) continue;
        double span = k->t[i + 1] - k->t[i];
        float f = span > 1e-6 ? (float)((target - k->t[i]) / span) : 1.0f;
        k->seg = i;
        k->frac = f > 1.0f ? 1.0f : f;
        break;
    }
}

int mavlink_receiver_init(mavlink_receiver_t *recv, uint16_t port, uint8_t channel) {
    bool debug = recv->debug;
    memset(recv, 0, sizeof(*recv));
    recv->debug = debug;
    recv->port = port;
    recv->channel = channel;
    recv->sockfd = SOCK_INVALID;

#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        fprintf(stderr, "WSAStartup failed: %d\n", WSAGetLastError());
        return -1;
    }
#endif

    recv->sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (recv->sockfd == SOCK_INVALID) {
        perror("socket");
        return -1;
    }

    set_nonblocking(recv->sockfd);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(recv->sockfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        SOCK_CLOSE(recv->sockfd);
        recv->sockfd = SOCK_INVALID;
        return -1;
    }

    printf("Listening for MAVLink on UDP port %u\n", port);
    return 0;
}

void mavlink_receiver_poll(mavlink_receiver_t *recv) {
    uint8_t buf[2048];
    struct sockaddr_in sender;
    socklen_t sender_len = sizeof(sender);
    bool got_data = false;

    for (;;) {
        int n = recvfrom(recv->sockfd, (char *)buf, sizeof(buf), 0,
                         (struct sockaddr *)&sender, &sender_len);
        if (n < 0) {
            // An empty non-blocking socket reports would-block every frame; that is the
            // normal idle path and says nothing. Anything else is a real failure.
            int err = SOCK_LAST_ERROR();
            if (!SOCK_WOULD_BLOCK(err) && !recv->logged_rx_error) {
                recv->logged_rx_error = true;
                log_socket_error("recvfrom", err);
            }
            break;
        }
        if (n == 0) break;

        got_data = true;

        if (!recv->sender_known) {
            memcpy(recv->sender_addr, &sender, sizeof(struct sockaddr_in));
            recv->sender_known = true;
        }

        mavlink_message_t msg;
        mavlink_status_t status;

        for (int i = 0; i < n; i++) {
            if (mavlink_parse_char(recv->channel, buf[i], &msg, &status)) {
                // System IDs are kept in 8 bits here and COMMAND_LONG addresses an 8-bit
                // target, so a sender using a MAVLink 32-bit system ID is ignored, as it was
                // before the parser learned the SYSID32 header, instead of being shown and
                // addressed under a truncated ID.
                if (msg.sysid > UINT8_MAX) continue;

                if (recv->debug) {
                    printf("[MAVLink] msgid=%u sysid=%u compid=%u seq=%u len=%u\n",
                           msg.msgid, msg.sysid, msg.compid, msg.seq, msg.len);
                }

                switch (msg.msgid) {
                    case MAVLINK_MSG_ID_EXTENDED_SYS_STATE:
                        recv->vtol_state = mavlink_msg_extended_sys_state_get_vtol_state(&msg);
                        break;
                    case MAVLINK_MSG_ID_HEARTBEAT: {
                        mavlink_heartbeat_t hb;
                        mavlink_msg_heartbeat_decode(&msg, &hb);
                        recv->mav_type = hb.type;
                        if (!recv->connected) {
                            recv->connected = true;
                            recv->sysid = msg.sysid;
                            // Start each session clean: clear optional-field validity so a
                            // HIL-only reconnect can't reuse a stale relative altitude from a
                            // previous standard-telemetry session.
                            recv->state.relative_alt_valid = false;
                            printf("Connected to system %u (type %u)\n", msg.sysid, hb.type);
                            request_telemetry(recv);
                        }
                        break;
                    }

                    case MAVLINK_MSG_ID_HOME_POSITION: {
                        mavlink_home_position_t hp;
                        mavlink_msg_home_position_decode(&msg, &hp);
                        recv->home.lat = hp.latitude;
                        recv->home.lon = hp.longitude;
                        recv->home.alt = hp.altitude;
                        recv->home.valid = true;
                        printf("Home position: lat=%.7f lon=%.7f alt=%.1fm\n",
                               hp.latitude * 1e-7, hp.longitude * 1e-7, hp.altitude * 1e-3);
                        break;
                    }

                    case MAVLINK_MSG_ID_HIL_STATE_QUATERNION: {
                        mavlink_hil_state_quaternion_t hil;
                        mavlink_msg_hil_state_quaternion_decode(&msg, &hil);

                        if (recv->ekf_pose) break;
                        recv->hil_seen = true;

                        recv->state.quaternion[0] = hil.attitude_quaternion[0];
                        recv->state.quaternion[1] = hil.attitude_quaternion[1];
                        recv->state.quaternion[2] = hil.attitude_quaternion[2];
                        recv->state.quaternion[3] = hil.attitude_quaternion[3];
                        recv->state.lat = hil.lat;
                        recv->state.lon = hil.lon;
                        recv->state.alt = hil.alt;
                        recv->state.vx = hil.vx;
                        recv->state.vy = hil.vy;
                        recv->state.vz = hil.vz;
                        recv->state.ind_airspeed = hil.ind_airspeed;
                        recv->state.true_airspeed = hil.true_airspeed;
                        recv->state.time_usec = hil.time_usec;
                        recv->state.valid = true;
                        push_sample(recv, &recv->pos, hil.time_usec);
                        recv->att = recv->pos;

                        if (recv->debug) {
                            printf("  HIL_STATE_Q: lat=%d lon=%d alt=%d q=[%.3f,%.3f,%.3f,%.3f]\n",
                                   hil.lat, hil.lon, hil.alt,
                                   hil.attitude_quaternion[0], hil.attitude_quaternion[1],
                                   hil.attitude_quaternion[2], hil.attitude_quaternion[3]);
                        }
                        break;
                    }

                    // Standard PX4 telemetry (real vehicle and non-SIH SITL). Orientation
                    // and position arrive in separate messages; both write the same
                    // recv->state fields as the HIL path, so the renderer is unchanged.
                    // A SIH sim sends these too once asked. HIL draws the vehicle until the
                    // first GLOBAL_POSITION_INT, then these do, the pose the log records.
                    case MAVLINK_MSG_ID_ATTITUDE_QUATERNION: {
                        if (recv->hil_seen && !recv->ekf_pose) break;
                        mavlink_attitude_quaternion_t att;
                        mavlink_msg_attitude_quaternion_decode(&msg, &att);
                        // MAVLink q1..q4 are w,x,y,z — matching hil_state_t.quaternion order.
                        recv->state.quaternion[0] = att.q1;
                        recv->state.quaternion[1] = att.q2;
                        recv->state.quaternion[2] = att.q3;
                        recv->state.quaternion[3] = att.q4;
                        recv->state.time_usec = (uint64_t)att.time_boot_ms * 1000;
                        push_sample(recv, &recv->att, recv->state.time_usec);
                        // Don't gate validity on attitude alone; position sets state.valid
                        // so the vehicle isn't placed at origin before a fix arrives.
                        break;
                    }

                    case MAVLINK_MSG_ID_GLOBAL_POSITION_INT: {
                        mavlink_global_position_int_t gpi;
                        mavlink_msg_global_position_int_decode(&msg, &gpi);
                        if (!recv->ekf_pose) {
                            recv->ekf_pose = true;
                            // airspeed came only from HIL
                            recv->state.ind_airspeed = 0;
                            recv->state.true_airspeed = 0;
                            if (recv->hil_seen)
                                printf("System %u: EKF position arrived, HIL_STATE_QUATERNION dropped\n",
                                       recv->sysid);
                        }
                        recv->state.lat = gpi.lat;   // degE7
                        recv->state.lon = gpi.lon;   // degE7
                        recv->state.alt = gpi.alt;   // mm MSL (same as HIL alt)
                        recv->state.relative_alt = gpi.relative_alt;  // mm above home
                        recv->state.relative_alt_valid = true;
                        recv->state.vx = gpi.vx;     // cm/s NED
                        recv->state.vy = gpi.vy;
                        recv->state.vz = gpi.vz;
                        recv->state.time_usec = (uint64_t)gpi.time_boot_ms * 1000;
                        recv->state.valid = true;
                        push_sample(recv, &recv->pos, recv->state.time_usec);
                        if (recv->debug) {
                            printf("  GLOBAL_POSITION_INT: lat=%d lon=%d alt=%d v=[%d,%d,%d]\n",
                                   gpi.lat, gpi.lon, gpi.alt, gpi.vx, gpi.vy, gpi.vz);
                        }
                        break;
                    }
                }
            }
        }
    }

    if (recv->interp) {
        double poll_time = get_wall_time();
        float poll_dt = recv->last_poll_time > 0 ? (float)(poll_time - recv->last_poll_time) : 0.0f;
        if (poll_dt > 0.05f) poll_dt = 0.05f;
        recv->last_poll_time = poll_time;
        recv->poll_dt = recv->poll_dt > 0.0f ? recv->poll_dt + (poll_dt - recv->poll_dt) * 0.05f : poll_dt;
        track_resolve(&recv->pos, poll_time, recv->poll_dt);
        track_resolve(&recv->att, poll_time, recv->poll_dt);
    } else if (recv->last_poll_time > 0) {
        // off: drop the buffer, so turning it on starts from fresh samples
        recv->pos.n = recv->att.n = 0;
        recv->pos.seg = recv->att.seg = -1;
        recv->pos.delay = recv->att.delay = 0.0f;
        recv->pos.polls = recv->att.polls = 0;
        recv->last_poll_time = 0;
        recv->poll_dt = 0.0f;
        recv->clock_known = false;
    }

    if (got_data) {
        recv->last_msg_time = get_wall_time();
    } else if (recv->connected && recv->last_msg_time > 0) {
        double now = get_wall_time();
        if (now - recv->last_msg_time > DISCONNECT_TIMEOUT_S) {
            recv->connected = false;
            recv->state.valid = false;
            recv->home.valid = false;
            recv->sender_known = false;
            recv->hil_seen = false;
            recv->ekf_pose = false;
            printf("Disconnected from system %u\n", recv->sysid);
        }
    }
}

void mavlink_receiver_close(mavlink_receiver_t *recv) {
    if (recv->sockfd != SOCK_INVALID) {
        SOCK_CLOSE(recv->sockfd);
        recv->sockfd = SOCK_INVALID;
    }
#ifdef _WIN32
    WSACleanup();
#endif
}
