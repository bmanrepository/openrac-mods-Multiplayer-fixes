// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shared world (world.cpp): the host's game runs the level (its enemies, crates, doors,
// platforms, bolts) and the members' games show it. No socket and no game here: given the Session,
// the Game (the SDK's 1.9 world calls) and the Coop (the players' poses and figures), on the game's
// thread, once a tick, plus the game's gate and hits as they come.
//
// A placed moby's own update hides and shows it (an enemy waiting to appear, a platform out of
// sight), so a member, whose game no longer runs the update of one it drives, would keep it as it
// was when the drive began: WORLD carries the host's (hidden or not), and the member hides or
// shows its copy so.
//
// With the verbose log on (the `verbose_log` setting: trace.hpp), a line for each moby that leaves
// the level, or is hidden or shown, here (despawn.hpp), on either side, and the world's pauses,
// run lists, snapshots, drives, messages and a census each second (world_trace.cpp).
//
// A death is known only from the game saying so (a placed moby listed dead), never from a moby
// missing from a listing; a tick the game lists nothing (loading) changes nothing.
//
// Host. Each moby the level placed is named by its key (its record in the level's file, the same in
// every game). The host sends each member in its level, as state up to 15 times a second, the mobys
// that moved or animated and that member does not have yet, what matters to it first (WORLD, at
// most kWorldEntries a datagram), tells everyone of the placed ones that died (KILLED) and of the
// ones it spawns that count (creatures, bolts: SPAWN and DESPAWN, by a net id of its own), and
// gives a member that arrives in its level the placed mobys dead there (DEAD) and what it has
// spawned. Every moby's update runs with the nearest player standing in for the hero (the gate): an
// enemy chases and hits that player's figure; a hit on a figure goes to its player (DAMAGE), the
// bolts a member's stand-in collected go to it (BOLTS). Mobys near the members run as if near the
// host (eyes).
//
// Bolts are the host's, once in the world. Only the host's game drops them (its crates, those a
// member broke too, and its enemies); a member's game drops none of its own (Moby_RecordDeath:
// quiet_drop). Each one the host drops goes to the members (SPAWN); the member's copy flies out as
// the host's does (WORLD poses it) and, once the host's has landed (WORLD's loose flag), runs in
// the member's game, so it hovers and flies to that member's own Ratchet. A bolt collected in a
// member's game (Moby_CollectBolt: collect) adds nothing there: it is a claim to the host (CLAIM,
// by net id or a placed bolt's key). The host grants the first claim of each bolt, while its own
// copy is still there and nobody (the host included) has taken it: it deletes its copy (DESPAWN or
// KILLED for everyone) and gives the claimant the bolt's value (BOLTS). A later claim is refused,
// and its player gets nothing. The host's own collection is the host's credit, and goes from every
// game.
//
// A bolt taken goes as the game takes one in every game that runs it: the host tells who took it
// (TAKEN), and each game where it hovers by itself (the host's for a member's claim, a member's
// for a bolt that landed, or a placed bolt) has it fly to that player (the taker's figure standing
// in for the hero during its update, the game's own pickup flight), then the bolt update deletes
// it there, nothing added (collect). DESPAWN or KILLED leave it to that flight; a bolt that has
// not arrived within kFlightMs is deleted.
//
// Member. In the host's level it drives every placed moby that has an update of its own (the game
// no longer runs it) and poses it from WORLD through a buffer per moby (play.hpp's, a delay
// behind), kills what the host killed, makes what the host spawned (driven too). A hit its game
// posts to a driven moby goes to the host (HIT) instead of the moby; a DAMAGE is posted to its own
// hero (who is hurt as the game hurts him); BOLTS are added to its own, the only bolts it gets in
// the host's level.
//
// The world's DATA kinds, after coop.hpp's:
//    9 WORLD   level i8, stamp i64, sequence u16 (this member's, each datagram one more), count u8,
//              then per moby: id u16 (a key; 0x8000 | a net id for
//              one spawned), position 3 x f32, rotation 3 x i16 (1/10,000 rad), seq u8, frame u8,
//              anim time u8 (/255), anim speed u8 (/32), flags u8 (1: hidden, drawn by nothing;
//              2: loose, a bolt landed in the host's game: the member's copy runs as its own)
//                                                                  the host to a member, as state;
//   10 KILLED  level i8, count u16, keys u16...                   the host to everyone;
//   11 SPAWN   level i8, net u16, class i16, position 3 x f32, yaw i16     the host;
//   12 DESPAWN level i8, count u16, nets u16...                   the host;
//   13 HIT     id u16, mask u32, damage f32, position 3 x f32, velocity 3 x f32   a member;
//   14 DAMAGE  attacker id u16 (0xFFFF none), mask u32, damage f32, position, velocity   the host;
//   15 BOLTS   count i32                                          the host to a member;
//   16 DEAD    level i8, count u16 (records), then a bit a record, 1 dead   the host to a member;
//   17 BROKE   level i8, key u16                                  a member broke a crate;
//   22 CLAIM   level i8, id u16 (a key; 0x8000 | a net id)        a member collected a bolt;
//   24 TAKEN   level i8, id u16 (as CLAIM's), player i32          the host: who took a bolt;
//   26 HELLO   level i8, load u32                                 a member: its game has this
//              level's mobys as made by this load, nothing of the host's world on them yet;
//   27 RESET   level i8                                           the host: its level was made
//              again (a death): what it spawned is gone, each member asks for the world again;
//   28 SYNCED  level i8, load u32 (HELLO's), rules u8 (1: revive)  the host to a member: all of
//              the world came, ahead of this message on the reliable stream;
//   71 REVIVE  how u8 (0: up where it lies, 1: to its checkpoint)  the host to a player down;
//   72 RESTORE level i8, key u16, class i16, position, yaw i16     the host: a placed moby back
//              in its level, made here if this game's copy is gone.
// RESET's optional byte is 1 for a level that does not agree, 2 for a full wipe. BROKE from the
// host tells a member of a respawning crate's break, and from a member has a byte, 1 for such a
// crate. CLAIM has a byte too, what: 1 for a pile of buried bolts by key.
//
// Levels that agree. WORLD names a placed moby by its record in the level's file, which holds for
// two games only if their records agree. Two discs of one world family do on all 19 levels today,
// measured; the sim digest (openrac_api.sim_digest) is what would catch a level that does not, at
// the moment it would start to go wrong: the member is given no world, and leaves the party with
// the words a different disc gets.
//
// Death (DECISIONS 9). A player's death is that player's own: each game's respawn makes its level
// again and the world goes on as the party left it (above and below). Three things come with it.
// - A placed moby that goes with a mission the host has not done comes back with the host's level:
//   the mission starts again, so it would be lost for good if it stayed dead. It leaves party_dead_
//   and each member, whose copy is gone, makes one to show it (RESTORE). A local class comes back
//   only in the host's game. Crates do not: a level ties its crates to a mission too, and one
//   broken stays broken for the party.
// - The bolts lying about when the host dies are made again where they lay (they are what the
//   party can still see). Enemies it had spawned go with its level; the level's spawners make new.
// - A full wipe: the host's level made again with every member dead too, or dead a moment ago. The
//   party goes back to the host's last checkpoint: only what the host's reloaded level has dead
//   stays dead, every member goes through its own respawn (RESET's wipe) and is then put by the
//   host.
// A host rule, off by default (the setting "revive", to members in SYNCED): a player who dies on
// his feet stays down for kDownedMs, and a living player standing over him for kReviveMs brings him
// back (REVIVE, the host's word). A player left down goes to his checkpoint as always; everyone
// down at once is a full wipe.
//
// Respawning crates. Level 5 (349), 16 (314) and 18 (24 ammo crates) have crates that come back:
// the byte at +0xC8 of the crate's pvars. Such a crate is never deleted: after its break it hides
// (state kCrateWaiting) until its timer is up and no camera sees it, in each game by itself. So the
// game never lists it dead, and no KILLED or BROKE came of it, yet a member's drop is left out. A
// crate going to that state is its break: a member says BROKE, the host's copy breaks and drops,
// and the host tells the others with BROKE (each game's copy breaks once; coming back stays each
// game's).
//
// Buried bolts. The metal detector digs a pile in one tick (Game's metal detect hook). In a
// member's game the dig waits for the host (CLAIM, what 1): the first claim of a pile that is still
// there gets TAKEN, and only that game digs; every other copy goes (KILLED). The host's own dig
// needs no asking, and its pile goes from every game the same way.
//
// What a game's own load does. A level is made more often than it is loaded: each death of a hero
// (the game's own respawn) runs the level's loader again in one frame, every moby back as the
// level file has it, the spawned ones gone (status.loads changes, level does not). So the world
// is never assumed to last. A member whose mobys were made, for whatever reason, says so (HELLO,
// again each kHelloMs until answered) and the host gives it the whole world as it stands, in order
// on the reliable stream: every placed moby dead (DEAD), every spawned one (SPAWN), SYNCED; WORLD
// goes to it from then on. A joiner's first load is no different, so a late joiner gets the same.
// What is dead for the party is the host's party_dead_, which outlives a respawn in the host's own
// game: there the mobys it kept are deleted again at once, and the members told (RESET) to drop
// what its game no longer has. One player's death puts nothing back for the others.
//
// WORLD is state and its datagrams are lost, so the host keeps count of what each member has. Each
// datagram has a sequence of that member's, and each pose the member sends says which of the last
// 33 it heard (play.hpp). The host keeps what each datagram carried: a moby is due until the newest
// word sent of it is known to have come and still says what it is. A word on its way holds the moby
// back until it is delivered or lost (two newer ones heard and not it, or twice the round trip gone
// by), when the moby is due again, at once if it stands. So a change that was delivered costs one
// entry and one that was lost goes again a round trip later, however far off the moby is: nothing
// repeats blindly and nothing waits for a refresh. What cannot be known (no pose coming back) comes
// down to a send each time-out. A moby that stands for kWorldKeepMs goes once more, for whatever a
// member's game did to it that the host cannot see. Only what a member took counts as heard; a
// snapshot refused by the session's bucket counts as not sent. Entries older than one already taken
// are dropped, per moby, so a late datagram brings nothing back.
//
// What goes first, when more is due than a datagram holds: a priority accumulator per member and
// moby. Each snapshot adds the moby's weight for that member (world_weight: distance first, then
// what can hurt the player, what it looks at, what it hit a moment ago, and what flies at it), a
// moby goes once its priority reaches 1, the highest first, and goes back to 0 when it does. The
// weight's floor is what keeps a far moby from starving: it may wait, but it rises until it is
// taken. It also sets how often a moby goes at all: a close one each snapshot, a far one each
// kWorldFloorMs, so the far part of a level costs a quarter of what it did. A moby that stands and
// was not delivered, or that hid or showed, goes at the next snapshot.

