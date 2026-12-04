// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shared world (world.hpp): bolt cranks. A crank is each game's own (its update takes that
// game's hero, pad and camera), but what it opens (a door, a bridge, a platform) is the host's, and
// reads how far the crank is turned straight from the crank. So a member's turn opened nothing.
//
// CRANK: the game whose own hero turns a crank (its state 3) says its state, how far it is turned
// and its heading to every other game, ten times a second and once when the turn ends. The others
// drive their copy of that crank (its update, which would let it go with no hero of theirs on it,
// does not run) and write those into it, so what it opens moves in the host's game and so in every
// game. When the turn ends the copy is let go: fully turned, it finishes as a turned crank does
// (lowered, then done); not, it eases back as a crank let go does.

#include <algorithm>
#include <cmath>
#include <string>

#include "world.hpp"
#include "world_util.hpp"

namespace mp {

using namespace wire;

namespace {

// rac1-decomp's bolt_crank_update: the class, the state while a hero turns it, the state that
// lowers a fully turned one (then done), and the state that waits for a hero.
constexpr int kCrankClass = 280;
constexpr std::uint8_t kCrankTurning = 3;
constexpr std::uint8_t kCrankLowering = 4;
constexpr std::uint8_t kCrankWaiting = 1;

// How often a turn goes out, and how long a copy waits for the next word before it is let go.
constexpr std::uint64_t kCrankSendMs = 100;
constexpr std::uint64_t kCrankLostMs = 1500;

}  // namespace

void World::send_crank(int key, const CrankState& c) {
    Writer w;
    w.u8(static_cast<std::uint8_t>(WorldKind::kCrank))
        .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level_)));
    u16(w, static_cast<std::uint16_t>(key));
    w.u8(c.state);
    f32(w, c.progress);
    f32(w, c.yaw);
    session_.send_data(kBroadcast, w.bytes());
}

void World::tick_cranks(std::uint64_t now) {
    // Only in the party's level: the host's game, or a member's once it has the host's world.
    if (!coop_.playing() || (!hosting_ && (!synced_ || level_ != coop_.host_level()))) {
        return;
    }

    const bool send = now - crank_sent_ms_ >= kCrankSendMs;

    for (const auto& [slot, moby] : mobys_) {
        // Only the level's own cranks, which every game has under the same key.
        if (moby.oclass != kCrankClass || moby.key < 0) {
            continue;
        }

        const auto remote = crank_remote_.find(moby.key);

        // Another player's turn: let go once the words stop (that player left, or the last word
        // was lost); its copy eases back as a crank let go does.
        if (remote != crank_remote_.end()) {
            if (now - remote->second >= kCrankLostMs) {
                CrankState c;

                // As it stands, waiting again.
                if (game_.crank_read(slot, moby.oclass, c)) {
                    c.state = kCrankWaiting;
                    game_.crank_write(slot, moby.oclass, c);
                }

                game_.moby_drive(slot, false);
                crank_remote_.erase(remote);
                trace_line("msg", "CRANK key " + std::to_string(moby.key) + " let go (no word)");
            }

            continue;
        }

        CrankState c;

        // A crank this game cannot read (a disc with no moby table) is left as it was.
        if (!game_.crank_read(slot, moby.oclass, c)) {
            continue;
        }

        const bool turning = c.state == kCrankTurning;
        const auto was = crank_turning_.find(moby.key);
        const bool was_turning = was != crank_turning_.end();

        // This game's hero turns it: the others hear how far, ten times a second.
        if (turning && (send || !was_turning)) {
            send_crank(moby.key, c);
            crank_turning_.insert(moby.key);

            // The first word of a turn is logged; the rest would be ten a second.
            if (!was_turning) {
                trace_line("msg", "sent CRANK key " + std::to_string(moby.key) + " turning");
            }
        } else if (!turning && was_turning) {
            // The turn ended (let go, or fully turned): the last word, so the others let go too.
            send_crank(moby.key, c);
            crank_turning_.erase(was);
            trace_line(
                "msg",
                "sent CRANK key " + std::to_string(moby.key) + " ended state "
                    + std::to_string(c.state) + " turned " + std::to_string(c.progress)
            );
        }
    }

    // What left the level left the books.
    for (auto it = crank_turning_.begin(); it != crank_turning_.end();) {
        it = alive_keys_.count(*it) == 0 ? crank_turning_.erase(it) : std::next(it);
    }

    if (send) {
        crank_sent_ms_ = now;
    }
}

