#include "JsonCodec.h"

#include "Cube.h"
#include <unordered_set>

namespace manduo {

Sequence sequenceFromJson(const nlohmann::json& document)
{
    Sequence seq;
    seq.sequenceId = document.at("sequenceId").get<std::string>();
    seq.name=document.value("name","");
    seq.nested=document.value("nested",std::vector<NestedRef>{});
    seq.frameRate = rationalFromJson(document.at("frameRate"));
    seq.width = document.at("width");
    seq.height = document.at("height");
    seq.audioSampleRate = document.at("audioSampleRate");
    seq.audioChannels = document.at("audioChannels");
    seq.masterGainDb = document.value("masterGainDb",0.);
    seq.colorSpace = document.at("colorSpace").get<std::string>();
    seq.markers=document.value("markers",std::vector<Marker>{});
    if (document.contains("notes")) {
        const auto& notesJson = document.at("notes");
        if (!notesJson.is_array()) throw std::invalid_argument("invalid_notes");
        std::unordered_set<Id> seen;
        seq.notes.reserve(notesJson.size());
        for (const auto& item : notesJson) {
            auto n = item.get<TimelineNote>();
            if (!seen.insert(n.id).second) throw std::invalid_argument("invalid_notes");
            seq.notes.push_back(std::move(n));
        }
        sortNotes(seq.notes);
    }
    seq.adjustments=document.value("adjustments",std::vector<Adjustment>{});
    seq.captions=document.value("captions",std::vector<Cue>{});
    seq.revision = document.at("revision");
    const auto tracks = [](const auto& rows, TrackKind kind) {
        std::vector<Track> decoded;
        for (const auto& row : rows) {
            Track track;
            track.kind = kind;
            track.trackId = row.at("trackId").template get<std::string>();
            track.index = row.at("index");
            track.name=row.value("name",std::string{});
            track.hidden=row.value("hidden",false);
            track.solo=row.value("solo",false);
            track.target=row.value("target",false);
            track.locked = row.at("locked");
            track.muted = row.at("muted");
            track.pan=row.value("pan",0.0);
            track.gainDb = row.at("gainDb");
            for (const auto& item : row.at("clips")) {
                const auto& image = item.at("transform");
                const auto& audio = item.at("audio");
                Clip clip;
                clip.clipId = item.at("clipId").template get<std::string>();
                clip.assetVersionId = item.at("assetVersionId").template get<std::string>();
                clip.trackId = item.at("trackId").template get<std::string>();
                clip.timeline = rangeFromJson(item.at("timeline"));
                clip.sourceStart = sourceTimeFromJson(item.at("sourceStart"));
                clip.sourceEnd = sourceTimeFromJson(item.at("sourceEnd"));
                clip.transform = image.template get<Transform>();
                clip.audio = audioFromJson(audio);
                clip.labelColor=item.value("labelColor",std::string{});
                if (!isClipLabelColor(clip.labelColor)) throw std::invalid_argument("invalid_clip_color");
                if (item.contains("groupId")) clip.groupId=item.at("groupId").template get<Id>();
                clip.pictureOnly = item.value("pictureOnly", false);
                clip.enabled = item.at("enabled");
                if (item.contains("linkGroupId")) clip.linkGroupId = item.at("linkGroupId").template get<std::string>();
                if (item.contains("speed") && !item.at("speed").is_null()) clip.speed = item.at("speed").template get<SpeedCurve>();
                track.clips.push_back(std::move(clip));
            }
            decoded.push_back(std::move(track));
        }
        return decoded;
    };
    seq.videoTracks = tracks(document.at("videoTracks"), TrackKind::Video);
    seq.audioTracks = tracks(document.at("audioTracks"), TrackKind::Audio);
    return seq;
}

}  // namespace manduo

