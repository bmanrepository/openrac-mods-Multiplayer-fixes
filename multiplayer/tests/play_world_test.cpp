// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Playing together, without the game or a socket: the shared world: its bytes, the host's mobys and the despawn log.

#include "test_support.hpp"

namespace mpt {
namespace {

// Checks that a WORLD datagram encodes, decodes and is cut to the entries a datagram holds.
void world_bytes() {
    mp::Pose p = pose_at(12.5f);
    p.rotation[2] = -1.5f;
    p.seq = 7;
    p.frame = 3;
    p.anim_time = 0.5f;
    p.anim_speed = 2.0f;
    std::vector<mp::WorldEntry> entries(mp::kWorldEntries + 5, mp::WorldEntry{0x8003, p});
    const Bytes b = mp::encode_world(4, 123456, entries);
    CHECK(b.size() == 1 + 1 + 8 + 2 + 1 + mp::kWorldEntries * mp::kWorldEntryBytes);
    CHECK(b.size() <= mp::kMaxDatagramBytes - mp::kClientStateHeader);
    int level = 0;
    std::int64_t stamp = 0;
    std::vector<mp::WorldEntry> out;
    CHECK(mp::decode_world(b, level, stamp, out) && level == 4 && stamp == 123456);
    CHECK(
        out.size() == mp::kWorldEntries && out[0].id == 0x8003 && out[0].pose.position[0] == 12.5f
    );
    CHECK(
        std::fabs(out[0].pose.rotation[2] + 1.5f) < 1e-3f && out[0].pose.seq == 7
        && out[0].pose.frame == 3
    );
    CHECK(std::fabs(out[0].pose.anim_time - 0.5f) < 0.01f && out[0].pose.anim_speed == 2.0f);
    CHECK(!mp::decode_world(Bytes(b.begin(), b.end() - 3), level, stamp, out));
}

// The host runs the level's world; the member drives its copy from it.
void the_world_is_the_hosts() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);

    // The same level in both: an enemy (key 0), a crate (key 1), a static rock (key 2, no
    // update); the host also has a bolt it spawned (slot 300, class 13).
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced;

    // Both games load the same level.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level =
            {moby(0, 0, 300, runs | mp::kMobyCreature, 10.0f),
             moby(1, 1, 500, runs, 20.0f),
             moby(2, 2, 77, mp::kMobyPlaced, 30.0f)};
    }

    host.game.level.push_back(moby(300, -1, 13, mp::kMobyUpdates, 11.0f));
    host.game.hero_pose.position[0] = 100.0f;
    member.game.hero_pose.position[0] = 12.0f;

    // A second lets the world sync and the enemy be driven.
    for (int i = 0; i < 20; ++i) {
        tick({&host, &member}, 50);
    }

    // The member drives the enemy only (not the crate: each game's; not the rock: no update).
    CHECK((member.game.drives == std::set<int>{0}));
    CHECK(member.world.driven() == 2 && member.world.spawned() == 1);  // the enemy, the bolt
    CHECK(
        std::count(member.game.world_calls.begin(), member.game.world_calls.end(), "spawn 13") == 1
    );
    CHECK(host.world.hosting() && !member.world.hosting());

    // The host's enemy moves: the member's follows, a delay behind.
    host.game.level[0].pose.position[0] = 15.0f;
    host.game.level[0].pose.seq = 4;

    // A second lets the host's enemy move and the member follow.
    for (int i = 0; i < 20; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(
        std::fabs(member.game.level[0].pose.position[0] - 15.0f) < 0.01f
        && member.game.level[0].pose.seq == 4
    );

    // The enemy's update on the host: the member is nearer than the host, so it stands in; the
    // bolts its update gave go to the member.
    const int before = host.game.stood;
    CHECK(!host.world.gate(0, mp::kMobyBefore));
    host.game.bolt_count += 25;
    CHECK(!host.world.gate(0, mp::kMobyAfter));
    CHECK(host.game.stood == before + 1 && host.game.world_calls.back().rfind("stand 12", 0) == 0);
    CHECK(host.game.bolt_count == 0);
    // The crate's update keeps the host's hero.
    host.world.gate(1, mp::kMobyBefore);
    host.world.gate(1, mp::kMobyAfter);
    CHECK(host.game.stood == before + 1);
    tick({&host, &member}, 50);
    CHECK(member.game.bolt_count == 25);

    // The member's wrench on the driven enemy: to the host, which posts it from the member's
    // figure; the member's own copy never sees it.
    mp::Hit wrench;
    wrench.victim = 0;
    wrench.attacker = 99;
    wrench.mask = 0x10000;
    wrench.damage = 1.0f;
    CHECK(member.world.hit(wrench));
    route({&host, &member});
    CHECK(
        host.game.hits.size() == 1 && host.game.hits[0].victim == 0
        && host.game.hits[0].mask == 0x10000
    );
    CHECK(host.game.hits[0].attacker == 100 + host.coop.figure_of(2));
    // A hit on the member's own hero is its game's.
    wrench.victim = 99;
    CHECK(!member.world.hit(wrench));

    // The enemy hits the member's figure on the host: the member's hero is hurt, by the enemy.
    mp::Hit bite;
    bite.victim = 100 + host.coop.figure_of(2);
    bite.attacker = 0;
    bite.mask = 1;
    bite.damage = 2.0f;
    CHECK(host.world.hit(bite));
    route({&host, &member});
    CHECK(
        member.game.hits.size() == 1 && member.game.hits[0].victim == 99
        && member.game.hits[0].attacker == 0
    );
    CHECK(member.game.hits[0].damage == 2.0f);

    // The member breaks the crate: the host's breaks too (a wrench's hit posted to it, its drop
    // kept quiet), and is deleted if it has not broken by the deadline.
    const std::size_t hits_before = host.game.hits.size();
    member.game.die(1);
    tick({&host, &member}, 50);
    tick({&host, &member}, 50);
    CHECK(host.game.hits.size() == hits_before + 1 && host.game.hits.back().victim == 1);
    CHECK(host.game.hits.back().mask == 0x10000 && host.game.hits.back().attacker == 99);
    CHECK(!host.world.quiet_drop(1) && !host.world.quiet_drop(0) && member.world.quiet_drop(1));
    tick({&host, &member}, mp::kReplayMs + 50);
    CHECK(host.game.moby_slot(1) == -1);

    // The host's enemy dies, its bolt is picked up: gone in the member's game too.
    host.game.die(0);
    host.game.die(300);
    tick({&host, &member}, 50);
    tick({&host, &member}, 50);
    CHECK(member.game.moby_slot(0) == -1 && member.world.spawned() == 0);
    CHECK(member.game.moby_slot(2) == 2 && member.game.moby_slot(1) == -1);
}

