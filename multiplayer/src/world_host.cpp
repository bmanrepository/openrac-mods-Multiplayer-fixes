// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shared world (world.hpp): the host's side: the world sent to the members, spawns, deaths and
// the tick.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "effects.hpp"
#include "world.hpp"
#include "world_util.hpp"

namespace mp {

using namespace wire;

void World::send_spawn(std::int32_t target, int level, std::uint16_t net, const MobyState& moby) {
    Writer w;
    w.u8(static_cast<std::uint8_t>(WorldKind::kSpawn))
        .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level)));
    u16(w, net);
    u16(w, static_cast<std::uint16_t>(static_cast<std::int16_t>(moby.oclass)));
    vec(w, moby.pose.position);
    u16(w, static_cast<std::uint16_t>(angle_bits(moby.pose.rotation[2])));
    session_.send_data(target, w.bytes());
    trace_line(
        "msg",
        "sent SPAWN to " + std::to_string(target) + " net " + std::to_string(net) + " class "
            + std::to_string(moby.oclass) + " slot " + std::to_string(moby.slot) + " at "
            + xyz(moby.pose.position)
    );
}

void World::member_away(std::int32_t member) {
    // No enemy holds a player who is not there: his game let him go by its lease.
    for (auto it = holds_.begin(); it != holds_.end();) {
        it = it->second.player == member ? (release_hold(it), holds_.begin()) : std::next(it);
    }

    const auto it = members_.find(member);

    // Only a member the world knows has state to clear.
    if (it != members_.end()) {
        it->second.synced = false;
        it->second.want = false;
    }
}

void World::member_back(std::int32_t member) {
    // Nothing it was told stands; what it is owed does.
    const auto it = members_.find(member);

    // Only a member the world knows has state to forget.
    if (it != members_.end()) {
        it->second.synced = false;
        it->second.want = false;
        it->second.tracked.clear();
        it->second.window.clear();
    }
}

void World::host_back() {
    // The reliable stream was cut: what went into it meanwhile never left. Every member asks for
    // the world again, as after a host's respawn.
    release_holds();

    // Every member asks for the world again, so none counts as synced.
    for (auto& [id, m] : members_) {
        m.synced = false;
        m.want = false;
    }

    // With no level known there is nothing for the members to ask for.
    if (level_ >= 0) {
        Writer w;
        w.u8(static_cast<std::uint8_t>(WorldKind::kReset))
            .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level_)));
        session_.send_data(kBroadcast, w.bytes());
    }

    log("back with the party: the members ask for the world again");
}

void World::rejoined() {
    release_holds();
    drop_spawned();
    synced_ = false;
    hello_ms_ = 0;
    world_heard_ = false;
    coop_.no_world_ack();
    // What it told a host that may never have heard is told again, and what the old host told it
    // is told on: the old host's word did not reach everyone before it went.
    reported_.clear();
    host_killed_.clear();
    log("back with the party: asking for the world again");
}

LedgerWorld World::ledger() const {
    LedgerWorld l;
    l.level = level_;
    l.revive = revive_rule_;
    l.next_net = next_net_;
    l.dead = party_dead_;
    l.dug = dug_;
    l.spared = spared_;

    // Each spawned moby the host shares goes into the ledger.
    for (const auto& [slot, net] : shared_) {
        const auto moby = mobys_.find(slot);

        // A shared slot that is not listed this tick is left out.
        if (moby != mobys_.end()) {
            LedgerMoby m;
            m.net = net.id;
            m.oclass = net.oclass;
            std::copy(moby->second.pose.position, moby->second.pose.position + 3, m.position);
            m.yaw = moby->second.pose.rotation[2];
            l.spawned.push_back(m);
        }
    }

    return l;
}

bool World::has_world(std::int32_t member) const {
    const auto it = members_.find(member);
    return it != members_.end() && it->second.synced;
}

