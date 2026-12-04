// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Playing together (coop.hpp): the level followed, the barrier and the ship's travel.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "coop.hpp"
#include "coop_util.hpp"

namespace mp {

using namespace coop_util;

void Coop::update_barrier(std::uint64_t now, const GameStatus& status) {
    // The scene's start and end in the log, and whether a skip ended it.
    const bool scene = status.phase == kPhaseScene;

    // A scene's start is logged once, when this game enters it.
    if (scene && !in_scene_) {
        log(std::string("scene started (") + (session_.role().host() ? "host" : "member")
            + (host_scene_ && !session_.role().host() ? ", the host's too" : "") + ")");
    } else if (!scene && in_scene_) {
        log(skip_asked_ ? "scene ended after the party's skip" : "scene ended");
        skip_asked_ = false;
    }

    in_scene_ = scene;
    bool waiting = false;

    // The host waits on its members' scenes; a member on the host's (below).
    if (session_.role().host() && play_ != 0) {
        // The host out of a scene while a member in its level still plays one.
        for (const auto& [id, r] : remotes_) {
            Pose p;
            // A member counts as in a scene while its poses are under 2 seconds old.
            waiting = waiting
                      || (r.scene && r.poses.newest(p) && p.level == status.level
                          && r.poses.silence_ms(static_cast<double>(now)) < 2000.0);
        }

        // Or still to play (or playing) the host's newest scene, as its SCENE_STATE says.
        waiting = waiting || members_in_scene(now, status);
    } else if (play_ != 0 && applied_ == play_ && host_level_ == status.level) {
        // A member out of its scene while the host's goes on, or with the host's scene still to
        // play here (until it played it, or the party skipped it).
        waiting = host_scene_ || scene_pending_;
    }

    // Let go by the players waiting (coop_wait.cpp), until what they waited for is over.
    if (!waiting) {
        barrier_open_ = false;
    }

    waiting = waiting && !barrier_open_;

    // The party on its way to a planet: nobody goes on until everyone is in.
    const bool arrival = arriving_ && play_ != 0 && status.level == travel_dest_;
    waiting = waiting || arrival;

    waiting = waiting && status.phase == kPhasePlaying && !joining_ && barrier_;

    // With nothing to wait for, control comes back and the end of a hold is logged.
    if (!waiting) {
        // (Into a scene of its own meanwhile: nobody is out yet, the hold ends.)
        if (hold_since_ != 0 && status.phase == kPhasePlaying) {
            log("everyone is out of the scene: going on");
        }

        hold_since_ = 0;
        hold_ = false;
    } else {
        // The log says what the player waits for once, when the wait starts.
        if (hold_since_ == 0) {
            hold_since_ = now;
            log(arrival                  ? (session_.role().host()
                                                ? "waiting for " + std::to_string(waiting_for_.size())
                                     + " players to arrive in level " + std::to_string(status.level)
                                                : "waiting for the party to arrive in level "
                                     + std::to_string(status.level))
                : session_.role().host() ? "waiting for the members to leave their scene"
                                         : "waiting for the host's scene to end");
        }

        // The arrival's own limit is kArriveMs (it ends the wait itself).
        const std::uint64_t most = arrival                  ? kArriveMs
                                   : session_.role().host() ? kBarrierMs
                                                            : kHostSceneMs;
        hold_ = now - hold_since_ < most;
    }

    // A party's skip still to act on the scene of this game's it came in (not one started since).
    if (skip_scene_ != 0 && skip_scene_ == scene_instance_ && now < skip_until_
        && status.phase == kPhaseScene && now - skip_ms_ >= kSkipMs) {
        skip_ms_ = now;
        skip_asked_ = true;
        game_.skip();
    }

    tick_wait(now, status);
}

void Coop::tick_host(std::uint64_t now, const GameStatus& status) {
    // The host has no game on yet.
    if (play_ == 0) {
        return;
    }

    // Those who left are forgotten (back, they are told again).
    told_.erase(
        std::remove_if(
            told_.begin(), told_.end(), [&](std::int32_t id) { return !member_of(session_, id); }
        ),
        told_.end()
    );

    // A member who came after the start: the host's game as it is now, once the host plays.
    for (const Member& m : session_.members()) {
        const bool told = std::find(told_.begin(), told_.end(), m.id) != told_.end();

        // A member is given the game once the host is in a level, and only if its mods match.
        if (m.id == session_.id() || told || !in_level(status.phase) || !may_play(m.id)) {
            continue;
        }

        const Bytes live = joiner_save_ ? joiner_save_() : game_.capture();

        // A game that could not be captured is tried again on the next tick.
        if (!live.empty()) {
            log("player " + std::to_string(m.id) + " joins the game in level "
                + std::to_string(status.level));
            send_play(m.id, live, status.level, true);
            told_.push_back(m.id);
        }
    }

    // A load into another level straight from one the host stood in is the host's departure, also
    // when the ship's planet select never reached the mod (its hook point not called: then no
    // member heard of the leave, and each had to fly its own ship). One the hook told is not told
    // twice.
    if (status.phase == kPhaseLoading && host_was_level_ >= 0 && status.level >= 0
        && status.level != host_was_level_ && !(arriving_ && travel_dest_ == status.level)) {
        log("the host's game loads level " + std::to_string(status.level) + " from "
            + std::to_string(host_was_level_) + ": a departure, the party leaves too");
        ship_travel(status.level, host_was_level_);
    }

    if (in_level(status.phase)) {
        host_was_level_ = status.level;
    } else if (status.phase != kPhaseLoading) {
        host_was_level_ = -1;
    }

    tick_arrival(now, status);
    tick_safe(now, status);
    host_played_ = host_played_ || in_level(status.phase);

    // The level played, at each change and once a second.
    const int level = in_level(status.phase) ? status.level : -1;

    const bool scene = status.phase == kPhaseScene;
    host_scene_ = scene;

    // LEVEL goes when what it says changed, and at least once a second.
    if (level != sent_level_ || scene != sent_scene_ || arriving_ != sent_arriving_
        || now - level_ms_ >= kLevelMs) {
        send_level(now, level, scene);
    }

    tick_host_scene(now, status);
}

void Coop::send_level(std::uint64_t now, int level, bool scene) {
    sent_level_ = level;
    sent_scene_ = scene;
    sent_arriving_ = arriving_;
    level_ms_ = now;
    session_.send_data(
        kBroadcast,
        Writer()
            .u8(static_cast<std::uint8_t>(GameKind::kLevel))
            .i32(play_)
            .i32(level)
            .u8(scene ? 1 : 0)
            .u8(static_cast<std::uint8_t>(travel_ >> 8))
            .u8(static_cast<std::uint8_t>(travel_))
            .i32(travel_dest_)
            .u8(arriving_ ? 1 : 0)
            .u8(hold_rule_ && arriving_ && ship_went_ != travel_ ? 1 : 0)
            .bytes()
    );
}

bool Coop::ship_travel(int dest, int here) {
    // Said each time, so a log shows the planet select reached the mod.
    log("the ship's planet select: level " + std::to_string(dest) + " from "
        + std::to_string(here) + (session_.role().host() ? " (host)" : " (member)")
        + (play_ != 0 && applied_ != play_ ? ", not in the host's game" : ""));

    // A landing again where the ship is, or no party's game: as the game does.
    if (dest == here || !session_.in_party() || play_ == 0) {
        return true;
    }

    // A member's ship travel is refused: only the host flies the ship.
    if (!session_.role().host()) {
        // A member outside the host's game flies its own ship, as the game does.
        if (applied_ != play_) {
            return true;
        }

        notice_ = "Only the host can fly";
        refused_until_ = clock_() + kRefusedMs;
        log("the ship's travel to level " + std::to_string(dest)
            + " refused: only the host flies it");
        return false;
    }

    // The host leaves: everyone who plays its game leaves with it, now, and is waited for there.
    const auto now = clock_();
    ++travel_;
    travel_dest_ = dest;
    arriving_ = true;
    depart_ms_ = now;
    depart_loads_ = game_.status().loads;
    waiting_for_.clear();

    // The departure waits for every member whose poses are still coming in.
    for (const auto& [id, r] : remotes_) {
        // A member silent for kGoneMs has left and is not waited for.
        if (member_of(session_, id) && r.poses.silence_ms(static_cast<double>(now)) < kGoneMs) {
            waiting_for_.push_back(id);
        }
    }

    log("leaving for level " + std::to_string(dest) + " by ship (travel " + std::to_string(travel_)
        + "): " + std::to_string(waiting_for_.size()) + " players leave too");
    send_level(now, here, host_scene_);
    return true;
}

std::string Coop::banner(std::uint64_t now) const {
    // The refusal of a ship travel shows for kRefusedMs.
    if (now < refused_until_) {
        return "Only the host can fly";
    }

    // The refusal of a skip shows for kSkipRefusedMs.
    if (now < skip_refused_until_) {
        return "Only the host can skip";
    }

    // Until the host's ship takes this game along, the banner says where it goes.
    if (leave_dest_ >= 0 && now < leave_at_) {
        const std::string planet = game_.level_name(leave_dest_);
        const std::string leaving =
            planet.empty() ? "The host is leaving" : "The host is leaving for " + planet;
        return ship_held_ ? leaving + ": press Start when you are ready" : leaving;
    }

    // A player held by a wait for others sees what it waits for and what Start does.
    if (hold_ && wait_.kind != kWaitNone) {
        const std::string what = arriving_ ? "Waiting for players" : "Waiting for the scene to end";

        // The host's Start goes on at once; a member's is a vote.
        if (session_.role().host()) {
            return what + ": Start goes on";
        }

        return what + ": Start to skip (" + std::to_string(wait_.votes) + "/"
               + std::to_string(wait_.voters) + ")";
    }

    // Held for the arrival before the host's wait word (WAIT_VOTE) has come: only says it waits.
    if (arriving_ && hold_) {
        return "Waiting for players";
    }

    // A joiner waiting to be put beside the host says so.
    if (placing_ == PlaceFor::kJoin) {
        return host_scene_ ? "Waiting for the host's scene to end: Start goes in now"
                           : "Joining...";
    }

    // A member sent to the host (Go to host) says so.
    if (placing_ == PlaceFor::kHost) {
        return "Going to the host";
    }

    // A game still joining says so.
    if (joining_) {
        return "Joining...";
    }

    // A joiner for whom the host had no safe spot is told so for a while.
    if (now < no_spot_until_) {
        return "No safe spot near the host";
    }

    return {};
}

void Coop::tick_arrival(std::uint64_t now, const GameStatus& status) {
    // Without an arrival there is nothing to count.
    if (!arriving_) {
        return;
    }

    // Each member waited for is in once its game plays the new level (its newest pose there).
    waiting_for_.erase(
        std::remove_if(
            waiting_for_.begin(),
            waiting_for_.end(),
            // Called by remove_if once per member waited for; true takes it off the list.
            [&](std::int32_t id) {
                const auto it = remotes_.find(id);
                Pose p;
                // A member is in once its newest pose is in the new level and under 2 seconds old.
                return !member_of(session_, id) || session_.away(id)
                       || (it != remotes_.end() && it->second.poses.newest(p)
                           && p.level == travel_dest_
                           && it->second.poses.silence_ms(static_cast<double>(now)) < 2000.0);
            }
        ),
        waiting_for_.end()
    );

    const bool here =
        in_level(status.phase) && status.level == travel_dest_ && status.loads != depart_loads_;

    // Everyone is in once this game plays the new level after a load and no member is still on its
    // way.
    if (here && waiting_for_.empty()) {
        arriving_ = false;
        log("everyone is in level " + std::to_string(travel_dest_) + ": going on ("
            + std::to_string(now - depart_ms_) + " ms after leaving)");
    } else if (now - depart_ms_ >= kArriveMs) {
        arriving_ = false;
        waiting_for_.clear();
        log("going on in level " + std::to_string(status.level)
            + " without the players still on their way");
    }
}

}  // namespace mp