#ifndef MULTIPLAYER_WORLD_H
#define MULTIPLAYER_WORLD_H

#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "coop.hpp"
#include "despawn.hpp"
#include "play.hpp"
#include "protocol.hpp"
#include "session.hpp"
#include "trace.hpp"

namespace mp {

// The kinds of the world's DATA messages, numbered as `kind` in kinds.hpp has them;
// the first byte of each message.
enum class WorldKind : std::uint8_t {
    kWorld = kind::kWorld,
    kKilled = kind::kKilled,
    kSpawn = kind::kSpawn,
    kDespawn = kind::kDespawn,
    kHit = kind::kHit,
    kDamage = kind::kDamage,
    kBolts = kind::kBolts,
    kDead = kind::kDead,
    kBroke = kind::kBroke,
    kClaim = kind::kClaim,
    kTaken = kind::kTaken,
    kHello = kind::kHello,
    kReset = kind::kReset,
    kSynced = kind::kSynced,
    kRevive = kind::kRevive,
    kRestore = kind::kRestore,
    kHold = kind::kHold,
    kRelease = kind::kRelease,
    kCrank = kind::kCrank,
    kSolved = kind::kSolved
};

// What every member keeps of the host's world, for one of them to carry on from (migrate.hpp):
// small state only, never a moby's place. One spawned moby: its net id, class and where it was
// made.
struct LedgerMoby {
    std::uint16_t net = 0;          // Its net id.
    int oclass = 0;                 // Its class.
    float position[3] = {0, 0, 0};  // Where it was made.
    float yaw = 0;                  // Its heading when it was made.
};

// The part of the host's world every member keeps. It holds the level, the revive rule, the next
// net id, what is dead for the party and the spawned mobys. World::ledger fills it and
// World::take_over reads it.
//
// A plain value; copied freely.
struct LedgerWorld {
    int level = -1;                   // The level it is of; -1 for none.
    bool revive = false;              // The host's revive rule.
    std::uint16_t next_net = 1;       // The next net id the host would give.
    std::set<int> dead;               // Keys of the placed mobys dead for the party.
    std::set<int> dug;                // Keys of the piles of buried bolts dug.
    std::set<int> spared;             // Keys of the placed mobys a death brought back.
    std::vector<LedgerMoby> spawned;  // The spawned mobys the host shares.
};

// The gate's moments (the SDK's OPENRAC_MOBY_BEFORE and _AFTER).
constexpr int kMobyBefore = 0;
constexpr int kMobyAfter = 1;

// A spawned moby's id on the wire: 0x8000 | its net id.
constexpr std::uint16_t kSpawnedId = 0x8000;
// The id that names no moby.
constexpr std::uint16_t kNoId = 0xFFFF;
// WORLD's entries a datagram (each 25 bytes), how often it goes to a member (at the least: the
// host's state budget of kWorldBudget a second is shared by the members; of the session's 52 a
// second POSES take 20, and while the party fires SHOTX takes up to 10, 8 of them from here), how
// long a moby that stands and was delivered waits before it goes once more, and how often a member
// says HELLO.
constexpr std::size_t kWorldEntries = 46;
constexpr std::size_t kWorldEntryBytes = 25;
constexpr std::uint64_t kWorldMs = 66;
constexpr std::uint64_t kWorldBudget = 30;
constexpr std::uint64_t kWorldFiringBudget = 22;
constexpr std::uint64_t kWorldKeepMs = 8000;
constexpr std::uint64_t kHelloMs = 1000;
// WORLD's delivery: the datagrams kept per member (what a pose's word can cover), how many newer
// ones heard make a datagram lost (at one, each reordered datagram would go twice), and the
// time-out's bounds around twice the round trip, first taken to be kWorldStartRttMs.
constexpr std::size_t kWorldWindow = 33;
constexpr int kWorldLostAfter = 2;
constexpr std::uint64_t kWorldMinWaitMs = 300;
constexpr std::uint64_t kWorldMaxWaitMs = 2000;
constexpr double kWorldStartRttMs = 400.0;
// WORLD's priority (world_weight): a moby of weight 1 is due each kWorldBaseMs, the least weight
// makes that kWorldFloorMs, weight 1 reaches this far from the player and then falls as the square
// of the distance, and how long a hit keeps its moby up.
constexpr float kWorldBaseMs = 66.0f;
constexpr float kWorldFloorMs = 250.0f;
constexpr float kWorldClose = 30.0f;
constexpr std::uint64_t kWorldHitMs = 2000;
// How often a member's verbose log says how the host's mobys are shown.
constexpr std::uint64_t kWorldPoseTraceMs = 1000;
// The bolt update's state while the bolt hovers where it landed (bolt_update's 3).
constexpr std::uint32_t kBoltHovering = 3;
// Its state while it flies to the Ratchet who takes it (bolt_update's 4), and how near that
// Ratchet stands in for its update while it has not set off (well within the hero's reach, which
// bolt_update's hover checks). How long a bolt taken by another player may fly before it is
// deleted.
constexpr std::uint32_t kBoltFlying = 4;
constexpr float kBoltReach = 0.5f;
constexpr std::uint64_t kFlightMs = 2000;
// How long a crate replaying another game's break may take to break before it is deleted.
constexpr std::uint64_t kReplayMs = 3000;
// How far a moby may move between two snapshots before its buffer starts again (a respawn).
constexpr float kWorldSnap = 12.0f;
// An enemy leaves its target only for a player nearer by this much (the distances' ratio), and not
// at all this soon after its state changed or it hit that player: an attack runs to its end.
constexpr float kTargetBand = 0.8f;
constexpr std::uint64_t kAttackStickMs = 1000;
// What a HIT or DAMAGE may say. The weapons' and enemies' own are far below (1 to 3 in a play of
// every weapon) and a difficulty mod scales them: this is against a message that makes no sense,
// not a judge of play. A guided shot flies far, so the reach is most of a level. A hit's position
// and velocity say nothing of where it was (hundreds of units off, in every hit seen), so no check
// reads them but that they are numbers.
constexpr float kMostHitDamage = 10000.0f;
constexpr float kHitReach = 400.0f;

// Returns whether a HIT or DAMAGE carries numbers that can be real: a finite damage from 0 to
// kMostHitDamage and finite position and velocity.
inline bool hit_makes_sense(const Hit& h) {
    const auto number = [](const float (&v)[3]) {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
    };
    return std::isfinite(h.damage) && h.damage >= 0.0f && h.damage <= kMostHitDamage
           && number(h.position) && number(h.velocity);
}

// A grab (world_hold.cpp): how often the host says where the player is held, how long he has to
// show he is before the host gives it up, how long a held player goes with no word before his game
// lets him go, how long a fatal grab may wait for him to come back, and how soon after a word that
// a player died (a kill volume under a stand-in) another may go.
constexpr std::uint64_t kHoldSendMs = 66;
constexpr std::uint64_t kHoldAckMs = 2000;
constexpr std::uint64_t kHoldLeaseMs = 1500;
constexpr std::uint64_t kFatalHoldMs = 8000;
constexpr std::uint64_t kKillAgainMs = 3000;
// HOLD's and RELEASE's bytes: kind, holder, flags, animation, place, yaw; kind, holder, place, yaw.
constexpr std::size_t kHoldBytes = 21;
constexpr std::size_t kReleaseBytes = 19;
// The crate update's states: broken, and hidden until it comes back.
constexpr std::uint32_t kCrateBroken = 3;
constexpr std::uint32_t kCrateWaiting = 6;
// How many bolts a host's death keeps, and how lately a member must have died for a wipe.
constexpr std::size_t kKeptBolts = 64;
constexpr std::uint64_t kWipeMs = 5000;
// A wipe's member is put by the host within this long of its respawn.
constexpr std::uint64_t kWipePlaceMs = 15000;
// The revive rule: how near a living player stands, for how long, the longest a player stays down,
// and how long past that a member waits for the host's word.
constexpr float kReviveReach = 2.5f;
constexpr std::uint64_t kReviveMs = 1500;
constexpr std::uint64_t kDownedMs = 30000;
constexpr std::uint64_t kDownedGraceMs = 5000;
// A dig in a member's game: how often it asks, how long after the word it may take.
constexpr std::uint64_t kDigAskMs = 500;
constexpr std::uint64_t kDigMs = 2000;

// How each class of the level's mobys is shared (WORLD.md's class inventory, from the catalogue):
//
// crates (500 bolt, 501 nanotech, 502 metal, 505 oom-oom box, 511 ammo crate): every game runs its
//   own (one breaks under its game's own hero), and a crate broken in one game breaks in all (BROKE
//   to the host, KILLED from it): the others post it a wrench's hit, so it breaks there with its
//   debris and sound. Its drop is the host's game's only (a member's is left out), its bolts
//   shared as the host's enemies' are (above).
// pickups (placed bolts, gold bolts, ammo, ammo and health crates of the ship levels, nanotech):
//   every game runs its own, so every player can collect one; the first collected is gone in every
//   game (removed, without its effect or a gold bolt's scene). A placed bolt is a claim as a
//   dropped one is (above); the others a member takes are its own and gone from the host's (BROKE).
// interactables (vendors, the ship and its pads, people, infobots, help desks and triggers, the
//   respawn point, gold-weapon cases, story pickups, the hero's own equipment), and what works on
//   the player standing in it (1378 updraft_vent, 1039 respawn_volume, 22 hero_relocation_trigger,
//   605 buried_bolts for the metal detector, 613 water_current, 610 wind_control, 679 grindrail):
//   each game's own, for its own player; nothing is shared. Host-driven, those would give a member
//   nothing and, with a member standing in for the host's hero, work on the host's hero instead: a
//   member in a 1039 kill volume would respawn the host.
// everything else the level placed with an update of its own: the host's (members drive it).

// Returns whether `oclass` is one of `classes`.
inline bool any_of_class(int oclass, std::initializer_list<int> classes) {
    for (const int c : classes) {
        if (c == oclass) {
            return true;
        }
    }

    return false;
}

// --- WP-DEATH: class lists ---
// Only WP-DEATH edits this block: crates and pickups the death work changes, in the shapes below.
// Read from the update on both discs, placed counts measured on both:
//   280 bolt_crank, 615 tresspasser_pad: take the hero, the pad and the camera: each game's own.
//     What they open stays the host's: a crank's turn goes to the other games (CRANK,
//     world_crank.cpp); a trespasser's, so far, only moves the host's world.
//   713 transport_pod (Aridia): its rider on it (Hero.ground_moby), it walks him in, takes the camera
//     (jet_mount), puts him in its ride (0x72) and carries him along its path, on rails it makes
//     itself (1057, 1058, never shared): each game's own, so each player rides their own. The
//     host's, under a member's stand-in, took the host's camera and walked the host's hero to it.
//   1005, 1016 gadget_pickup (trespasser, hydrodisplacer): give the gadget and play a scene: each
//     player gets their own, as a story pickup.
//   208 swingshot, 454 ryno, 1251 hydrodisplacer: the held item's moby, never placed on either disc
//     (spawned, and no creature, so nobody shares them): no entry.
//   1451, 1899 giant_clank_pad: boards Giant Clank. Stay the host's: a member's game has no vehicle
//     running to board (its update is the host's).
// Class 152 (spawned_bolt_class) is neither placed nor spawned by any code on either disc.

// Returns whether `oclass` is a crate the death work adds to the crate classes; none is.
inline bool death_crate_class(int /*oclass*/) {
    return false;
}

// Returns whether `oclass` is a pickup the death work adds to the pickup classes; none is.
inline bool death_pickup_class(int /*oclass*/) {
    return false;
}

// Returns whether `oclass` is one of the death work's interactables (the list above), each game's
// own.
inline bool death_interactable_class(int oclass) {
    return any_of_class(oclass, {280, 615, 713, 1005, 1016});
}

// A pickup whose update adds to the bolts itself (bolt_pickup_update): shared when spawned, and
// under a member's stand-in its bolts are that member's (the gate).
inline bool spawned_bolt_class(int oclass) {
    return oclass == 152;
}

// --- end WP-DEATH ---

// --- WP-TETHER: class lists ---
// Only WP-TETHER edits this block: classes the tether work adds, in the shapes below.
// Every moby update that writes the hero, on both discs (seen in game code). Enemies that grab:
//   35 sharkigator (Rilgar): rises under a hero in the water, takes him and Hero_OnKilled. It has
//     no health and hits nobody, and only ever looks at the hero of the game it runs in: each
//     game's own, as water that kills. Host-driven it would leave a member swimming for ever.
//   1059 sharkigator (Umbris): leaps at him, health 0 and state 0x3D, carries him: the fatal grab.
//   1106 snagglebeast: state 0x78 and pulls him along its rope in its state 8: the hold.
// Those two can be fought, so they stay the host's (grab_class).

// Returns whether `oclass` is a crate the tether work adds to the crate classes; none is.
inline bool tether_crate_class(int /*oclass*/) {
    return false;
}

// Returns whether `oclass` is a pickup the tether work adds to the pickup classes; none is.
inline bool tether_pickup_class(int /*oclass*/) {
    return false;
}

// Returns whether `oclass` is a hero-writing moby that stays each game's own (the sharkigator in
// water).
inline bool tether_interactable_class(int oclass) {
    return oclass == 35;
}

// How far from where the host made it this game's own copy of a spawned moby may stand.
inline constexpr float kOwnCopyReach = 30.0f;

// update_moby_spatial_trigger: wakes groups of mobys by who is in its zone.
inline constexpr int kSpatialTriggerClass = 258;

// A grab: the class, the states of the moby in which it goes for its target (no other player can
// take it away, however long they last), the hero's state it puts its victim in, his animation
// (below 0: that state's own) and what it does to him (kGrab*).
struct GrabClass {
    int oclass;
    std::uint32_t lunge_first;
    std::uint32_t lunge_last;
    std::int32_t hero_state;
    int animation;
    std::uint32_t flags;
};

// Returns the grab entry of `oclass`, or null when the class does not grab.
inline const GrabClass* grab_class(int oclass) {
    static constexpr GrabClass kGrabs[] = {
        {1059, 5, 5, 0x3D, -1, kGrabFatal},
        {1106, 8, 8, 0x78, 0xB, kGrabSpin},
    };

    for (const GrabClass& grab : kGrabs) {
        if (grab.oclass == oclass) {
            return &grab;
        }
    }

    return nullptr;
}

// Enemies that keep the hero's moby in their own memory from one tick to the next (a hit's answer:
// horny toad's +0x1C0, sand shark's +0x210, and so on): they act on the one they kept, so the aim
// stays with him until he is gone. Read on both discs.
//   580 sand_shark, 612 constructorbot, 749 horny_toad, 827 frog, 1199, 1231 psytcopus,
//   1440 veldin_robot_enemy, 1906 gadgebot.
inline bool keeps_hero_class(int oclass) {
    return any_of_class(oclass, {580, 612, 749, 827, 1199, 1231, 1440, 1906});
}

// --- end WP-TETHER ---

// Returns whether `oclass` is a crate: every game runs its own.
inline bool crate_class(int oclass) {
    return any_of_class(oclass, {500, 501, 502, 505, 511}) || death_crate_class(oclass)
           || tether_crate_class(oclass);
}

// Returns whether `oclass` is a placed pickup: every game runs its own.
inline bool pickup_class(int oclass) {
    return any_of_class(oclass, {13,  14,   15,   16,   1134, 204, 213, 214,  222,  223, 225,
                                 226, 1006, 1438, 1447, 1449, 224, 228, 1218, 1220, 806})
           || death_pickup_class(oclass) || tether_pickup_class(oclass);
}

// Pickups an enemy of the host's drops that every game gets its own of (ammo, health).
inline bool loot_class(int oclass) {
    return pickup_class(oclass) && oclass > 16 && oclass != 1134;
}

// Returns whether `oclass` is an interactable, or works on the player standing in it: each game's
// own.
inline bool interactable_class(int oclass) {
    return any_of_class(oclass, {11,   298,  644,  1432, 1326, 925,  530,  666,  712,  816,  1012,
                                 38,   1474, 998,  424,  557,  1109, 1448, 1766, 484,  1120, 318,
                                 1135, 1190, 750,  774,  1283, 890,  909,  1377, 1455, 328,  90,
                                 114,  1105, 805,  1324, 1341, 1342, 1348, 1561, 558,  304,  23,
                                 18,   1354, 1038, 1040, 1297, 1559, 1388, 585,  607,  618,  849,
                                 1289, 1290, 229,  1143, 71,   74,   121,  153,  163,  172,  203,
                                 270,  457,  1378, 1039, 22,   605,  613,  610,  679})
           || (oclass >= 1456 && oclass <= 1465) || death_interactable_class(oclass)
           || tether_interactable_class(oclass);
}

// The host's mobys that only move when the hero stands on them (Hero.ground_moby == itself, on the
// ground), and do nothing else to him: a member standing on one is its rider for its update
// (world_gate.cpp). Read from the update (rac1-decomp), each checked to write neither the hero's
// state nor the camera:
//   651 elevator (Aridia, ElevatorUpdate), 792 liftcar_platform (Aridia, liftcar_platform_update),
//   685 elevator (Oltanis, elevator_685_update), 1416 button (Oltanis, StepOnSwitchUpdate),
//   844 drain_cover (Rilgar, update_drain_cover_tilt), 886 timed_activation_pads
//   (timed_activation_pads_update), 1826 elevator (Kalebo III, ElevatorPlatformUpdate).
// Not the ones that take their rider (a transport pod, a turret, a shuttle, a lift with its own
// camera: jet_mount, hero_set_state, request_hero_target_pose): under a stand-in those took the
// host's camera and walked the host's hero.
inline bool rider_class(int oclass) {
    return any_of_class(oclass, {651, 685, 792, 844, 886, 1416, 1826});
}

// What follows a bolt crank by changing its own class: Eudora's bridge (eudora_bridge_update, in
// rac1-decomp's big_axebot.c) is placed as 432, makes itself 1052 (folded) on its first update and
// 432 again once its crank is fully turned, its model and collision with it. A copy driven from the
// host never ran that first update, or did and missed the second, so it kept the other class from
// the host's, and the host's animation drew nothing of it: the bridge was invisible (and came back
// or went with a death's reload). Each game runs its own: it follows that game's crank, which CRANK
// keeps turned as in the others (world_crank.cpp).
inline bool crank_follower_class(int oclass) {
    return oclass == 432 || oclass == 1052;
}

// The level's look, drawn by a callback its update registers each frame (AddDrawCallback; the
// list is emptied every frame): a copy driven from the host runs no update, so a member saw none of
// it. Read from the updates (rac1-decomp), each checked to draw and animate only (no hit, damage,
// kill, spawn, collision, camera or hero state; some read the hero's position, for ripples or
// tiling, which is right of each game's own hero):
//   Novalis: 678, 761, 1225 scroll layers, 751 pool tiles, 1848 environment-mapped meshes;
//   760, 809 smoke and fire (Veldin, Novalis, Gemlik); Aridia: 854 ocean; 1060 red orb;
//   994 an ambient sound stream (Kerwan); 832 the Visibomb's outside-the-zone overlay (each
//   player's own); Rilgar: 879 ocean; Batalia: 327 water splash, 600, 671, 1649 mesh effects;
//   Umbris: 1018 ocean; Pokitaru: 1111 ocean (also Gaspar), 1158 water tiles, 1903, 1919 layered
//   effects; Hoven: 19 water tiles, 1901 texture layers; Gemlik: 1263, 1393 pool tiles;
//   Quartu, Kalebo III, the Fleet: ripple strips, draw-only mobys, 1947 reflection, 1772 backdrop.
// Not those with a part in the game (Rilgar's flood water 831, Umbris' water plates, electric water
// 655, the background ships a skill point counts, Aridia's elevator 651, whose rings are drawn so):
// they stay the host's.
inline bool look_class(int oclass) {
    return any_of_class(
        oclass, {678,  761,  1225, 751,  1848, 760,  809,  854,  1060, 994,  832,  879,  327,
                 600,  671,  1649, 1018, 1111, 1158, 1903, 1919, 19,   1901, 1263, 1393, 1405,
                 1406, 1407, 1408, 1409, 1426, 1565, 1567, 1907, 1908, 1910, 1911, 1913, 1918,
                 1952, 1947, 1772}
    );
}

// Every game runs its own copy: crates, pickups, interactables, what follows a crank by its class,
// the level's look.
inline bool local_class(int oclass) {
    return crate_class(oclass) || pickup_class(oclass) || interactable_class(oclass)
           || crank_follower_class(oclass) || look_class(oclass);
}

// The bolt classes (bolts, hexnut, starnut, circlenut), spawned and shared.
inline bool bolt_class(int oclass) {
    return oclass >= 13 && oclass <= 16;
}

// What a bolt of the class is worth (collect_bolt's: 1, 5, 20, 50), 0 for another class.
inline int bolt_value(int oclass) {
    // In class order: bolt, hexnut, starnut, circlenut.
    switch (oclass) {
        case 13:
            return 1;
        case 14:
            return 5;
        case 15:
            return 20;
        case 16:
            return 50;
        default:
            return 0;
    }
}

// One moby in WORLD.
struct WorldEntry {
    std::uint16_t id = 0;  // Its id on the wire (kSpawnedId | net for a spawned one).
    Pose pose;             // Where it is and how it is animated.
    bool hidden = false;   // Nothing draws it.
    bool loose = false;    // A bolt that landed in the host's game.
    bool solid = false;    // Its collision is on in the host's game (hits can land on it).
};

// Returns a WORLD message for `level` with the first kWorldEntries of `entries`. `stamp` is the
// host's clock in milliseconds; `sequence` numbers the datagram, and the member's next pose says
// it back.
Bytes encode_world(
    int level,
    std::int64_t stamp,
    const std::vector<WorldEntry>& entries,
    std::uint16_t sequence = 0
);
// Reads a WORLD message into `level`, `stamp`, `out` and, if given, `sequence`; false for another
// kind or a message cut short.
bool decode_world(
    const Bytes& bytes,
    int& level,
    std::int64_t& stamp,
    std::vector<WorldEntry>& out,
    std::uint16_t* sequence = nullptr
);

// What a member was told of a moby: as much of it as tells a change.
struct WorldTold {
    float position[3] = {0, 0, 0};  // Where it was said to be.
    float rotation[3] = {0, 0, 0};  // Its angles.
    std::uint32_t seq = 0;          // Its sequence number.
    std::uint32_t frame = 0;        // Its animation frame.
    bool hidden = false;            // Whether it was said to be hidden.
    bool loose = false;             // Whether it was said to be loose.
};

// What a moby is to one member, for WORLD's priority: how far, and the rest of what Reach's
// relevance reads that the host knows here.
struct WorldSight {
    float distance = 0;     // How far the moby is from the player.
    bool creature = false;  // It can hurt the player.
    bool ahead = false;     // The player faces it.
    bool hit = false;       // The player hit it a moment ago.
    bool flying = false;    // A bolt on its way, before it lands.
    bool hidden = false;    // Nothing draws it.
};

// A moby's weight for a member: 1 is due each kWorldBaseMs.
float world_weight(const WorldSight& sight);

// The shared world of one game: on the host it shares the level's mobys with the members, on a
// member it shows the host's. The file comment says how.
//
// Holds references to the session, the game and the coop, which must outlive it. The game's thread
// calls everything: tick, the messages and the game's gate and hit calls.
class World {
public:
    // Makes the world of one game; `clock` gives milliseconds (the monotonic clock when empty), and
    // the tests pass their own.
    World(Session& session, Game& game, Coop& coop, std::function<std::uint64_t()> clock = {});

