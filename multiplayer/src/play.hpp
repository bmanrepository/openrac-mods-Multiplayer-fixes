// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The players' poses (play.cpp): a pose as the game gives it (the SDK's openrac_pose, without the
// SDK: the tests need no game), its bytes on the wire, and the buffer a remote player's poses go
// through to be shown smoothly (INTERPOLATION.md).
//
// The wire, the POSE kind of the game's DATA (coop.hpp), sent as state (UDP where offered), each
// game about 20 a second:
//   kind u8 (7), owner i32 (whose Ratchet), sequence u16, stamp i64 (the server's clock, ms),
//   level i8, flags u8 (blending 1, teleport 2, in a scene 4, in a menu 8, airborne 0x10),
//   position 3 x f32, rotation 3 x f32,
//   velocity 3 x f32, state i16, health i16, item i16, seq u8, frame u8, next frame u8,
//   anim time u8 (0 to 255 for 0 to 1), anim speed i16 (thousandths)
// 65 bytes. Integers big-endian as the server's; floats their IEEE bits as a u32. Then what the
// Ratchet wears and holds (a pose without it is read as wearing nothing):
//   count u8, then a piece each: slot u8, part u8, item u8, class i16, joint u8, flags u8 (hidden
//   1, blending 2, loose 4), seq u8, frame u8, next frame u8, anim time u8, anim speed i16, and
//   for a loose piece its position 3 x f32 and rotation 3 x f32
// (13 bytes a piece, 37 a loose one).
//
// A SHOTX (coop.hpp's kinds; state: it may be lost, and comes late only to be dropped): kind u8
// (48), count u8, then for each shot owner i32, level i8, item u8, flags u8, what follows u8 (bits:
// velocity, aim, velocity2, aux, target), stamp u32, position 3 x f32, and what follows of velocity
// 3 x f32, aim 4 x f32, velocity2 3 x f32, aux 4 x f32, target key i16.
//
// A SHOT (coop.hpp's kinds; reliable): kind u8 (19), owner i32, level i8, item i16, position
// 3 x f32, velocity 3 x f32, aim 4 x f32: 48 bytes. The figure fires it as far behind as its poses
// are played.
//
// The buffer. Each pose is stamped with the sender's estimate of the server's clock; the receiver
// turns it into its own clock and plays the poses back a delay behind their stamps. The delay is
// the link's: the time in transit as measured (arrival less stamp, averaged, so the clock
// estimates' error is in it too), and a margin past it of a send interval and the transit's jitter,
// never under two send intervals of that stream (and kMinBufferMs), so one pose lost still leaves a
// pose to play; up to an interval more while poses are lost. It rises in about half a second when
// the link gets worse and falls in about four when it calms. Between two poses: the position along
// a cubic Hermite curve through their velocities (a jump stays an arc), the yaw the short way
// round, the place in the animation's seq on from the one's to the other's (the game keeps the
// figure to it, play.c), and a new seq and the state from the nearer one. Poses without velocities
// (the host's mobys and bolts, WORLD) get them from their neighbours, limited so the curve never
// goes past a pose and back (Fritsch and Carlson), and the margin has one interval more so a pose's
// neighbour after it is there before it plays. The playback cursor runs up to 10 % fast or slow to
// keep its delay, so a change of delay never jumps; far behind (a stall, then a burst), it jumps.
// Along an axis two poses did not move on (kStillStep), the velocities are not used: a standing
// Ratchet's says he falls at 0.75 units a second (gravity, which the ground takes back each tick).
// Past the newest pose a figure goes on along its velocity for at most 150 ms, then holds (at once
// when it was slowing down: a stop); a moby holds where it is (WORLD stops sending one that stops).
// When the next pose comes, what is shown goes back onto the curve over about kCatchUpMs rather
// than at once. A teleport (the sender's flag, a level change, or a step of more than
// kSnapDistance) starts the buffer again: the figure is put there. One back after a silence
// (kStallMs) goes on from where it stood.

#ifndef MULTIPLAYER_PLAY_H
#define MULTIPLAYER_PLAY_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>

#include "protocol.hpp"