void World::take_over(const LedgerWorld& l) {
    const bool here = l.level == level_ && level_ >= 0;
    int killed = 0, made = 0;

    release_holds();

    // Each moby runs again. One that will not is that moby's trouble alone.
    for (const int slot : driven_) {
        game_.moby_drive(slot, false);
    }

    driven_.clear();
    poses_.clear();
    posed_at_.clear();
    hidden_.clear();
    host_ms_.clear();
    stamps_.clear();
    loose_.clear();
    landed_early_.clear();
    loot_.clear();
    world_heard_ = false;
    coop_.no_world_ack();
    members_.clear();
    aims_.clear();
    deaths_.clear();
    downs_.clear();
    claimed_.clear();
    broke_.clear();
    broke_back_.clear();
    host_killed_.clear();
    reported_.clear();
    restored_.clear();
    digs_.clear();
    dig_asked_.clear();
    wipe_until_ = 0;
    kept_bolts_.clear();
    remade_ = false;
    revive_rule_ = l.revive;
    next_net_ = l.next_net;

    // What it spawned goes on under the same ids; what this game lacks is made where it was made.
    shared_.clear();
    std::set<std::uint16_t> nets;

    // The mobys this game made from the old host's SPAWNs carry on under the same net ids.
    for (const auto& [net, slot] : net_slot_) {
        const auto moby = mobys_.find(slot);

        // A copy whose moby is gone here is dropped; the ledger may make it again below.
        if (moby != mobys_.end()) {
            shared_[slot] = {net, moby->second.oclass};
            nets.insert(net);
        }
    }

    net_slot_.clear();

    // The ledger counts only when it is of the level this game is in.
    if (here) {
        party_dead_ = l.dead;
        dug_ = l.dug;
        spared_ = l.spared;

        // Each spawned moby of the ledger that this game lacks is made where it was made.
        for (const LedgerMoby& m : l.spawned) {
            // A net id this game already has keeps its moby.
            if (nets.count(m.net) == 0) {
                Pose pose;
                std::copy(m.position, m.position + 3, pose.position);
                pose.rotation[2] = m.yaw;
                const int slot = game_.moby_spawn(m.oclass, pose);

                // A spawn that failed is not recorded.
                if (slot >= 0) {
                    shared_[slot] = {m.net, m.oclass};
                    ++made;
                }
            }
        }

        // Dead for the party and not here: the ledger's word over this game's copy.
        // Each moby dead for the party is deleted here if this game still has a copy.
        for (const int key : party_dead_) {
            const int slot = game_.moby_slot(key);

            // Only a copy this game still lists is deleted.
            if (slot >= 0 && mobys_.count(slot) != 0) {
                note(slot, "dead for the party, by the ledger", 0);
                kill(slot, "dead for the party (the ledger)");
                ++killed;
            }
        }
    }

    // Loot made here is this game's own: it is nobody's to share.
    level_own_.clear();

    // Each loot moby made here and not shared is this game's own.
    for (const auto& [slot, moby] : mobys_) {
        // Only unplaced loot that is not in the shared table counts.
        if (moby.key < 0 && loot_class(moby.oclass) && shared_.count(slot) == 0) {
            level_own_.insert(slot);
        }
    }

    placed_driven_ = false;
    synced_ = false;
    log("this game hosts now: " + std::to_string(party_dead_.size()) + " dead for the party, "
        + std::to_string(shared_.size()) + " spawned, " + std::to_string(killed) + " deleted and "
        + std::to_string(made) + " made by the ledger");
}

void World::send_dead(std::int32_t member, int level) {
    const int records = party_dead_.empty() ? 0 : *party_dead_.rbegin() + 1;
    Writer w;
    w.u8(static_cast<std::uint8_t>(WorldKind::kDead))
        .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level)));
    u16(w, static_cast<std::uint16_t>(records));
    std::vector<std::uint8_t> bits(static_cast<std::size_t>((records + 7) / 8), 0);

    // Each key of the party's dead is one bit of the message.
    for (const int key : party_dead_) {
        bits[static_cast<std::size_t>(key / 8)] |= static_cast<std::uint8_t>(1u << (key % 8));
    }

    w.raw(bits);
    session_.send_data(member, w.bytes());
    trace_line(
        "msg",
        "sent DEAD to " + std::to_string(member) + " level " + std::to_string(level) + " records "
            + std::to_string(records) + " dead " + std::to_string(party_dead_.size())
    );
}

Bytes World::save_for_a_joiner() {
    std::uint8_t row[kMissions] = {};
    std::uint8_t held[kMissions] = {};
    bool any = false;

    // The missions' row is read only if the game has one for this level.
    if (game_.mission_row(level_, row)) {
        // A mission whose flag is set, and that a placed moby here still belongs to, is left out of
        // the joiner's save.
        for (const auto& [slot, moby] : mobys_) {
            if (moby.key >= 0 && moby.mission >= 0 && moby.mission < kMissions
                && row[moby.mission] != 0 && !local_class(moby.oclass)) {
                held[moby.mission] = 1;
                any = true;
            }
        }
    }

    // With nothing to hold back, or if the game cannot clear it, the save is the game's as it
    // stands.
    if (!any || !game_.mission_clear(level_, held)) {
        return game_.capture();
    }

    Bytes save = game_.capture();
    game_.mission_set(level_, held);
    log("a joiner's save leaves out what this level's load did not see");
    return save;
}

