# Horse copy on 1.0.0.4014 (offline check, 2026-12-11)

Exe 4014 = PE 0x6B1B65C1 (Steam 27311695). Compared with 3850 (0x6B0D18E9). The game was not run.

## Addresses of the horse path

| Name | 3850 | 4014 | How checked |
|---|---|---|---|
| kRideOnEnter | 0x7B6060 | 0x7D0F20 | vf7 of the RideOn vtable (3850 0x5B36238, 4014 0x5B82F18); same slot layout (all slots +0x1AEC0); .pdata length 1593 = 1593, 92 differing bytes (rel32s); prologue still checks TS+0x3DC, V, [[V+0x18]+0x10] (section 3.4 of caballo-coop.md) |
| kRideOffEnter | 0x7B7030 | 0x7D1EF0 | vf7 of the RideOff vtable (0x5B36290 / 0x5B82E78); length 1716 = 1716 |
| HorseDiag kCcUpdate / kCcPost / kRestore / kPending | 0x9B0460 / 0x9B1690 / 0x9B5280 / 0x2671280 | 0x9CB8A0 / 0x9CCAD0 / 0x9D0790 / 0x268F5E0 | same lengths (1587 / 713 / 1143 / 389) |
| kActionLayerAdvance, kActionLayersAdvance | 0x227AA00, 0x2670A80 | 0x228F220, 0x268EDE0 | identical bytes |
| kCopyMotionStep, kLayer*Site*, kEmptyActionReads, kFlagChainReads | | | check_heads OK (ported in 3999/4014) |

`check_heads.py` printed `?? no address for kRideEnter`: the head array is shared by RideOn and RideOff
and has no address of its own (since the import). offsets.h now has `kRideEnter = 0x7D0F20` (= kRideOnEnter)
and `kRideOffEnterHead`, so both Enters are checked: heads ok 35 bad 0. Opcodes: 112 checked, 0 wrong.
MoveActorReq/Ack, StartActionReq/Ack and RotateActorReq field lists are the same on 3850 and 4014
(troc_layout).

## Why horse=1 was gated off (0.5.10, 83baa83)

Not a crash and not a missing address. It was the Move layout. machiats + laurence 12-04 (3850): the
horse copy never moved (or loaded 3 km away). The rider stayed on it at the map origin, and the stuck
check reloaded it every 20 s. `ride_horse()` builds the horse's Move from the rider's Path.world
(`off::kMoveWorld` = 0x8C). That held the horse's world transform on 2976 (+0x94), but on 3840+ it is **0
for a horse parent**. So `hp == 0` and ride_horse returns: no horse Moves at all. The 0.5.10 layout-check
log showed: in a parented Move, **+0x04/+0x10 = the rider's position and rotation relative to the horse
(seat offset)** and **Path.local +0x4C/+0x58 = the rider's world transform**.

The crashes from the horse copy (no action on a layer) are a separate issue. They are contained:
HorseDiag containment, the layer guards, kEmptyActionReads and kFlagChainReads, plus 0.5.52, where a load
goes with the current action. All of them are installed before a horse copy may load (the mod refuses
horse copies otherwise).

## What is still needed (code, not offsets)

ride_horse must take the horse's world transform from the rider:

    q_horse = q_world(+0x58) * conj(q_rel(+0x10))
    p_horse = p_world(+0x4C) - rotate(q_horse, p_rel(+0x04))

It should fall back to Path.world when that is non-zero. Then drop the `horse_3850` requirement in
config.cpp. Not verified: the quaternion order (x,y,z,w), the scale at +0x68, and whether the rider's
rotation relative to the horse is close to identity.