namespace mp {

// openrac_pose.flags: blending into `seq`. And the wire's teleport flag.
constexpr std::uint32_t kPoseBlending = 0x1;
// openrac_pose.flags too: the hero stands where another can be put beside him. Not on the wire.
constexpr std::uint32_t kPoseSteady = 0x8;
// His feet are off the ground (the SDK's OPENRAC_POSE_AIRBORNE): an enemy that takes him in the air
// or in the water needs it on the host.
constexpr std::uint32_t kPoseAirborne = 0x10;
// The wire's flag for a teleport: the sender put the figure somewhere, it did not walk.
constexpr std::uint8_t kWireTeleport = 0x2;
// The wire's flag for a sender whose game plays a scene.
constexpr std::uint8_t kWireScene = 0x4;
// 0x8 is "in a pause/menu overlay": peers already send it, so it keeps that meaning.
constexpr std::uint8_t kWireMenu = 0x8;
// The wire's flag for kPoseAirborne.
constexpr std::uint8_t kWireAirborne = 0x10;
// The pose ends with its scale (4 bytes, after the world's ack): without it a peer's figure kept
// the scale the hero had when it was made, a wide Ratchet after Go to host.
constexpr std::uint8_t kWireScale = 0x20;
// The pose ends with what it stands on (Pose.ground_key, after the scale): key u16, where on it
// (3 x f32) and the heading less its (f32).
constexpr std::uint8_t kWireGround = 0x40;

// A piece a Ratchet wears or holds (the SDK's openrac_held_piece): the game's slot and which of
// its mobys, the item, the moby's class, the body's joint it follows, kHeld* flags, where a loose
// one is, and its own animation.
constexpr std::uint32_t kHeldHidden = 0x1;
constexpr std::uint32_t kHeldBlending = 0x2;
constexpr std::uint32_t kHeldLoose = 0x4;
// The most pieces one pose carries.
constexpr std::size_t kHeldMax = 8;

// One piece a Ratchet wears or holds, as the SDK's openrac_held_piece has it.
struct HeldPiece {
    // The game's slot and which of its mobys, the item, the moby's class and the joint it follows.
    std::int32_t slot = 0;
    std::int32_t part = 0;
    std::int32_t item = 0;
    std::int32_t oclass = 0;
    std::int32_t joint = 0;
    // The kHeld* flags.
    std::uint32_t flags = 0;
    // Where a loose piece is and how it turns, in the game's units.
    float position[3] = {0, 0, 0};
    float rotation[3] = {0, 0, 0};
    // Its own animation: sequence, frame, next frame, the place between them (0 to 1) and speed.
    std::uint32_t seq = 0;
    std::uint32_t frame = 0;
    std::uint32_t next_frame = 0;
    float anim_time = 0;
    float anim_speed = 0;
};

// A pose of a Ratchet (the SDK's openrac_pose after its size; the game's units), and what it wears
// and holds (the SDK's openrac_held: `held_count` of `held`).
struct Pose {
    // The level the figure is in; -1 for none.
    std::int32_t level = -1;
    // Where it is and how it turns, in the game's units.
    float position[3] = {0, 0, 0};
    float rotation[3] = {0, 0, 0};
    // The figure's scale; 0 keeps the one it has.
    float scale = 0;
    // What it stands on, when that is a moby the level placed (a moving platform): its key (-1:
    // the level's own ground, or nothing), and where on it the figure stands, in its frame (turned
    // by its heading), and the figure's heading less its. A game that has that moby puts the figure
    // on its own copy of it: each game shows a moving platform at its own time, a member's up to
    // a few tenths of a second behind the host's, and a figure placed by the world's coordinates
    // stood in or above it.
    std::int32_t ground_key = -1;
    float ground_at[3] = {0, 0, 0};
    float ground_yaw = 0;
    // Its velocity, in units a second.
    float velocity[3] = {0, 0, 0};
    // The game's state and health for it, and the item it holds (-1 for none).
    std::int32_t state = 0;
    std::int32_t health = 0;
    std::int32_t item = -1;
    // The animation: sequence, frame, next frame, the place between them (0 to 1) and speed.
    std::uint32_t seq = 0;
    std::uint32_t frame = 0;
    std::uint32_t next_frame = 0;
    float anim_time = 0;
    float anim_speed = 0;
    // The kPose* flags.
    std::uint32_t flags = 0;
    // How many pieces of `held` are set, at most kHeldMax.
    std::uint32_t held_count = 0;
    HeldPiece held[kHeldMax];
};

// A POSE message: whose, its sequence and stamp, the teleport flag, the pose.
struct PoseMessage {
    // Whose Ratchet, the sequence (16 bits, wrapping) and the stamp (the server's clock, ms).
    std::int32_t owner = 0;
    std::uint16_t sequence = 0;
    std::int64_t stamp_ms = 0;
    // The pose is a jump, not a step.
    bool teleport = false;
    // The sender's game plays a scene (a cutscene, a landing): its player waits on it.
    bool scene = false;
    // The sender is in a pause/menu overlay: status may inspect it, rescue may not progress.
    bool menu = false;
    // The pose itself.
    Pose pose;
    // A member's word on WORLD: the newest sequence heard and, bit n, whether the one n + 1 before
    // it was.
    bool world_ack = false;
    std::uint16_t world_newest = 0;
    std::uint32_t world_bits = 0;
};

// The POSE kind's first byte (coop.hpp's kinds), and its size on the wire.
constexpr std::uint8_t kPoseKind = kind::kPose;
constexpr std::size_t kPoseBytes = 65;  // The fixed part of a pose.
// The world's ack at the end of a pose: the newest sequence (2 bytes) and the bits (4).
constexpr std::size_t kPoseAckBytes = 6;
constexpr std::size_t kPoseScaleBytes = 4;
constexpr std::size_t kPoseGroundBytes = 18;

// Returns the bytes of a POSE message: kPoseBytes, then the pieces, the ack when there is one and
// the scale when the figure has one.
Bytes encode_pose(const PoseMessage& message);
// Reads a POSE message's bytes into `out`.
// False for bytes that are not a whole POSE.
bool decode_pose(const Bytes& bytes, PoseMessage& out);

// A shot a Ratchet fired (the SDK's openrac_shot2), and the SHOT message: whose, in which level.
// A weapon that is no single shot is a track: the flags say where in it this one is, aux[0] which
// of the player's tracks.
constexpr std::uint32_t kShotStart = 0x1;
constexpr std::uint32_t kShotMove = 0x2;
constexpr std::uint32_t kShotStop = 0x4;
constexpr std::uint32_t kShotBurst = 0x8;

// One shot as the SDK's openrac_shot2 has it.
struct Shot {
    // The item (weapon) that fired it.
    std::int32_t item = 0;
    // Where it starts, how it moves, and its aim.
    float position[3] = {0, 0, 0};
    float velocity[3] = {0, 0, 0};
    float aim[4] = {0, 0, 0, 0};
    // The kShot* flags: where in a track this shot is.
    std::uint32_t flags = 0;
    // The key of what it targets; -1 for none.
    std::int32_t target_key = -1;
    // A second velocity, and extra values a weapon needs (aux[0] names the track).
    float velocity2[3] = {0, 0, 0};
    float aux[4] = {0, 0, 0, 0};
};

// A SHOT message: the shot, whose it is and the level it was fired in.
struct ShotMessage {
    std::int32_t owner = 0;
    std::int32_t level = -1;
    Shot shot;
};

// The SHOT kind's first byte, and its size on the wire.
constexpr std::uint8_t kShotKind = kind::kShot;
constexpr std::size_t kShotBytes = 48;

// Returns the bytes of a SHOT message.
Bytes encode_shot(const ShotMessage& message);
// Reads a SHOT message's bytes into `out`.
// False for bytes that are not a whole SHOT.
bool decode_shot(const Bytes& bytes, ShotMessage& out);

// One shot of a SHOTX: whose, in which level, when (the low 32 bits of the stamp a pose has).
struct ShotEntry {
    std::int32_t owner = 0;
    std::int32_t level = -1;
    std::uint32_t stamp = 0;
    Shot shot;
};

// The SHOTX kind's first byte.
constexpr std::uint8_t kShotXKind = kind::kShotX;
// The most shots a SHOTX holds: well within a datagram, at the most each can be.
constexpr std::size_t kShotXMax = 12;

// Returns the bytes of a SHOTX holding the first kShotXMax of `shots`.
Bytes encode_shotx(const std::vector<ShotEntry>& shots);
// Reads a SHOTX's bytes into `out`, which is empty when this returns false.
// False for bytes that are not a whole SHOTX.
bool decode_shotx(const Bytes& bytes, std::vector<ShotEntry>& out);

// Whether a queued shot replaces `older`: the newer MOVE of the same track, so a queue held back
// by the rates sends where a track is now, not everywhere it has been.
bool shot_replaces(const ShotEntry& newer, const ShotEntry& older);

// Whether sequence `a` is newer than `b`, 16 bits wrapping (serial arithmetic).
bool sequence_newer(std::uint16_t a, std::uint16_t b);

// The buffer's constants (INTERPOLATION.md, section 2), in milliseconds and game units.
// The most poses an Interpolator keeps.
constexpr std::size_t kBufferSamples = 32;
// The least margin past the transit, the most (a moby far from the player comes a few times a
// second, so its margin of two intervals is longer), and the most delay in all.
constexpr double kMinBufferMs = 100.0;
constexpr double kMaxBufferMs = 400.0;
constexpr double kMaxMobyBufferMs = 700.0;
constexpr double kMaxDelayMs = 1000.0;
// How long past the newest pose a figure goes on along its velocity.
constexpr double kExtrapolateMs = 150.0;
// How long at the end of that its speed fades to nothing.
constexpr double kFadeMs = 50.0;
// A step of more than this between two poses, in game units, is a teleport.
constexpr double kSnapDistance = 8.0;
// A step between two poses along an axis below this is standing still on it: no velocity is
// drawn or carried on along it (a grounded Ratchet's z velocity is the game's gravity).
constexpr double kStillStep = 0.01;
// Silence this long is a stall: the figure holds, and a pose after it starts from where it stood.
constexpr double kStallMs = 1000.0;
// A gap between two poses still counts as the send interval below this; past it, a pause.
constexpr double kPauseGapMs = 200.0;
// The same for a moby's stream, which sends less often.
constexpr double kMobyPauseGapMs = 600.0;
// The slowest and fastest the playback cursor runs, as a share of real time.
constexpr double kRateMin = 0.9;
constexpr double kRateMax = 1.1;
// How fast the delay follows the link, up and down (time constants), ms.
constexpr double kDelayRiseMs = 500.0;
constexpr double kDelayFallMs = 4000.0;
// Back from past the newest pose onto the curve: the difference eased out in about this, ms.
constexpr double kCatchUpMs = 120.0;

// What the last Interpolator::at showed: before the first pose, between two, on past the newest
// along its velocity, held at the newest, or put somewhere at once (a jump of the cursor).
enum class Shown : std::uint8_t {
    kNone,
    kBefore,
    kBetween,
    kAhead,
    kHeld,
    kJump
};

// Returns a Shown's name for the log.
const char* shown_name(Shown s);

// Counts as "between B ahead A held H jump J before F" for the verbose log.
std::string counts_text(const int by[6]);

// One remote player's poses, or one moby's, played back a delay behind. Times are this game's
// clock, ms.
class Interpolator {
public:
    // `derive`: the poses carry no velocities (WORLD's): made from the neighbours, and nothing
    // is carried on past the newest.
    explicit Interpolator(bool derive = false)
        : derive_(derive),
          interval_(derive ? 100.0 : 50.0) {}