// An enemy whose own update turned its collision off where it waited (a birdbot perched in the
// air) and on when it woke: in the member's game, which does not run that update, it is made solid
// once the host's is, so the member's hits land on it; one the host's game does not know is left.
void the_hosts_solid_mobys_are_solid_here() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature;

    // Both games hold two enemies near the member, their collision off in both.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {moby(0, 0, 459, runs, 10.0f), moby(1, 1, 459, runs, 14.0f)};
        p->game.solid = {{0, 0}, {1, 0}};
    }

    member.game.hero_pose.position[0] = 12.0f;

    // A second with neither solid in the host's game: neither is made solid here.
    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK((member.game.drives == std::set<int>{0, 1}));
    CHECK(member.game.solid[0] == 0 && member.game.solid[1] == 0);

    // The first wakes in the host's game (its collision on) and flies down: solid here too.
    host.game.solid[0] = 1;
    host.game.level[0].pose.position[2] -= 5.0f;

    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(member.game.solid[0] == 1 && member.game.solid[1] == 0);
    CHECK(
        std::count(member.game.world_calls.begin(), member.game.world_calls.end(), "solid 0") == 1
    );
}

// A bolt crank is each game's own, but what it opens is the host's and reads the crank: a member's
// turn turns the host's copy (driven while it lasts), so what it opens moves; fully turned, the
// copy is let go to finish as a turned crank does. The host's own turn turns the member's copy.
void a_members_crank_turns_the_hosts() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced;

    // Both games hold the same crank (key 4), waiting.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {moby(4, 4, 280, runs, 10.0f)};
        p->game.cranks = {{4, {1, 0.0f, 0.0f}}};
    }

    member.game.hero_pose.position[0] = 12.0f;

    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    // Neither game drives it: each runs its own.
    CHECK(host.game.drives.count(4) == 0 && member.game.drives.count(4) == 0);

    // The member's hero turns it half way.
    member.game.cranks[4] = {3, 0.5f, 1.0f};

    for (int i = 0; i < 5; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(host.game.drives.count(4) == 1);
    CHECK(host.game.cranks[4].state == 3 && host.game.cranks[4].progress == 0.5f);
    CHECK(host.game.cranks[4].yaw == 1.0f);

    // Fully turned: the member's crank lowers; the host's is let go to do the same.
    member.game.cranks[4] = {4, 1.0f, 2.0f};

    for (int i = 0; i < 5; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(host.game.drives.count(4) == 0);
    CHECK(host.game.cranks[4].state == 4 && host.game.cranks[4].progress == 1.0f);

    // The host's hero turns another go of it: the member's copy follows, and is let go when the
    // host's words stop.
    host.game.cranks[4] = {3, 0.25f, 0.5f};
    member.game.cranks[4] = {1, 0.0f, 0.0f};

    for (int i = 0; i < 5; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(member.game.drives.count(4) == 1 && member.game.cranks[4].progress == 0.25f);
    host.game.cranks[4] = {1, 0.25f, 0.5f};

    for (int i = 0; i < 5; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(member.game.drives.count(4) == 0 && member.game.cranks[4].state == 1);
}

// A trespasser solved in one game is done in the others, so the host's doors (which open at their
// pad's state 4) open for a member's solve; a pad its own game's hero is at is left to him.
void a_solved_trespasser_is_solved_everywhere() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced;

    // Two pads (keys 5 and 6), waiting in both games.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {moby(5, 5, 615, runs, 10.0f), moby(6, 6, 615, runs, 40.0f)};
        p->game.states = {{5, 1}, {6, 1}};
    }

    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    // The host's hero is at pad 6 (its puzzle up); the member solves both.
    host.game.states[6] = 2;

    for (const int state : {2, 3, 4}) {
        member.game.states[5] = state;
        member.game.states[6] = state;

        for (int i = 0; i < 3; ++i) {
            tick({&host, &member}, 50);
        }
    }

    CHECK(host.game.states[5] == 4);
    CHECK(host.game.states[6] == 2);
}

// A player on a moving platform says which and where on it; a game that has it puts that player's
// figure on its own copy, wherever its own copy is (a member's runs behind the host's).
void a_figure_stands_on_its_platform() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced;

    // A platform (key 7): the host's at x 20, the member's copy behind it at x 18.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {moby(7, 7, 703, runs, 20.0f)};
        p->game.hero_pose.level = 0;
    }

    for (int i = 0; i < 20; ++i) {
        tick({&host, &member}, 50);
    }

    // The host's platform moves on, a tenth of a unit a tick; the member's copy follows a while
    // behind. The member stands on its copy, a unit along it and half a unit up, wherever it is.
    member.game.ground_slot = 7;

    for (int i = 0; i < 6; ++i) {
        host.game.level[0].pose.position[0] += 0.1f;
        const mp::Pose& under = member.game.level[0].pose;
        member.game.hero_pose.position[0] = under.position[0] + 1.0f;
        member.game.hero_pose.position[1] = under.position[1];
        member.game.hero_pose.position[2] = under.position[2] + 0.5f;
        tick({&host, &member}, 50);
    }

    // Its copy was behind, so where the member says it stands is not where the host's platform
    // is; in the host's game the figure stands a unit along the host's platform all the same.
    const float host_at = host.game.level[0].pose.position[0];
    CHECK(member.game.level[0].pose.position[0] < host_at - 0.05f);
    CHECK(host.game.figures.size() == 1);
    const mp::Pose& shown = host.game.figures.begin()->second;
    CHECK(std::fabs(shown.position[0] - (host_at + 1.0f)) < 0.01f);
    CHECK(std::fabs(shown.position[2] - (host.game.level[0].pose.position[2] + 0.5f)) < 0.01f);
}

