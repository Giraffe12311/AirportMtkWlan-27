/* MT7922 A-MSDU receive reconstruction. Host copies only; no DMA ownership.
 * Deliver one complete MPDU to net80211, which reorders/replay-checks once
 * before its validated software A-MSDU decoder splits the subframes. */
static void
mwx_amsdu_flush_locked(struct mwx_softc *sc)
{
    for (unsigned i = 0; i < 8; ++i) {
        if (sc->sc_amsdu_rx[i].packet)
            m_freem(sc->sc_amsdu_rx[i].packet);
        memset(&sc->sc_amsdu_rx[i], 0, sizeof(sc->sc_amsdu_rx[i]));
    }
}

static struct mbuf *
mwx_amsdu_rx_join(struct mwx_softc *sc, struct mbuf *m,
    struct ieee80211_rxinfo *info, unsigned format)
{
    uint8_t h[36] = {}, sub[22] = {};
    size_t size = mbuf_pkthdr_len(m);
    if (size < 26 || mbuf_copydata(m, 0, 26, h) != 0)
        goto invalid;
    if ((h[0] & IEEE80211_FC0_TYPE_MASK) != IEEE80211_FC0_TYPE_DATA ||
        !(h[0] & IEEE80211_FC0_SUBTYPE_QOS) ||
        (h[1] & IEEE80211_FC1_DIR_MASK) != IEEE80211_FC1_DIR_FROMDS)
        goto invalid;
    {
        unsigned tid = h[24] & 15;
        size_t hdrlen = ieee80211_get_hdrlen((struct ieee80211_frame *)h);
        if (tid >= 8 || hdrlen > sizeof(h) || size < hdrlen ||
            mbuf_copydata(m, 0, hdrlen, h) != 0)
            goto invalid;
        auto state = &sc->sc_amsdu_rx[tid];
        if (format == 0) {
            if (state->packet) {
                m_freem(state->packet);
                memset(state, 0, sizeof(*state));
                ++sc->sc_amsdu_rejected;
            }
            ++sc->sc_amsdu_raw;
            return m;
        }
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        uint64_t now = ns / 1000000;
        if (state->packet && now - state->started_ms > 250) {
            m_freem(state->packet);
            memset(state, 0, sizeof(*state));
            ++sc->sc_amsdu_rejected;
        }
        size_t payload = 0, pad = 0;
        bool valid = false;
        for (pad = 0; pad <= 2; pad += 2) {
            if (size < hdrlen + pad + sizeof(sub) ||
                mbuf_copydata(m, hdrlen + pad, sizeof(sub), sub) != 0)
                continue;
            payload = (unsigned(sub[12]) << 8) | sub[13];
            size_t left = size - hdrlen - pad;
            if (payload >= 8 && payload <= 2304 && 14 + payload <= left &&
                left - 14 - payload <= 3 &&
                sub[14] == 0xaa && sub[15] == 0xaa && sub[16] == 3) {
                valid = true;
                break;
            }
        }
        if (!valid) {
            if (state->packet) m_freem(state->packet);
            memset(state, 0, sizeof(*state));
            goto invalid;
        }
        if (format == MT_RXD4_FIRST_AMSDU_FRAME) {
            if (state->packet) {
                m_freem(state->packet);
                ++sc->sc_amsdu_rejected;
            }
            memset(state, 0, sizeof(*state));
            uint32_t chunks = 1;
            if (mbuf_allocpacket(M_DONTWAIT, 8192, &chunks, &state->packet) ||
                !state->packet)
                goto invalid;
            if (mbuf_next(state->packet) || mbuf_len(state->packet) < 8192) {
                m_freem(state->packet);
                memset(state, 0, sizeof(*state));
                goto invalid;
            }
            memcpy(state->header, h, hdrlen);
            state->header[24] |= IEEE80211_QOS_AMSDU;
            memcpy(mtod(state->packet, void *), state->header, hdrlen);
            state->used = state->hdrlen = hdrlen;
            state->started_ms = now;
            state->info = *info;
        } else if ((format != MT_RXD4_MID_AMSDU_FRAME &&
                    format != MT_RXD4_LAST_AMSDU_FRAME) || !state->packet) {
            goto invalid;
        }
        if (state->hdrlen != hdrlen ||
            memcmp(state->header + 4, h + 4, 20) != 0 ||
            ((state->header[1] ^ h[1]) & ~IEEE80211_FC1_RETRY) != 0 ||
            state->info.rxi_flags != info->rxi_flags) {
            m_freem(state->packet);
            memset(state, 0, sizeof(*state));
            goto invalid;
        }
        size_t align = (4 - ((state->used - hdrlen) & 3)) & 3;
        size_t add = 14 + payload;
        if (state->used + align + add > hdrlen + 7935) {
            m_freem(state->packet);
            memset(state, 0, sizeof(*state));
            goto invalid;
        }
        uint8_t *dest = mtod(state->packet, uint8_t *) + state->used;
        memset(dest, 0, align);
        if (mbuf_copydata(m, hdrlen + pad, add, dest + align) != 0) {
            m_freem(state->packet);
            memset(state, 0, sizeof(*state));
            goto invalid;
        }
        state->used += align + add;
        m_freem(m);
        if (format != MT_RXD4_LAST_AMSDU_FRAME)
            return NULL;
        struct mbuf *ready = state->packet;
        mbuf_setlen(ready, state->used);
        mbuf_pkthdr_setlen(ready, state->used);
        *info = state->info;
        memset(state, 0, sizeof(*state));
        ++sc->sc_amsdu_reassembled;
        return ready;
    }
invalid:
    ++sc->sc_amsdu_rejected;
    m_freem(m);
    return NULL;
}