    // A pose sent at `time_ms` (its stamp in this clock) that arrived at `arrival_ms`. One not
    // newer than the newest (by sequence) is dropped, but after kStallMs of silence; a teleport
    // starts the buffer again, and so does one after that silence but where it stood.
    void add(
        const Pose& pose, std::uint16_t sequence, double time_ms, double arrival_ms, bool teleport
    );

    // The pose to show at `now_ms`; false while there is none.
    bool at(double now_ms, Pose& out);

    // The delay played behind the stamps now, and the part of it past the transit (how long after
    // a message arrives what it says is shown).
    double delay_ms() const;

    double behind_ms() const { return std::max(0.0, delay_ms() - transit_); }

    // What the link looks like: the time in transit, its jitter, the send interval.
    double transit_ms() const { return transit_; }

    double jitter_ms() const { return jitter_; }

    // The share of poses that never came (by the sequence's gaps; for WORLD's, whose moby a
    // datagram may leave out, the stream's as a whole, set from outside).
    double loss() const { return loss_; }

    void set_loss(double loss) { loss_ = loss; }

    double interval_ms() const { return interval_; }

    // The cursor (in the stamps' time), how far ahead of it the newest pose is (negative: past
    // it), and what the last at() showed.
    double cursor_ms() const { return cursor_; }

