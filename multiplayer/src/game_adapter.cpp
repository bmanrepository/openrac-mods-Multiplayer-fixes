// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The multiplayer mod's game (game_adapter.hpp).

#include "game_adapter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>

#include "mod_state.hpp"
#include "save_check.hpp"

namespace mpmod {

// Where each disc keeps the progress a party shares (progress.hpp; rac1-decomp's names, the US
// addresses from OpenRAC's versionmap): item_available (40 bytes, a byte an item), the gold bolts
// (gold_bolts_collected, 4 a level), level_available (the planets, 20), and the game's own GiveItem
// (grant_inventory_item) and UnlockPlanet (unlock_planet). For a quiet give: the planets in order
// of unlocking (gGalaxyList, a word each) and GiveItem's banner text per item, then per item
// already had (item_pickup_banner_ids, 37 + 37 words in level 0's program, -1 for none).
struct ProgressDisc {
    const char* version;          // The disc's version string.
    openrac::gaddr items;         // The item_available table.
    openrac::gaddr gold;          // The gold bolts.
    openrac::gaddr planets;       // The level_available table.
    const char* give_item;        // The symbol of the game's GiveItem.
    const char* unlock_planet;    // The symbol of the game's UnlockPlanet.
    openrac::gaddr planet_order;  // The order of unlocking (gGalaxyList).
    openrac::gaddr item_banners;  // GiveItem's banner words.
    openrac::gaddr moby_array;    // The word holding the level's moby array's address.
    openrac::gaddr hero;          // The hero (g_hero).
};

// One row for each disc version the progress places are known for.
constexpr ProgressDisc kProgressDiscs[] = {
    {"pal",
     0x0013D5C8u,
     0x0014BFC0u,
     0x0013DE48u,
     "func_L00_002618D8",
     "func_L00_00261848",
     0x0013D618u,
     0x001B06C0u,
     0x00160018u,
     0x0013F450u},
    {"ntsc",
     0x0013D4C0u,
     0x0014BEC0u,
     0x0013DD40u,
     "FUN_L00_00260860",
     "FUN_L00_002607d0",
     0x0013D510u,
     0x001B0340u,
     0x0015FF18u,
     0x0013F350u},
};

// GiveItem's table: this many items, then as many again for an item already had.
constexpr int kBannerItems = 37;

mp::GameStatus ModGame::status() {
    const openrac_play_status s = mod_.play_status();
    return {s.phase, s.level, s.loads, mod_.scene_playing(), s.levels};
}

bool ModGame::save_usable(const mp::Bytes& save) {
    const mp::SaveFault fault = mp::check_save(save);

    // A save the check refuses is logged with the reason.
    if (fault != mp::SaveFault::kNone) {
        mod_.warn(std::string("multiplayer: a save was refused: ") + mp::save_fault_name(fault));
    }

    return fault == mp::SaveFault::kNone;
}

std::uint32_t ModGame::sim_digest(int level) {
    return mod_.sim_digest(level);
}

bool ModGame::start(int level, const mp::Bytes& save) {
    return mod_.play_start(level, save) == OPENRAC_HOOK_OK;
}

bool ModGame::has_card_filter() {
    return mod_.has_save_filter() && mod_.has_card_notes();
}

bool ModGame::card_filter(int mode) {
    // Only the redirect mode names the co-op's folder.
    return mod_.card_filter(mode, mode == mp::kCardRedirect ? mp::kCoFolder : "");
}

void ModGame::card_slot(int slot) {
    mod_.card_slot_hint(slot);
}

bool ModGame::card_write(int slot, const mp::Bytes& save) {
    return mod_.coop_save_write(slot, save);
}

mp::Bytes ModGame::card_read(int slot) {
    return mod_.save_read2(mp::kCoFolder, slot);
}

std::uint32_t ModGame::card_saves() {
    return mod_.card_saves();
}

std::string ModGame::card_note(int slot) {
    return mod_.card_note_read(mp::kCoFolder, slot);
}

void ModGame::card_note_write(int slot, const std::string& text) {
    mod_.card_note_write(slot, text);
}

std::int64_t ModGame::wall_seconds() {
    return static_cast<std::int64_t>(std::time(nullptr));
}

#ifdef MULTIPLAYER_BOT
bool ModGame::game_save() {
    // memcard_Save(0, -1), as a gold bolt's pickup calls it.
    const ProgressDisc* disc = progress_disc();
    // The two discs name this function differently; the PAL one is the disc with the PAL gold
    // address.
    const char* name = disc == nullptr             ? nullptr
                       : disc->gold == 0x0014BFC0u ? "func_0020BFC8"
                                                   : "FUN_0020b178";
    const auto save = name != nullptr
                          ? mod_.function<std::int32_t (*)(std::int32_t, std::int32_t)>(name)
                          : nullptr;

    if (save == nullptr) {
        return false;
    }

    save(0, -1);
    return true;
}
#endif

bool ModGame::travel(int level) {
    return mod_.play_travel(level) == OPENRAC_HOOK_OK;
}

bool ModGame::ship_takeoff(int level) {
    // The game's travel takes a level of its own only: another number reads past its tables.
    if (level < 0 || level >= mod_.play_status().levels) {
        return false;
    }

    const ProgressDisc* disc = progress_disc();
    // The two discs name this function differently; the PAL one is the disc with the PAL gold
    // address.
    const char* name = disc == nullptr             ? nullptr
                       : disc->gold == 0x0014BFC0u ? "func_L00_00290030"
                                                   : "FUN_L00_0028ed58";
    const auto travel_to = name != nullptr ? mod_.function<void (*)(std::int32_t)>(name) : nullptr;

    if (travel_to == nullptr) {
        return false;
    }

    travel_to(level);
    return true;
}

mp::Bytes ModGame::capture() {
    return mod_.save_capture();
}

bool ModGame::hero(mp::Pose& out) {
    openrac_pose p{};

    if (!mod_.hero_pose(p)) {
        return false;
    }

    out = from_sdk(p);
    openrac_held held{};

    // A port without the pieces: the pose wears nothing.
    if (mod_.hero_held(held)) {
        held_from_sdk(held, out);
    }

    return true;
}

int ModGame::figure_create() {
    return mod_.figure_create();
}

bool ModGame::figure_pose(int id, const mp::Pose& pose) {
    if (!mod_.figure_pose(id, to_sdk(pose))) {
        return false;
    }

    // Held pieces go only to a port that has them.
    if (mod_.has_held()) {
        mod_.figure_held(id, held_to_sdk(pose));
    }

    return true;
}

std::vector<mp::Shot> ModGame::hero_shots() {
    std::vector<mp::Shot> out;

    // A port with the second shot call reports flags, a target and the extra vectors too.
    if (mod_.has_shots2()) {
        for (const openrac_shot2& s : mod_.hero_shots2()) {
            mp::Shot shot;
            shot.item = s.item;
            std::copy(s.position, s.position + 3, shot.position);
            std::copy(s.velocity, s.velocity + 3, shot.velocity);
            std::copy(s.aim, s.aim + 4, shot.aim);
            shot.flags = s.flags;
            shot.target_key = s.target_key;
            std::copy(s.velocity2, s.velocity2 + 3, shot.velocity2);
            std::copy(s.aux, s.aux + 4, shot.aux);
            out.push_back(shot);
        }

        return out;
    }

    for (const openrac_shot& s : mod_.hero_shots()) {
        mp::Shot shot;
        shot.item = s.item;
        std::copy(s.position, s.position + 3, shot.position);
        std::copy(s.velocity, s.velocity + 3, shot.velocity);
        std::copy(s.aim, s.aim + 4, shot.aim);
        out.push_back(shot);
    }

    return out;
}

bool ModGame::figure_shot(int id, const mp::Shot& shot) {
    // A port with the second shot call takes those fields too.
    if (mod_.has_shots2()) {
        openrac_shot2 s{};
        s.size = sizeof s;
        s.item = shot.item;
        std::copy(shot.position, shot.position + 3, s.position);
        std::copy(shot.velocity, shot.velocity + 3, s.velocity);
        std::copy(shot.aim, shot.aim + 4, s.aim);
        s.flags = shot.flags;
        s.target_key = shot.target_key;
        std::copy(shot.velocity2, shot.velocity2 + 3, s.velocity2);
        std::copy(shot.aux, shot.aux + 4, s.aux);
        return mod_.figure_shot2(id, s);
    }

    openrac_shot s{};
    s.size = sizeof s;
    s.item = shot.item;
    std::copy(shot.position, shot.position + 3, s.position);
    std::copy(shot.velocity, shot.velocity + 3, s.velocity);
    std::copy(shot.aim, shot.aim + 4, s.aim);
    return mod_.figure_shot(id, s);
}

void ModGame::figure_remove(int id) {
    mod_.figure_remove(id);
}

std::vector<mp::MobyState> ModGame::mobys() {
    std::vector<mp::MobyState> out;
    const auto add = [&out](const auto& m, int mission) {
        mp::MobyState s;
        s.slot = m.slot;
        s.key = m.key;
        s.oclass = m.oclass;
        s.flags = m.flags;
        s.state = m.state;
        s.mission = mission;
        std::copy(m.position, m.position + 3, s.pose.position);
        std::copy(m.rotation, m.rotation + 3, s.pose.rotation);
        s.pose.scale = m.scale;
        s.pose.seq = m.seq;
        s.pose.frame = m.frame;
        s.pose.next_frame = m.next_frame;
        s.pose.anim_time = m.anim_time;
        s.pose.anim_speed = m.anim_speed;
        out.push_back(s);
    };

    // A port with the second moby list reports each moby's mission; the first list has none, so -1.
    if (mod_.has_moby_list2()) {
        for (const openrac_moby2& m : mod_.moby_list2()) {
            add(m, m.mission);
        }
    } else {
        for (const openrac_moby& m : mod_.moby_list()) {
            add(m, -1);
        }
    }

    return out;
}

// --- WP-DEATH ---
bool ModGame::can_revive() {
    return mod_.has_hero_place();
}

void ModGame::hold_death(bool on) {
    mod_.hero_revive(nullptr, on ? OPENRAC_REVIVE_HOLD : OPENRAC_REVIVE_LET_GO);
}

bool ModGame::revive() {
    return mod_.hero_revive();
}

bool ModGame::respawn() {
    return mod_.hero_revive(nullptr, OPENRAC_REVIVE_RESPAWN);
}

bool ModGame::mission_row(int level, std::uint8_t* out) {
    static_assert(mp::kMissions == OPENRAC_MISSION_STATE_SIZE);
    std::uint8_t row[OPENRAC_MISSION_STATE_SIZE] = {};

    if (!mod_.mission_state_read(level, row)) {
        return false;
    }

    std::copy(row, row + OPENRAC_MISSION_STATE_SIZE, out);
    return true;
}

// --- end WP-DEATH ---

bool ModGame::mission_clear(int level, const std::uint8_t* flags) {
    std::uint8_t row[OPENRAC_MISSION_STATE_SIZE] = {};
    std::copy(flags, flags + OPENRAC_MISSION_STATE_SIZE, row);
    return mod_.mission_state_clear(level, row);
}

bool ModGame::mission_set(int level, const std::uint8_t* flags) {
    std::uint8_t row[OPENRAC_MISSION_STATE_SIZE] = {};
    std::copy(flags, flags + OPENRAC_MISSION_STATE_SIZE, row);
    return mod_.mission_state_write(level, row);
}

int ModGame::moby_slot(int key) {
    return mod_.moby_slot(key);
}

bool ModGame::moby_drive(int slot, bool on) {
    return mod_.moby_drive(slot, on);
}

bool ModGame::moby_pose(int slot, const mp::Pose& pose) {
    return pose_carrying(slot, pose);
}

bool ModGame::moby_kill(int slot) {
    return mod_.moby_kill(slot);
}

bool ModGame::moby_hide(int slot, bool hidden) {
    return mod_.moby_hide(slot, hidden);
}

namespace {

// A moby in the game's memory (rac1-decomp's struct Moby, 0x100 bytes): its class header at +0x24,
// its collision at +0x94 (0: none; the collision queries pass over it), its class number at +0xA6.
// The class header keeps the class's collision at +0x10, which the game copies to the moby.
constexpr openrac::gaddr kMobyBytes = 0x100u;

// Whether `bytes` at the game address `a` lie in the console's main memory (32 MiB), above its
// first page. The SDK's Memory reads and writes wherever it is told: a pointer read from the game
// that is not one (a slot not holding a moby, a level mid-load) would have the mod read or write
// outside game memory, and the port would crash. Every address this file builds from a pointer it
// read is checked here first.
constexpr openrac::gaddr kGameRamEnd = 0x02000000u;
constexpr openrac::gaddr kGameRamStart = 0x00001000u;
bool in_ram(openrac::gaddr a, openrac::gaddr bytes) {
    return a >= kGameRamStart && a < kGameRamEnd && bytes <= kGameRamEnd - a;
}
constexpr openrac::gaddr kMobyClassHeader = 0x24u;
constexpr openrac::gaddr kMobyCollision = 0x94u;
constexpr openrac::gaddr kMobyClass = 0xA6u;
constexpr openrac::gaddr kClassCollision = 0x10u;
// Its state byte at +0x20, its heading at +0x48 (rotation's z), its own variables at +0x78. A bolt
// crank keeps how far it is turned in the first word of its variables.
constexpr openrac::gaddr kMobyState = 0x20u;
constexpr openrac::gaddr kMobyYaw = 0x48u;
constexpr openrac::gaddr kMobyVars = 0x78u;

}  // namespace

openrac::gaddr ModGame::moby_address(int slot, int oclass) {
    const ProgressDisc* disc = progress_disc();

    // Only with the player in a level: under a menu the game may have another moby array up.
    if (disc == nullptr || slot < 0 || mod_.play_status().phase != mp::kPhasePlaying) {
        return 0;
    }

    const openrac::Memory memory = mod_.memory();
    const auto base = memory.read<std::uint32_t>(mod_.relocate(disc->moby_array));
    const openrac::gaddr moby = base + static_cast<openrac::gaddr>(slot) * kMobyBytes;

    // A moby array, and a moby in it, in game memory (a slot past any sane count reads nothing).
    if (!in_ram(base, kMobyBytes) || slot > 0xFFFF || !in_ram(moby, kMobyBytes)) {
        return 0;
    }

    // The slot must hold the moby the listing named: its class, read back (-1: any class, for a
    // slot the port has just answered for).
    if (base == 0
        || (oclass >= 0 && static_cast<int>(memory.read<std::int16_t>(moby + kMobyClass)) != oclass)) {
        return 0;
    }

    return moby;
}

int ModGame::moby_solid(int slot, int oclass) {
    const openrac::gaddr moby = moby_address(slot, oclass);
    return moby == 0 ? -1 : (mod_.memory().read<std::uint32_t>(moby + kMobyCollision) != 0 ? 1 : 0);
}

namespace {

// A moving platform (rac1-decomp's get_moby_pvars_link: flag 0x20, the word at its variables +8)
// keeps how it moved this frame where its update writes it (update_entity_matrix): the turn, as
// angles, at +0x00 and the step at +0x10. The game moves a hero standing on it by those. A driven
// moby's update does not run, so they stayed as they were when it was first driven: the hero on a
// member's copy was not carried (and slid off), or was pushed on by a step it no longer took.
constexpr std::uint16_t kMobyCarries = 0x20;
constexpr openrac::gaddr kMobyFlags = 0x34u;
constexpr openrac::gaddr kMobyPosition = 0x10u;
constexpr openrac::gaddr kMobyRotation = 0x40u;
constexpr openrac::gaddr kCarryTurn = 0x00u;
constexpr openrac::gaddr kCarryStep = 0x10u;
// A step longer than this (a moby put somewhere, not moved) carries nobody.
constexpr float kCarryMaxStep = 3.0f;

// `a` - `b` as an angle between -pi and pi.
float turn_between(float a, float b) {
    constexpr float kPi = 3.14159265f;
    float d = std::fmod(a - b, 2.0f * kPi);
    d = d > kPi ? d - 2.0f * kPi : (d < -kPi ? d + 2.0f * kPi : d);
    return d;
}

}  // namespace

bool ModGame::pose_carrying(int slot, const mp::Pose& pose) {
    const openrac::gaddr moby = moby_address(slot, -1);
    const openrac::Memory memory = mod_.memory();
    openrac::gaddr carry = 0;
    float was_at[3] = {0, 0, 0};
    float was_turned[3] = {0, 0, 0};

    // A moby that carries what stands on it: where it was before it is put in this pose.
    if (moby != 0 && (memory.read<std::uint16_t>(moby + kMobyFlags) & kMobyCarries) != 0) {
        const auto vars = memory.read<std::uint32_t>(moby + kMobyVars);
        carry = in_ram(vars, 12) ? memory.read<std::uint32_t>(vars + 8) : 0u;

        // The record is written whole (two vectors): it must lie in game memory.
        if (!in_ram(carry, 0x20)) {
            carry = 0;
        }

        for (openrac::gaddr i = 0; carry != 0 && i < 3; ++i) {
            was_at[i] = memory.read<float>(moby + kMobyPosition + 4 * i);
            was_turned[i] = memory.read<float>(moby + kMobyRotation + 4 * i);
        }
    }

    const bool posed = mod_.moby_pose(slot, moby_of(pose));

    // The moby at that address is the one just posed (its position is the pose's): else the
    // address is not this slot's moby, and nothing is written.
    if (posed && carry != 0) {
        for (openrac::gaddr i = 0; i < 3; ++i) {
            const float at = memory.read<float>(moby + kMobyPosition + 4 * i);

            if (!(std::fabs(at - pose.position[i]) < 0.01f)) {
                carry = 0;
            }
        }
    }

    // The step and turn it took, written where its own update would: a hero on it moves with it.
    if (posed && carry != 0) {
        float step[3];
        float turn[3];
        float length2 = 0;

        for (openrac::gaddr i = 0; i < 3; ++i) {
            step[i] = memory.read<float>(moby + kMobyPosition + 4 * i) - was_at[i];
            turn[i] = turn_between(memory.read<float>(moby + kMobyRotation + 4 * i), was_turned[i]);
            length2 += step[i] * step[i];
        }

        const bool jumped = !(length2 <= kCarryMaxStep * kCarryMaxStep);

        for (openrac::gaddr i = 0; i < 3; ++i) {
            memory.write<float>(carry + kCarryStep + 4 * i, jumped ? 0.0f : step[i]);
            memory.write<float>(carry + kCarryTurn + 4 * i, jumped ? 0.0f : turn[i]);
        }

        memory.write<float>(carry + kCarryStep + 12, 0.0f);
        memory.write<float>(carry + kCarryTurn + 12, 0.0f);
    }

    return posed;
}

namespace {

// The hero's ground moby (rac1-decomp's Hero.ground_moby, +0x2FC): 0 for the level's ground; and
// his frames off the ground (Hero.air_frames, +0x30E): 0 on it.
constexpr openrac::gaddr kHeroGroundMoby = 0x2FCu;
constexpr openrac::gaddr kHeroAirFrames = 0x30Eu;

}  // namespace

bool ModGame::hero_ground_swap(int slot, std::uint32_t& was) {
    const ProgressDisc* disc = progress_disc();
    const openrac::gaddr moby = moby_address(slot, -1);

    // Only on a disc this mod knows, for a moby there.
    if (disc == nullptr || moby == 0) {
        return false;
    }

    const openrac::Memory memory = mod_.memory();
    const openrac::gaddr hero = mod_.relocate(disc->hero);
    was = memory.read<std::uint32_t>(hero + kHeroGroundMoby);
    memory.write<std::uint32_t>(hero + kHeroGroundMoby, moby);
    // On the ground for the update; the stand-in's end puts his air counts back (hero_grab.c).
    memory.write<std::int16_t>(hero + kHeroAirFrames, 0);
    return true;
}

void ModGame::hero_ground_put_back(std::uint32_t was) {
    const ProgressDisc* disc = progress_disc();

    if (disc != nullptr) {
        mod_.memory().write<std::uint32_t>(mod_.relocate(disc->hero) + kHeroGroundMoby, was);
    }
}

int ModGame::hero_ground_slot() {
    const ProgressDisc* disc = progress_disc();

    // Only with the player in a level, on a disc this mod knows.
    if (disc == nullptr || mod_.play_status().phase != mp::kPhasePlaying) {
        return -1;
    }

    const auto moby =
        mod_.memory().read<std::uint32_t>(mod_.relocate(disc->hero) + kHeroGroundMoby);
    return moby != 0 ? mod_.moby_slot_of(moby) : -1;
}

bool ModGame::moby_place(int slot, int oclass, float* at, float& yaw) {
    const openrac::gaddr moby = moby_address(slot, oclass);

    // Not that moby there.
    if (moby == 0) {
        return false;
    }

    const openrac::Memory memory = mod_.memory();

    for (openrac::gaddr i = 0; i < 3; ++i) {
        at[i] = memory.read<float>(moby + kMobyPosition + 4 * i);
    }

    yaw = memory.read<float>(moby + kMobyYaw);
    return true;
}

int ModGame::moby_state(int slot, int oclass) {
    const openrac::gaddr moby = moby_address(slot, oclass);
    return moby == 0 ? -1 : mod_.memory().read<std::uint8_t>(moby + kMobyState);
}

bool ModGame::moby_set_state(int slot, int oclass, std::uint8_t state) {
    const openrac::gaddr moby = moby_address(slot, oclass);

    if (moby == 0) {
        return false;
    }

    mod_.memory().write<std::uint8_t>(moby + kMobyState, state);
    return true;
}

bool ModGame::crank_read(int slot, int oclass, mp::CrankState& out) {
    const openrac::gaddr moby = moby_address(slot, oclass);
    const openrac::Memory memory = mod_.memory();
    const auto vars = moby != 0 ? memory.read<std::uint32_t>(moby + kMobyVars) : 0u;

    // A crank with no variables (one the level left bare), or none in game memory: nothing to read.
    if (!in_ram(vars, 4)) {
        return false;
    }

    out.state = memory.read<std::uint8_t>(moby + kMobyState);
    out.progress = memory.read<float>(vars);
    out.yaw = memory.read<float>(moby + kMobyYaw);
    return true;
}

bool ModGame::crank_write(int slot, int oclass, const mp::CrankState& in) {
    const openrac::gaddr moby = moby_address(slot, oclass);
    const openrac::Memory memory = mod_.memory();
    const auto vars = moby != 0 ? memory.read<std::uint32_t>(moby + kMobyVars) : 0u;

    // As above: no variables (or none in game memory), nothing to write.
    if (!in_ram(vars, 4)) {
        return false;
    }

    memory.write<std::uint8_t>(moby + kMobyState, in.state);
    memory.write<float>(vars, in.progress);
    memory.write<float>(moby + kMobyYaw, in.yaw);
    return true;
}

bool ModGame::moby_make_solid(int slot, int oclass) {
    const openrac::gaddr moby = moby_address(slot, oclass);
    const openrac::Memory memory = mod_.memory();

    // Not that moby, or already solid: nothing to do.
    if (moby == 0 || memory.read<std::uint32_t>(moby + kMobyCollision) != 0) {
        return false;
    }

    const auto header = memory.read<std::uint32_t>(moby + kMobyClassHeader);
    const auto collision =
        in_ram(header, kClassCollision + 4) ? memory.read<std::uint32_t>(header + kClassCollision) : 0u;

    // A class with no collision of its own has none to give (nor one outside game memory, which
    // the game's own collision queries would then read).
    if (!in_ram(collision, 4)) {
        return false;
    }

    memory.write<std::uint32_t>(moby + kMobyCollision, collision);
    return true;
}

bool ModGame::moby_deletion(int slot, int& by, int& by_class, bool& by_mod) {
    openrac_moby_deletion d{};

    if (!mod_.moby_deletion(slot, d)) {
        return false;
    }

    by = d.by;
    by_class = d.by_class;
    by_mod = d.by_mod != 0;
    return true;
}

bool ModGame::camera(float* xyz) {
    float at[3] = {0, 0, 0};

    if (!mod_.camera_position(at)) {
        return false;
    }

    std::copy(at, at + 3, xyz);
    return true;
}

bool ModGame::level_line(const float* from, const float* to, bool& blocked) {
    return mod_.level_line(from, to, blocked);
}

bool ModGame::moby_run(int slot, mp::MobyRun& out) {
    openrac_moby_run r{};

    if (!mod_.moby_run(slot, r)) {
        return false;
    }

    out.runs = r.runs;
    std::copy(r.camera, r.camera + 3, out.camera);
    out.menu_ticks = r.menu_ticks;
    out.menu = r.menu;
    std::copy(r.level_camera, r.level_camera + 3, out.level_camera);
    out.level_mode = r.level_mode;
    out.context = r.context;
    out.update_dist = r.update_dist;
    out.draw_dist = r.draw_dist;
    out.drawn = r.drawn;
    out.ran = r.ran;
    out.distance = r.distance;
    return true;
}

int ModGame::moby_spawn(int oclass, const mp::Pose& pose) {
    return mod_.moby_spawn(oclass, moby_of(pose));
}

int ModGame::figure_slot(int id) {
    return mod_.figure_slot(id);
}

bool ModGame::stand_in(const float* position, int figure) {
    return mod_.hero_stand_in(position, figure);
}

bool ModGame::can_hold() {
    return mod_.has_hero_hold();
}

bool ModGame::stand_in_as(const mp::StandIn& as, int figure) {
    openrac_stand_in in{};
    std::copy(as.position, as.position + 3, in.position);
    in.state = as.state;
    in.health = as.health;
    in.flags = as.flags;
    return mod_.hero_stand_in_as(in, figure);
}

bool ModGame::stand_in_read(mp::StandIn& out) {
    openrac_stand_in did{};

    if (!mod_.hero_stand_in_read(did)) {
        return false;
    }

    std::copy(did.position, did.position + 3, out.position);
    out.yaw = did.yaw;
    out.state = did.state;
    out.health = did.health;
    out.flags = did.flags;
    return true;
}

bool ModGame::grab(int animation, std::uint32_t flags) {
    return mod_.hero_grab(animation, flags);
}

bool ModGame::hold_at(const float* position, float yaw) {
    const float at[3] = {position[0], position[1], position[2]};
    return mod_.hero_hold_at(at, yaw);
}

bool ModGame::let_go() {
    return mod_.hero_release();
}

bool ModGame::hit(const mp::Hit& h) {
    openrac_hit out{};
    out.victim = h.victim;
    out.attacker = h.attacker;
    out.mask = h.mask;
    out.damage = h.damage;
    std::copy(h.position, h.position + 3, out.position);
    std::copy(h.velocity, h.velocity + 3, out.velocity);
    return mod_.moby_hit(out);
}

void ModGame::eyes(const std::vector<float>& xyz) {
    mod_.play_eyes(xyz);
}

int ModGame::bolts(int add) {
    return mod_.bolts(add);
}

bool ModGame::shared_read(int tag, mp::Bytes& out) {
    return mp::in_level(mod_.play_status().phase) && mod_.shared_read(tag, out);
}

bool ModGame::shared_give(int tag, const mp::Bytes& data) {
    return mod_.shared_give(tag, data);
}

bool ModGame::progress(mp::ProgressBits& out) {
    const ProgressDisc* disc = progress_disc();

    // A disc this mod does not know, or a game outside a level, has no progress to read.
    if (disc == nullptr || !mp::in_level(mod_.play_status().phase)) {
        return false;
    }

    const openrac::Memory memory = mod_.memory();
    read_bytes(memory, mod_.relocate(disc->items), out.items.data(), out.items.size());
    read_bytes(memory, mod_.relocate(disc->gold), out.gold.data(), out.gold.size());
    read_bytes(memory, mod_.relocate(disc->planets), out.planets.data(), out.planets.size());
    return true;
}

bool ModGame::give_item(int id) {
    const ProgressDisc* disc = progress_disc();
    const auto give = disc != nullptr
                          ? mod_.function<void (*)(std::int32_t, std::int32_t)>(disc->give_item)
                          : nullptr;

    if (give == nullptr) {
        return false;
    }

    // A joiner's: GiveItem as ever (its ammo, slot lists and marks), with no banner for this call:
    // it shows none for a word of -1.
    const bool quiet = quiet_ && id >= 0 && id < kBannerItems;
    const openrac::Memory memory = mod_.memory();
    const openrac::gaddr banners = quiet ? mod_.relocate_level(0, disc->item_banners) : 0;
    const openrac::gaddr first = banners + static_cast<openrac::gaddr>(id) * 4u;
    const openrac::gaddr again = banners + static_cast<openrac::gaddr>(id + kBannerItems) * 4u;
    const std::int32_t first_text = quiet ? memory.read<std::int32_t>(first) : -1;
    const std::int32_t again_text = quiet ? memory.read<std::int32_t>(again) : -1;

    // Blank this item's banner words for the call.
    if (quiet) {
        memory.write<std::int32_t>(first, -1);
        memory.write<std::int32_t>(again, -1);
    }

    // Another player's item, as it is: no mod makes it something else here.
    mod_.party_replay(true);
    give(id, 0);
    mod_.party_replay(false);

    // Put the banner words back as they were.
    if (quiet) {
        memory.write<std::int32_t>(first, first_text);
        memory.write<std::int32_t>(again, again_text);
    }

    return true;
}

bool ModGame::give_gold_bolt(int index) {
    const ProgressDisc* disc = progress_disc();

    // A disc this mod does not know, or a bolt past the gold bolts, is refused.
    if (disc == nullptr || index < 0 || index >= static_cast<int>(mp::kProgressGoldBolts)) {
        return false;
    }

    mod_.memory()
        .write<std::uint8_t>(mod_.relocate(disc->gold) + static_cast<openrac::gaddr>(index), 1);
    return true;
}

bool ModGame::unlock_planet(int planet) {
    const ProgressDisc* disc = progress_disc();

    // A joiner's: UnlockPlanet less its message, the planet marked and next in the order of
    // unlocking.
    if (quiet_ && disc != nullptr && planet >= 0
        && planet < static_cast<int>(mp::kProgressPlanets)) {
        const openrac::Memory memory = mod_.memory();
        const openrac::gaddr planets = mod_.relocate(disc->planets);
        int count = 0;

        // The planets already unlocked are counted: the new one goes next in the order.
        for (int i = 0; i < static_cast<int>(mp::kProgressPlanets); ++i) {
            count +=
                memory.read<std::uint8_t>(planets + static_cast<openrac::gaddr>(i)) != 0 ? 1 : 0;
        }

        // A planet already marked keeps its place in the order.
        if (memory.read<std::uint8_t>(planets + static_cast<openrac::gaddr>(planet)) == 0) {
            memory.write<std::uint8_t>(planets + static_cast<openrac::gaddr>(planet), 1);
            memory.write<std::int32_t>(
                mod_.relocate(disc->planet_order) + static_cast<openrac::gaddr>(count) * 4u, planet
            );
        }

        return true;
    }

    const auto unlock =
        disc != nullptr ? mod_.function<void (*)(std::int32_t)>(disc->unlock_planet) : nullptr;

    if (unlock == nullptr) {
        return false;
    }

    mod_.party_replay(true);
    unlock(planet);
    mod_.party_replay(false);
    return true;
}

// --- WP-JOIN ---
bool ModGame::can_place() {
    return mod_.has_hero_place();
}

bool ModGame::place(const float* position, float yaw, bool beside) {
    const float at[3] = {position[0], position[1], position[2]};
    return mod_
        .hero_place(at, yaw, OPENRAC_PLACE_INVULNERABLE | (beside ? OPENRAC_PLACE_BESIDE : 0u));
}

std::string ModGame::level_name(int level) {
    return mod_.level_name(level);
}

// --- end WP-JOIN ---

mp::ModList ModGame::mod_list() {
    mp::ModList list;
    list.multiplayer = kModVersion;
    list.openrac = std::string(mod_.openrac_version());
    list.disc = std::string(mod_.version());
    // A port that does not say: the disc itself, so that only the same disc plays together.
    list.family = mod_.world_family();

    if (list.family.empty()) {
        list.family = list.disc;
    }

    list.key = mod_.identity_key();

    // A key this game could not send again is none.
    if (!mp::valid_key(list.key)) {
        list.key.clear();
    }

    openrac_packs_info packs{};
    packs.size = sizeof packs;

    // A port without the packs call lists none.
    if (mod_.packs_info(packs)) {
        for (int i = 0; i < packs.count; ++i) {
            mp::PackInfo p;

            if (mod_.packs_entry(i, p.id, p.name, p.version, p.digest)) {
                list.packs.push_back(std::move(p));
            }
        }
    }

    // Every other mod of this run goes in the list.
    for (const openrac::ModEntry& e : mod_.mods()) {
        // Multiplayer is the build's own, not a mod to compare.
        if (e.id == "multiplayer") {
            continue;
        }

        mp::ModInfo m{e.id, e.name, e.version, e.party, {}};

        // A player's own mod is compared by nothing: its name is enough.
        if (m.counts()) {
            for (const openrac::ModSetting& s : mod_.mod_settings(e.index)) {
                m.settings.push_back(
                    {s.key, s.name, s.value, s.shown, mp::setting_party(e.id, s.party), s.is_default}
                );
            }
        }

        indices_[e.id] = e.index;
        list.mods.push_back(std::move(m));
    }

    return list;
}

std::vector<mp::PartyRules> ModGame::party_rules() {
    std::vector<mp::PartyRules> out;

    // Each mod that may publish rules, by id.
    for (const auto& [id, index] : indices_) {
        mp::Bytes data;
        std::uint32_t version = 0;

        // Only a mod with rules to publish is listed.
        if (mod_.party_rules_read(index, data, version)) {
            out.push_back({id, std::move(data), mod_.party_rules_text(index), version});
        }
    }

    return out;
}

bool ModGame::deliver_rules(const std::string& id, const mp::Bytes& data) {
    const auto it = indices_.find(id);
    return it != indices_.end() && mod_.party_rules_deliver(it->second, data);
}

bool ModGame::hand_over_rules(const std::string& id) {
    const auto it = indices_.find(id);
    // Not null, 0 bytes: the SDK's wrapper would make an empty vector null (none any more).
    static const std::uint8_t kNone = 0;
    return it != indices_.end() && mod_.has_party_rules()
           && mod_.api().party_rules_deliver(it->second, &kNone, 0) == OPENRAC_HOOK_OK;
}

void ModGame::overlay_pause(bool on) {
    mod_.play_overlay_pause(on);

    // The others' world goes on under the menu, in the picture too.
    if (on) {
        mod_.play_live_picture(true);
    }
}

void ModGame::skip() {
    mod_.play_skip();
}

bool ModGame::play_scene(int scene) {
    return mod_.play_scene(scene);
}

// --- WP-CAMERA ---
bool ModGame::camera_view(mp::CameraView& out) {
    return mod_.camera_script_view(out.eye, out.rotation, out.where, &out.stand_in);
}

bool ModGame::camera_play(int id) {
    return mod_.camera_script_play(id);
}

bool ModGame::camera_show(const float* eye, const float* rotation) {
    const float at[3] = {eye[0], eye[1], eye[2]};
    const float turned[3] = {rotation[0], rotation[1], rotation[2]};
    return mod_.camera_script_show(at, turned);
}

// --- end WP-CAMERA ---

openrac_moby ModGame::moby_of(const mp::Pose& p) {
    openrac_moby out{};
    out.size = sizeof out;
    std::copy(p.position, p.position + 3, out.position);
    std::copy(p.rotation, p.rotation + 3, out.rotation);
    out.scale = p.scale;
    out.seq = p.seq;
    out.frame = p.frame;
    out.next_frame = p.next_frame;
    out.anim_time = p.anim_time;
    out.anim_speed = p.anim_speed;
    return out;
}

mp::Pose ModGame::from_sdk(const openrac_pose& p) {
    mp::Pose out;
    out.level = p.level;
    std::copy(p.position, p.position + 3, out.position);
    std::copy(p.rotation, p.rotation + 3, out.rotation);
    out.scale = p.scale;
    std::copy(p.velocity, p.velocity + 3, out.velocity);
    out.state = p.state;
    out.health = p.health;
    out.item = p.item;
    out.seq = p.seq;
    out.frame = p.frame;
    out.next_frame = p.next_frame;
    out.anim_time = p.anim_time;
    out.anim_speed = p.anim_speed;
    out.flags = p.flags;
    return out;
}

void ModGame::held_from_sdk(const openrac_held& h, mp::Pose& out) {
    const auto count = static_cast<std::size_t>(
        std::clamp<std::int32_t>(h.count, 0, static_cast<std::int32_t>(mp::kHeldMax))
    );
    out.held_count = static_cast<std::uint32_t>(count);

    // Each piece the SDK reports is copied across.
    for (std::size_t i = 0; i < count; ++i) {
        const openrac_held_piece& s = h.pieces[i];
        mp::HeldPiece& d = out.held[i];
        d.slot = s.slot;
        d.part = s.part;
        d.item = s.item;
        d.oclass = s.oclass;
        d.joint = s.joint;
        d.flags = s.flags;
        std::copy(s.position, s.position + 3, d.position);
        std::copy(s.rotation, s.rotation + 3, d.rotation);
        d.seq = s.seq;
        d.frame = s.frame;
        d.next_frame = s.next_frame;
        d.anim_time = s.anim_time;
        d.anim_speed = s.anim_speed;
    }
}

openrac_held ModGame::held_to_sdk(const mp::Pose& p) {
    openrac_held h{};
    h.size = sizeof h;
    const std::size_t count = std::min<std::size_t>(p.held_count, OPENRAC_HELD_MAX);
    h.count = static_cast<std::int32_t>(count);

    // Each piece is copied across, up to the count.
    for (std::size_t i = 0; i < count; ++i) {
        const mp::HeldPiece& s = p.held[i];
        openrac_held_piece& d = h.pieces[i];
        d.slot = s.slot;
        d.part = s.part;
        d.item = s.item;
        d.oclass = s.oclass;
        d.joint = s.joint;
        d.flags = s.flags;
        std::copy(s.position, s.position + 3, d.position);
        std::copy(s.rotation, s.rotation + 3, d.rotation);
        d.seq = s.seq;
        d.frame = s.frame;
        d.next_frame = s.next_frame;
        d.anim_time = s.anim_time;
        d.anim_speed = s.anim_speed;
    }

    return h;
}

openrac_pose ModGame::to_sdk(const mp::Pose& p) {
    openrac_pose out{};
    out.size = sizeof out;
    out.level = p.level;
    std::copy(p.position, p.position + 3, out.position);
    std::copy(p.rotation, p.rotation + 3, out.rotation);
    out.scale = p.scale;
    std::copy(p.velocity, p.velocity + 3, out.velocity);
    out.state = p.state;
    out.health = p.health;
    out.item = p.item;
    out.seq = p.seq;
    out.frame = p.frame;
    out.next_frame = p.next_frame;
    out.anim_time = p.anim_time;
    out.anim_speed = p.anim_speed;
    out.flags = p.flags;
    return out;
}

bool ModGame::open_home() {
    return home != nullptr && home->open();
}

const ProgressDisc* ModGame::progress_disc() const {
    // The disc is found by its version string.
    for (const ProgressDisc& d : kProgressDiscs) {
        if (mod_.version() == d.version) {
            return &d;
        }
    }

    return nullptr;
}

void ModGame::read_bytes(
    const openrac::Memory& memory, openrac::gaddr at, std::uint8_t* out, std::size_t n
) {
    // The bytes are read one at a time through the game's memory.
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = memory.read<std::uint8_t>(at + static_cast<openrac::gaddr>(i));
    }
}

}  // namespace mpmod