namespace {

// rac1-decomp's tresspasser_pad_update: the class, the state that waits for a hero, the one of the
// puzzle's last move (the gate opening) and the one once solved. The trespasser's doors
// (tresspasser_door1_update, tresspasser_door2_update) open when their pad is in state 4.
constexpr int kTrespasserClass = 615;
constexpr int kPadWaiting = 1;
constexpr int kPadOpening = 3;
constexpr std::uint8_t kPadSolved = 4;

}  // namespace

void World::tick_solved() {
    // As the cranks: the party's level, the host's game or a member's with the host's world.
    if (!coop_.playing() || (!hosting_ && (!synced_ || level_ != coop_.host_level()))) {
        return;
    }

    for (const auto& [slot, moby] : mobys_) {
        if (moby.oclass != kTrespasserClass || moby.key < 0) {
            continue;
        }

        const int state = game_.moby_state(slot, moby.oclass);
        const auto was = pad_state_.find(moby.key);

        // This game's hero solved it (its last move done, now solved): the others hear it.
        if (was != pad_state_.end() && was->second == kPadOpening && state == kPadSolved) {
            Writer w;
            w.u8(static_cast<std::uint8_t>(WorldKind::kSolved))
                .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level_)));
            u16(w, static_cast<std::uint16_t>(moby.key));
            session_.send_data(kBroadcast, w.bytes());
            trace_line("msg", "sent SOLVED key " + std::to_string(moby.key));
        }

        pad_state_[moby.key] = state;
    }
}

void World::take_solved(std::int32_t sender, Reader& r) {
    const int level = static_cast<std::int8_t>(r.u8());
    const int key = u16(r);

    if (!r.ok() || level != level_) {
        return;
    }

    const int slot = game_.moby_slot(key);
    const auto moby = mobys_.find(slot);

    // Not a trespasser here.
    if (moby == mobys_.end() || moby->second.oclass != kTrespasserClass) {
        return;
    }

    // Only one waiting for a hero is set done: one this game's hero is at (its puzzle view up,
    // the camera his) ends as he ends it, and one done is done.
    if (game_.moby_state(slot, moby->second.oclass) == kPadWaiting
        && game_.moby_set_state(slot, moby->second.oclass, kPadSolved)) {
        pad_state_[key] = kPadSolved;
        trace_line(
            "msg", "received SOLVED from " + std::to_string(sender) + " key " + std::to_string(key)
                       + ": done here"
        );
    }
}

