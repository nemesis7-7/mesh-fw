#pragma once

#include "SinglePortModule.h"
#include "concurrency/OSThread.h"
#include "configuration.h"
#include <stdint.h>

/**
 * MeshBazaar: A decentralized community resource-exchange board for Meshtastic.
 *
 * Nodes broadcast "offers" (I have X) and "requests" (I need X) as short text
 * messages over the mesh.  Every receiving node stores them in a fixed-size
 * ring-buffer and logs them so users and companion apps can browse what is
 * available on the local mesh without any central server.
 *
 * Wire format (up to 237 bytes, carried in MeshPacket.decoded.payload):
 *   [type : 1 byte][ttl_hours : 1 byte][text : 1-235 bytes, NUL-terminated]
 *
 * type values:
 *   BAZAAR_OFFER   (0x01) – "I have something to offer"
 *   BAZAAR_REQUEST (0x02) – "I need something"
 *   BAZAAR_REVOKE  (0x03) – "Cancel my previous post"
 *
 * Port: meshtastic_PortNum_PRIVATE_APP (256)
 */

/** Maximum number of posts kept in the ring-buffer. */
#define BAZAAR_MAX_POSTS 20

/**
 * Maximum size of the text body buffer in bytes, **including** the NUL
 * terminator.  The usable text length is therefore BAZAAR_TEXT_MAX - 1 = 234
 * characters.
 */
#define BAZAAR_TEXT_MAX 235

/** Supported post types. */
enum BazaarPostType : uint8_t {
    BAZAAR_OFFER = 0x01,
    BAZAAR_REQUEST = 0x02,
    BAZAAR_REVOKE = 0x03,
};

/** One entry in the local post ring-buffer. */
struct BazaarPost {
    uint32_t node_num;             ///< NodeNum of the originating node
    BazaarPostType type;           ///< OFFER / REQUEST / REVOKE
    uint8_t ttl_hours;             ///< Requested time-to-live in hours (1-24)
    uint32_t received_at;          ///< Epoch-seconds when post was received
    char text[BAZAAR_TEXT_MAX];    ///< NUL-terminated description
    bool active;                   ///< false = slot is free / post has been revoked
};

/**
 * MeshBazaarModule – handles receiving, storing, and re-broadcasting
 * community-exchange posts over the Meshtastic mesh.
 */
class MeshBazaarModule : public SinglePortModule, private concurrency::OSThread
{
  public:
    MeshBazaarModule();

    /**
     * Broadcast an OFFER post from the local node.
     * @param text        Short description of what is being offered
     *                    (max BAZAAR_TEXT_MAX-1 = 234 chars, NUL-terminated).
     * @param ttl_hours   How long (in hours) the post should remain valid (1-24).
     */
    void postOffer(const char *text, uint8_t ttl_hours = 4);

    /**
     * Broadcast a REQUEST post from the local node.
     * @param text        Short description of what is needed
     *                    (max BAZAAR_TEXT_MAX-1 = 234 chars, NUL-terminated).
     * @param ttl_hours   How long (in hours) the post should remain valid (1-24).
     */
    void postRequest(const char *text, uint8_t ttl_hours = 4);

    /**
     * Revoke (cancel) all local posts whose text matches the given string.
     * Sends a REVOKE packet so neighbouring nodes can remove the entry.
     */
    void revokePost(const char *text);

    /** Return a pointer to the internal post ring-buffer (read-only). */
    const BazaarPost *getPosts() const { return posts; }

    /** Return the number of slots in the ring-buffer (always BAZAAR_MAX_POSTS). */
    size_t getPostCount() const { return BAZAAR_MAX_POSTS; }

  protected:
    /** Called by the mesh when a packet on our port arrives. */
    virtual ProcessMessage handleReceived(const meshtastic_MeshPacket &mp) override;

    /** Periodic housekeeping: expire stale posts. */
    virtual int32_t runOnce() override;

  private:
    BazaarPost posts[BAZAAR_MAX_POSTS];
    size_t nextSlot;  ///< Ring-buffer write pointer

    /** Store or update a post in the ring-buffer. */
    void storePost(uint32_t node_num, BazaarPostType type, uint8_t ttl_hours,
                   uint32_t received_at, const char *text);

    /** Mark any posts from node_num with matching text as inactive. */
    void revokeFromBuffer(uint32_t node_num, const char *text);

    /** Build and transmit a bazaar packet. */
    void sendPost(BazaarPostType type, const char *text, uint8_t ttl_hours);

    /** Expire posts whose TTL has elapsed. */
    void expirePosts();
};

extern MeshBazaarModule *meshBazaarModule;