// A member riding the host's lift: in the host's game the lift's update sees him on it (its rider:
// the hero's ground moby, for that update), standing on the host's copy of it; and the hero's own
// ground comes back after. A moby he does not stand on sees no rider.
void a_lift_sees_the_member_on_it() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced;

    // A lift (key 9) at x 30 and another moby (key 8) beside it; the host far off.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {moby(9, 9, 651, runs, 30.0f), moby(8, 8, 652, runs, 33.0f)};
    }

    host.game.hero_pose.position[0] = -200.0f;
    member.game.ground_slot = 9;
    member.game.hero_pose.position[0] = 30.5f;
    member.game.hero_pose.position[1] = member.game.level[0].pose.position[1];
    member.game.hero_pose.position[2] = member.game.level[0].pose.position[2] + 1.0f;

    for (int i = 0; i < 20; ++i) {
        tick({&host, &member}, 50);
    }

    host.game.world_calls.clear();
    host.world.gate(9, mp::kMobyBefore);
    host.world.gate(9, mp::kMobyAfter);
    host.world.gate(8, mp::kMobyBefore);
    host.world.gate(8, mp::kMobyAfter);

    const auto& calls = host.game.world_calls;
    const auto at = [&](const std::string& c) {
        return std::find(calls.begin(), calls.end(), c) - calls.begin();
    };
    // The lift's update: stood in for, on it, its ground put back after.
    CHECK(at("stand 30 0") < at("ground on 9") && at("ground on 9") < at("ground back 7777"));
    // The other moby's: stood in for, no rider.
    CHECK(std::count(calls.begin(), calls.end(), "ground on 8") == 0);
    CHECK(std::count(calls.begin(), calls.end(), "stand 30 0") == 2);
}