    // One of the world's DATA messages (WorldKind first), from `sender`.
    void handle(std::int32_t sender, const Bytes& bytes);

    // Once a game tick, after the Coop's.
    void tick(std::uint64_t now_ms);

    // The game's gate around a moby's update (the SDK's openrac_moby_update_fn): true before skips
    // it. And a hit the game posted: true takes it back.
    bool gate(int slot, int phase);
    bool hit(const Hit& hit);
    // Whether a member's HIT is one to take.
    bool member_hit_ok(std::int32_t sender, const Hit& h) const;

    // The hits taken from members, and the HITs and DAMAGEs refused.
    int hits_taken() const { return hits_taken_; }

    int hits_refused() const { return hits_refused_; }

    // The game records a moby's death (its killed bits, then its bolts dropped): true when its drop
    // is left out (its killed bits kept), as in a member's game in the host's level, whose bolts
    // are all the host's game's.
    bool quiet_drop(int slot);

    // The game collects a bolt (collect_bolt): true when its value is this game's to add. In a
    // member's game in the host's level, a claim to the host instead (false).
    bool collect(int slot);

    // The metal detector is about to dig the pile `key`: true lets it. In a member's game in the
    // host's level, not before the host's word.
    bool metal_detect(int key);

    // The host's revive rule, from its setting; for a member, what the host said.
    void rule_revive(bool on) { revive_rule_ = on; }

