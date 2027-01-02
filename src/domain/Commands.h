#pragma once
#include <optional>
#include "Model.h"
#include <string>
#include <variant>
#include <vector>

namespace manduo {

struct InsertClip {
    Id trackId;
    Id clipId;
    Id assetVersionId;
    HalfOpenRange timeline;
    SourceTime sourceStart;
    SourceTime sourceEnd;
    std::optional<Id> linkGroupId;
    bool pictureOnly{};
    bool linkSourceAudio{}; // Resolved by the caller from probed media, never inferred by the domain.
    std::optional<SpeedCurve> speed;
    // CollisionPolicy: default reject (ordinary drag must not silently overwrite).
};

struct OverwriteClip {
    Id trackId;
    Id clipId;
    Id assetVersionId;
    HalfOpenRange timeline;
    SourceTime sourceStart;
    SourceTime sourceEnd;
    std::optional<Id> linkGroupId;
    bool pictureOnly{}, linkSourceAudio{};
};

struct ReplaceClip {
    Id clipId;
    Id assetVersionId;
    SourceTime sourceStart;
    SourceTime sourceEnd;
    std::string component;
};

struct MoveClip {
    Id clipId;
    Id toTrackId;
    int64_t toBegin;
};

struct SplitClip {
    Id clipId;
    int64_t atTimelineFrame;
    Id rightClipId;
};

struct TrimClip {
    Id clipId;
    HalfOpenRange newTimeline;
    SourceTime newSourceStart;
    SourceTime newSourceEnd;
};

struct DeleteClip {
    Id clipId;
};

struct RippleDeleteClip {
    Id clipId;
};

struct SetTransform {
    Id clipId;
    Transform transform;
};

struct SetAudioParams {
    Id clipId;
    AudioParams audio;
    // Distinguish older mix-only requests from an explicit reset to stream 0 / stereo.
    bool setStream{true}, setChannel{true}, setDuck{true};
};

struct SetSpeedCurve {
    Id clipId;
    std::optional<SpeedCurve> speed;
    std::string durationMode{"ripple"};
    std::optional<SourceTime> newSourceEnd;
};

struct SetTrackLock {
    Id trackId;
    bool locked;
};

struct SetTrackMute {
    Id trackId;
    bool muted;
};

struct SetTrackGain {
    Id trackId;
    double gainDb;
};

struct SetMasterGain { double gainDb{}; };

struct AddTrack {
    Id trackId;
    TrackKind kind{TrackKind::Video};
    int index{-1};
};

struct UnlinkClip {
    Id clipId;
};

// Half-open project frames. An empty track list selects every track.
// Opening space and placing source clips share one EditBatch.
struct SpliceRange {
    HalfOpenRange timeline;
    std::vector<Id> tracks;
    Id splitPrefix;
    bool openSpace{};
    bool gapsOnly{};
};

struct SetMarker { int64_t frame; std::string name; Id id; std::string binding{"timeline"}; Id clipId; };
struct SetCaptions { std::vector<Cue> cues; };
struct SetAdjustments { std::vector<Adjustment> adjustments; };
struct AddNote { Id id; int64_t begin{}; int64_t end{}; std::string text; };
struct SetNoteRange { Id id; int64_t begin{}; int64_t end{}; };
struct SetNoteText { Id id; std::string text; };
struct DeleteNote { Id id; };

struct SetClipColor { Id clipId; std::string labelColor; };

struct SetClipMembership {
    Id clipId;
    std::optional<Id> groupId, linkGroupId;
    bool pictureOnly{};
    bool enabled{true};
};

struct EditTrack {
    Id trackId;
    std::string action;
    std::string value;
};

using Command = std::variant<EditTrack,SetCaptions,SetMarker,SetClipMembership, SpliceRange, InsertClip, OverwriteClip, ReplaceClip, MoveClip, SplitClip, TrimClip, DeleteClip,
                             RippleDeleteClip, SetTransform, SetAudioParams, SetSpeedCurve, SetTrackLock, SetTrackMute, SetTrackGain,
                             AddTrack, UnlinkClip, SetMasterGain, SetAdjustments, SetClipColor,
                             AddNote, SetNoteRange, SetNoteText, DeleteNote>;

struct EditBatch {
    Id projectId;
    Id sequenceId;
    int64_t expectedRevision{0};
    Id requestId;
    std::optional<Id> runId;
    std::vector<Command> operations;
    std::optional<std::string> multicamJson;
    std::optional<std::string> reason;
    std::optional<std::string> revertTarget; // internal only, never accept a serialized patch
};

struct OperationError {
    int index{-1};
    std::string code;
    std::string message;
    std::optional<int64_t> expected;
    std::optional<int64_t> actual;
};

struct AppliedChange {
    std::string op;
    Id clipId;
    std::optional<HalfOpenRange> before;
    std::optional<HalfOpenRange> after;
    Id trackId;
};

struct PreviewResult {
    bool ok{false};
    std::optional<OperationError> error;
    std::vector<AppliedChange> changes;
    int64_t unchangedRevision{0};
};

struct CommitResult {
    bool ok{false};
    std::optional<OperationError> error;
    std::optional<std::string> conflictCode;
    int64_t newRevision{0};
    Id receiptId;
    std::vector<Id> newClipIds;
    std::vector<AppliedChange> changes;
    Id undoToken;
};

}  // namespace manduo