void World::give_world(std::int32_t id, Member& m) {
    m.want = false;
    m.synced = true;
    // Its mobys are new: nothing it was told stands, and a word on it from before says nothing.
    m.tracked.clear();
    m.window.clear();
    send_dead(id, level_);

    // Every spawned moby is told to the member.
    for (const auto& [slot, net] : shared_) {
        send_spawn(id, level_, net.id, mobys_[slot]);
    }

    // Every placed moby a death brought back is restored in the member's game.
    for (const int key : spared_) {
        send_restore(id, key);
    }

    Writer w;
    w.u8(static_cast<std::uint8_t>(WorldKind::kSynced))
        .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level_)));
    w.i32(static_cast<std::int32_t>(m.load));
    w.u8(revive_rule_ ? 1 : 0);
    session_.send_data(id, w.bytes());
    log("player " + std::to_string(id) + " is given the world of level " + std::to_string(level_)
        + ": " + std::to_string(party_dead_.size()) + " dead, " + std::to_string(shared_.size())
        + " spawned");
}

void World::take_broke() {
    // Each crate or pickup a member broke is dealt with at this listing.
    for (const auto& [key, sender] : broke_) {
        const int slot = game_.moby_slot(key);
        const auto it = mobys_.find(slot);
        trace_line(
            "msg",
            "BROKE of key " + std::to_string(key) + " from " + std::to_string(sender) + " slot "
                + std::to_string(slot)
        );

        // A crate breaks here as it broke there; a pickup taken there is gone here.
        if (slot >= 0 && it != mobys_.end() && crate_class(it->second.oclass)) {
            note(slot, "BROKE, a crate broken as there", sender);
            replay_break(slot, clock_(), broke_back_.count(key) != 0);
        } else if (slot >= 0 && it != mobys_.end() && pickup_class(it->second.oclass)) {
            note(slot, "BROKE, a pickup taken there", sender);
            kill(slot, "BROKE from " + std::to_string(sender));
        }
    }

    broke_.clear();
    broke_back_.clear();
}

bool World::party_wiped() const {
    const std::uint64_t now = clock_();
    int others = 0;

    // Every other player in this level is checked.
    for (const mp::Member& who : session_.members()) {
        Pose p;

        // Players in another level, or with no word yet, do not count.
        if (who.id == session_.id() || !coop_.latest(who.id, p) || p.level != level_) {
            continue;
        }

        const auto died = deaths_.find(who.id);

        // A player who is alive, or died longer ago than kWipeMs, means the party is not wiped.
        if (p.health > 0 && (died == deaths_.end() || now - died->second > kWipeMs)) {
            return false;
        }

        ++others;
    }

    return others > 0;
}

void World::send_restore(std::int32_t target, int key) {
    const auto moby = mobys_.find(alive_keys_.count(key) != 0 ? game_.moby_slot(key) : -1);

    // A moby that is gone here has nothing to restore.
    if (moby == mobys_.end()) {
        return;
    }

    Writer w;
    w.u8(static_cast<std::uint8_t>(WorldKind::kRestore))
        .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level_)));
    u16(w, static_cast<std::uint16_t>(key));
    u16(w, static_cast<std::uint16_t>(static_cast<std::int16_t>(moby->second.oclass)));
    vec(w, moby->second.pose.position);
    u16(w, static_cast<std::uint16_t>(angle_bits(moby->second.pose.rotation[2])));
    session_.send_data(target, w.bytes());
    trace_line("msg", "sent RESTORE to " + std::to_string(target) + " key " + std::to_string(key));
}