// What an enemy of the host's fires, and the parts a dying one throws off, show in the member's
// game (made there and driven); a crate's fragments, which each game makes itself, do not go.
void the_hosts_shots_and_debris_show_here() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature;

    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {moby(0, 0, 459, runs, 10.0f)};
    }

    member.game.hero_pose.position[0] = 12.0f;

    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    // The host's birdbot fires (722), a part flies off a dying peckbot (1747) and a crate breaks
    // into fragments (357).
    for (const int oclass : {722, 1747, 357}) {
        mp::MobyState m = moby(300 + oclass % 100, -1, oclass, mp::kMobyUpdates, 11.0f);
        host.game.level.push_back(m);
    }

    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    const auto calls = [&](const std::string& call) {
        return std::count(member.game.world_calls.begin(), member.game.world_calls.end(), call);
    };
    CHECK(calls("spawn 722") == 1 && calls("spawn 1747") == 1 && calls("spawn 357") == 0);
    CHECK(member.world.spawned() == 2);
}

// An enemy the host's game hides (its update: one waiting to appear) is hidden in the member's,
// whose game does not run that update, and shown with the host's; one the host has not sent is held
// as it is (a missing snapshot changes nothing).
void the_hosts_hidden_mobys_are_hidden_here() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);

    // Two enemies: key 0 near the member, key 1 far from it and still (sent once, then held).
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature;

    // Both games hold two enemies, one near the member and one far from it.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {moby(0, 0, 300, runs, 10.0f), moby(1, 1, 301, runs, 900.0f)};
    }

    member.game.hero_pose.position[0] = 12.0f;
    host.game.level[0].flags |= mp::kMobyHidden;

    // A second with the host's enemy hidden.
    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK((member.game.drives == std::set<int>{0, 1}));
    CHECK((member.game.level[0].flags & mp::kMobyHidden) != 0);
    CHECK((member.game.level[1].flags & mp::kMobyHidden) == 0);

    // It appears in the host's game: shown in the member's.
    host.game.level[0].flags &= ~mp::kMobyHidden;

    // A second after the host's enemy appears.
    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK((member.game.level[0].flags & mp::kMobyHidden) == 0);
    CHECK(
        std::count(member.game.world_calls.begin(), member.game.world_calls.end(), "hide 0") == 1
    );
    CHECK(
        std::count(member.game.world_calls.begin(), member.game.world_calls.end(), "show 0") == 1
    );

    // The host stops sending both (no snapshot for a long while): nothing hidden, nothing killed.
    host.game.listing_blank = true;
    const std::size_t calls = member.game.world_calls.size();

    // A long time passes with no snapshot from the host.
    for (int i = 0; i < 40; ++i) {
        tick({&host, &member}, 100);
    }

    CHECK(
        member.game.world_calls.size() == calls && member.game.moby_slot(0) == 0
        && member.game.moby_slot(1) == 1
    );
}