    // Returns whether the revive rule is on.
    bool revive_on() const { return revive_rule_; }

    // The party or the level is gone: nothing is kept.
    void reset();

    // A change in who is connected (migrate.hpp). The host: a member's connection dropped, or it
    // came back; its own came back. A member: this game has its slot back.
    void member_away(std::int32_t member);
    void member_back(std::int32_t member);
    void host_back();
    void rejoined();

    // The host: what the ledger is to say of the world.
    LedgerWorld ledger() const;
    // This game hosts now: its copy of the world is matched to the ledger, then the game runs it.
    void take_over(const LedgerWorld& ledger);
    // The host: whether `member` has the world, and so could carry it on.
    bool has_world(std::int32_t member) const;

    // What it does, for the pages and the tests.
    bool hosting() const { return hosting_; }

    // Returns how many mobys this game drives from the host's.
    std::size_t driven() const { return driven_.size(); }

    // The host's progress for a joiner: without the flags of missions done since this game's load
    // that still have a moby here, whose load would otherwise leave those mobys out.
    Bytes save_for_a_joiner();

    // Returns how many of the host's spawned mobys this game has made.
    std::size_t spawned() const { return net_slot_.size(); }

    // Returns how many mobys the last listing held.
    std::size_t mobys() const { return mobys_.size(); }