void World::remade() {
    int killed = 0;
    const bool wipe = party_wiped();
    std::vector<int> restored;
    // The row as the save has it. One that cannot be read spares nothing: the party's dead stay.
    std::uint8_t missions[kMissions] = {};
    const bool known = game_.mission_row(level_, missions);

    // Each game's own interactables follow that game's own story (a dug pile is the party's); a
    // mission's mobys return with the mission, but for crates, which a level ties to a mission of
    // its own and no mission needs back; the rest stay as the party left them. After a full wipe,
    // what the host's level has made again stands.
    for (auto it = party_dead_.begin(); it != party_dead_.end();) {
        const int key = *it;
        const int slot = alive_keys_.count(key) != 0 ? game_.moby_slot(key) : -1;
        const auto moby = mobys_.find(slot);

        // A moby that is not here this tick has nothing to decide.
        if (moby == mobys_.end()) {
            ++it;
        } else if (wipe) {
            it = party_dead_.erase(it);
        } else if (interactable_class(moby->second.oclass) && dug_.count(key) == 0) {
            ++it;
        } else if (known && !crate_class(moby->second.oclass) && moby->second.mission >= 0
                   && moby->second.mission < kMissions
                   && missions[moby->second.mission] != kMissionDone) {
            trace_line(
                "despawn",
                moby_name(slot) + " comes back with its mission "
                    + std::to_string(moby->second.mission)
            );
            it = party_dead_.erase(it);

            // Local classes come back in each game by themselves; the others are restored to the
            // members.
            if (!local_class(moby->second.oclass)) {
                spared_.insert(key);
                restored.push_back(key);
            }
        } else {
            note(slot, "dead for the party, made again by the level", 0);
            kill(slot, "dead for the party");
            ++killed;
            ++it;
        }
    }

    // What the party could still see: the bolts where they lay.
    for (const KeptBolt& bolt : kept_bolts_) {
        game_.moby_spawn(bolt.oclass, bolt.pose);
    }

    log("level " + std::to_string(level_) + " made again here: " + std::to_string(killed)
        + " mobys dead for the party deleted, " + std::to_string(restored.size())
        + " back with their mission, " + std::to_string(kept_bolts_.size())
        + " bolts kept, the members told" + (wipe ? " (a full wipe)" : ""));
    kept_bolts_.clear();

    // After a full wipe nothing is spared and no pile counts as dug.
    if (wipe) {
        spared_.clear();
        dug_.clear();
    }

    Writer w;
    w.u8(static_cast<std::uint8_t>(WorldKind::kReset))
        .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level_)));

    // A full wipe adds a byte to RESET, 2.
    if (wipe) {
        w.u8(2);
    }

    session_.send_data(kBroadcast, w.bytes());

    // Each moby a death brought back is made again in the members' games.
    for (const int key : restored) {
        send_restore(kBroadcast, key);
    }
}

void World::tick_death_hold() {
    const bool want =
        session_.in_party() && revive_rule_ && session_.members().size() > 1 && game_.can_revive();

    coop_.show_fallen(want);

    // The game is told only when the wish changes.
    if (want != death_held_) {
        death_held_ = want;
        game_.hold_death(want);
    }
}

void World::lift(std::int32_t player, int how) {
    // The host's own player is lifted by the game; any other by a REVIVE message.
    if (player == session_.id()) {
        how == 0 ? game_.revive() : game_.respawn();
        return;
    }

    session_.send_data(
        player,
        Writer()
            .u8(static_cast<std::uint8_t>(WorldKind::kRevive))
            .u8(static_cast<std::uint8_t>(how))
            .bytes()
    );
}

void World::tick_revive(std::uint64_t now) {
    // Who is in this level, and where.
    std::map<std::int32_t, Pose> players;
    Pose hero;

    // The host's own hero is one of the players.
    if (game_.hero(hero)) {
        players[session_.id()] = hero;
    }

    // Each member in this level is a player.
    for (const auto& [id, member] : members_) {
        Pose p;

        // A member in another level stands near nobody here.
        if (member.level == level_ && coop_.latest(id, p)) {
            players[id] = p;
        }
    }

    bool any_up = false;

    // The party has someone up if any player has health left.
    for (const auto& [id, p] : players) {
        any_up = any_up || p.health > 0;
    }

    // A player who is up again, or gone, leaves the downs.
    for (auto it = downs_.begin(); it != downs_.end();) {
        const auto p = players.find(it->first);
        it = p == players.end() || p->second.health > 0 ? downs_.erase(it) : std::next(it);
    }

    // Each player down is timed: since when, and for how long stood over.
    for (const auto& [id, p] : players) {
        // A living player has nothing to track.
        if (p.health > 0) {
            continue;
        }

        Down& d = downs_[id];
        const std::uint64_t step = d.seen != 0 ? now - d.seen : 0;
        d.since = d.since != 0 ? d.since : now;
        d.seen = now;
        bool over = false;

        // A living player within kReviveReach is standing over him.
        for (const auto& [other, q] : players) {
            over = over
                   || (other != id && q.health > 0
                       && distance2(q.position, p.position) <= kReviveReach * kReviveReach);
        }

        d.over = over ? d.over + step : 0;
    }

    // Everyone down: the host's own respawn makes it a full wipe (remade).
    if (!any_up && !downs_.empty()) {
        // The respawn goes out at most once each kWipeMs.
        if (wipe_ms_ == 0 || now - wipe_ms_ >= kWipeMs) {
            wipe_ms_ = now;
            game_.respawn();
        }

        return;
    }

    // A player stood over for kReviveMs is revived; one down for kDownedMs goes to his checkpoint.
    for (auto it = downs_.begin(); it != downs_.end();) {
        // Either condition ends his time down.
        if (it->second.over >= kReviveMs || now - it->second.since >= kDownedMs) {
            log("player " + std::to_string(it->first)
                + (it->second.over >= kReviveMs ? " is revived" : " stayed down too long"));
            lift(it->first, it->second.over >= kReviveMs ? 0 : 1);
            it = downs_.erase(it);
        } else {
            ++it;
        }
    }
}