    double ahead_ms() const { return samples_.empty() ? 0.0 : samples_.back().time - cursor_; }

    Shown shown() const { return shown_; }

    // How many at()s showed each kind (Shown's order) since the last take_counts(), which zeroes
    // them.
    struct Counts {
        int by[6] = {0, 0, 0, 0, 0, 0};  // One count for each Shown value.
    };

    // Returns the counts and zeroes them.
    Counts take_counts() {
        const Counts out = counts_;
        counts_ = Counts{};
        return out;
    }

    // The buffer for the verbose log: "delay D transit T jitter J interval I loss L ahead A depth
    // N" (ms; depth the poses kept).
    std::string describe() const;

    // Whether nothing came for kStallMs (the figure holds), and how long since anything came.
    bool stalled(double now_ms) const { return empty() || now_ms - last_arrival_ > kStallMs; }

    double silence_ms(double now_ms) const { return empty() ? 1e9 : now_ms - last_arrival_; }

    // Returns whether no pose is kept.
    bool empty() const { return samples_.empty(); }

    // The newest pose that came; false while none.
    bool newest(Pose& out) const {
        // No pose has come yet, so there is nothing to give.
        if (samples_.empty()) {
            return false;
        }

        out = samples_.back().pose;
        return true;
    }

    // Returns how many poses are kept.
    std::size_t size() const { return samples_.size(); }