    // A member: whether the host gave it the world of the level as it stands.
    bool synced() const { return synced_; }

    // The host's level does not agree with this game's (the sim digests): true once, and this game
    // cannot share it.
    bool take_level_differs() {
        const bool out = level_differs_;
        level_differs_ = false;
        return out;
    }

    // Sets where the world's log lines go.
    void on_log(std::function<void(const std::string&)> log) { log_ = std::move(log); }

    // The verbose log (trace.hpp; null or off: none), its despawn lines with it; the game recorded
    // a moby's death.
    void trace(Trace* trace) {
        trace_ = trace;
        despawn_on_ = tracing();
    }

    void note_death(int slot) {
        // The despawn log runs only while the verbose log is on.
        if (despawn_on_) {
            despawn_.note_death(slot);
        }
    }

    // Returns the despawn log.
    const DespawnLog& despawn() const { return despawn_; }

private:
    // A moby as one member has it.
    struct Tracked {
        WorldTold sent;               // The newest word that went, in datagram `sent_seq`.
        std::uint16_t sent_seq = 0;   // The sequence of that datagram.
        bool flying = false;          // True while that word's fate is not known.
        WorldTold known;              // The newest word known to have come, in `known_seq`.
        std::uint16_t known_seq = 0;  // The sequence of that datagram.
        bool delivered = false;       // True once `known` means something.
        std::uint64_t ms = 0;         // When it last went.
        float priority = 0;           // The accumulator: the moby goes at 1.
    };