// The despawn log's who and why, from each tick's listing against the last.
void the_despawn_log_says_who_and_why() {
    std::vector<std::string> lines;
    std::map<int, mp::MobyDeletion> deleted;
    mp::DespawnLog log;
    log.out = [&](const std::string& l) {
        lines.push_back(l);
    };
    log.deletion = [&](int slot, mp::MobyDeletion& d) {
        const auto it = deleted.find(slot);

        if (it == deleted.end()) {
            return false;
        }

        d = it->second;
        return true;
    };
    log.role = [](int slot, const mp::MobyState&) {
        return slot < 5 ? std::string("driven") : std::string("local");
    };
    mp::DespawnLog::View view;
    view.hero = true;
    view.hero_at[0] = 10.0f;
    view.camera = true;
    view.camera_at[0] = 14.0f;

    const std::uint32_t placed = mp::kMobyPlaced | mp::kMobyUpdates;
    std::vector<mp::MobyState> level;

    // Eight mobys: six placed by the level, with keys, and two spawned, without.
    for (int slot = 0; slot < 8; ++slot) {
        level.push_back(moby(
            slot, slot < 6 ? slot : -1, 300 + slot, slot < 6 ? placed : mp::kMobyUpdates, 20.0f
        ));
    }

    log.tick(1000, level, view);
    CHECK(lines.empty());

    // 0 killed by the sync, 1 by its own update, 2 by slot 7's update, 3 by another mod, 4 listed
    // dead with no deletion seen, 6 (spawned) gone from the listing; 5 hidden, its death recorded
    // for none.
    log.note_sync(0, "KILLED", 1);
    deleted[0] = {-1, -1, true, 300};
    deleted[1] = {1, 301, false, 301};
    deleted[2] = {7, 307, false, 302};
    deleted[3] = {-1, -1, true, 303};
    log.note_death(1);
    std::vector<mp::MobyState> next = level;

    for (int slot : {0, 1, 2, 3, 4}) {
        next[static_cast<std::size_t>(slot)].flags |= mp::kMobyDead;
    }

    next[5].flags |= mp::kMobyHidden;
    next.erase(next.begin() + 6);
    log.tick(1050, next, view);

    const auto has = [&](const std::string& text) {
        return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) {
            return l.find(text) != std::string::npos;
        });
    };
    CHECK(lines.size() == 7);
    CHECK(
        has("gone class 300 key 0 slot 0 driven by sync (KILLED from 1) at 20.0 0.0 0.0, hero "
            "10.0, camera 6.0")
    );
    CHECK(has("gone class 301 key 1 slot 1 driven by game (its own update, its death recorded)"));
    CHECK(has("gone class 302 key 2 slot 2 driven by game (the update of slot 7 class 307)"));
    CHECK(has("gone class 303 key 3 slot 3 driven by mod (moby_kill, not the sync's)"));
    CHECK(has("gone class 304 key 4 slot 4 driven vanished (listed dead, no deletion seen)"));
    CHECK(has("gone class 306 key -1 slot 6 local vanished (left the listing, no deletion seen)"));
    CHECK(has("hidden class 305 key 5 slot 5 local by game"));

    // A dead one stays dead (no line again); an empty listing (a load) changes nothing.
    lines.clear();
    log.tick(1100, next, view);
    log.tick(1150, {}, view);
    log.tick(1200, next, view);
    CHECK(lines.empty());

    // A slot made again for another class: the old one gone.
    next[5].flags &= ~mp::kMobyHidden;  // slot 5 shown
    std::vector<mp::MobyState> again = next;
    again.back().oclass = 999;  // slot 7 now another moby
    log.tick(1250, again, view);
    CHECK(
        lines.size() == 2 && has("shown class 305")
        && has("gone class 307 key -1 slot 7 local vanished")
    );

    // The verbose log's cap: kTraceLinesPerSecond lines a second, the rest said in the next.
    mp::Trace trace;
    std::vector<std::string> traced;
    trace.tick(5000, "host");
    trace.line("run", "off: nothing");
    CHECK(!trace.on() && trace.written() == 0);
    trace.open([&](const std::string& l) { traced.push_back(l); });
    trace.tick(5000, "host");

    // More lines than the limit are sent within one second, to see the limit hold.
    for (int i = 0; i < mp::kTraceLinesPerSecond + 10; ++i) {
        trace.line("run", "far");
    }

    CHECK(
        traced.size() == static_cast<std::size_t>(mp::kTraceLinesPerSecond) && trace.dropped() == 10
    );
    CHECK(traced.front() == "[mp-trace] f=2 t=5000 host run far");
    trace.tick(6100, "host");
    CHECK(traced.size() == static_cast<std::size_t>(mp::kTraceLinesPerSecond) + 1);
    CHECK(
        traced.back()
        == "[mp-trace] f=3 t=6100 host trace dropped 10 lines in the last second (at most 2000 a "
           "second)"
    );
}

// With the verbose log on, the member's despawn line for a moby the host killed names the sync and the
// sender, and the moby as one it drove.
void the_world_logs_its_despawns() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    std::vector<std::string> member_log;
    mp::Trace trace;
    trace.open([&](const std::string& l) { member_log.push_back(l); });
    member.world.trace(&trace);
    const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature;

    // Both games hold the same two mobys in level 0.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        // (and a rock: a level always lists some moby alive)
        p->game.level = {moby(0, 0, 300, runs, 10.0f), moby(1, 1, 77, mp::kMobyPlaced, 30.0f)};
    }

    host.game.hero_pose.position[0] = 100.0f;
    member.game.hero_pose.position[0] = 12.0f;

    // A second lets the world sync and the enemy be driven.
    for (int i = 0; i < 20; ++i) {
        tick({&host, &member}, 50);
    }

    host.game.die(0);

    // A few ticks let the member see the host kill the enemy.
    for (int i = 0; i < 4; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(std::any_of(member_log.begin(), member_log.end(), [](const std::string& l) {
        return l.rfind("[mp-trace] ", 0) == 0
               && l.find(" despawn gone class 300 key 0 slot 0 driven by sync (KILLED from 1)")
                      != std::string::npos
               && l.find("host sent it") != std::string::npos;
    }));
}