void World::drop_spawned() {
    // Each spawned moby the host made is deleted here.
    for (const auto& [net, slot] : net_slot_) {
        // A bolt flying to whoever took it is left to its flight.
        if (flights_.count(slot) == 0) {
            note(slot, "RESET, the host's level made again", session_.host());
            kill(slot, "RESET from the host");
        }

        driven_.erase(slot);
        poses_.erase(static_cast<std::uint16_t>(kSpawnedId | net));
        hidden_.erase(static_cast<std::uint16_t>(kSpawnedId | net));
        solid_.erase(static_cast<std::uint16_t>(kSpawnedId | net));
    }

    net_slot_.clear();
    loose_.clear();
    loot_.clear();
}

namespace {

// Records in `told` what a member is told of a moby.
void tell(WorldTold& told, const Pose& pose, bool hidden, bool loose) {
    std::copy(pose.position, pose.position + 3, told.position);
    std::copy(pose.rotation, pose.rotation + 3, told.rotation);
    told.seq = pose.seq;
    told.frame = pose.frame;
    told.hidden = hidden;
    told.loose = loose;
}

// Returns whether a moby's pose, or its hidden or loose state, differs from what the member was
// told.
bool differs(const WorldTold& told, const Pose& pose, bool hidden, bool loose) {
    // A bolt landed: the member's copy runs as its own once told, however it spins.
    if (told.hidden != hidden || told.loose != loose) {
        return true;
    }

    Pose was;
    std::copy(told.position, told.position + 3, was.position);
    std::copy(told.rotation, told.rotation + 3, was.rotation);
    was.seq = told.seq;
    was.frame = told.frame;
    return !loose && changed(was, pose);
}

}  // namespace

void World::take_ack(Member& m, std::uint16_t newest, std::uint32_t bits, std::uint64_t now) {
    // Each datagram sent is settled by this word.
    for (auto it = m.window.begin(); it != m.window.end();) {
        const auto behind = static_cast<std::uint16_t>(newest - it->sequence);

        // Newer than this word speaks of.
        if (behind >= 0x8000) {
            ++it;
            continue;
        }

        const bool heard = behind == 0 || (behind <= 32 && ((bits >> (behind - 1)) & 1) != 0);

        // Not heard, but it may still be on its way behind the newer ones.
        if (!heard && behind < kWorldLostAfter) {
            ++it;
            continue;
        }

        // Only the newest datagram gives a round-trip sample; each sample moves the estimate by a
        // tenth.
        if (behind == 0) {
            m.rtt_ms += 0.1 * (static_cast<double>(now - it->ms) - m.rtt_ms);
        }

        // Each moby told in the datagram is settled.
        for (const auto& [id, told] : it->told) {
            const auto t = m.tracked.find(id);

            // A moby no longer tracked has nothing to settle.
            if (t == m.tracked.end()) {
                continue;
            }

            // A heard word that is newer than the one known becomes what the member is known to
            // have.
            if (heard
                && (!t->second.delivered || sequence_newer(it->sequence, t->second.known_seq))) {
                t->second.known = told;
                t->second.known_seq = it->sequence;
                t->second.delivered = true;
            }

            t->second.flying = t->second.flying && t->second.sent_seq != it->sequence;
        }

        it = m.window.erase(it);
    }
}

void World::expire_window(Member& m, std::uint64_t now) {
    // A datagram waits twice the round trip, within the bounds, before it counts as lost.
    const auto wait =
        std::clamp(static_cast<std::uint64_t>(2.0 * m.rtt_ms), kWorldMinWaitMs, kWorldMaxWaitMs);

    // A datagram older than the wait, or beyond the window, counts as lost.
    while (!m.window.empty()
           && (now - m.window.front().ms >= wait || m.window.size() > kWorldWindow)) {
        // The mobys told in a lost datagram are no longer in flight.
        for (const auto& [id, told] : m.window.front().told) {
            const auto t = m.tracked.find(id);

            // Only if that datagram holds the newest word sent of the moby.
            if (t != m.tracked.end() && t->second.sent_seq == m.window.front().sequence) {
                t->second.flying = false;
            }
        }

        m.window.pop_front();
    }
}