    // A datagram whose fate is not known: its sequence, when it went, what it said.
    struct Datagram {
        std::uint16_t sequence = 0;                             // Its sequence number.
        std::uint64_t ms = 0;                                   // When it went.
        std::vector<std::pair<std::uint16_t, WorldTold>> told;  // Each moby's id and what it said.
    };

    // What the host keeps of one member's world: its level, its HELLO, its WORLD bookkeeping and
    // the bolts it is owed.
    struct Member {
        // The level it last said it is in; -1 for none.
        int level = -1;
        // True once its HELLO was heard and the world is not given yet.
        bool want = false;
        // The load that HELLO named.
        std::uint32_t load = 0;
        // True once it was given the world: WORLD goes to it.
        bool synced = false;
        // When the last WORLD for it was made.
        std::uint64_t world_ms = 0;
        // The sequence of the last WORLD sent; each datagram is one more.
        std::uint16_t sequence = 0;
        // What it was told of each moby, by id.
        std::map<std::uint16_t, Tracked> tracked;
        // The datagrams whose fate is not known, oldest first.
        std::deque<Datagram> window;
        // The round trip, smoothed, in milliseconds.
        double rtt_ms = kWorldStartRttMs;
        // The mobys it hit, by id, and when.
        std::map<std::uint16_t, std::uint64_t> hit_ms;
        // The bolts it is owed (its stand-in collected them), sent as BOLTS.
        int bolts = 0;
    };

    // A spawned moby the host shares: its net id and class.
    struct Net {
        std::uint16_t id = 0;  // Its net id.
        int oclass = 0;        // Its class.
    };

    // An enemy's target (0 the host, a member's id) and when its state last changed.
    struct Aim {
        std::int32_t player = -1;    // The player it goes for (0 the host); -1 for none.
        std::uint32_t state = 0;     // The moby's state when last seen.
        std::uint64_t state_ms = 0;  // When that state last changed.
    };

    // A grab: of whom, the moby's id on the wire, how, where he is held, since when; whether his
    // pose has shown it, and, a fatal one, that he has died; when he was last told.
    struct Hold {
        std::int32_t player = 0;        // Who is held (0 the host).
        std::uint16_t id = 0;           // The grabbing moby's id.
        std::int32_t hero_state = 0;    // The state his hero is put in.
        int animation = -1;             // His animation; below 0 for the state's own.
        std::uint32_t flags = 0;        // What it does to him (kGrab*).
        float position[3] = {0, 0, 0};  // Where he is held.
        float yaw = 0;                  // His heading there.
        std::uint64_t since = 0;        // When the grab began.
        // When he was last told.
        std::uint64_t told = 0;
        // Whether his pose has shown the state.
        bool shown = false;
        // For a fatal grab, whether he has died.
        bool dead = false;
    };

    // A bolt to make again after the host's death.
    struct KeptBolt {
        int oclass = 0;  // The bolt's class.
        Pose pose;       // Where it lay.
    };

    // A player down under the revive rule: since when, and for how long stood over.
    struct Down {
        std::uint64_t since = 0;  // When he went down.
        std::uint64_t over = 0;   // How long a living player has stood over him, in milliseconds.
        std::uint64_t seen = 0;   // When this was last updated.
    };

    // A grab (world_hold.cpp). Host: the moby's stand-in for `target`, and what its update did; the
    // host's own hero in its grip; whether another moby holds `player`; each hold's end; a hold
    // ended, and every one. Member: the host's word, and no word for too long.
    bool stand_for(const MobyState& moby, std::int32_t target, const Pose& at);
    void after_stand_in(int slot, std::int32_t player);
    void after_update(int slot);
    bool held_elsewhere(std::int32_t player, int slot) const;
    void tick_holds(std::uint64_t now);
    void tell_hold(Hold& hold, std::uint64_t now);
    void release_hold(std::map<int, Hold>::iterator it);
    void release_holds();
    void hold_heard(Reader& r);
    void release_heard(Reader& r);
    void tick_held(std::uint64_t now);