// The verbose log: none of its lines while off; on, a pause with a moby going out of range, a
// snapshot with a moby missing, a moby driven, KILLED, and a census's comings and goings.
void the_verbose_log_traces_a_pause() {
    // The log is tried once with the verbose log off and once with it on.
    for (const bool on : {false, true}) {
        Player host(1), member(2);
        const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
        host.session.handle(info(both));
        member.session.handle(info(both));
        host.coop.choose({}, "New game");
        CHECK(start_ready(host));
        route({&host, &member});
        tick({&host, &member}, 16);
        std::vector<std::string> host_lines, member_lines;
        mp::Trace host_trace, member_trace;

        // With the log on, each side's trace goes into its own list of lines.
        if (on) {
            host_trace.open([&](const std::string& l) { host_lines.push_back(l); });
            member_trace.open([&](const std::string& l) { member_lines.push_back(l); });
        }

        host.world.on_log([&](const std::string& l) { host_lines.push_back(l); });
        member.world.on_log([&](const std::string& l) { member_lines.push_back(l); });
        host.world.trace(&host_trace);
        member.world.trace(&member_trace);
        const auto step = [&](int n) {
            // Each step advances both clocks and both traces by 50 ms.
            for (int i = 0; i < n; ++i) {
                host.clock += 50;
                member.clock += 50;
                host_trace.tick(host.clock, "host");
                member_trace.tick(member.clock, "member");

                for (Player* p : {&host, &member}) {
                    p->coop.tick(p->clock);
                    p->world.tick(p->clock);
                }

                route({&host, &member});
            }
        };
        const std::uint32_t runs = mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature;

        // Both games hold the same mobys in level 0.
        for (Player* p : {&host, &member}) {
            p->game.now = {mp::kPhasePlaying, 0, 2};
            p->game.level =
                {moby(0, 0, 300, runs, 10.0f),
                 moby(1, 1, 77, mp::kMobyPlaced, 30.0f),
                 moby(2, 2, 301, runs, 1000.0f),
                 moby(3, 3, 78, mp::kMobyPlaced, 40.0f)};
            p->game.run_on = true;
            p->game.run.ran = 3;  // near
            p->game.run.update_dist = 50;
            p->game.run.distance = 10.0f;
        }

        host.game.hero_pose.position[0] = 100.0f;
        member.game.hero_pose.position[0] = 12.0f;
        step(30);

        // Only moby 0 moves: the next snapshot misses 2. A census later, 3 has gone.
        host.game.level[0].pose.position[0] = 11.0f;
        host.game.level.pop_back();
        step(25);

        // The host pauses: the pause menu's level camera put up; moby 0 left out by distance.
        host.game.now.phase = mp::kPhaseMenu;
        host.game.run.menu = 3;
        host.game.run.menu_ticks = 1;
        host.game.run.level_camera[0] = 99.0f;
        host.game.camera_x = 256.0f;
        step(1);
        host.game.slot_runs[0] = host.game.run;
        host.game.slot_runs[0].ran = 0;
        host.game.slot_runs[0].distance = 60.0f;
        host.game.run.menu_ticks = 2;
        step(1);
        host.game.now.phase = mp::kPhasePlaying;
        host.game.slot_runs.clear();
        step(1);
        host.game.die(2);
        step(4);

        const auto has = [](const std::vector<std::string>& lines, const std::string& text) {
            return std::any_of(lines.begin(), lines.end(), [&](const std::string& l) {
                return l.rfind("[mp-trace] ", 0) == 0 && l.find(text) != std::string::npos;
            });
        };
        const auto any_trace = [](const std::vector<std::string>& lines) {
            return std::any_of(lines.begin(), lines.end(), [](const std::string& l) {
                return l.find("[mp-trace]") != std::string::npos
                       || l.find("despawn") != std::string::npos;
            });
        };

        // With the log off nothing is traced, so there is nothing more to check.
        if (!on) {
            CHECK(!any_trace(host_lines) && !any_trace(member_lines));
            continue;
        }

        CHECK(
            has(host_lines,
                " host pause enter phase 5 level 0 mode 0 scene -1 camera_position 256.0 0.0 0.0"
                " run_camera 0.0 0.0 0.0 level_camera 99.0 0.0 0.0 menu level-camera menu_ticks 1")
        );
        CHECK(has(host_lines, " host pause frame phase 5"));
        CHECK(
            has(host_lines,
                " host run out slot 0 class 300 key 0 at 11.0 0.0 0.0 distance 60.0 update_dist 50")
        );
        CHECK(has(host_lines, " host pause exit phase 3"));
        CHECK(has(host_lines, " host run in slot 0 class 300"));
        CHECK(has(host_lines, " host snap sent to 2 n=1 added [] missing [2]"));
        CHECK(has(member_lines, " member snap received from 1 n=1 added [] missing [2]"));
        CHECK(has(host_lines, " host census came [] went [k3]"));
        CHECK(has(host_lines, " host eyes set n=1 2 at 12.0 0.0 0.0"));
        CHECK(has(host_lines, " host msg sent KILLED to all level 0 n=1 keys [2]"));
        CHECK(has(member_lines, " member msg received KILLED key 2 slot 2"));
        CHECK(has(member_lines, " member despawn moby_kill slot 2 class 301 key 2"));
        CHECK(has(member_lines, " member drive on slot 0 class 300 key 0"));
        CHECK(has(member_lines, " member drive off slot 2 class 301 key 2"));
    }
}
}  // namespace

