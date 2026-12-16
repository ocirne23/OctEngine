# Wire format

The byte layout of every NetworkManager message, per channel. The concepts (ownership, claims, validation, snapshots) are in
[Multiplayer.md](Multiplayer.md).

`GameProtocolId` bumps on ANY format change. The transport handshake denies mismatched ids, which is the version gate.

**Code:** `Code/Entity/Private/NetworkManagerState.ixx` (the registry and the handlers), `Code/Entity/Private/NetworkManager.cpp`.
**See also:** [Multiplayer.md](Multiplayer.md), [Network](../Network/CONTEXT.md), [NetFuzz](../NetFuzz/CONTEXT.md) (run it after any wire change).

## Channels

```
ch0 Unreliable:  Snapshot - PER PEER: records chosen by the entity's distance to THAT peer's player (see sendSnapshotTick). [u8][varuint serverTick]
                 [u8 flags bit0=quantized][f32 maxVel][f32 maxAngVel (quantized only - the velocity quantization ranges are live tweaks, so the decoder
                 must be told per message)][u16 count] + records
                 record: [varuint netId][u8 recFlags (NetRecFlag bits)][pos 3xf32][rot u32 smallest-three | 4xf32]
                 + when NetRecFlag_Physics: [linVel][angVel], each 3xu16 quantized over +-range | 3xf32.
                 Physics records carry the BODY's world pose; non-physics records the entity's LOCAL pos/rot. Chunked under "Snapshot max bytes";
                 every chunk repeats the tick, staleness is dropped PER ENTITY (record tick <= last applied), so chunk reordering is harmless
                 (UnreliableSequenced would drop sibling chunks instead).
ch1 Reliable:    Event [u8][varuint senderClientId (server->client ONLY)][varuint senderNetId][string name][varuint dataLen][data]
                 A client sends no CLIENT id: its identity is the connection. The NET id names the entity that fired it and travels both ways;
                 being client-supplied, the server resolves it only after an ownership check.
ch2 Reliable:    Hello (client->server) [u8][u16 version]
                 Welcome (server->client) [u8][u16 version][varuint serverTick][f32 snapshotHz][varuint yourClientId]
                 Deny [u8][string reason]
                 Spawn (server->client) [u8][u16 count] + count records, each [varuint baseId][varuint componentCount][varuint ownerClientId]
                 [string path][pos 3xf32][rot 4xf32][f32 scale][linVel 3xf32][angVel 3xf32].
                 Despawn (server->client) [u8][u16 count][varuint baseId x count]
ch3 Unreliable:  Claim (owner->server) [u8][varuint netId][varuint newestSeq][u8 count][u8 flags bit0=quantized][f32 maxVel][f32 maxAngVel (quantized
                 only - the owner's live ranges, so the server decodes with what was encoded)] + count records oldest->newest, each [u32 buttons]
                 [move 3xf32][pos 3xf32][rot u32 smallest-three | 4xf32][linVel + angVel 3xu16 over +-range | 3xf32] + ONE trailing [look 3xf32]
                 applied to every record.
```

## Rules behind the layout

* **Spawn and Despawn ride the session channel (ch2)**, so they order after Welcome. A late joiner gets every live spawn record
  replayed right after its Welcome.
* **Spawn batches are flow-controlled.** The server owes every ready peer a queue of spawn and despawn ids (the join replay plus
  each frame's announces). It drains that queue in `send()` only while the peer's session channel holds fewer than
  "Queue target" reliable messages and at most "Records per frame" records. A 20k-unit world never trips the transport's
  queued-reliable disconnect, and the client spawns at a bounded rate.
* **Claims are redundant.** The last "Claim redundancy" claims ride in every packet. Redundancy beats a reliable channel under
  loss, with no head-of-line stall. The server dedups by seq.
* **The claim count comes from the valid consecutive run ending at `newestSeq`**, not from the monotonic sequence. A re-acquired
  entity's first packet must not replay the previous episode's positions (the server's dedup resets on an ownership change).
* **Smallest-three rotation:** a 2-bit index of the largest component, then 3 × 10-bit snorm over [-1/√2, 1/√2]. The sign is flipped so the largest component is positive.
* **Quantization ranges read off the wire are clamped to [1, 1000]** (`MinWireQuantizeRange` / `MaxWireQuantizeRange`), so a peer cannot scale every velocity in a message.
* **Event limits:** name at most 64 bytes, payload at most 1024 bytes. The largest event message is static_asserted to fit one packet.
* The server validates each claim (see Validation in Multiplayer.md). Accepted claims overwrite the server twin and flow to
  the other clients as normal snapshots. Rejections bump `violations` and arm `NetRecFlag_Forced` on the owner's records.