    // New mobys (status.loads, the level): nothing of the last ones stands.
    void follow_load(const GameStatus& status);
    // Host: the tick's work: shares the spawned mobys, tells the members and settles the grabs.
    void tick_host(std::uint64_t now, const GameStatus& status);
    // Member: the tick's work: asks for the world, poses the driven mobys, hides and shows them.
    void tick_member(std::uint64_t now, const GameStatus& status);
    // Host: sends `member` (its bookkeeping `m`, its pose `at`) a WORLD of the mobys that are due.
    void send_world(std::int32_t member, Member& m, std::uint64_t now, const Pose& at);
    // Host: a member's word on the datagrams it heard, and the ones out too long given up.
    void take_ack(Member& m, std::uint16_t newest, std::uint32_t bits, std::uint64_t now);
    void expire_window(Member& m, std::uint64_t now);
    // Member: a WORLD taken: its sequence, for the next pose to say.
    void hear_world(std::uint16_t sequence);
    // Member: a host's bolt landed: its copy runs here from now on.
    void land(std::uint16_t net, int slot);
    // Host: sends `member` the placed mobys dead for the party in `level` (DEAD).
    void send_dead(std::int32_t member, int level);
    // Host: the whole world to one member that said HELLO (DEAD, SPAWNs, SYNCED).
    void give_world(std::int32_t id, Member& m);
    // Host: its level made again: the party's dead deleted here again, the bolts it had made
    // again, the members told.
    void remade();
    // Host: whether every member is dead too, or was a moment ago.
    bool party_wiped() const;
    // Host: a moby brought back to its level, to one player or all.
    void send_restore(std::int32_t target, int key);
    // Who an update runs for: the player `moby` goes for (0 the host), -1 for nobody who can be
    // fought.
    std::int32_t pick_target(int slot, const MobyState& moby, Pose& at);
    // A crate that went to kCrateWaiting broke: told on.
    void tick_crates(std::uint64_t now);
    // The revive rule: the game told, and the host's watch over who is down.
    void tick_death_hold();
    void tick_revive(std::uint64_t now);
    // Host: brings `player` back up: `how` 0 where he lies, 1 to his checkpoint.
    void lift(std::int32_t player, int how);
    // A member's dig: the host's word out of time.
    void tick_digs(std::uint64_t now);
    // Host: a member's claim of a pile of buried bolts.
    void claim_dig(std::int32_t member, int level, int key);
    // Host: the members' breaks heard since the last listing, done here.
    void take_broke();
    // Bolt cranks (world_crank.cpp): this game's hero's turn told to the others, and theirs
    // written into this game's copy.
    void tick_cranks(std::uint64_t now);
    void send_crank(int key, const CrankState& c);
    void take_crank(std::int32_t sender, Reader& r);
    // Trespasser pads (world_crank.cpp): one solved here told to the others, and theirs set done.
    void tick_solved();
    void take_solved(std::int32_t sender, Reader& r);
    // Member: what the host spawned, gone (RESET).
    void drop_spawned();
    // Host: a member's claim of a bolt, by its id (a key, or kSpawnedId | a net id).
    void claim(std::int32_t member, int level, std::uint16_t id);
    // Host: who took a bolt (TAKEN), to every member.
    void send_taken(std::uint16_t id, std::int32_t player);
    // A bolt taken by `player` flies to that player here before it goes (the host's copy of one a
    // member claimed, or a member's copy that runs by itself); false when it cannot (no figure).
    bool fly(int slot, std::uint16_t id, std::int32_t player, std::uint64_t now);
    // A flight's stand-in before its bolt's update; the flights done or out of time.
    void stand_flight(int slot);
    void tick_flights(std::uint64_t now);
    // An eye (Game::eyes) on each bolt flying, so it runs wherever the camera is.
    void add_flight_eyes(std::vector<float>& eyes) const;
    // Writes the log line of what was done since the last one, every kWorldLogMs.
    void log_counts(std::uint64_t now);
    // A crate broken in another game broken here too (a wrench's hit posted to it: its own debris
    // and sound), its drop left out; deleted if it has not broken by the deadline.
    void replay_break(int slot, std::uint64_t now, bool respawning = false);
    // Host: tells `target` of a spawned moby in `level`: its `net` id, class, place and yaw.
    void send_spawn(std::int32_t target, int level, std::uint16_t net, const MobyState& moby);
    // Returns the id of the moby in `slot` on the wire (its key, or kSpawnedId and its net id);
    // kNoId for none.
    std::uint16_t id_of(int slot) const;
    // Returns the slot an id names in this game; -1 for none.
    int slot_of(std::uint16_t id) const;
    // The tick: lists the mobys, finds the deaths and runs the host's or the member's part.
    void tick_world(std::uint64_t now);
    // Gives the despawn log this tick's `listing`, setting its hooks on the first call.
    void tick_despawn(std::uint64_t now, const std::vector<MobyState>& listing);

    // The verbose log (world_trace.cpp): each tick's pause, run, vis, drive and census lines; a
    // line of `what`; a WORLD's ids against the last one's; a moby deleted by the sync.
    // Returns whether the verbose log is on.
    bool tracing() const { return trace_ != nullptr && trace_->on(); }

    void trace_tick(std::uint64_t now);

    void trace_line(const std::string& what, const std::string& text) {
        if (tracing()) {
            trace_->line(what, text);
        }
    }

    void trace_snapshot(
        const std::string& how, std::set<std::uint16_t>& last, const std::set<std::uint16_t>& ids
    );
    // Deletes the moby in `slot` for the sync and logs `why`; true when the game did.
    bool kill(int slot, const std::string& why);
    // Returns a moby's name for the log: its slot, class, key and place.
    std::string moby_name(int slot) const;
    // A hit as one [mp-trace] "hit" line, only with the verbose log on.
    void trace_hit(const char* what, const Hit& h);

    // Tells the despawn log that the sync removed, hid or showed the moby in `slot`: `why`, from
    // `sender`.
    void note(int slot, const std::string& why, std::int32_t sender) {
        // The despawn log runs only while the verbose log is on.
        if (despawn_on_) {
            despawn_.note_sync(slot, why, sender);
        }
    }

    // Writes a line to the log set by on_log, if there is one.
    void log(const std::string& line) const {
        if (log_) {
            log_(line);
        }
    }

    Session& session_;                             // The session of this game; not owned.
    Game& game_;                                   // The game's calls; not owned.
    Coop& coop_;                                   // The co-op state; not owned.
    std::function<std::uint64_t()> clock_;         // Milliseconds; the tests give their own.
    std::function<void(const std::string&)> log_;  // Where on_log lines go.
    bool hosting_ = false;                         // True while this game hosts.
    // The level load the state below is of (this game's), and its level.
    std::uint32_t loads_ = 0;
    int level_ = -1;
    // This tick's mobys by slot, and the placed ones' keys alive.
    std::map<int, MobyState> mobys_;
    std::set<int> alive_keys_;
    // The keys of the placed mobys the game lists dead this tick.
    std::set<int> dead_keys_;
    // True once this load's mobys have been listed.
    bool listed_ = false;
    // Host: every placed moby dead for the party in this level, whatever became of this game's
    // mobys since; whether the level was made again and that is still to be dealt with; loot the
    // level made itself at its load (a crate's own nanotech), not one of the host's to share.
    std::set<int> party_dead_;
    bool remade_ = false;
    // Host: the members' BROKE to act on at the next listing, by key: who said so, and those of
    // crates that come back.
    std::map<int, std::int32_t> broke_;
    std::set<int> broke_back_;
    // Host: the bolts to make again; the placed mobys a death brought back that members lost; the
    // piles of buried bolts dug, by key; when each member last died (it outlives a respawn).
    std::vector<KeptBolt> kept_bolts_;
    std::set<int> spared_;
    std::set<int> dug_;
    std::map<std::int32_t, std::uint64_t> deaths_;
    // Host: the players down under the revive rule.
    std::map<std::int32_t, Down> downs_;
    // Host: when the revive rule last made the host respawn for a full wipe.
    std::uint64_t wipe_ms_ = 0;
    // The enemies' targets by slot, this tick's clock.
    std::map<int, Aim> aims_;
    // The grabs by the moby's slot, an exclusive lock on the player for as long as they last; what
    // this tick's stand-in showed; when each member was last told it died.
    std::map<int, Hold> holds_;
    std::int32_t stood_state_ = 0;
    std::int32_t stood_health_ = 0;
    std::map<std::int32_t, std::uint64_t> kills_;
    // Member: its own hero held, and since when it has heard no word of it.
    bool held_ = false;
    std::uint64_t held_ms_ = 0;
    // This tick's time in milliseconds.
    std::uint64_t tick_ms_ = 0;
    // The revive rule, and whether the game was told to keep a dead hero down. A member: since when
    // its hero is dead.
    bool revive_rule_ = false;
    bool death_held_ = false;
    std::uint64_t dead_ms_ = 0;
    // Each crate's last state, by key, and the replays of crates that come back (no deadline
    // deletes one).
    std::map<int, std::uint32_t> crate_states_;
    std::set<int> soft_replays_;
    // Member: the mobys the host brought back, made here, by key; the piles it may dig, until when;
    // when each was last asked for; until when a wipe's place is to be asked.
    std::map<int, int> restored_;
    std::map<int, std::uint64_t> digs_;
    std::map<int, std::uint64_t> dig_asked_;
    std::uint64_t wipe_until_ = 0;
    // Host: the loot the level made itself at its load, by slot; not the host's to share.
    std::set<int> level_own_;
    // The placed mobys seen dead in this load. One alive again was hatched by another's update, in
    // a slot only the host's game has brought back: shared as what it now is, a spawned one.
    std::set<int> once_dead_keys_;
    // Member: whether the host gave it the world of this load, and when it last asked.
    bool synced_ = false;
    // The host's level does not agree with this game's; take_level_differs reads it.
    bool level_differs_ = false;
    std::uint64_t hello_ms_ = 0;
    // Member: whether this load's placed mobys were taken over.
    bool placed_driven_ = false;
    // Host: the spawned mobys it shares (by slot), the next net id, the members, the stand-in of
    // the update running (its player, 0 none) and the bolts before it.
    std::map<int, Net> shared_;
    std::uint16_t next_net_ = 1;
    std::map<std::int32_t, Member> members_;
    std::int32_t standing_ = 0;
    // The stood-in member stands on the moby updating: the hero's ground moby, swapped for the
    // update (world_gate.cpp), and what it was.
    bool ground_swapped_ = false;
    std::uint32_t ground_was_ = 0;
    int bolts_before_ = 0;
    // Host: the bolts taken (granted to a member, or collected here), by id.
    std::set<std::uint16_t> claimed_;