void World::take_crank(std::int32_t sender, Reader& r) {
    const int level = static_cast<std::int8_t>(r.u8());
    const int key = u16(r);
    CrankState heard;
    heard.state = r.u8();
    heard.progress = f32(r);
    heard.yaw = f32(r);

    // Only for this game's level and a crank it has; a word that does not read is no word.
    if (!r.ok() || level != level_) {
        return;
    }

    const int slot = game_.moby_slot(key);
    const auto moby = mobys_.find(slot);

    // Not a crank here (another level's slot, or gone).
    if (moby == mobys_.end() || moby->second.oclass != kCrankClass) {
        return;
    }

    const bool ours = crank_remote_.count(key) != 0;

    // This game's own hero holds it: his turn stands, and the other's word is passed over.
    if (!ours && crank_turning_.count(key) != 0) {
        return;
    }

    // Nor if he took it this very frame, before this game's books heard of it: a crank not driven
    // is only turning with this game's hero on it, and driving it then would stop the update that
    // lets him go (he would be stuck turning it).
    if (!ours) {
        CrankState mine;

        if (game_.crank_read(slot, moby->second.oclass, mine) && mine.state == kCrankTurning) {
            return;
        }
    }

    heard.progress = std::fmin(std::fmax(heard.progress, 0.0f), 1.0f);

    // Turning there: driven here (its update would let it go, with no hero of this game's on it),
    // and turned as far as that player has.
    if (heard.state == kCrankTurning) {
        // Driven from the first word of the turn.
        if (!ours) {
            game_.moby_drive(slot, true);
            trace_line(
                "msg", "received CRANK from " + std::to_string(sender) + " key "
                           + std::to_string(key) + " turning: driven here"
            );
        }

        game_.crank_write(slot, moby->second.oclass, heard);
        crank_remote_[key] = clock_();
        return;
    }

    // The turn ended there. A copy this game was turning for that player is let go: fully turned,
    // it is lowered and done as a turned crank is; not, it waits and eases back.
    if (ours) {
        heard.state = heard.progress >= 1.0f ? kCrankLowering : kCrankWaiting;
        game_.crank_write(slot, moby->second.oclass, heard);
        game_.moby_drive(slot, false);
        crank_remote_.erase(key);
        trace_line(
            "msg", "received CRANK from " + std::to_string(sender) + " key " + std::to_string(key)
                       + " ended turned " + std::to_string(heard.progress) + ": let go"
        );
    }
}

namespace {

// How far a figure put on its platform may stand from where its own coordinates put it: further,
// the platform is not the one it stood on there (a key this game's level has elsewhere).
constexpr float kGroundReach = 8.0f;

}  // namespace

void World::ground_relate(Pose& pose) {
    // In the air, or standing on the level's own ground: nothing to say.
    if ((pose.flags & kPoseAirborne) != 0) {
        return;
    }

    const int slot = game_.hero_ground_slot();
    const auto moby = mobys_.find(slot);

    // Only a moby the level placed (the same key in every game), and the host's world's: a crate
    // or a pickup is each game's own and stands still.
    if (moby == mobys_.end() || moby->second.key < 0 || moby->second.oclass == 0
        || local_class(moby->second.oclass)) {
        return;
    }

    float at[3];
    float yaw = 0;

    // Where it is now, as this frame's hero is.
    if (!game_.moby_place(slot, moby->second.oclass, at, yaw)) {
        return;
    }

    // The hero's place in the moby's frame: the step from it, turned back by its heading.
    const float dx = pose.position[0] - at[0];
    const float dy = pose.position[1] - at[1];
    const float c = std::cos(yaw);
    const float s = std::sin(yaw);
    pose.ground_key = moby->second.key;
    pose.ground_at[0] = c * dx + s * dy;
    pose.ground_at[1] = -s * dx + c * dy;
    pose.ground_at[2] = pose.position[2] - at[2];
    pose.ground_yaw = pose.rotation[2] - yaw;
}

void World::ground_place(Pose& pose) {
    // A figure in the air, or on the level's own ground, stands where its coordinates say.
    if (pose.ground_key < 0 || (pose.flags & kPoseAirborne) != 0 || pose.level != level_) {
        return;
    }

    const int slot = game_.moby_slot(pose.ground_key);
    const auto moby = mobys_.find(slot);
    float at[3];
    float yaw = 0;

    // A moby this game does not have (dead here, another level's key) leaves the figure as it is.
    if (moby == mobys_.end() || !game_.moby_place(slot, moby->second.oclass, at, yaw)) {
        return;
    }

    const float c = std::cos(yaw);
    const float s = std::sin(yaw);
    const float placed[3] = {
        at[0] + c * pose.ground_at[0] - s * pose.ground_at[1],
        at[1] + s * pose.ground_at[0] + c * pose.ground_at[1],
        at[2] + pose.ground_at[2],
    };

    // Too far from where its coordinates put it: not the platform it stood on there.
    if (distance2(placed, pose.position) > kGroundReach * kGroundReach) {
        return;
    }

    std::copy(placed, placed + 3, pose.position);
    pose.rotation[2] = yaw + pose.ground_yaw;
}

}  // namespace mp
