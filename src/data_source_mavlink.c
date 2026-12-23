#include "data_source.h"
#include "mavlink_receiver.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void mavlink_poll(data_source_t *ds, float dt) {
    (void)dt;
    mavlink_receiver_t *recv = (mavlink_receiver_t *)ds->impl;
    recv->interp = ds->playback.interpolation;
    mavlink_receiver_poll(recv);

    // Copy state up to data_source fields
    ds->state = recv->state;
    ds->playback.interp_delay_s = recv->pos.delay;
    if (ds->playback.interpolation && ds->state.valid) {
        // Draw between two samples that arrived, a sample interval behind.
        if (recv->pos.seg >= 0) {
            const hil_state_t *a = &recv->pos.s[recv->pos.seg], *b = a + 1;
            double f = recv->pos.frac;
            ds->state.lat = a->lat + (int32_t)lround((b->lat - a->lat) * f);
            ds->state.lon = a->lon + (int32_t)lround((b->lon - a->lon) * f);
            ds->state.alt = a->alt + (int32_t)lround((b->alt - a->alt) * f);
            ds->state.relative_alt = a->relative_alt + (int32_t)lround((b->relative_alt - a->relative_alt) * f);
        }
        if (recv->att.seg >= 0) {
            const float *a = recv->att.s[recv->att.seg].quaternion, *b = recv->att.s[recv->att.seg + 1].quaternion;
            float f = recv->att.frac, dot = 0.0f, len = 0.0f, out[4];
            for (int i = 0; i < 4; i++) dot += a[i] * b[i];
            for (int i = 0; i < 4; i++) {
                out[i] = (dot < 0.0f ? -a[i] : a[i]) * (1.0f - f) + b[i] * f;
                len += out[i] * out[i];
            }
            if (len > 1e-12f) for (int i = 0; i < 4; i++) ds->state.quaternion[i] = out[i] / sqrtf(len);
        }
    }
    ds->home = recv->home;
    ds->connected = recv->connected;
    ds->sysid = recv->sysid;
    ds->mav_type = recv->mav_type;
    ds->vtol_state = recv->vtol_state;
}

static void mavlink_close(data_source_t *ds) {
    mavlink_receiver_t *recv = (mavlink_receiver_t *)ds->impl;
    if (recv) {
        mavlink_receiver_close(recv);
        free(recv);
        ds->impl = NULL;
    }
}

static const data_source_ops_t mavlink_ops = {
    .poll = mavlink_poll,
    .close = mavlink_close,
};

int data_source_mavlink_create(data_source_t *ds, uint16_t port, uint8_t channel, bool debug_flag) {
    memset(ds, 0, sizeof(*ds));
    ds->ops = &mavlink_ops;

    mavlink_receiver_t *recv = (mavlink_receiver_t *)calloc(1, sizeof(mavlink_receiver_t));
    if (!recv) return -1;

    recv->debug = debug_flag;
    int ret = mavlink_receiver_init(recv, port, channel);
    if (ret != 0) {
        free(recv);
        return ret;
    }

    ds->impl = recv;
    ds->debug = debug_flag;
    ds->playback.speed = 1.0f;
    return 0;
}