    // The bolts flying to the player who took them (fly), by slot: who, that player's figure here
    // (-1: this game's Ratchet), its id, until when.
    struct Flight {
        std::int32_t player = 0;  // Who took the bolt.
        int figure = -1;          // His figure here; -1 for this game's Ratchet.
        std::uint16_t id = 0;     // The bolt's id.
        std::uint64_t until = 0;  // When the flight times out.
    };

    std::map<int, Flight> flights_;
    // Member: whether its eyes are on flying bolts (to be cleared once none fly).
    bool flight_eyes_ = false;
    // Member: the crates the host killed (not to be told back), last tick's placed mobys' classes.
    std::set<int> host_killed_;
    // Crates breaking here for another game's break: their slots, until when they may take.
    std::map<int, std::uint64_t> replays_;
    // Member: the host's loot made here as this game's own, by net id.
    std::set<std::uint16_t> loot_;
    // Member: the classes of last tick's placed mobys, by key.
    std::map<int, int> placed_class_;
    // Member: the crates and pickups gone here that the host was told of.
    std::set<int> reported_;
    // Member: the mobys it drives, their poses by id, the host's spawned ones by net id.
    std::set<int> driven_;
    std::map<std::uint16_t, Interpolator> poses_;
    // Member, for the verbose log: where each driven moby was put last tick (to see whether
    // anything else moved it since), how many were, and when the log last said how they are shown.
    std::map<int, std::array<float, 3>> posed_at_;
    int moved_since_ = 0;
    std::uint64_t poses_traced_ms_ = 0;
    // Member: the host's spawned mobys made here, by net id, to their slots.
    std::map<std::uint16_t, int> net_slot_;
    // This game's own spawned copy of what the host says it spawned there, -1 for none.
    int own_copy_of(int oclass, const float position[3]) const;
    // With the host's world here: what is left of this game's own copies of what the host spawned.
    void drop_own_copies();

public:
    // What a pose stands on (Pose.ground_key, world_crank.cpp): this game's hero's, filled in; and
    // another player's figure put on this game's copy of it.
    void ground_relate(Pose& pose);
    void ground_place(Pose& pose);

private:
    // A member: the driven mobys the host said are solid made solid here (world_member.cpp).
    void make_solid();
    // Member: the classes of what the host spawned, to find this game's own copies.
    std::set<int> spawn_classes_;
    // Member: the host's bolts landed there and so run here, by net id.
    std::set<std::uint16_t> loose_;
    // Member: bolts WORLD says landed ahead of their SPAWN on the stream.
    std::set<std::uint16_t> landed_early_;
    // Member: WORLD's delivery: whether any came, the newest sequence, the 32 before it, and the
    // share that never came.
    bool world_heard_ = false;
    std::uint16_t world_newest_ = 0;
    std::uint32_t world_bits_ = 0;
    double world_loss_ = 0.0;
    // Member: whether the host's copy of each is hidden, when the host last sent each, and the
    // newest stamp taken of each (older datagrams leave it alone).
    std::map<std::uint16_t, bool> hidden_;
    // A member: the driven mobys the host said are solid (WorldEntry.solid), by id.
    std::set<std::uint16_t> solid_;
    // Cranks (world_crank.cpp): the keys this game's own hero turns, the ones turned for another
    // player (key: when the last word came), and when the last turn went out.
    std::set<int> crank_turning_;
    std::map<int, std::uint64_t> crank_remote_;
    std::uint64_t crank_sent_ms_ = 0;
    // Trespasser pads, by key: their state at the last tick.
    std::map<int, int> pad_state_;
    std::map<std::uint16_t, std::uint64_t> host_ms_;
    std::map<std::uint16_t, std::int64_t> stamps_;
    bool despawn_on_ = false;  // True while the despawn log is on.
    DespawnLog despawn_;       // The despawn lines.
    Trace* trace_ = nullptr;   // The verbose log; null for none, not owned.

    // What the verbose log last saw: the phase, the level's mode, whether a menu was open and its
    // far mobys listed, the menu updates; each slot's run (in range or not) and flags; the driven;
    // the census's ids; the eyes; the snapshots' ids, sent by member and received.
    struct Traced {
        int phase = -1;
        std::uint32_t loads = 0xFFFFFFFFu;
        int level_mode = -999;
        bool menu = false;
        bool menu_listed = false;
        std::uint32_t menu_ticks = 0;
        std::map<int, bool> in_range;
        std::map<int, MobyState> listed;
        std::set<int> driven;
        std::set<std::string> census;
        std::uint64_t census_ms = 0;
        std::uint64_t run_ms = 0;
        std::size_t eyes = 0;
        std::uint64_t eyes_ms = 0;
        std::map<std::int32_t, std::set<std::uint16_t>> sent;
        std::set<std::uint16_t> received;
    } traced_;

    // What it did since the last line in the log (every kWorldLogMs when something happened).
    struct Counts {
        int snapshots = 0, hits = 0, kills = 0, spawns = 0, despawns = 0, damage = 0, bolts = 0;
        int holds = 0, releases = 0;
    } counts_;

    // When counts_ was last written to the log.
    std::uint64_t counts_ms_ = 0;
    // For the whole session: counts_ starts again at each line it logs.
    int hits_taken_ = 0;
    int hits_refused_ = 0;
};

// How often the world says in the log what it did.
constexpr std::uint64_t kWorldLogMs = 5000;

}  // namespace mp

#endif  // MULTIPLAYER_WORLD_H