// Checks that a joiner's save keeps a mission's done flag only where its level load makes a moby.
void a_joiners_save_leaves_out_missions_its_load_would_miss_mobys_for() {
    Player host(1);
    host.session.handle(info({{1, "P1"}}));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host});
    tick({&host}, 16);
    const std::uint32_t alive = mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature;
    mp::MobyState there = moby(10, 10, 28, alive, 10.0f);
    there.mission = 8;
    // A person's flag stays: a scene it has played would play again.
    mp::MobyState person = moby(11, 11, 11, alive, 11.0f);
    person.mission = 3;
    host.game.now = {mp::kPhasePlaying, 15, 2};
    host.game.level = {there, person};

    // Ten ticks let the host's world list the level's mobys.
    for (int i = 0; i < 10; ++i) {
        tick({&host}, 50);
    }

    host.game.mission_row_bytes[8] = 0xFF;  // done since the load: its moby is still here
    host.game.mission_row_bytes[3] = 0xFF;
    host.game.mission_row_bytes[5] = 0xFF;  // done, no moby here: its load would make none either

    (void)host.world.save_for_a_joiner();
    CHECK(host.game.captured_row[8] == 0);
    CHECK(host.game.captured_row[3] == 0xFF);
    CHECK(host.game.captured_row[5] == 0xFF);
    // The host's own stands as it was.
    CHECK(host.game.mission_row_bytes[8] == 0xFF);
}

// Checks that a hit with a bad damage, or from too far away, is refused.
void a_hit_that_makes_no_sense_is_refused() {
    mp::Hit fine;
    fine.damage = 3.0f;
    CHECK(mp::hit_makes_sense(fine));
    mp::Hit h = fine;
    h.damage = -1.0f;
    CHECK(!mp::hit_makes_sense(h));
    h.damage = mp::kMostHitDamage + 1.0f;
    CHECK(!mp::hit_makes_sense(h));
    h.damage = std::numeric_limits<float>::quiet_NaN();
    CHECK(!mp::hit_makes_sense(h));
    h = fine;
    h.position[1] = std::numeric_limits<float>::infinity();
    CHECK(!mp::hit_makes_sense(h));
    // A hit's place says nothing of where it was: far off is fine.
    h = fine;
    h.position[0] = 340.0f;
    CHECK(mp::hit_makes_sense(h));

    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    const mp::MobyState enemy =
        moby(0, 0, 300, mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature, 10.0f);

    // Both games hold the same enemy.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {enemy};
    }

    member.game.hero_pose.position[0] = 12.0f;
    member.game.hero_pose.level = 0;

    // Two seconds let the world sync.
    for (int i = 0; i < 40; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(member.world.synced());
    const auto member_hits = [&](float damage) {
        mp::Hit by;
        by.victim = member.game.moby_slot(0);
        by.damage = damage;
        by.mask = 0x10000;
        CHECK(member.world.hit(by));
        route({&host, &member});
        tick({&host, &member}, 16);
    };
    const std::size_t was = host.game.hits.size();
    member_hits(2.0f);
    CHECK(host.game.hits.size() == was + 1);
    CHECK(host.world.hits_refused() == 0);
    member_hits(mp::kMostHitDamage * 2.0f);
    CHECK(host.game.hits.size() == was + 1);
    CHECK(host.world.hits_refused() == 1);

    // From across the level: refused; the same damage nearer was taken.
    member.game.hero_pose.position[0] = 10.0f + mp::kHitReach + 50.0f;

    // Half a second lets the host take or refuse the member's hit.
    for (int i = 0; i < 10; ++i) {
        tick({&host, &member}, 50);
    }

    member_hits(2.0f);
    CHECK(host.game.hits.size() == was + 1);
    CHECK(host.world.hits_refused() == 2);
}