void World::send_world(std::int32_t member, Member& m, std::uint64_t now, const Pose& at) {
    struct Pick {
        float priority;
        std::uint16_t id;
        int slot;
    };

    const auto since =
        static_cast<float>(std::min<std::uint64_t>(now - m.world_ms, kWorldMaxWaitMs));
    expire_window(m, now);

    // A hit stops raising the weight after kWorldHitMs.
    for (auto it = m.hit_ms.begin(); it != m.hit_ms.end();) {
        it = now - it->second >= kWorldHitMs ? m.hit_ms.erase(it) : std::next(it);
    }

    std::vector<Pick> picks;
    std::set<std::uint16_t> here;

    // Each moby the member may need is considered.
    for (const auto& [slot, moby] : mobys_) {
        const bool placed_runs = moby.key >= 0 && (moby.flags & kMobyUpdates) != 0
                                 && moby.oclass != 0 && !local_class(moby.oclass);

        // The host's loot is every game's own once made: not posed from here.
        if (!placed_runs && (shared_.count(slot) == 0 || loot_class(moby.oclass))) {
            continue;
        }

        const std::uint16_t id = id_of(slot);
        here.insert(id);
        const bool hidden = (moby.flags & kMobyHidden) != 0;
        const bool loose = bolt_class(moby.oclass) && moby.state == kBoltHovering;
        const auto [track, first] = m.tracked.try_emplace(id);
        Tracked& t = track->second;
        // The member has it: the newest word that went came, and it says what the moby is. A word
        // older than that says nothing of what the member shows once the newest comes, and a word
        // given up for lost may still come, so even a moby back where it was known to be goes.
        const bool known =
            t.delivered && t.known_seq == t.sent_seq && !differs(t.known, moby.pose, hidden, loose);
        // Or the word that will give it is on its way.
        const bool waiting = t.flying && !differs(t.sent, moby.pose, hidden, loose);

        // A moby the member has, or has a word on its way for, waits.
        if (waiting || (known && now - t.ms < kWorldKeepMs)) {
            t.priority = 0;
            continue;
        }

        const float dx = moby.pose.position[0] - at.position[0];
        const float dy = moby.pose.position[1] - at.position[1];
        const float d = std::sqrt(distance2(moby.pose.position, at.position));
        const float yaw = at.rotation[2];
        WorldSight sight;
        sight.distance = d;
        sight.creature = (moby.flags & kMobyCreature) != 0;
        // Ahead is within 60 degrees of where the player faces (a cosine above 0.5).
        sight.ahead = d > 0.0f && (dx * std::cos(yaw) + dy * std::sin(yaw)) / d > 0.5f;
        sight.hit = m.hit_ms.count(id) != 0;
        // A bolt in flight, a shot or debris: there for a moment, so wanted at once.
        sight.flying = (bolt_class(moby.oclass) && !loose) || effect_class(moby.oclass);
        sight.hidden = hidden;
        const float weight = world_weight(sight);
        t.priority += weight * since / kWorldBaseMs;

        // New to it: the nearest first. It stands and the last word did not come, or it hid or
        // showed: a change to see now, not a stream that has its next word coming anyway.
        const bool flipped = t.ms != 0 && (t.sent.hidden != hidden || t.sent.loose != loose);

        // Due at once, ahead of anything a weight alone brings.
        if (first || (!known && !differs(t.sent, moby.pose, hidden, loose)) || flipped) {
            t.priority = std::max(t.priority, 1.0f + weight);
        }

        // A moby goes once its priority reaches 1.
        if (t.priority >= 1.0f) {
            picks.push_back({t.priority, id, slot});
        }
    }

    // What left the level left the books.
    for (auto it = m.tracked.begin(); it != m.tracked.end();) {
        it = here.count(it->first) == 0 ? m.tracked.erase(it) : std::next(it);
    }

    std::sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) {
        return a.priority != b.priority ? a.priority > b.priority : a.id < b.id;
    });
    std::vector<WorldEntry> entries;

    // The highest priority goes first, up to what a datagram holds.
    for (const Pick& p : picks) {
        // A full datagram is sent as it is; the rest wait for the next.
        if (entries.size() >= kWorldEntries) {
            break;
        }

        const MobyState& moby = mobys_[p.slot];
        const bool hidden = (moby.flags & kMobyHidden) != 0;
        const bool loose = bolt_class(moby.oclass) && moby.state == kBoltHovering;
        // Solid as the host's game has it: a copy whose own update turned its collision off (a
        // birdbot perched in the air) is made solid there once it is solid here.
        const bool solid = game_.moby_solid(p.slot, moby.oclass) == 1;
        entries.push_back({p.id, moby.pose, hidden, loose, solid});
    }

    m.world_ms = now;

    // A tick with nothing due sends no datagram.
    if (entries.empty()) {
        return;
    }

    const std::int64_t stamp =
        session_.has_clock() ? session_.server_ms() : static_cast<std::int64_t>(now);
    const auto sequence = static_cast<std::uint16_t>(m.sequence + 1);

    // Refused by the bucket: nothing is taken as sent, and the priorities stand.
    if (!session_.send_state(member, encode_world(level_, stamp, entries, sequence))) {
        return;
    }

    m.sequence = sequence;
    Datagram datagram;
    datagram.sequence = sequence;
    datagram.ms = now;
    datagram.told.reserve(entries.size());

    // Each entry sent is remembered per moby, for the member's word to settle.
    for (const WorldEntry& e : entries) {
        WorldTold told;
        tell(told, e.pose, e.hidden, e.loose);
        datagram.told.emplace_back(e.id, told);
        Tracked& t = m.tracked[e.id];
        t.sent = told;
        t.sent_seq = sequence;
        t.flying = true;
        t.ms = now;
        // What is left over counts for the next: a snapshot's steps do not round a period up.
        t.priority = t.priority < 2.0f ? t.priority - 1.0f : 0.0f;
    }

    m.window.push_back(std::move(datagram));

    // The ids sent are listed in the verbose log.
    if (tracing()) {
        std::set<std::uint16_t> ids;

        for (const WorldEntry& e : entries) {
            ids.insert(e.id);
        }

        trace_snapshot("sent to " + std::to_string(member), traced_.sent[member], ids);
    }

    ++counts_.snapshots;
}

