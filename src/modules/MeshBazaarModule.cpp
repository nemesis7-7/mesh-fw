#include "MeshBazaarModule.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "Router.h"
#include "configuration.h"
#include "gps/RTC.h"
#include <cstring>

MeshBazaarModule *meshBazaarModule;

// ---------------------------------------------------------------------------
// Housekeeping interval: check for expired posts every 60 seconds.
// ---------------------------------------------------------------------------
static constexpr int32_t BAZAAR_CHECK_INTERVAL_MS = 60 * 1000;

// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------
MeshBazaarModule::MeshBazaarModule()
    : SinglePortModule("MeshBazaar", meshtastic_PortNum_PRIVATE_APP),
      concurrency::OSThread("MeshBazaar"), nextSlot(0)
{
    memset(posts, 0, sizeof(posts));
    LOG_INFO("MeshBazaar: module initialised (portnum=%d, max_posts=%d)\n",
             meshtastic_PortNum_PRIVATE_APP, BAZAAR_MAX_POSTS);
}

// ---------------------------------------------------------------------------
// Public API – post offer / request / revoke
// ---------------------------------------------------------------------------

void MeshBazaarModule::postOffer(const char *text, uint8_t ttl_hours)
{
    if (!text || text[0] == '\0') {
        LOG_WARN("MeshBazaar: postOffer called with empty text, ignoring\n");
        return;
    }
    LOG_INFO("MeshBazaar: broadcasting OFFER (ttl=%uh): %s\n", ttl_hours, text);
    sendPost(BAZAAR_OFFER, text, ttl_hours);
}

void MeshBazaarModule::postRequest(const char *text, uint8_t ttl_hours)
{
    if (!text || text[0] == '\0') {
        LOG_WARN("MeshBazaar: postRequest called with empty text, ignoring\n");
        return;
    }
    LOG_INFO("MeshBazaar: broadcasting REQUEST (ttl=%uh): %s\n", ttl_hours, text);
    sendPost(BAZAAR_REQUEST, text, ttl_hours);
}

void MeshBazaarModule::revokePost(const char *text)
{
    if (!text || text[0] == '\0')
        return;
    LOG_INFO("MeshBazaar: revoking post: %s\n", text);
    revokeFromBuffer(nodeDB->getNodeNum(), text);
    sendPost(BAZAAR_REVOKE, text, 0);
}

// ---------------------------------------------------------------------------
// handleReceived – called for every packet on our portnum
// ---------------------------------------------------------------------------

ProcessMessage MeshBazaarModule::handleReceived(const meshtastic_MeshPacket &mp)
{
    auto &d = mp.decoded;

    // Need at least 3 bytes: type + ttl + at least one text character.
    if (d.payload.size < 3) {
        LOG_WARN("MeshBazaar: received malformed packet (size=%u), ignoring\n",
                 (unsigned)d.payload.size);
        return ProcessMessage::CONTINUE;
    }

    const uint8_t *buf = d.payload.bytes;
    BazaarPostType type = static_cast<BazaarPostType>(buf[0]);
    uint8_t ttl_hours   = buf[1];

    // Validate type.
    if (type != BAZAAR_OFFER && type != BAZAAR_REQUEST && type != BAZAAR_REVOKE) {
        LOG_WARN("MeshBazaar: unknown post type 0x%02x, ignoring\n", (unsigned)type);
        return ProcessMessage::CONTINUE;
    }

    // Extract text body (NUL-terminated, capped at BAZAAR_TEXT_MAX - 1).
    char text[BAZAAR_TEXT_MAX] = {};
    size_t textLen = d.payload.size - 2;
    if (textLen >= BAZAAR_TEXT_MAX)
        textLen = BAZAAR_TEXT_MAX - 1;
    memcpy(text, buf + 2, textLen);
    text[textLen] = '\0';

    const char *typeStr = (type == BAZAAR_OFFER)   ? "OFFER"
                        : (type == BAZAAR_REQUEST) ? "REQUEST"
                                                   : "REVOKE";

    LOG_INFO("MeshBazaar: [%s] from=0x%08x ttl=%uh msg=\"%s\"\n",
             typeStr, (unsigned)mp.from, (unsigned)ttl_hours, text);

    if (type == BAZAAR_REVOKE) {
        revokeFromBuffer(mp.from, text);
    } else {
        // Use rx_time when available; fall back to the wall clock (getTime())
        // for locally generated or re-injected packets where rx_time may be 0.
        uint32_t received_at = (mp.rx_time != 0) ? mp.rx_time : getTime();
        storePost(mp.from, type, ttl_hours, received_at, text);
    }

    return ProcessMessage::CONTINUE;
}