namespace manduo {
namespace {

SourceTime st(const nlohmann::json& j, const char* key) { return sourceTimeFromJson(j.at(key)); }
HalfOpenRange rg(const nlohmann::json& j, const char* key) { return rangeFromJson(j.at(key)); }
std::optional<Id> optId(const nlohmann::json& j, const char* key) {
    if (!j.contains(key) || j[key].is_null()) return std::nullopt;
    return j.at(key).get<std::string>();
}

}  // namespace

Command commandFromJson(const nlohmann::json& j) {
    const auto op = j.at("op").get<std::string>();
    if (op=="setMarker") return SetMarker{j.at("frame").get<int64_t>(),j.at("name").get<std::string>(),j.value("id",""),j.value("binding","timeline"),j.value("clipId","")};
    if (op=="addNote") {
        for (const auto& [k, _] : j.items())
            if (k != "op" && k != "id" && k != "begin" && k != "end" && k != "text")
                throw std::invalid_argument("invalid_note_field: " + k);
        if (!j.at("id").is_string() || !j.at("begin").is_number_integer() || !j.at("end").is_number_integer())
            throw std::invalid_argument("invalid_note");
        std::string text;
        if (j.contains("text")) {
            if (!j.at("text").is_string()) throw std::invalid_argument("invalid_note_text");
            text = j.at("text").get<std::string>();
        }
        return AddNote{j.at("id").get<std::string>(), j.at("begin").get<int64_t>(), j.at("end").get<int64_t>(), std::move(text)};
    }
    if (op=="setNoteRange") {
        for (const auto& [k, _] : j.items())
            if (k != "op" && k != "id" && k != "begin" && k != "end")
                throw std::invalid_argument("invalid_note_field: " + k);
        if (!j.at("id").is_string() || !j.at("begin").is_number_integer() || !j.at("end").is_number_integer())
            throw std::invalid_argument("invalid_note");
        return SetNoteRange{j.at("id").get<std::string>(), j.at("begin").get<int64_t>(), j.at("end").get<int64_t>()};
    }
    if (op=="setNoteText") {
        if (j.size() != 3 || !j.contains("id") || !j.contains("text") || !j.at("id").is_string() || !j.at("text").is_string())
            throw std::invalid_argument("setNoteText requires exactly op, id (string), and text (string)");
        return SetNoteText{j.at("id").get<std::string>(), j.at("text").get<std::string>()};
    }
    if (op=="deleteNote") {
        if (j.size() != 2 || !j.contains("id") || !j.at("id").is_string())
            throw std::invalid_argument("deleteNote requires exactly op and id (string)");
        return DeleteNote{j.at("id").get<std::string>()};
    }
    if (op=="setCaptions") return SetCaptions{j.at("cues").get<std::vector<Cue>>()};
    if (op=="editTrack") return EditTrack{j.at("trackId").get<Id>(),j.at("action").get<std::string>(),j.at("value").get<std::string>()};
    if (op=="setClipColor")
        return SetClipColor{j.at("clipId").get<Id>(),j.at("labelColor").get<std::string>()};
    if (op=="setClipMembership")
        return SetClipMembership{j.at("clipId").get<Id>(),optId(j,"groupId"),optId(j,"linkGroupId"),
                                 j.at("pictureOnly").get<bool>(),j.at("enabled").get<bool>()};
    if (op=="openSpace" || op=="extractRange" || op=="closeGap")
        return SpliceRange{rg(j,"timeline"), j.at("tracks").get<std::vector<Id>>(),
                           j.at("splitPrefix").get<Id>(), op=="openSpace", op=="closeGap"};
    if (op == "insertClip") {
        return InsertClip{j.at("trackId").get<std::string>(),
                          j.at("clipId").get<std::string>(),
                          j.at("assetVersionId").get<std::string>(),
                          rg(j, "timeline"),
                          st(j, "sourceStart"),
                          st(j, "sourceEnd"),
                          optId(j, "linkGroupId"), j.value("pictureOnly", false),false,
                          j.contains("speed") && !j.at("speed").is_null()
                            ? std::optional<SpeedCurve>(j.at("speed").get<SpeedCurve>()) : std::nullopt};
    }
    if (op == "overwriteClip") {
        return OverwriteClip{j.at("trackId").get<std::string>(),
                             j.at("clipId").get<std::string>(),
                             j.at("assetVersionId").get<std::string>(),
                             rg(j, "timeline"),
                             st(j, "sourceStart"),
                             st(j, "sourceEnd"),
                             optId(j, "linkGroupId"),j.value("pictureOnly",false)};
    }
    if (op == "replaceClip") {
        if (j.contains("component") && j.at("component")!="video" &&
            j.at("component")!="audio" && j.at("component")!="av")
            throw std::invalid_argument("invalid_component");
        return ReplaceClip{j.at("clipId").get<std::string>(), j.at("assetVersionId").get<std::string>(), st(j, "sourceStart"),
                           st(j, "sourceEnd"),j.contains("component") ? j.at("component").get<std::string>() : std::string{}};
    }
    if (op == "moveClip") {
        return MoveClip{j.at("clipId").get<std::string>(), j.at("toTrackId").get<std::string>(), j.at("toBegin").get<int64_t>()};
    }
    if (op == "splitClip") {
        return SplitClip{j.at("clipId").get<std::string>(), j.at("atTimelineFrame").get<int64_t>(),
                         j.at("rightClipId").get<std::string>()};
    }
    if (op == "trimClip") {
        return TrimClip{j.at("clipId").get<std::string>(), rg(j, "newTimeline"), st(j, "newSourceStart"), st(j, "newSourceEnd")};
    }
    if (op == "deleteClip") return DeleteClip{j.at("clipId").get<std::string>()};
    if (op == "rippleDeleteClip") return RippleDeleteClip{j.at("clipId").get<std::string>()};
    if (op=="setAdjustments") {
        auto layers=j.at("adjustments").get<std::vector<Adjustment>>();
        for (const auto& layer:layers) if (!project::Cube{}.parse(layer.transform.effects))
            throw std::invalid_argument("invalid adjustment LUT data or content identity");
        return SetAdjustments{std::move(layers)};
    }
    if (op == "setTransform") {
        const auto& t = j.at("transform");
        if (!t.is_object() || !t.contains("scale") || !t.contains("rotationDeg") || !t.contains("x") || !t.contains("y"))
            throw std::invalid_argument("transform needs scale, rotationDeg, x and y");
        auto tx=t.get<Transform>();
        if (!project::Cube{}.parse(tx.effects)) throw std::invalid_argument("invalid clip LUT data or content identity");
        return SetTransform{j.at("clipId").get<std::string>(),std::move(tx)};
    }
    if (op == "setAudioParams") {
        const auto& a = j.at("audio");
        return SetAudioParams{j.at("clipId").get<std::string>(),audioFromJson(a),
                              a.contains("audioStreamIndex"),a.contains("channel"),a.contains("duck")};
    }
    if (op == "setSpeedCurve") {
        SetSpeedCurve cmd;
        cmd.clipId = j.at("clipId").get<std::string>();
        if (j.contains("speed") && !j.at("speed").is_null()) cmd.speed = j.at("speed").get<SpeedCurve>();
        else if (j.contains("curve") && !j.at("curve").is_null()) cmd.speed = j.at("curve").get<SpeedCurve>();
        cmd.durationMode = j.value("durationMode", cmd.speed ? cmd.speed->durationMode : std::string{"ripple"});
        if (j.contains("newSourceEnd") && !j.at("newSourceEnd").is_null()) cmd.newSourceEnd = sourceTimeFromJson(j.at("newSourceEnd"));
        return cmd;
    }
    if (op == "setTrackLock") return SetTrackLock{j.at("trackId").get<std::string>(), j.at("locked").get<bool>()};
    if (op == "setTrackMute") return SetTrackMute{j.at("trackId").get<std::string>(), j.at("muted").get<bool>()};
    if (op == "setTrackGain") return SetTrackGain{j.at("trackId").get<std::string>(), j.at("gainDb").get<double>()};
    if (op == "setMasterGain") return SetMasterGain{j.at("gainDb").get<double>()};
    if (op == "addTrack") {
        AddTrack cmd;
        cmd.trackId = j.at("trackId").get<std::string>();
        const auto kind = j.value("kind", std::string{"video"});
        cmd.kind = kind == "audio" ? TrackKind::Audio : TrackKind::Video;
        cmd.index = j.value("index", -1);
        return cmd;
    }
    if (op == "unlinkClip") return UnlinkClip{j.at("clipId").get<std::string>()};
    throw std::invalid_argument("unknown op: " + op);
}

nlohmann::json commandToJson(const Command& command) {
    return std::visit(
        [](const auto& cmd) -> nlohmann::json {
            using T = std::decay_t<decltype(cmd)>;
            if constexpr (std::is_same_v<T, SetMarker>) return {{"op","setMarker"},{"frame",cmd.frame},{"name",cmd.name},{"id",cmd.id},{"binding",cmd.binding},{"clipId",cmd.clipId}};
            else if constexpr (std::is_same_v<T, AddNote>) return {{"op","addNote"},{"id",cmd.id},{"begin",cmd.begin},{"end",cmd.end},{"text",cmd.text}};
            else if constexpr (std::is_same_v<T, SetNoteRange>) return {{"op","setNoteRange"},{"id",cmd.id},{"begin",cmd.begin},{"end",cmd.end}};
            else if constexpr (std::is_same_v<T, SetNoteText>) return {{"op","setNoteText"},{"id",cmd.id},{"text",cmd.text}};
            else if constexpr (std::is_same_v<T, DeleteNote>) return {{"op","deleteNote"},{"id",cmd.id}};
            else if constexpr (std::is_same_v<T, SetCaptions>) return {{"op","setCaptions"},{"cues",cmd.cues}};
            else if constexpr (std::is_same_v<T, EditTrack>) {
                return {{"op","editTrack"},{"trackId",cmd.trackId},{"action",cmd.action},{"value",cmd.value}};
            } else if constexpr (std::is_same_v<T, SetClipColor>) {
                return {{"op","setClipColor"},{"clipId",cmd.clipId},{"labelColor",cmd.labelColor}};
            } else if constexpr (std::is_same_v<T, SetClipMembership>) {
                nlohmann::json j={{"op","setClipMembership"},{"clipId",cmd.clipId},
                                  {"pictureOnly",cmd.pictureOnly},{"enabled",cmd.enabled}};
                if (cmd.groupId) j["groupId"]=*cmd.groupId;
                if (cmd.linkGroupId) j["linkGroupId"]=*cmd.linkGroupId;
                return j;
            } else if constexpr (std::is_same_v<T, SpliceRange>) {
                return {{"op",cmd.openSpace?"openSpace":cmd.gapsOnly?"closeGap":"extractRange"},
                        {"timeline",toJson(cmd.timeline)},{"tracks",cmd.tracks},{"splitPrefix",cmd.splitPrefix}};
            } else if constexpr (std::is_same_v<T, InsertClip>) {
                nlohmann::json j = {{"op", "insertClip"},
                                    {"trackId", cmd.trackId},
                                    {"clipId", cmd.clipId},
                                    {"assetVersionId", cmd.assetVersionId},
                                    {"timeline", toJson(cmd.timeline)},
                                    {"sourceStart", toJson(cmd.sourceStart)},
                                    {"sourceEnd", toJson(cmd.sourceEnd)}};
                if (cmd.linkGroupId) j["linkGroupId"] = *cmd.linkGroupId;
                if (cmd.pictureOnly) j["pictureOnly"] = true;
                if (cmd.speed) j["speed"]=*cmd.speed;
                return j;
            } else if constexpr (std::is_same_v<T, OverwriteClip>) {
                nlohmann::json j = {{"op", "overwriteClip"},
                                    {"trackId", cmd.trackId},
                                    {"clipId", cmd.clipId},
                                    {"assetVersionId", cmd.assetVersionId},
                                    {"timeline", toJson(cmd.timeline)},
                                    {"sourceStart", toJson(cmd.sourceStart)},
                                    {"sourceEnd", toJson(cmd.sourceEnd)}};
                if (cmd.linkGroupId) j["linkGroupId"] = *cmd.linkGroupId;
                if (cmd.pictureOnly) j["pictureOnly"]=true;
                return j;
            } else if constexpr (std::is_same_v<T, ReplaceClip>) {
                nlohmann::json j={{"op", "replaceClip"},
                        {"clipId", cmd.clipId},
                        {"assetVersionId", cmd.assetVersionId},
                        {"sourceStart", toJson(cmd.sourceStart)},
                        {"sourceEnd", toJson(cmd.sourceEnd)}};
                if (!cmd.component.empty()) j["component"]=cmd.component;
                return j;
            } else if constexpr (std::is_same_v<T, MoveClip>) {
                return {{"op", "moveClip"}, {"clipId", cmd.clipId}, {"toTrackId", cmd.toTrackId}, {"toBegin", cmd.toBegin}};
            } else if constexpr (std::is_same_v<T, SplitClip>) {
                return {{"op", "splitClip"},
                        {"clipId", cmd.clipId},
                        {"atTimelineFrame", cmd.atTimelineFrame},
                        {"rightClipId", cmd.rightClipId}};
            } else if constexpr (std::is_same_v<T, TrimClip>) {
                return {{"op", "trimClip"},
                        {"clipId", cmd.clipId},
                        {"newTimeline", toJson(cmd.newTimeline)},
                        {"newSourceStart", toJson(cmd.newSourceStart)},
                        {"newSourceEnd", toJson(cmd.newSourceEnd)}};
            } else if constexpr (std::is_same_v<T, DeleteClip>) {
                return {{"op", "deleteClip"}, {"clipId", cmd.clipId}};
            } else if constexpr (std::is_same_v<T, RippleDeleteClip>) {
                return {{"op", "rippleDeleteClip"}, {"clipId", cmd.clipId}};
            } else if constexpr (std::is_same_v<T, SetAdjustments>) {
                return {{"op","setAdjustments"},{"adjustments",cmd.adjustments}};
            } else if constexpr (std::is_same_v<T, SetTransform>) {
                return {{"op", "setTransform"}, {"clipId", cmd.clipId}, {"transform", toJson(cmd.transform)}};
            } else if constexpr (std::is_same_v<T, SetAudioParams>) {
                auto a=toJson(cmd.audio);
                if (cmd.setStream) a["audioStreamIndex"]=cmd.audio.audioStreamIndex;
                if (cmd.setChannel) a["channel"]=cmd.audio.channel;
                if (cmd.setDuck) a["duck"]=cmd.audio.duck;
                return {{"op", "setAudioParams"}, {"clipId", cmd.clipId}, {"audio", a}};
            } else if constexpr (std::is_same_v<T, SetSpeedCurve>) {
                nlohmann::json j = {{"op", "setSpeedCurve"}, {"clipId", cmd.clipId}, {"durationMode", cmd.durationMode}};
                if (cmd.speed) j["speed"] = nlohmann::json(*cmd.speed);
                if (cmd.newSourceEnd) j["newSourceEnd"] = toJson(*cmd.newSourceEnd);
                return j;
            } else if constexpr (std::is_same_v<T, SetTrackLock>) {
                return {{"op", "setTrackLock"}, {"trackId", cmd.trackId}, {"locked", cmd.locked}};
            } else if constexpr (std::is_same_v<T, SetTrackMute>) {
                return {{"op", "setTrackMute"}, {"trackId", cmd.trackId}, {"muted", cmd.muted}};
            } else if constexpr (std::is_same_v<T, SetMasterGain>) {
                return {{"op","setMasterGain"},{"gainDb",cmd.gainDb}};
            } else if constexpr (std::is_same_v<T, SetTrackGain>) {
                return {{"op", "setTrackGain"}, {"trackId", cmd.trackId}, {"gainDb", cmd.gainDb}};
            } else if constexpr (std::is_same_v<T, AddTrack>) {
                return {{"op", "addTrack"},
                        {"trackId", cmd.trackId},
                        {"kind", cmd.kind == TrackKind::Audio ? "audio" : "video"},
                        {"index", cmd.index}};
            } else if constexpr (std::is_same_v<T, UnlinkClip>) {
                return {{"op", "unlinkClip"}, {"clipId", cmd.clipId}};
            } else {
                return {{"op", "unknown"}};
            }
        },
        command);
}

EditBatch batchFromJson(const nlohmann::json& j) {
    EditBatch batch;
    if(j.contains("reason")) batch.reason=j.at("reason").get<std::string>();
    if(j.contains("revertTarget") || j.contains("multicamJson")) throw std::runtime_error("internal batch fields");
    batch.projectId = j.at("projectId").get<std::string>();
    batch.sequenceId = j.at("sequenceId").get<std::string>();
    batch.expectedRevision = j.at("expectedRevision").get<int64_t>();
    batch.requestId = j.at("requestId").get<std::string>();
    if (j.contains("runId") && !j["runId"].is_null()) batch.runId = j["runId"].get<std::string>();
    for (const auto& op : j.at("operations")) batch.operations.push_back(commandFromJson(op));
    return batch;
}

}  // namespace manduo