void World::tick_host(std::uint64_t now, const GameStatus& status) {
    // The spawned mobys that count: creatures, bolts, loot, and enemies' shots and debris
    // (effects.hpp); never a figure (class 0), nor a scene's actor (each game playing the scene
    // makes its own: coop_scenes.cpp).
    std::set<int> seen;

    // Each moby of this tick is a candidate to share as a spawned one.
    for (const auto& [slot, moby] : mobys_) {
        const bool made = moby.key < 0 || once_dead_keys_.count(moby.key) != 0;
        const bool counts = made && moby.oclass != 0 && (moby.flags & kMobyScene) == 0
                            && ((moby.flags & kMobyCreature) != 0 || bolt_class(moby.oclass)
                                || loot_class(moby.oclass) || spawned_bolt_class(moby.oclass)
                                || effect_class(moby.oclass));

        // Only creatures, bolts, loot, shots and debris that the game made count.
        if (!counts) {
            continue;
        }

        // Loot there when the level is first listed is the level's own (a nanotech crate makes
        // its pickup at its first update): every game's load makes its own.
        if (loot_class(moby.oclass) && !listed_) {
            level_own_.insert(slot);
        }

        // The level's own loot is not shared.
        if (level_own_.count(slot) != 0) {
            continue;
        }

        seen.insert(slot);
        const auto it = shared_.find(slot);

        // A slot made again for another class is a new moby.
        if (it != shared_.end() && it->second.oclass == moby.oclass) {
            continue;
        }

        const std::uint16_t net = next_net_;
        // Net ids run from 1 to 0x7FFF and wrap, so the top bit of an id on the wire stays free.
        next_net_ = static_cast<std::uint16_t>(next_net_ % 0x7FFE + 1);
        shared_[slot] = {net, moby.oclass};

        send_spawn(kBroadcast, level_, net, moby);
        ++counts_.spawns;
    }

    // A slot of the level's own loot that is gone is forgotten.
    for (auto it = level_own_.begin(); it != level_own_.end();) {
        it = mobys_.count(*it) == 0 ? level_own_.erase(it) : std::next(it);
    }

    std::vector<std::uint16_t> gone;

    // Each shared moby not seen this tick is gone.
    for (auto it = shared_.begin(); it != shared_.end();) {
        // A shared slot that was not seen again is dropped and its net id is told in DESPAWN.
        if (seen.count(it->first) == 0) {
            // Its net id may come again (they wrap): a new bolt's then, not taken.
            gone.push_back(it->second.id);
            claimed_.erase(static_cast<std::uint16_t>(kSpawnedId | it->second.id));
            it = shared_.erase(it);
        } else {
            ++it;
        }
    }

    // A DESPAWN goes out for the mobys that are gone.
    if (!gone.empty()) {
        Writer w;
        w.u8(static_cast<std::uint8_t>(WorldKind::kDespawn))
            .u8(static_cast<std::uint8_t>(static_cast<std::int8_t>(level_)));
        u16(w, static_cast<std::uint16_t>(gone.size()));

        std::string nets;

        // Each net id goes into the message and the trace line.
        for (const std::uint16_t net : gone) {
            u16(w, net);
            nets += (nets.empty() ? "" : " ") + std::to_string(net);
        }

        session_.send_data(kBroadcast, w.bytes());
        trace_line(
            "msg", "sent DESPAWN to all n=" + std::to_string(gone.size()) + " nets [" + nets + "]"
        );
        counts_.despawns += static_cast<int>(gone.size());
    }

    // The members: where each is, what it is told, the eyes on them.
    std::vector<float> eyes;
    std::string eye_players;

    // A member that left the session is dropped from the world.
    for (auto it = members_.begin(); it != members_.end();) {
        it = std::any_of(
                 session_.members().begin(),
                 session_.members().end(),
                 [&](const mp::Member& x) { return x.id == it->first; }
             )
                 ? std::next(it)
                 : members_.erase(it);
    }

    // Each member but the host gets its snapshots.
    for (const mp::Member& who : session_.members()) {
        // The host's own game needs no snapshot of itself.
        if (who.id == session_.id()) {
            continue;
        }

        Member& m = members_[who.id];
        Pose at;

        // The world to one that asked; it asks again when it has new mobys.
        if (m.want) {
            give_world(who.id, m);
        }

        // Elsewhere, or nothing heard yet: no snapshots to place. Its world stands: a game that
        // left says HELLO when it is back, and its HELLO may arrive before its first pose here.
        if (!coop_.latest(who.id, at) || at.level != status.level) {
            m.level = at.level;
            continue;
        }

        m.level = at.level;

        // A member at 0 health is noted for the wipe check.
        if (at.health <= 0) {
            deaths_[who.id] = now;
        }

        // At most 8 eyes, three floats each, go to the game.
        if (eyes.size() < 3 * 8) {
            eyes.insert(eyes.end(), at.position, at.position + 3);
            eye_players += " " + std::to_string(who.id) + " at " + xyz(at.position);
        }

        std::uint16_t newest = 0;
        std::uint32_t bits = 0;

        // The member's word on the datagrams it heard settles them.
        if (coop_.take_world_ack(who.id, newest, bits)) {
            take_ack(m, newest, bits, now);
        }

        // Each gets its share of what the state's budget has left for the world, the shots' first.
        const std::uint64_t budget = coop_.firing(now) ? kWorldFiringBudget : kWorldBudget;
        // A share is the milliseconds between datagrams: 1000 over the budget, split among the
        // members.
        const std::uint64_t share = 1000 * (session_.members().size() - 1) / budget;

        // A member that has the world and has waited its share gets a snapshot.
        if (m.synced && now - m.world_ms >= std::max(kWorldMs, share)) {
            send_world(who.id, m, now, at);
        }

        // Bolts a member's stand-in collected are credited to it.
        if (m.bolts > 0) {
            session_.send_data(
                who.id,
                Writer().u8(static_cast<std::uint8_t>(WorldKind::kBolts)).i32(m.bolts).bytes()
            );
            counts_.bolts += m.bolts;
            m.bolts = 0;
        }
    }

    tick_holds(now);

    // An aim whose moby is gone is dropped.
    for (auto it = aims_.begin(); it != aims_.end();) {
        it = mobys_.count(it->first) == 0 ? aims_.erase(it) : std::next(it);
    }

    // The revive rule only runs while dead heroes are held down.
    if (death_held_) {
        tick_revive(now);
    }

    // A bolt flying to whoever took it runs wherever the camera is (an eye on it).
    add_flight_eyes(eyes);
    game_.eyes(eyes);

    // Each change of their number, each tick a menu is up, else once a second.
    if (tracing()
        && (eyes.size() != traced_.eyes || status.phase == kPhaseMenu
            || now - traced_.eyes_ms >= 1000)) {
        traced_.eyes = eyes.size();
        traced_.eyes_ms = now;
        trace_line(
            "eyes",
            "set n=" + std::to_string(eyes.size() / 3)
                + (eye_players.empty() ? " (none)" : eye_players)
        );
    }
}

}  // namespace mp