// ---------------------------------------------------------------------------
// runOnce – periodic expiry check (OSThread)
// ---------------------------------------------------------------------------

int32_t MeshBazaarModule::runOnce()
{
    expirePosts();
    return BAZAAR_CHECK_INTERVAL_MS;
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

void MeshBazaarModule::storePost(uint32_t node_num, BazaarPostType type,
                                  uint8_t ttl_hours, uint32_t received_at,
                                  const char *text)
{
    // Check whether we already have an active post from the same node with
    // the same text – if so, refresh it in-place instead of adding a new slot.
    for (size_t i = 0; i < BAZAAR_MAX_POSTS; ++i) {
        BazaarPost &p = posts[i];
        if (p.active && p.node_num == node_num &&
            strncmp(p.text, text, BAZAAR_TEXT_MAX) == 0) {
            p.type        = type;
            p.ttl_hours   = ttl_hours;
            p.received_at = received_at;
            LOG_DEBUG("MeshBazaar: refreshed existing post at slot %u\n", (unsigned)i);
            return;
        }
    }

    // Write into the next ring-buffer slot (overwriting the oldest entry if full).
    BazaarPost &slot = posts[nextSlot];
    slot.node_num    = node_num;
    slot.type        = type;
    slot.ttl_hours   = ttl_hours;
    slot.received_at = received_at;
    slot.active      = true;
    strncpy(slot.text, text, BAZAAR_TEXT_MAX - 1);
    slot.text[BAZAAR_TEXT_MAX - 1] = '\0';

    LOG_DEBUG("MeshBazaar: stored post at slot %u\n", (unsigned)nextSlot);
    nextSlot = (nextSlot + 1) % BAZAAR_MAX_POSTS;
}

void MeshBazaarModule::revokeFromBuffer(uint32_t node_num, const char *text)
{
    for (size_t i = 0; i < BAZAAR_MAX_POSTS; ++i) {
        BazaarPost &p = posts[i];
        if (p.active && p.node_num == node_num &&
            strncmp(p.text, text, BAZAAR_TEXT_MAX) == 0) {
            p.active = false;
            LOG_INFO("MeshBazaar: revoked post at slot %u\n", (unsigned)i);
        }
    }
}

void MeshBazaarModule::sendPost(BazaarPostType type, const char *text, uint8_t ttl_hours)
{
    meshtastic_MeshPacket *p = allocDataPacket();
    if (!p) {
        LOG_ERROR("MeshBazaar: failed to allocate mesh packet\n");
        return;
    }

    uint8_t *buf       = p->decoded.payload.bytes;
    size_t textLen     = strnlen(text, BAZAAR_TEXT_MAX - 1);
    size_t totalLen    = 2 + textLen + 1; // type + ttl + text + NUL

    if (totalLen > sizeof(p->decoded.payload.bytes)) {
        totalLen = sizeof(p->decoded.payload.bytes);
        textLen  = totalLen - 3; // type + ttl + NUL
    }

    buf[0] = static_cast<uint8_t>(type);
    buf[1] = ttl_hours;
    memcpy(buf + 2, text, textLen);
    buf[2 + textLen] = '\0';

    p->decoded.payload.size = static_cast<pb_size_t>(totalLen);
    p->to                   = NODENUM_BROADCAST;
    p->want_ack             = false;

    service->sendToMesh(p);
}

void MeshBazaarModule::expirePosts()
{
    uint32_t now = getTime(); // seconds since epoch

    for (size_t i = 0; i < BAZAAR_MAX_POSTS; ++i) {
        BazaarPost &p = posts[i];
        if (!p.active)
            continue;

        // NOTE: This assumes the wall clock moves monotonically forward.
        // If the system clock is stepped backward (e.g. after a GPS fix),
        // a post's age will appear negative and it will not expire until
        // the clock advances past received_at again.  This is an
        // acceptable trade-off for the embedded use case.
        uint32_t age_seconds = (now > p.received_at) ? (now - p.received_at) : 0;
        uint32_t ttl_seconds = (uint32_t)p.ttl_hours * 3600u;

        if (age_seconds >= ttl_seconds) {
            p.active = false;
            LOG_INFO("MeshBazaar: expired post at slot %u from node 0x%08x\n",
                     (unsigned)i, (unsigned)p.node_num);
        }
    }
}