    // Whether the last at() jumped (a teleport or the cursor far behind).
    bool jumped() const { return jumped_; }

    // Drops the poses and the playback cursor; the link's estimates stay.
    void reset();

private:
    // A pose and its stamp in this game's clock, in milliseconds.
    struct Sample {
        double time = 0;
        Pose pose;
    };

    // at() before the way back to the curve.
    bool place(double now_ms, Pose& out);

    // The delay the link asks for now (the delay eases to it).
    double wanted_ms() const;

    // Velocities for the newest pose and the one before it, from their neighbours (derive_).
    void derive_velocities();

    // True for a stream whose poses carry no velocities (WORLD's).
    bool derive_ = false;
    // The poses kept, oldest first, at most kBufferSamples.
    std::deque<Sample> samples_;
    // The newest pose's sequence.
    std::uint16_t sequence_ = 0;
    // The send interval learned from the gaps, in milliseconds.
    double interval_ = 50.0;
    // Whether a pose has set the link estimates: the transit, its jitter and the loss.
    bool link_set_ = false;
    // The average time in transit, in milliseconds.
    double transit_ = 0.0;
    // The average deviation of the transit, in milliseconds.
    double jitter_ = 0.0;
    // The share of poses that never came.
    double loss_ = 0.0;
    // Whether delay_ has a value yet.
    bool delay_set_ = false;
    // The delay played behind the stamps, in milliseconds.
    double delay_ = 0.0;
    // When the newest pose arrived, in this game's clock (milliseconds).
    double last_arrival_ = 0.0;
    // Whether the playback cursor has a value yet.
    bool cursor_set_ = false;
    // The playback cursor, in the stamps' time (milliseconds).
    double cursor_ = 0.0;
    // The clock reading at the last at(), in milliseconds.
    double last_now_ = 0.0;
    // Whether the last at() jumped the cursor.
    bool jumped_ = false;
    // What the last at() showed.
    Shown shown_ = Shown::kNone;
    // What was shown last, and the step that took it there; the way back to the curve after a
    // stretch past the newest pose (eased out over kCatchUpMs).
    Counts counts_;
    bool shown_set_ = false;
    float shown_at_[3] = {0, 0, 0};
    float shown_step_[3] = {0, 0, 0};
    float offset_[3] = {0, 0, 0};
};

// The yaw from `a` to `b` by `s` (0 to 1), the short way round.
float lerp_angle(float a, float b, float s);

}  // namespace mp

#endif  // MULTIPLAYER_PLAY_H
