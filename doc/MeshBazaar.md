# MeshBazaar – Decentralised Community Resource Exchange

## Overview

**MeshBazaar** is a new original application layer built on top of the Meshtastic
mesh-networking firmware.  It turns every LoRa node into a node of a distributed,
infrastructure-free community bulletin board.

People in the same mesh can broadcast short **Offers** ("I have a solar generator
available") or **Requests** ("Does anyone have clean water?") and every other node
in radio range stores and displays them automatically – no internet, no servers, no
accounts.

### Why is this original?

Meshtastic already supports text messaging and position sharing.  MeshBazaar adds a
completely new social-economic layer:

| Feature | Standard Meshtastic | MeshBazaar |
|---------|-------------------|------------|
| Point-to-point text | ✓ | – |
| Broadcast announcement | ✓ (text only) | ✓ typed & searchable |
| Resource discovery | ✗ | ✓ |
| Post expiry (TTL) | ✗ | ✓ |
| Post revocation | ✗ | ✓ |
| Persistent local board | ✗ | ✓ ring-buffer of 20 posts |

---

## Use Cases

* **Disaster / Emergency Response** – Coordinate the distribution of food, medicine,
  tools and shelter across a community without any infrastructure.
* **Remote Events** (festivals, hiking groups) – Share ride-shares, lost items, skill
  offers within the group.
* **Off-grid Communities** – A low-power, long-range classifieds board that works
  without the internet.
* **CERT / Search & Rescue Teams** – Quickly broadcast what equipment is available at
  each staging post.

---

## Wire Protocol

Posts are carried in the standard `meshtastic_MeshPacket.decoded.payload` field on
**port 256** (`meshtastic_PortNum_PRIVATE_APP`).

> **Note on port selection:** Port 256 is the generic "private/experimental" port
> defined in the Meshtastic protocol.  If multiple custom applications on the same
> mesh use this port they will all receive each other's packets; MeshBazaar silently
> discards packets with an unrecognised type byte (0x00 or ≥ 0x04), so coexistence
> is safe even though the port is shared.  When/if MeshBazaar is registered as a
> first-class third-party application a dedicated port in the 64-127 range can be
> assigned.

```
Byte  0     : Post type
                0x01 = OFFER   – "I have something to offer"
                0x02 = REQUEST – "I need something"
                0x03 = REVOKE  – "Cancel my previous post"
Byte  1     : TTL in hours (1-24)
Bytes 2-235 : NUL-terminated UTF-8 description
              (max 234 chars + 1 NUL byte = 235 bytes total)
```

Total maximum payload: **237 bytes** (fits within the LoRa MTU).

---

## Architecture

### Class diagram (simplified)

```
concurrency::OSThread          SinglePortModule
        │                             │
        └───────── MeshBazaarModule ──┘
                        │
                   BazaarPost[20]   (ring-buffer)
```

### Key classes / files

| File | Purpose |
|------|---------|
| `src/modules/MeshBazaarModule.h` | Public interface, `BazaarPost` struct, constants |
| `src/modules/MeshBazaarModule.cpp` | Implementation – receive, store, expire, broadcast |
| `src/modules/Modules.cpp` | Registration via `setupModules()` |

### Receiving

`handleReceived()` is called for every packet on port 256:

1. Validate wire format (minimum 3 bytes, valid type byte).
2. Decode type, TTL and text body.
3. For OFFER / REQUEST: call `storePost()` → ring-buffer with deduplication.
4. For REVOKE: call `revokeFromBuffer()` → mark matching entry inactive.

### Expiry

`runOnce()` fires every 60 seconds (via `OSThread`).  It compares each post's
`received_at + ttl_hours * 3600` against the current epoch time and marks expired
entries inactive.

### Broadcasting

`sendPost()` builds a raw binary payload and calls `service->sendToMesh()` with
`to = NODENUM_BROADCAST`.

---

## Companion App Integration

A companion phone/desktop app can interact with MeshBazaar through the standard
Meshtastic Bluetooth / serial API:

1. **Subscribe** to packets on port 256 to display the live board.
2. **Publish** an OFFER or REQUEST by writing a port-256 packet through the API.
3. **Revoke** a post by sending a REVOKE packet with the same text body.

The phone app can maintain a richer database (unlimited posts, search, categories)
while the firmware acts as a mesh transport relay.

---

## Build Configuration

The module is enabled by default.  To exclude it from a build (e.g., to save flash
on very small targets), define:

```ini
; platformio.ini
build_flags =
    -D MESHTASTIC_EXCLUDE_MESHBAZAAR
```

---

## Future Extensions

* **Categories** – Add a category byte after the type byte (food, water, tools, …).
* **GPS-tagged posts** – Attach the sender's position so receivers can filter by
  distance.
* **Encrypted posts** – Use the existing Meshtastic channel key to encrypt post content.
* **Post acknowledgement** – Allow nodes to "claim" an offer so it is removed from
  the board automatically.
* **Priority flooding** – Emergency requests flood with higher `MeshPacket.priority`.