// Checks that a moby the host hatches from a placed egg is shared as one the host spawned.
void a_placed_moby_hatched_is_shared_as_a_spawned_one() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    const std::uint32_t alive = mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature;
    const mp::MobyState other = moby(0, 0, 300, alive, 90.0f);
    const auto settle = [&] {
        // A second lets changes travel to the other game.
        for (int i = 0; i < 20; ++i) {
            tick({&host, &member}, 50);
        }
    };

    // Both games' level deleted it at its start: the hatch's waiting slot, dead in both.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 9, 2};
        p->game.level = {other, moby(57, 70, 193, alive | mp::kMobyDead, 10.0f)};
    }

    settle();
    CHECK(member.world.spawned() == 0);

    // The host's egg hatches it, in that slot; the member's game has no egg's update to do so.
    host.game.level = {other, moby(57, 70, 193, alive, 20.0f)};
    settle();
    CHECK(member.world.spawned() == 1);
    CHECK(
        std::count(member.game.world_calls.begin(), member.game.world_calls.end(), "spawn 193") == 1
    );

    // Killed there: gone here, and hatched again it is a new one.
    host.game.level = {other, moby(57, 70, 193, alive | mp::kMobyDead, 20.0f)};
    settle();
    CHECK(member.world.spawned() == 0);
    host.game.level = {other, moby(57, 70, 193, alive, 30.0f)};
    settle();
    CHECK(member.world.spawned() == 1);
    CHECK(
        std::count(member.game.world_calls.begin(), member.game.world_calls.end(), "spawn 193") == 2
    );
}

// Checks that a member adopts its own copy of a moby the level made rather than a second one.
void a_member_takes_over_its_own_copy_of_what_the_level_spawned() {
    Player host(1), member(2);
    const std::vector<mp::Member> both = {{1, "P1"}, {2, "P2"}};
    host.session.handle(info(both));
    member.session.handle(info(both));
    host.coop.choose({}, "New game");
    CHECK(start_ready(host));
    route({&host, &member});
    tick({&host, &member}, 16);
    // Both games' maker made its turret at its first update: slot 700 in each, unkeyed.
    const mp::MobyState turret = moby(700, -1, 872, mp::kMobyUpdates | mp::kMobyCreature, 40.0f);

    // Both games hold the same enemy and turret.
    for (Player* p : {&host, &member}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {
            moby(0, 0, 300, mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature, 10.0f), turret
        };
    }

    // A second lets the world sync and the turrets be matched up.
    for (int i = 0; i < 20; ++i) {
        tick({&host, &member}, 50);
    }

    CHECK(member.world.spawned() == 1);
    CHECK(
        std::count(member.game.world_calls.begin(), member.game.world_calls.end(), "spawn 872") == 0
    );
    CHECK(
        std::count_if(
            member.game.level.begin(),
            member.game.level.end(),
            [](const mp::MobyState& m) { return m.oclass == 872; }
        )
        == 1
    );
    CHECK(member.game.drives.count(700) == 1);

    // Its copy too far from the host's, whose maker moved: the host's is made, its own goes.
    Player host2(1), member2(2);
    host2.session.handle(info(both));
    member2.session.handle(info(both));
    host2.coop.choose({}, "New game");
    CHECK(start_ready(host2));
    route({&host2, &member2});
    tick({&host2, &member2}, 16);

    // Both games hold the same enemy.
    for (Player* p : {&host2, &member2}) {
        p->game.now = {mp::kPhasePlaying, 0, 2};
        p->game.level = {
            moby(0, 0, 300, mp::kMobyUpdates | mp::kMobyPlaced | mp::kMobyCreature, 10.0f)
        };
    }

    host2.game.level.push_back(moby(700, -1, 872, mp::kMobyUpdates | mp::kMobyCreature, 500.0f));
    member2.game.level.push_back(moby(700, -1, 872, mp::kMobyUpdates | mp::kMobyCreature, 40.0f));

    // A second lets the world sync.
    for (int i = 0; i < 20; ++i) {
        tick({&host2, &member2}, 50);
    }

    CHECK(
        std::count(member2.game.world_calls.begin(), member2.game.world_calls.end(), "spawn 872")
        == 1
    );
    CHECK(
        std::count_if(
            member2.game.world_calls.begin(),
            member2.game.world_calls.end(),
            [](const std::string& c) { return c.rfind("kill 700", 0) == 0; }
        )
        == 1
    );
}

void run_world_tests() {
    a_member_takes_over_its_own_copy_of_what_the_level_spawned();
    a_placed_moby_hatched_is_shared_as_a_spawned_one();
    a_hit_that_makes_no_sense_is_refused();
    a_joiners_save_leaves_out_missions_its_load_would_miss_mobys_for();
    world_bytes();
    the_world_is_the_hosts();
    the_hosts_hidden_mobys_are_hidden_here();
    the_hosts_solid_mobys_are_solid_here();
    a_members_crank_turns_the_hosts();
    a_figure_stands_on_its_platform();
    the_hosts_shots_and_debris_show_here();
    a_lift_sees_the_member_on_it();
    a_solved_trespasser_is_solved_everywhere();
    the_despawn_log_says_who_and_why();
    the_world_logs_its_despawns();
    the_verbose_log_traces_a_pause();
}

}  // namespace mpt
