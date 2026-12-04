// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Playing together (coop.hpp): the host's PLAY and its save, LEVEL, WANT and the tick.

#include "coop.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "coop_util.hpp"

namespace mp {

using namespace coop_util;

std::string save_description(
    const std::string& planet, int gold_bolts, bool new_game, Language language
) {
    // The lobby and the lists say "New game" for a start with no save.
    if (new_game) {
        return translated("New game", language);
    }

    std::string text = planet.empty() ? translated("A save", language) : planet;

    // The gold bolts say how far a save has come, where the game has no percentage.
    if (gold_bolts > 0) {
        text += ", " + std::to_string(gold_bolts)
                + (gold_bolts == 1 ? translated(" gold bolt", language)
                                   : translated(" gold bolts", language));
    }

    return text;
}

Coop::Coop(Session& session, Game& game, std::function<std::uint64_t()> clock)
    : session_(session),
      game_(game),
      clock_(std::move(clock)) {
    // Without a clock of the caller's, the monotonic one.
    if (!clock_) {
        clock_ = now_ms;
    }
}

void Coop::choose(Bytes save, std::string description) {
    chosen_ = std::move(save);
    description_ = std::move(description);
}

std::string Coop::take_notice() {
    std::string out;
    out.swap(notice_);
    return out;
}

int Coop::figures() const {
    return static_cast<int>(std::count_if(remotes_.begin(), remotes_.end(), [](const auto& r) {
        return r.second.figure >= 0;
    }));
}

bool Coop::about_to_start(const Bytes& save) {
    return !starting_ || starting_(save);
}

bool Coop::starts_again() const {
    return session_.role().host() && play_ != 0 && host_played_
           && game_.status().phase == kPhaseFrontEnd;
}

bool Coop::can_start() const {
    return starts_again()
           || (session_.role().host() && play_ == 0 && game_.status().phase == kPhaseFrontEnd
               && session_.all_ready());
}

bool Coop::start() {
    // The host starts from the title when every member is ready, or starts again with its party
    // playing the last game (Starting again, coop.hpp).
    if (!can_start()) {
        return false;
    }

    // A save nobody could load: said here, before anyone is told of a game.
    if (!chosen_.empty() && !game_.save_usable(chosen_)) {
        notice_ = kBadSaveHost;
        log("refused the chosen save");
        return false;
    }

    // A game's id: any but 0 (none), new each time.
    const bool again = play_ != 0;
    clear_game();

    // A new start's saves are not the last one's: they go to a slot of their own.
    if (again && start_again_) {
        start_again_();
    }

    // The id mixes the clock with Knuth's multiplier and sets bit 0, so it is never 0.
    play_ = static_cast<std::int32_t>((clock_() * 2654435761u) | 1u);
    const int level = chosen_.empty() ? 0 : -1;

    // Only the first start opens the session's game; a start again is in the same one.
    if (!again) {
        session_.start();
    }

    send_play(kBroadcast, chosen_, level, false);
    told_.clear();

    // The members this PLAY went to are remembered as told.
    for (const Member& m : session_.members()) {
        // The host is not told of its own game.
        if (m.id != session_.id()) {
            told_.push_back(m.id);
        }
    }

    log("starting "
        + (chosen_.empty() ? std::string("a new game")
                           : "a save of " + std::to_string(chosen_.size()) + " bytes")
        + " for the party");

    // The host plays it too; a refusal (a save the game will not take) is said.
    if (!about_to_start(chosen_)) {
        notice_ = kNoCardFilter;
        log("not started: the party's saves cannot be kept apart from the card's");
        return false;
    }

    // The game refused the start, and the player sees "Can't start".
    if (!game_.start(level, chosen_)) {
        notice_ = "Can't start";
        return false;
    }

    start_ms_ = clock_();

    return true;
}

bool Coop::adopt() {
    const GameStatus status = game_.status();

    // Only the host of a party, standing in a level, can make that game the party's.
    if (!session_.in_party() || !session_.role().host() || !in_level(status.phase)) {
        return false;
    }

    // Again: nothing of the last game carries over, and its saves are not this one's.
    const bool again = play_ != 0;
    clear_game();

    // A new game of the party's saves to a slot of its own, as start() does.
    if (again && start_again_) {
        start_again_();
    }

    // A new id, and nobody told yet: tick_host gives each member the game as it is now.
    play_ = static_cast<std::int32_t>((clock_() * 2654435761u) | 1u);
    told_.clear();
    adopted_ = true;
    party_game_ = true;
    host_played_ = true;
    start_ms_ = clock_();
    log(std::string(again ? "playing again" : "playing") + " level " + std::to_string(status.level)
        + " for the party: the members join it");
    return true;
}

void Coop::ship_ready() {
    ship_held_ = false;

    // Only a departure being followed has a leave time to bring forward.
    if (leave_dest_ >= 0) {
        leave_at_ = std::min(leave_at_, clock_());
    }
}

bool Coop::start_blocked(int phase) const {
    // Held for the host's ship, a member's Start means ready and goes to no menu.
    if (phase == kPhasePlaying && ship_held()) {
        return true;
    }

    return (phase == kPhaseScene || phase == kPhaseLoading) && play_ != 0 && session_.in_party()
           && !session_.role().host() && !joining_;
}

void Coop::own_skip(int phase, std::uint64_t now) {
    // Held for the host's ship: ready.
    if (phase == kPhasePlaying && ship_held()) {
        log("ready to leave with the host's ship");
        ship_ready();
        return;
    }

    // A joiner waiting to be placed: in, where it stands.
    if (placing_ == PlaceFor::kJoin) {
        log("not waiting any longer: in where this game stands");
        end_place(now, "start pressed");
        return;
    }

    // Held for others: go on, or a vote to (coop_wait.cpp).
    if (phase == kPhasePlaying && hold_) {
        skip_wait(now);
        return;
    }

    // Only a scene or a movie (a load: the title leaving, the flight between planets), in a game
    // of the party's, once in a while.
    if ((phase != kPhaseScene && phase != kPhaseLoading) || play_ == 0 || !session_.in_party()
        || (own_skip_ms_ != 0 && now - own_skip_ms_ < kSkipMs) || joining_) {
        return;
    }

    own_skip_ms_ = now;

    // Only the host skips: a member's Start is taken out of its pad (start_blocked), and said so.
    if (!session_.role().host()) {
        skip_refused_until_ = now + kSkipRefusedMs;
        log("skip pressed here: only the host can skip, it plays on");
        return;
    }

    ++skip_sequence_;

    // What it was pressed in: the host's scene (by its sequence), a scene of this game's own, or a
    // movie; the others skip that one only.
    const GameStatus status = game_.status();
    note_phase(status);
    const std::uint16_t shared = phase == kPhaseScene ? shared_here(now, status) : 0;
    const std::uint8_t what = phase != kPhaseScene ? kSkipMovie
                              : shared != 0        ? kSkipShared
                                                   : kSkipOther;

    // The host's scene skipped is remembered, so it is not played again here.
    if (shared != 0) {
        party_skip_ = shared;
    }

    log("skip pressed here: the party skips it"
        + (shared != 0 ? std::string(" (the host's scene ") + std::to_string(shared) + ")"
                       : std::string()));
    // The sequence and the scene go as two bytes each, high byte first.
    const Bytes bytes = Writer()
                            .u8(static_cast<std::uint8_t>(GameKind::kSkip))
                            .i32(session_.id())
                            .u8(static_cast<std::uint8_t>(skip_sequence_ >> 8))
                            .u8(static_cast<std::uint8_t>(skip_sequence_))
                            .i32(play_)
                            .u8(what)
                            .u8(static_cast<std::uint8_t>(shared >> 8))
                            .u8(static_cast<std::uint8_t>(shared))
                            .bytes();
    session_.send_data(session_.role().host() ? kBroadcast : session_.host(), bytes);
}

bool Coop::movie_press(std::uint64_t now) {
    // Only for the movie the skip came in (the same load): never the next one, nor a scene.
    const GameStatus status = game_.status();
    note_phase(status);

    // On its way into a game that is on: whatever plays on the way, press after press.
    if (joining_ && status.phase == kPhaseLoading) {
        joining_press_ = !joining_press_;
        return joining_press_;
    }

    // The presses stop once the skip is over, the movie's load has gone, or the game left loading.
    if (movie_presses_ <= 0 || now >= skip_until_ || status.phase != kPhaseLoading
        || movie_load_ != load_instance_) {
        movie_presses_ = 0;
        return false;
    }

    // Pressed every other report: each press is a new one.
    --movie_presses_;
    return (movie_presses_ & 1) != 0;
}

void Coop::handle(std::int32_t sender, const Bytes& bytes) {
    // Nothing is read from an empty datagram, or from one outside a party.
    if (bytes.empty() || !session_.in_party()) {
        return;
    }

    const auto kind = static_cast<GameKind>(bytes[0]);

    // A POSE goes to its handler whole, kind byte included.
    if (kind == GameKind::kPose) {
        on_pose(sender, bytes);
        return;
    }

    // A SHOT goes to its handler whole, kind byte included.
    if (kind == GameKind::kShot) {
        on_shot(sender, bytes);
        return;
    }

    // A SHOTX goes to its handler whole, kind byte included.
    if (kind == GameKind::kShotX) {
        on_shotx(sender, bytes);
        return;
    }

    Reader r(bytes.data() + 1, bytes.size() - 1);
    const bool from_host = session_.role().from_host(sender);

    // POSES is the host's relay of everyone's poses.
    if (kind == GameKind::kPoses) {
        // A POSES from anyone but the host is dropped.
        if (from_host) {
            on_poses(sender, r);
        }

        return;
    }

    // The other kinds are read with a Reader past the kind byte.
    switch (kind) {
        case GameKind::kPlay: {
            const std::int32_t play = r.i32();
            const bool save = r.u8() != 0;
            const std::int32_t level = r.i32();
            const std::int32_t size = r.i32();
            const std::string build = r.left() > 0 ? r.str() : std::string();
            const bool joining = r.left() > 0 && r.u8() != 0;

            // The host's word only, whole, and a save of a size a game has.
            if (!from_host || !r.ok() || play == 0 || size < 0
                || static_cast<std::size_t>(size) > kMaxSaveBytes || (save && size == 0)) {
                return;
            }

            // Another build plays another game: refused, and said why (the lobby's page has it
            // in full: party_mods.hpp).
            if (build != build_) {
                clear_game();
                notice_ = "Games differ";
                log("refused the host's game: its build is " + build + ", this one " + build_);
                play_ = play;
                applied_ = play;  // not asked for again
                return;
            }

            // The host started again: nothing of the last game carries over.
            if (applied_ != 0 && applied_ != play) {
                clear_game();
            }

            play_ = play;
            pending_ = true;
            start_copied_ = false;
            pending_play_ = play;
            pending_level_ = level;
            pending_save_ = save;
            pending_joining_ = joining;
            expected_ = save ? static_cast<std::size_t>(size) : 0;
            received_ = 0;
            save_.assign(expected_, 0);
            notice_ = "Starting";
            log("the host's game: "
                + (save ? std::to_string(size) + " bytes of save" : std::string("a new game"))
                + ", level " + std::to_string(level));
            break;
        }
        case GameKind::kChunk: {
            const std::int32_t play = r.i32();
            const std::int32_t at = r.i32();
            const Bytes piece = r.rest();

            // A piece of the save awaited, inside it.
            if (!from_host || !r.ok() || !pending_ || play != pending_play_ || at < 0
                || static_cast<std::size_t>(at) + piece.size() > expected_) {
                return;
            }

            std::copy(piece.begin(), piece.end(), save_.begin() + at);
            received_ += piece.size();
            break;
        }
        case GameKind::kLevel: {
            const std::int32_t play = r.i32();
            const std::int32_t level = r.i32();
            const bool scene = r.left() > 0 && r.u8() != 0;
            // The host's travels (a host without them: none).
            const bool travels = r.left() >= 7;  // u16 count, i32 planet, u8 arriving
            const std::uint8_t travel_high = travels ? r.u8() : 0;
            const auto travel =
                static_cast<std::uint16_t>(travel_high << 8 | (travels ? r.u8() : 0));
            const std::int32_t heard_dest = travels ? r.i32() : -1;
            const bool arriving = travels && r.u8() != 0;
            const bool ship_held = r.left() > 0 && r.u8() != 0;

            // A LEVEL counts only whole, from the host, and for a game that is on.
            if (!from_host || !r.ok() || play == 0) {
                break;
            }

            // A level or a destination this game does not have is no travel to follow.
            const int levels = game_.status().levels;
            const auto in_game = [levels](std::int32_t l) {
                return l >= 0 && (levels <= 0 || l < levels);
            };

            // A level the game does not have is ignored whole.
            if (level != -1 && !in_game(level)) {
                break;
            }

            const std::int32_t dest = in_game(heard_dest) ? heard_dest : -1;

            play_ = play;
            host_level_ = level;
            host_scene_ = scene;
            host_arriving_ = arriving;

            // A host without travel counts sends none of the departure's fields.
            if (!travels) {
                break;
            }

            // The first word heard is where the host is now (this game starts there); a newer
            // travel is a departure to follow.
            if (!heard_travel_) {
                heard_travel_ = true;
                host_travel_ = travel;
            } else if (travel != host_travel_) {
                host_travel_ = travel;

                // A departure is followed only toward a level this game has, once it plays the
                // host's game.
                if (dest >= 0 && applied_ == play_) {
                    const auto now = clock_();
                    leave_dest_ = travel_dest_ = dest;
                    leave_at_ = now + (ship_held ? kShipHoldMs : kTravelWarnMs);
                    ship_held_ = ship_held;
                    leave_ms_ = 0;
                    arriving_ = true;

                    // A member waiting to be put beside the host stops waiting: the host left that
                    // level.
                    if (placing_ != PlaceFor::kNone) {
                        end_place(now, "the host left the level");
                    }

                    depart_ms_ = now;
                    log("the host's ship leaves for level " + std::to_string(dest)
                        + ": leaving with it soon");
                } else {
                    // Said, so a log shows why a departure was not followed.
                    log("the host's ship leaves for level " + std::to_string(heard_dest)
                        + ": not followed (" + (dest < 0 ? "no such level here" : "not in the host's game")
                        + ")");
                }
            }

            // The host went on without waiting for it: the ship takes it now.
            if (ship_held_ && !ship_held) {
                log("the host's ship waits no longer");
                ship_ready();
            }

            break;
        }
        case GameKind::kSkip:
            on_skip(sender, from_host, bytes, r);
            break;
        case GameKind::kWant: {
            const std::int32_t play = r.i32();

            // The host answers a member that asks for the game that is on.
            if (session_.role().host() && r.ok() && play_ != 0 && play == play_
                && member_of(session_, sender) && may_play(sender)) {
                const GameStatus status = game_.status();
                const Bytes live = !in_level(status.phase) ? Bytes{}
                                   : joiner_save_          ? joiner_save_()
                                                           : game_.capture();

                log("player " + std::to_string(sender) + " asked for the game");

                // A game in a level goes as a live save to join; one in the title gets the chosen
                // game.
                if (!live.empty()) {
                    send_play(sender, live, status.level, true);
                } else {
                    send_play(sender, chosen_, chosen_.empty() ? 0 : -1, false);
                }
            }

            break;
        }
        case GameKind::kScene:
            on_scene(from_host, r);
            break;
        case GameKind::kSceneState:
            on_scene_state(sender, r);
            break;
        case GameKind::kPlace:
            on_place(from_host, r);
            break;
        case GameKind::kPlaceAsk:
            on_place_ask(sender, r);
            break;
        case GameKind::kWaitVote:
            on_wait_vote(sender, from_host, r);
            break;
        default:
            break;
    }
}

void Coop::tick(std::uint64_t now) {
    // A party playing: the world runs on under the game's menus; otherwise the game as it is.
    const bool overlay = session_.in_party() && play_ != 0;

    // The game is told only when the party starts or stops playing.
    if (overlay != overlay_) {
        overlay_ = overlay;
        game_.overlay_pause(overlay);
    }

    // Outside a party none of the co-op's work runs but the leaving.
    if (!session_.in_party()) {
        // The party went: so does what was shown of it, and a game playing the party's (the
        // host's as a member's: alone, its world is no game) goes back to the title, then to the
        // Multiplayer page. One in the title's pages stays.
        // Only a party that left something behind has anything to reset.
        if (play_ != 0 || !remotes_.empty() || pending_) {
            const int phase = game_.status().phase;
            const bool starting = start_ms_ != 0 && now - start_ms_ < kStartingMs;

            // (The host's game it played before the party, adopt: it goes on.)
            if (party_game_ && !adopted_ && phase != kPhaseNone
                && (phase != kPhaseFrontEnd || starting)) {
                to_title_ = true;
                title_since_ = now;
                left_title_ = phase != kPhaseFrontEnd;
                title_ms_ = 0;
                title_taken_ = false;
                home_ = false;
                log("out of the party: back to the title");
            }

            reset();
        }

        tick_leaving(now);
        return;
    }

    to_title_ = home_ = false;

    party_game_ = play_ != 0 && (session_.role().host() || applied_ == play_);

    // The clock asked again now and then, so a long session's stamps do not drift.
    if (clock_ms_ == 0) {
        clock_ms_ = now;
    } else if (now - clock_ms_ >= kClockMs) {
        clock_ms_ = now;
        session_.sync_clock();
    }

    const GameStatus status = game_.status();
    note_phase(status);

    // Each change of the game's phase, level or load in the log, with the clock (the same on every
    // game of a machine): the party's timeline.
    if (status.phase != logged_.phase || status.level != logged_.level
        || status.loads != logged_.loads) {
        logged_ = status;
        log("game at " + std::to_string(now) + " ms: phase " + std::to_string(status.phase)
            + ", level " + std::to_string(status.level) + ", load " + std::to_string(status.loads)
            + (arriving_ ? ", arriving" : ""));
    }

    // Which side's tick runs follows from who hosts.
    if (between_hosts_) {
        // Nothing of either until the party is this game's.
    } else if (session_.role().host()) {
        tick_host(now, status);
    } else {
        tick_member(now, status);
    }

    send_pose(now, status);
    send_shots(status);

    // The host out of a level has no pose of its own to go with the members': theirs go alone.
    if (session_.role().host() && !relay_.empty() && now - relay_ms_ >= 2 * kPoseMs) {
        relay_ms_ = now;

        // A member's pose has someone to go to only when two members or more are there besides the
        // host.
        if (session_.members().size() > 2) {
            send_poses(nullptr);
        } else {
            relay_.clear();
        }
    }

    // With OPENRAC_ANIM_TRACE set, the hero's own pose is traced beside the sent and shown ones.
    if (tracing() && in_level(status.phase)) {
        Pose hero;

        if (game_.hero(hero)) {
            mp::trace("H", static_cast<double>(now), 0.0, hero);
        }
    }

    show_remotes(now, status);
    update_barrier(now, status);
}

bool Coop::start_pending() {
    // Once for a start, however often the title has it asked again.
    if (!start_copied_) {
        start_copied_ = true;
        start_allowed_ = about_to_start(pending_save_ ? save_ : Bytes{});
    }

    return start_allowed_;
}

void Coop::tick_member(std::uint64_t now, const GameStatus& status) {
    // The host's game, once its save is all here.
    if (pending_ && (!pending_save_ || received_ >= expected_)) {
        // A game can only be started from the title.
        if (status.phase == kPhaseFrontEnd) {
            // The host's save is not trusted: one that does not pass is not loaded, kept or asked
            // for again.
            if (pending_save_ && !game_.save_usable(save_)) {
                notice_ = kBadSaveMember;
                log("refused the host's save");
                applied_ = pending_play_;
                pending_ = false;
                save_.clear();
            } else if (!start_pending()) {
                // The card would take the party's saves over the player's own: not joined.
                notice_ = kNoCardFilter;
                log("not joined: the party's saves cannot be kept apart from the card's");
                applied_ = pending_play_;
                pending_ = false;
                save_.clear();
            } else if (game_.start(pending_level_, pending_save_ ? save_ : Bytes{})) {
                applied_ = pending_play_;
                start_ms_ = now;
                joining_ = pending_joining_;
                joining_since_ = now;
                log(joining_ ? "joining the host's game" : "started the host's game");
                pending_ = again_ = false;
                save_.clear();
            } else if (!again_ || now - again_since_ >= kHomeMs) {
                // (On the way back from a level the title may need a moment: asked again.)
                notice_ = "Can't start here";
                pending_ = again_ = false;
                save_.clear();
            }
        } else if (in_level(status.phase)) {
            // A PLAY already applied here was asked for twice; any other is a new game of the
            // host's.
            if (applied_ == pending_play_) {
                // This game's own again (asked for twice): the level follows.
                pending_ = false;

                // A PLAY with no level (a save sends -1) leaves the host's level as LEVEL last said
                // it.
                if (pending_level_ >= 0) {
                    host_level_ = pending_level_;
                }
            } else {
                tick_again(now);
            }
        }
    }

    tick_joining(now, status);
    tick_place(now, status);
    tick_follow(now, status);

    // A joiner's gifts come quietly, and a while after.
    const bool quiet = joining_ || now < quiet_until_;

    // The game is told only when the quiet state changes.
    if (quiet != quiet_) {
        quiet_ = quiet;
        game_.quiet_gifts(quiet);
    }

    // A scene of this game's that the host is out of (skipped there, or played out): skipped here,
    // through the game's own skip, so the party goes on together.
    const bool together = play_ != 0 && applied_ == play_ && host_level_ == status.level;

    // The count of how long the host has been out of scenes starts when it leaves one.
    if (host_scene_ || host_out_since_ == 0) {
        host_out_since_ = host_scene_ ? 0 : now;
    }

    // A scene of the host's that started late here plays out as long as it was late (coop.hpp).
    tick_member_scene(now, status);
    const bool host_out = !host_scene_ && host_out_since_ != 0
                          && now - host_out_since_ >= kHostOutMs + scene_lag_ms();

    // A scene of this game's is skipped only once the host has been out of its own a while.
    if (together && status.phase == kPhaseScene && host_out
        && (skip_ms_ == 0 || now - skip_ms_ >= kSkipMs)) {
        // The log says it at the first ask, not at each one.
        if (skip_ms_ == 0) {
            log("skip requested: the host is out of the scene");
        }

        skip_ms_ = now;
        skip_asked_ = true;
        game_.skip();
    } else if (status.phase != kPhaseScene) {
        skip_ms_ = 0;
    }

    // The host's ship left: this game leaves too, from wherever it is in its level (playing, a
    // scene, the pause menu, a vendor), asked again until a level load says it went; then the
    // party arrives together (the host says when everyone is in).
    if (leave_dest_ >= 0 && now >= leave_at_) {
        // The leave is done once a load went by since it was asked, or the level is the
        // destination.
        if ((leave_ms_ != 0 && status.loads != leave_loads_)
            || (in_level(status.phase) && status.level == leave_dest_)) {
            log("left for level " + std::to_string(leave_dest_));
            leave_dest_ = -1;
            ship_held_ = false;
        } else if (in_level(status.phase) && status.level != leave_dest_
                   && (leave_ms_ == 0 || now - leave_ms_ >= (took_off_ ? kTakeoffMs : kLeaveMs))) {
            // The log says it at the first ask only.
            if (leave_ms_ == 0) {
                log("leaving level " + std::to_string(status.level) + " for "
                    + std::to_string(leave_dest_) + " (phase " + std::to_string(status.phase)
                    + ")");
            }

            const bool first = leave_ms_ == 0;
            leave_ms_ = now;
            leave_loads_ = status.loads;
            took_off_ = false;

            // From its feet, its own ship takes it from the pad, as the host's took the host; from
            // anything else, or if that has not left in time, the flight between planets.
            if (first && status.phase == kPhasePlaying) {
                taking_off_ = true;
                took_off_ = game_.ship_takeoff(leave_dest_);
                taking_off_ = false;
            }

            // A take-off from the pad is the whole leave; without one the plain flight starts.
            if (took_off_) {
                log("taking off from the pad");
            } else {
                game_.travel(leave_dest_);
            }
        }
    }

    // An arrival wait ends when the host says everyone is in, or after kArriveMs.
    if (arriving_) {
        // The host says everyone is in, and this game stands in its level.
        if (!host_arriving_ && in_level(status.phase) && host_level_ == status.level) {
            arriving_ = false;
            log("everyone is in level " + std::to_string(status.level) + ": going on");
        } else if (now - depart_ms_ >= kArriveMs) {
            arriving_ = false;
            log("the party's arrival took too long: going on");
        }
    }

    // In the host's game: in the host's level (not while the party is on its way to it).
    if (play_ != 0 && applied_ == play_ && status.phase == kPhasePlaying && host_level_ >= 0
        && !arriving_ && status.level != host_level_
        && (travel_ms_ == 0 || now - travel_ms_ >= kTravelMs)) {
        travel_ms_ = now;
        log("travelling to the host's level " + std::to_string(host_level_));
        game_.travel(host_level_);
    }

    // A host that lost the party: out of its game, then in as anyone (the old world is no one's).
    if (demoted_ && in_level(status.phase) && (again_ms_ == 0 || now - again_ms_ >= kTravelMs)) {
        again_ms_ = now;
        game_.travel(-1);
    } else if (demoted_ && !in_level(status.phase) && status.phase != kPhaseLoading) {
        demoted_ = false;
    }

    // Back in the title with the host's game on: asked for again.
    if (play_ != 0 && applied_ != play_ && !pending_ && status.phase == kPhaseFrontEnd
        && (want_ms_ == 0 || now - want_ms_ >= kWantMs)) {
        want_ms_ = now;
        session_.send_data(
            session_.host(),
            Writer().u8(static_cast<std::uint8_t>(GameKind::kWant)).i32(play_).bytes()
        );
    }
}

void Coop::reset() {
    world_ack_ = false;
    world_acks_.clear();

    // Every figure shown is taken down before the remotes are forgotten.
    for (auto& entry : remotes_) {
        drop_figure(entry.first, entry.second, "the party's game reset");
    }

    remotes_.clear();
    relay_.clear();

    // A game left quiet goes back to showing the game's banners.
    if (quiet_) {
        quiet_ = false;
        game_.quiet_gifts(false);
    }

    clear_game();
    world_ready_ = false;
    pending_joining_ = false;
    play_ = 0;
    told_.clear();
    pending_ = false;
    save_.clear();
    expected_ = received_ = 0;
    applied_ = 0;
    party_game_ = false;
    adopted_ = false;
    start_ms_ = 0;
    host_scene_ = sent_scene_ = false;
    hold_ = false;
    skip_until_ = 0;
    movie_presses_ = 0;
    skip_scene_ = movie_load_ = 0;
    hold_since_ = skip_ms_ = host_out_since_ = 0;
    in_scene_ = skip_asked_ = false;
    host_level_ = -1;
    sent_level_ = -2;
    host_was_level_ = -1;
    pose_sent_ = false;
    travel_ = 0;
    travel_dest_ = -1;
    arriving_ = sent_arriving_ = false;
    waiting_for_.clear();
    heard_travel_ = false;
    host_travel_ = 0;
    ship_held_ = false;
    leave_dest_ = -1;
    leave_ms_ = 0;
    host_arriving_ = false;
    host_hold_ = false;
    between_hosts_ = false;
    demoted_ = false;
    refused_until_ = 0;
    skip_refused_until_ = 0;
}

}  // namespace mp
