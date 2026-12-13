// MAVLink receiver tests over UDP loopback (no Raylib needed).
//
// The receiver binds a real socket, so these send real datagrams to it on 127.0.0.1.

#include "mavlink_receiver.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET test_sock_t;
typedef int test_socklen_t;
#define TEST_SOCK_INVALID INVALID_SOCKET
static void sleep_ms(int ms) { Sleep((DWORD)ms); }
static void close_sock(test_sock_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int test_sock_t;
typedef socklen_t test_socklen_t;
#define TEST_SOCK_INVALID (-1)
static void sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}
static void close_sock(test_sock_t s) { close(s); }
#endif

#include <mavlink.h>

// Binds the receiver to a port the OS picks, so runs in parallel can't collide, and
// returns that port.
static uint16_t open_receiver(mavlink_receiver_t *r, uint8_t channel) {
    assert(mavlink_receiver_init(r, 0, channel) == 0);
    struct sockaddr_in addr;
    test_socklen_t len = sizeof(addr);
    assert(getsockname(r->sockfd, (struct sockaddr *)&addr, &len) == 0);
    return ntohs(addr.sin_port);
}

static void send_heartbeat(test_sock_t s, uint16_t port, uint32_t sysid) {
    mavlink_message_t msg;
    uint8_t buf[MAVLINK_MAX_PACKET_LEN];
    mavlink_msg_heartbeat_pack(sysid, 1, &msg, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_PX4,
                               0, 0, MAV_STATE_ACTIVE);
    uint16_t len = mavlink_msg_to_send_buffer(buf, &msg);

    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int sent = (int)sendto(s, (const char *)buf, len, 0, (struct sockaddr *)&to, sizeof(to));
    assert(sent == (int)len);
}

// Polls for up to max_ms, stopping early once the receiver has connected.
static void poll_for(mavlink_receiver_t *r, int max_ms) {
    for (int waited = 0; waited < max_ms; waited += 10) {
        mavlink_receiver_poll(r);
        if (r->connected) return;
        sleep_ms(10);
    }
}

// Hawkeye keeps system IDs in 8 bits and addresses COMMAND_LONG with an 8-bit target.
// A sender using a MAVLink 32-bit system ID must be ignored, as the parser did before
// it learned the SYSID32 header, rather than shown under a truncated ID. The receiver
// connects to the first system it hears, so if system 300 were accepted it would
// connect as system 44 before system 1's heartbeat arrives.
static void test_ignores_32bit_system_id(test_sock_t s) {
    mavlink_receiver_t r = {0};
    uint16_t port = open_receiver(&r, 0);

    send_heartbeat(s, port, 300);  // 300 & 0xFF == 44
    send_heartbeat(s, port, 1);
    poll_for(&r, 1000);
    assert(r.connected);
    assert(r.sysid == 1);

    mavlink_receiver_close(&r);
    printf("  ignores_32bit_system_id: OK\n");
}

static void test_accepts_8bit_system_id(test_sock_t s) {
    mavlink_receiver_t r = {0};
    uint16_t port = open_receiver(&r, 1);

    send_heartbeat(s, port, 255);
    poll_for(&r, 1000);
    assert(r.connected);
    assert(r.sysid == 255);
    assert(r.mav_type == MAV_TYPE_QUADROTOR);

    mavlink_receiver_close(&r);
    printf("  accepts_8bit_system_id: OK\n");
}

int main(void) {
#ifdef _WIN32
    WSADATA wsa;
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
    test_sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    assert(s != TEST_SOCK_INVALID);

    printf("mavlink_receiver tests:\n");
    test_accepts_8bit_system_id(s);
    test_ignores_32bit_system_id(s);

    close_sock(s);
#ifdef _WIN32
    WSACleanup();
#endif
    printf("All mavlink_receiver tests passed.\n");
    return 0;
}
