#include "ShotAnalysis.h"
#include "EventSearch.h"
#include "ShotFrames.h"
#include "ShotRhythm.h"
#include "common/PathUtf8.h"
#include "media/CutDetector.h"
#include "media/SourceClock.h"
#include "project/Sha256.h"
#include <algorithm>
#include <set>
#include <iomanip>
#include <map>
#include <sstream>

namespace manduo::application {
namespace {

std::filesystem::path resolveMediaPath(const project::ProjectStore& store, const project::AssetVersionRecord& rec) {
    if (rec.originalPath && !rec.originalPath->empty()) {
        auto p = pathFromUtf8(*rec.originalPath);
        if (std::filesystem::exists(p)) return p;
    }
    if (rec.relativePath && !rec.relativePath->empty()) {
        auto p = store.root() / pathFromUtf8(*rec.relativePath);
        if (std::filesystem::exists(p)) return p;
    }
    return {};
}

std::string makeRevisionRowId(const std::string& analysisRef, int64_t revision) {
    return analysisRef + "@r" + std::to_string(revision);
}

std::string encodeCursor(const std::string& analysisRef, int64_t revision, const std::string& view, size_t offset) {
    return analysisRef + "|" + std::to_string(revision) + "|" + view + "|" + std::to_string(offset);
}

bool decodeCursor(const std::string& cursor, const std::string& expectedRef, int64_t expectedRev,
                  const std::string& expectedView, size_t& outOffset) {
    if (cursor.empty()) {
        outOffset = 0;
        return true;
    }
    std::vector<std::string> parts;
    std::stringstream ss(cursor);
    std::string seg;
    while (std::getline(ss, seg, '|')) parts.push_back(seg);
    if (parts.size() != 4) return false;
    if (parts[0] != expectedRef || parts[2] != expectedView) return false;
    try {
        if (std::stoll(parts[1]) != expectedRev) return false;
        outOffset = static_cast<size_t>(std::stoull(parts[3]));
        return encodeCursor(expectedRef,expectedRev,expectedView,outOffset)==cursor;
    } catch (...) {
        return false;
    }
}

nlohmann::json loadManifestRevision(const project::ProjectStore& store, const std::string& analysisRef,
                                    int64_t requestedRev, int64_t& resolvedRev) {
    auto head = store.getAnalysis(analysisRef);
    if (!head || head->kind != "shot_manifest" || requestedRev < 0) return nlohmann::json();
    auto headDoc = nlohmann::json::parse(head->payload, nullptr, false);
    if (!headDoc.is_object() || headDoc.value("analysisRef", "") != analysisRef) return nlohmann::json();
    const int64_t latestRev = headDoc.value("revision", int64_t{1});
    resolvedRev = (requestedRev > 0) ? requestedRev : latestRev;
    if (resolvedRev == latestRev) return headDoc;
    auto revRow = store.getAnalysis(makeRevisionRowId(analysisRef, resolvedRev));
    if (!revRow || revRow->kind != "shot_manifest_revision") return nlohmann::json();
    auto revDoc = nlohmann::json::parse(revRow->payload, nullptr, false);
    if (!revDoc.is_object() || revDoc.value("analysisRef", "") != analysisRef ||
        revDoc.value("revision", int64_t{0}) != resolvedRev) return nlohmann::json();
    return revDoc;
}

using Json = nlohmann::json;

// Only persist the fields consumed by the shot manifest. No frame pixels or
// decoder objects belong in an engineering project or a job response.
Json saveMarks(const std::vector<media::CutMark>& marks) {
    Json result = Json::array();
    for (const auto& m : marks)
        result.push_back({m.frame,m.pts,m.type,m.confidence,m.transitionStartFrame,m.transitionEndFrame});
    return result;
}

std::vector<media::CutMark> loadMarks(const Json& rows, int64_t lo, int64_t hi) {
    std::vector<media::CutMark> result;
    for (const auto& row : rows) {
        media::CutMark m;
        m.frame=row.at(0); m.pts=row.at(1); m.type=row.at(2).get<std::string>();
        m.confidence=row.at(3); m.transitionStartFrame=row.at(4); m.transitionEndFrame=row.at(5);
        if (m.frame < lo || m.frame >= hi) throw std::runtime_error("invalid boundary checkpoint");
        result.push_back(std::move(m));
    }
    return result;
}

struct ScanStats {
    int64_t decoded{}, reused{}, sampled{}, sampleHits{};
    std::string checkpoint;
    Json ranges = Json::array();
};

media::CutReport scanItem(project::ProjectStore& store, const ShotAnalysisStartRequest& req, size_t idx,
                          const std::string& itemId, const std::filesystem::path& path,
                          const project::AssetVersionRecord& asset, const media::SourceClock& clock,
                          int64_t lo, int64_t hi, ScanStats& stats) {
    const auto& item = req.items[idx];
    if (!req.onScan) return media::detectCuts(path,item.threshold,lo,hi);
    project::AnalysisRecord row;
    row.assetVersionId=item.assetVersionId;
    row.timeBase=clock.timeBase;
    row.kind="shot_boundary_checkpoint";
    row.algorithmVersion="shot-boundary-v3";
    row.analysisId="sa-block-"+project::sha256Bytes(Json::array({
        row.algorithmVersion,row.assetVersionId,asset.sha256.value_or(""),pathToUtf8(path),
        std::filesystem::file_size(path),std::filesystem::last_write_time(path).time_since_epoch().count(),
        clock.streamIndex,clock.frameCount(),clock.streamStartPts,clock.timeBase.num,clock.timeBase.den,
        lo,hi,item.threshold
    }).dump());
    stats.checkpoint=row.analysisId;
    media::CutReport prefix;
    prefix.algorithm=row.algorithmVersion;
    int64_t cursor=lo;
    if (auto saved=store.getAnalysis(row.analysisId); saved && saved->kind==row.kind &&
        saved->algorithmVersion==row.algorithmVersion && saved->assetVersionId==row.assetVersionId) {
        const auto data=Json::parse(saved->payload);
        cursor=data.at("until");
        if (cursor<=lo || cursor>hi) throw std::runtime_error("invalid boundary checkpoint");
        prefix.cuts=loadMarks(data.at("cuts"),lo,cursor);
        prefix.lowConfidenceCandidates=loadMarks(data.at("candidates"),lo,cursor);
        prefix.totalFrames=cursor-lo;
        stats.reused+=prefix.totalFrames;
    }
    auto report = [&](int64_t until, const media::CutReport& part) {
        const auto fraction=double(until-lo)/double(hi-lo);
        auto ranges=stats.ranges;
        if (until>lo) ranges.push_back({{"itemId",itemId},{"sourceInFrame",lo},{"sourceOutFrame",until}});
        auto preview=Json::array();
        int64_t start=lo;
        auto addPreview = [&](const auto& marks) {
            for (const auto& mark : marks) {
                if (preview.size()>=10) break;
                preview.push_back({{"itemId",itemId},{"inFrame",start},{"outFrame",mark.frame}});
                start=mark.frame;
            }
        };
        addPreview(prefix.cuts);
        addPreview(part.cuts);
        req.onScan({{"currentFrame",until-lo},{"totalFrames",hi-lo},{"itemId",itemId},
                    {"progress",std::min(99.0,100.0*(idx+fraction)/req.items.size())},
                    {"decodedFrames",stats.decoded+part.decodedFrames},{"reusedFrames",stats.reused},
                    {"sampleDecodedFrames",stats.sampled},{"completedRanges",ranges},{"previewShots",preview}});
    };
    media::CutReport part;
    report(cursor,part);
    if (cursor<hi) {
        media::CutProgress progress;
        progress.cancelled=req.cancelled;
        progress.resumeFrame=cursor;
        progress.scanned=[&](int64_t scanned,int64_t decoded) {
            req.onScan({{"scannedFrame",scanned},{"decodedFrames",stats.decoded+decoded}});
        };
        progress.checkpoint=[&](int64_t until,const media::CutReport& span) {
            auto cuts=saveMarks(prefix.cuts), candidates=saveMarks(prefix.lowConfidenceCandidates);
            for (auto& m : saveMarks(span.cuts)) cuts.push_back(std::move(m));
            for (auto& m : saveMarks(span.lowConfidenceCandidates)) candidates.push_back(std::move(m));
            row.startPts=clock.frameAt(lo).inPts;
            row.endPts=clock.frameAt(until-1).outPts;
            row.payload=Json{{"until",until},{"cuts",cuts},{"candidates",candidates}}.dump();
            if (!store.upsertAnalysis(row)) throw std::runtime_error("cannot store boundary checkpoint");
            cursor=until;
            report(cursor,span);
        };
        part=media::detectCuts(path,item.threshold,lo,hi,&progress);
        if (!part.totalFrames || req.cancelled()) {
            report(cursor,part);
            return {};
        }
        if (part.algorithm!=prefix.algorithm) {
            stats.checkpoint.clear();
            report(hi,part);
            prefix.algorithm=part.algorithm;
        }
        prefix.cuts.insert(prefix.cuts.end(),part.cuts.begin(),part.cuts.end());
        prefix.lowConfidenceCandidates.insert(prefix.lowConfidenceCandidates.end(),
                                              part.lowConfidenceCandidates.begin(),part.lowConfidenceCandidates.end());
        stats.decoded+=part.decodedFrames;
        prefix.totalFrames=hi-lo;
    }
    stats.ranges.push_back({{"itemId",itemId},{"sourceInFrame",lo},{"sourceOutFrame",hi}});
    return prefix;
}

std::vector<Json> sampleBatch(project::ProjectStore& store, const std::string& assetId,
                              const std::filesystem::path& source, const media::SourceClock& clock,
                              const std::vector<int64_t>& bounds, size_t begin, size_t end, ScanStats& stats) {
    if (stats.checkpoint.empty()) return selectShotBatch(source,clock,bounds,begin,end,stats.sampled);
    project::AnalysisRecord row;
    row.assetVersionId=assetId;
    row.timeBase=clock.timeBase;
    row.startPts=clock.frameAt(bounds[begin]).inPts;
    row.endPts=clock.frameAt(bounds[end]-1).outPts;
    row.kind="shot_sample_checkpoint";
    row.algorithmVersion="shot-sample-v1";
    const std::vector<int64_t> edges(bounds.begin()+begin,bounds.begin()+end+1);
    row.analysisId="sa-sample-"+project::sha256Bytes(Json::array({
        row.algorithmVersion,stats.checkpoint,edges
    }).dump());
    if (auto saved=store.getAnalysis(row.analysisId); saved && saved->kind==row.kind &&
        saved->algorithmVersion==row.algorithmVersion && saved->assetVersionId==assetId) {
        auto samples=Json::parse(saved->payload).get<std::vector<Json>>();
        if (samples.size()!=end-begin) throw std::runtime_error("invalid sample checkpoint");
        stats.sampleHits+=static_cast<int64_t>(samples.size());
        return samples;
    }
    auto samples=selectShotBatch(source,clock,bounds,begin,end,stats.sampled);
    row.payload=Json(samples).dump();
    if (!store.upsertAnalysis(row)) throw std::runtime_error("cannot store sample checkpoint");
    return samples;
}

}  // namespace

nlohmann::json shotAnalysisIdentity(const ShotAnalysisStartRequest& req) {
    if (req.items.empty()) {
        return {{"ok", false}, {"code", "empty_scope"}, {"message", "items must not be empty"}};
    }

    // The request key determines the identity, all operation inputs determine whether replay is safe.
    auto parameters = nlohmann::json::array();
    std::set<std::string> itemIds;
    for (const auto& item : req.items) {
        const auto id = item.itemId.empty() ? "item-" + std::to_string(parameters.size()+1) : item.itemId;
        if (!itemIds.insert(id).second) return {{"ok",false},{"code","duplicate_item_id"}};
        parameters.push_back({id,item.assetVersionId,item.sourceInFrame,item.sourceOutFrame,item.threshold,
                              item.audioTrack,item.includeAudio,item.includeEvents});
    }
    const auto digest = project::sha256Bytes(parameters.dump());
    const auto hash = project::sha256Bytes(req.requestId.empty() ? "input:"+digest : "request:"+req.requestId).substr(0,16);
    const std::string analysisRef = "sa-" + hash;
    const std::string jobId = "job-sa-" + hash;
    return {{"ok",true},{"jobId",jobId},{"analysisRef",analysisRef},{"parametersDigest",digest}};
}

nlohmann::json startShotAnalysis(project::ProjectStore& store, const ShotAnalysisStartRequest& req) {
    const auto identity=shotAnalysisIdentity(req);
    if (!identity.at("ok").get<bool>()) return identity;
    const auto digest=identity.at("parametersDigest").get<std::string>();
    const auto analysisRef=identity.at("analysisRef").get<std::string>();
    const auto jobId=identity.at("jobId").get<std::string>();
    const auto cancelled=[&] {return req.cancelled && req.cancelled();};
    ScanStats stats;
    if (auto existing = store.getAnalysis(analysisRef)) {
        auto doc = nlohmann::json::parse(existing->payload, nullptr, false);
        if (!doc.is_object() || doc.value("requestId","") != req.requestId || doc.value("parametersDigest","") != digest)
            return {{"ok",false},{"code","request_conflict"}};
        return {{"ok",true},{"idempotentReplay",true},{"jobId",jobId},{"analysisRef",analysisRef},
                {"revision",doc.at("revision")},{"items",doc.at("items")},{"shotCount",doc.at("shots").size()},
                {"missingCount",doc.at("missing").size()}};
    }

    nlohmann::json itemsOut = nlohmann::json::array();
    nlohmann::json shotsOut = nlohmann::json::array();
    nlohmann::json audioOut = nlohmann::json::array();
    nlohmann::json eventsOut = nlohmann::json::array();
    nlohmann::json missingOut = nlohmann::json::array();
    nlohmann::json candidates = nlohmann::json::array();

    // Dedup only compatible source intervals and analysis options.
    std::map<std::string,std::pair<std::string,ShotAnalysisItemInput>> seenContent;
    std::string primaryAssetId;

    for (size_t idx = 0; idx < req.items.size(); ++idx) {
        if (cancelled()) return {{"ok",false},{"code","cancelled"}};
        if (idx && req.onProgress) req.onProgress(idx);
        const auto& item = req.items[idx];
        const std::string itemId = item.itemId.empty() ? ("item-" + std::to_string(idx + 1)) : item.itemId;


        auto asset = store.getAsset(item.assetVersionId);
        if (!asset) {
            itemsOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"status", "failed"},
                                {"errorCode", "asset_not_found"}, {"errorMessage", "asset version not found"}, {"shotCount", 0}});
            missingOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"reason", "asset_not_found"}});
            continue;
        }
        if (primaryAssetId.empty()) primaryAssetId = item.assetVersionId;
        const auto media = resolveMediaPath(store, *asset);
        if (media.empty() || !std::filesystem::exists(media)) {
            itemsOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"status", "failed"},
                                {"errorCode", "media_offline"}, {"errorMessage", "media file missing on disk"}, {"shotCount", 0}});
            missingOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"reason", "media_offline"}});
            continue;
        }

        // A previous richer result can satisfy a subset, never a different requested track.
        const auto contentKey = nlohmann::json::array({
            asset->sha256 && !asset->sha256->empty() ? *asset->sha256 : pathToUtf8(media),
            item.sourceInFrame,item.sourceOutFrame,item.threshold,item.audioTrack
        }).dump();
        if (auto it=seenContent.find(contentKey); it!=seenContent.end()
             && (!item.includeAudio || it->second.second.includeAudio)
             && (!item.includeEvents || it->second.second.includeEvents)) {
            itemsOut.push_back({{"itemId",itemId},{"assetVersionId",item.assetVersionId},{"status","deduplicated"},
                                {"duplicateOfItemId",it->second.first},{"shotCount",0}});
            continue;
        }
        auto failItem = [&](const char* reason) {
            itemsOut.push_back({{"itemId",itemId},{"assetVersionId",item.assetVersionId},{"status","failed"},
                                {"errorCode",reason},{"shotCount",0}});
            missingOut.push_back({{"itemId",itemId},{"assetVersionId",item.assetVersionId},{"reason",reason}});
        };
        const auto clock = media::analysisClock(media);
        const int64_t totalFrames = clock.frameCount();
        if (totalFrames <= 0) {
            itemsOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"status", "failed"},
                                {"errorCode", "probe_failed"}, {"errorMessage", "cannot probe video stream"}, {"shotCount", 0}});
            missingOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"reason", "probe_failed"}});
            continue;
        }

        const int64_t rangeIn = item.sourceInFrame == -1 ? 0 : item.sourceInFrame;
        const int64_t rangeOut = item.sourceOutFrame == -1 ? totalFrames : item.sourceOutFrame;
        if (rangeIn<0 || rangeOut<=rangeIn || rangeOut>totalFrames) {
            failItem("invalid_frame_range");
            continue;
        }
        if (item.includeAudio) {
            const auto streams = media::probeAudioStreams(media);
            if ((streams.empty() && item.audioTrack!=0) || (!streams.empty() &&
                std::none_of(streams.begin(),streams.end(),[&](const auto& st){return st.ordinal==item.audioTrack;}))) {
                failItem("audio_track_unavailable");
                continue;
            }
        }
        const auto cutReport = scanItem(store,req,idx,itemId,media,*asset,clock,rangeIn,rangeOut,stats);
        if (cancelled()) return {{"ok",false},{"code","cancelled"}};
        if (!cutReport.totalFrames) {
            failItem("video_decode_failed");
            continue;
        }
        seenContent[contentKey] = {itemId, item};
        for (const auto& mark : cutReport.lowConfidenceCandidates) {
            candidates.push_back({
                {"itemId", itemId}, {"type", mark.type}, {"frame", mark.frame},
                {"pts", std::to_string(mark.pts)}, {"score", mark.confidence},
                {"transitionStartFrame", mark.transitionStartFrame}, {"transitionEndFrame", mark.transitionEndFrame}
            });
        }

        // Build shot boundaries within [rangeIn, rangeOut)
        std::vector<int64_t> bounds;
        bounds.push_back(rangeIn);
        std::map<int64_t, media::CutMark> markByFrame;
        for (const auto& cm : cutReport.cuts) {
            if (cm.frame > rangeIn && cm.frame < rangeOut) {
                bounds.push_back(cm.frame);
                markByFrame[cm.frame] = cm;
            }
        }
        bounds.push_back(rangeOut);
        std::sort(bounds.begin(), bounds.end());
        bounds.erase(std::unique(bounds.begin(), bounds.end()), bounds.end());

        std::vector<ShotSpan> itemSpans;
        std::vector<Json> batch;
        constexpr size_t batchSize=12;
        int ordinal = 0;
        for (size_t b = 0; b + 1 < bounds.size(); ++b) {
            ++ordinal;
            const int64_t inF = bounds[b];
            const int64_t outF = bounds[b + 1];
            const auto inT = clock.frameAt(inF);
            const auto lastT = clock.frameAt(std::max(inF, outF - 1));
            std::ostringstream sid;
            sid << itemId << "-" << std::setw(3) << std::setfill('0') << ordinal;

            if (cancelled()) return {{"ok",false},{"code","cancelled"}};
            if (b%batchSize==0) {
                batch=sampleBatch(store,item.assetVersionId,media,clock,bounds,b,
                                  std::min(bounds.size()-1,b+batchSize),stats);
                if (req.onScan) req.onScan({{"sampleDecodedFrames",stats.sampled},{"reusedSampleShots",stats.sampleHits}});
            }
            const auto& reps = batch.at(b%batchSize);
            nlohmann::json boundaryOut = nlohmann::json::object();
            if (auto mit = markByFrame.find(outF); mit != markByFrame.end()) {
                boundaryOut = {
                    {"type", mit->second.type},
                    {"frame", mit->second.frame},
                    {"pts", std::to_string(mit->second.pts)},
                    {"score", mit->second.confidence},
                    {"transitionStartFrame", mit->second.transitionStartFrame},
                    {"transitionEndFrame", mit->second.transitionEndFrame},
                    {"algorithm", cutReport.algorithm}
                };
            } else {
                boundaryOut = {{"type", "end_of_range"}, {"frame", outF}, {"pts", std::to_string(lastT.outPts)}};
            }

            shotsOut.push_back({
                {"itemId", itemId},
                {"assetVersionId", item.assetVersionId},
                {"analysisRevision", 1},
                {"streamIndex", clock.streamIndex},
                {"shotId", sid.str()},
                {"ordinal", ordinal},
                {"tombstone", false},
                {"timeBase", {{"num", clock.timeBase.num}, {"den", clock.timeBase.den}}},
                {"streamStartPts", std::to_string(clock.streamStartPts)},
                {"inFrame", inF},
                {"outFrame", outF},
                {"inPts", std::to_string(inT.inPts)},
                {"outPts", std::to_string(lastT.outPts)},
                {"boundaryOut", boundaryOut},
                {"frames", reps},
                {"eventRefs", nlohmann::json::array()},
                {"audioRefs", nlohmann::json::array()},
                {"manualLocks", nlohmann::json::array()},
                {"review", "pending"}
            });

            itemSpans.push_back({
                sid.str(), inF, outF,
                static_cast<double>(inT.inPts) * clock.timeBase.toDouble(),
                static_cast<double>(lastT.outPts) * clock.timeBase.toDouble()
            });
        }

        if (cancelled()) return {{"ok",false},{"code","cancelled"}};
        if (item.includeAudio) {
            auto rhythm = analyzeShotRhythm(store, item.assetVersionId, media, clock, itemSpans, item.audioTrack);
            rhythm["itemId"] = itemId;
            audioOut.push_back(std::move(rhythm));
        }

        if (cancelled()) return {{"ok",false},{"code","cancelled"}};
        if (item.includeEvents) {
            EventIndexOptions eopts;
            eopts.assetVersionId = item.assetVersionId;
            eopts.startSec = itemSpans.front().inSec;
            eopts.endSec = itemSpans.back().outSec;
            auto ev = indexAssetEvents(store, eopts);
            ev["itemId"] = itemId;
            if (ev.contains("events")) {
                for (size_t k = shotsOut.size() - itemSpans.size(); k < shotsOut.size(); ++k) {
                    auto& shot = shotsOut[k];
                    for (const auto& event : ev.at("events")) {
                        if (event.at("beginFrame") < shot.at("outFrame") && event.at("endFrame") > shot.at("inFrame"))
                            shot["eventRefs"].push_back(event.at("eventId"));
                    }
                }
            }
            eventsOut.push_back(std::move(ev));
        }

        itemsOut.push_back({
            {"itemId", itemId},
            {"assetVersionId", item.assetVersionId},
            {"status", "ok"},
            {"shotCount", ordinal},
            {"totalFrames", totalFrames},
            {"sourceInFrame",rangeIn},{"sourceOutFrame",rangeOut},{"streamIndex",clock.streamIndex},
            {"threshold",item.threshold},{"audioTrack",item.audioTrack},
            {"includeAudio",item.includeAudio},{"includeEvents",item.includeEvents},
            {"variableFrameRate", clock.variable},
            {"timestampQuality", clock.timestampQuality},
            {"timeBase", {{"num", clock.timeBase.num}, {"den", clock.timeBase.den}}}
        });
    }

    nlohmann::json manifest = {
        {"analysisRef", analysisRef},
        {"jobId", jobId},
        {"revision", 1},
        {"requestId", req.requestId},
        {"parametersDigest",digest},
        {"items", itemsOut},
        {"shots", shotsOut},
        {"audio", audioOut},
        {"events", eventsOut},
        {"candidates", candidates},
        {"missing", missingOut},
        {"lineage", nlohmann::json::array()}
    };

    if (primaryAssetId.empty()) return {{"ok",false},{"code","asset_not_found"},{"items",itemsOut}};
    project::AnalysisRecord headRec;
    headRec.analysisId = analysisRef;
    headRec.assetVersionId = primaryAssetId;
    headRec.kind = "shot_manifest";
    headRec.algorithmVersion = "shot-manifest-v1";
    headRec.confidence = 1.0;
    headRec.timeBase = {1, 1000};
    headRec.payload = manifest.dump();


    project::AnalysisRecord revRec = headRec;
    revRec.analysisId = makeRevisionRowId(analysisRef, 1);
    revRec.kind = "shot_manifest_revision";
    if (cancelled()) return {{"ok",false},{"code","cancelled"}};
    if (!store.commitAnalysisRevision(headRec,revRec,std::nullopt)) return {{"ok",false},{"code","request_conflict"}};
    if (req.onProgress) req.onProgress(req.items.size());

    return {
        {"ok", true},
        {"jobId", jobId},
        {"status", "succeeded"},
        {"analysisRef", analysisRef},
        {"revision", 1},
        {"items", itemsOut},
        {"shotCount", static_cast<int64_t>(shotsOut.size())},
        {"missingCount", static_cast<int64_t>(missingOut.size())}
    };
}

nlohmann::json readShotAnalysis(const project::ProjectStore& store, const ShotAnalysisReadRequest& req) {
    int64_t rev = 0;
    const auto doc = loadManifestRevision(store, req.analysisRef, req.revision, rev);
    if (doc.is_null()) {
        return {{"ok", false}, {"code", "analysis_not_found"}, {"message", req.analysisRef}};
    }

    const std::string view = req.view.empty() ? "summary" : req.view;
    size_t offset = 0;
    if (!decodeCursor(req.cursor, req.analysisRef, rev, view, offset)) {
        return {{"ok", false},
                {"code", "cursor_scope_mismatch"},
                {"message", "cursor does not match requested analysisRef, revision, or view"}};
    }

    const int limit = std::clamp(req.limit, 1, 200);
    if (view == "summary") {
        return {
            {"ok", true},
            {"analysisRef", req.analysisRef},
            {"revision", rev},
            {"view", "summary"},
            {"items", doc.value("items", nlohmann::json::array())},
            {"shotCount", static_cast<int64_t>(doc.value("shots", nlohmann::json::array()).size())},
            {"audioCount", static_cast<int64_t>(doc.value("audio", nlohmann::json::array()).size())},
            {"eventCount", static_cast<int64_t>(doc.value("events", nlohmann::json::array()).size())},
            {"missingCount", static_cast<int64_t>(doc.value("missing", nlohmann::json::array()).size())}
        };
    }

    nlohmann::json arr = nlohmann::json::array();
    if (view == "shots") arr = doc.value("shots", nlohmann::json::array());
    else if (view == "candidates") arr = doc.value("candidates", nlohmann::json::array());
    else if (view == "events") arr = doc.value("events", nlohmann::json::array());
    else if (view == "audio") arr = doc.value("audio", nlohmann::json::array());
    else if (view == "missing") arr = doc.value("missing", nlohmann::json::array());
    else return {{"ok", false}, {"code", "invalid_view"}, {"message", view}};

    nlohmann::json page = nlohmann::json::array();
    const size_t total = arr.size();
    if (offset>total) return {{"ok",false},{"code","cursor_scope_mismatch"}};
    const size_t end = std::min(total, offset + static_cast<size_t>(limit));
    for (size_t i = offset; i < end; ++i) page.push_back(arr[i]);
    const std::string nextCursor = (end < total) ? encodeCursor(req.analysisRef, rev, view, end) : "";

    return {
        {"ok", true},
        {"analysisRef", req.analysisRef},
        {"revision", rev},
        {"view", view},
        {"total", static_cast<int64_t>(total)},
        {"offset", static_cast<int64_t>(offset)},
        {"items", page},
        {"nextCursor", nextCursor}
    };
}

namespace {
using Json = nlohmann::json;

void applyLocks(Json& selected, const Json& locks) {
    for (const auto& lock : locks) {
        const auto old = std::find_if(selected.begin(), selected.end(),
            [&](const Json& frame) { return frame.at("role") == lock.at("role"); });
        if (old == selected.end()) selected.push_back(lock);
        else *old = lock;
    }
}

bool inside(const Json& shot, int64_t frame) {
    return frame >= shot.at("inFrame").get<int64_t>() && frame < shot.at("outFrame").get<int64_t>();
}

bool refreshShot(Json& shot, const std::filesystem::path& path, const media::SourceClock& clock,
                 const Json& indexes, int64_t revision) {
    const auto lo = shot.at("inFrame").get<int64_t>();
    const auto hi = shot.at("outFrame").get<int64_t>();
    if (lo < 0 || hi <= lo || hi > clock.frameCount()) return false;
    std::set<std::string> roles;
    for (auto& lock : shot["manualLocks"]) {
        const auto frame = lock.at("frame").get<int64_t>();
        if (!inside(shot, frame) || !roles.insert(lock.at("role").get<std::string>()).second) return false;
        const auto t = clock.frameAt(frame);
        lock["assetVersionId"] = shot.at("assetVersionId");
        lock["streamIndex"] = clock.streamIndex;
        lock["pts"] = lock["inPts"] = std::to_string(t.inPts);
        lock["outPts"] = std::to_string(t.outPts);
    }
    shot["analysisRevision"] = revision;
    shot["streamIndex"] = clock.streamIndex;
    shot["inPts"] = std::to_string(clock.frameAt(lo).inPts);
    shot["outPts"] = std::to_string(clock.frameAt(hi - 1).outPts);
    shot["frames"] = selectShotRepresentativeFrames(path, clock, lo, hi);
    applyLocks(shot["frames"], shot["manualLocks"]);
    shot["eventRefs"] = Json::array();
    for (const auto& index : indexes) {
        if (index.at("itemId") != shot.at("itemId") || !index.contains("events")) continue;
        for (const auto& event : index.at("events")) {
            if (event.at("beginFrame") < hi && event.at("endFrame") > lo)
                shot["eventRefs"].push_back(event.at("eventId"));
        }
    }
    return true;
}
} // namespace

nlohmann::json reviseShotAnalysis(project::ProjectStore& store, const ShotAnalysisReviseRequest& req) {
    auto head = store.getAnalysis(req.analysisRef);
    if (!head || head->kind != "shot_manifest") return {{"ok", false}, {"code", "analysis_not_found"}};
    const auto previous = head->payload;
    auto doc = Json::parse(previous, nullptr, false);
    if (!doc.is_object() || doc.value("analysisRef", "") != req.analysisRef)
        return {{"ok", false}, {"code", "invalid_payload"}};
    auto currentRev = doc.at("revision").get<int64_t>();
    const auto fail = [&](const char* code) -> Json {
        return {{"ok", false}, {"code", code}, {"baseRevision", req.baseRevision},
                {"currentRevision", currentRev}, {"conflicts", Json::array({{{"code", code}}})}};
    };
    const auto digest = project::sha256Bytes(Json::array({req.baseRevision, req.actions}).dump());
    const auto receiptOrConflict = [&](const Json& receipts) -> Json {
        if (req.requestId.empty() || !receipts.contains(req.requestId)) return fail("revision_conflict");
        const auto& receipt = receipts.at(req.requestId);
        if (receipt.at("digest") != digest) return fail("request_conflict");
        auto replay = receipt.at("response");
        replay["idempotentReplay"] = true;
        return replay;
    };
    auto& receipts = doc["revisionReceipts"];
    if (currentRev != req.baseRevision || (!req.requestId.empty() && receipts.contains(req.requestId)))
        return receiptOrConflict(receipts);
    if (!req.actions.is_array() || req.actions.empty()) return fail("invalid_actions");

    const auto nextRev = currentRev + 1;
    auto& shots = doc["shots"];
    shots.erase(std::remove_if(shots.begin(), shots.end(), [](const Json& s) {
        return s.value("tombstone", false);
    }), shots.end());
    auto& lineage = doc["lineage"];
    auto affected = Json::array();
    std::set<std::string> changed;
    std::map<std::string, std::pair<std::filesystem::path, media::SourceClock>> sources;
    for (const auto& act : req.actions) {
        if (!act.is_object() || !act.contains("op") || !act.at("op").is_string()) return fail("invalid_action");
        const auto op = act.value("op", "");
        const auto id = act.value(op == "merge_shots" ? "leftShotId" : "shotId", "");
        const auto left = std::find_if(shots.begin(), shots.end(), [&](const Json& s) {
            return s.at("shotId") == id;
        });
        if (left == shots.end()) return fail("shot_not_found");
        affected.push_back(id);
        if (op == "set_label") {
            if (!act.contains("review") && !act.contains("label")) return fail("invalid_label");
            for (const auto key : {"review", "label"}) {
                if (!act.contains(key)) continue;
                if (!act.at(key).is_string()) return fail("invalid_label");
                (*left)[key] = act.at(key);
            }
            (*left)["analysisRevision"] = nextRev;
            continue;
        }
        const auto assetId = left->at("assetVersionId").get<std::string>();
        const auto itemId = left->at("itemId").get<std::string>();
        if (sources.find(assetId) == sources.end()) {
            const auto asset = store.getAsset(assetId);
            if (!asset) return fail("asset_not_found");
            const auto mediaPath = resolveMediaPath(store, *asset);
            if (mediaPath.empty()) return fail("media_offline");
            sources.emplace(assetId, std::make_pair(mediaPath, media::analysisClock(mediaPath)));
        }
        const auto& [path, clock] = sources.at(assetId);
        if (left->value("streamIndex", clock.streamIndex) != clock.streamIndex ||
            left->at("streamStartPts") != std::to_string(clock.streamStartPts) ||
            left->at("timeBase").at("num") != clock.timeBase.num ||
            left->at("timeBase").at("den") != clock.timeBase.den)
            return fail("source_clock_changed");
        const auto refresh = [&](Json& s) { return refreshShot(s, path, clock, doc["events"], nextRev); };
        if (op == "lock_frame") {
            const auto role = act.value("role", "representative");
            if (role != "representative" && role != "first_stable" && role != "last_stable" &&
                role != "sharp_subject" && role != "peak_change") return fail("invalid_role");
            if (!act.contains("frame") || !act.at("frame").is_number_integer() ||
                !inside(*left, act.at("frame").get<int64_t>())) return fail("frame_out_of_range");
            auto& locks = (*left)["manualLocks"];
            locks.erase(std::remove_if(locks.begin(), locks.end(), [&](const Json& lock) {
                return lock.at("role") == role;
            }), locks.end());
            locks.push_back({{"role", role}, {"frame", act.at("frame")}, {"revision", nextRev}});
            if (!refresh(*left)) return fail("lock_conflict");
        } else if (op == "split_shot") {
            if (!act.contains("splitFrame") || !act.at("splitFrame").is_number_integer())
                return fail("split_out_of_range");
            const auto frame = act.at("splitFrame").get<int64_t>();
            if (!inside(*left, frame) || frame == left->at("inFrame")) return fail("split_out_of_range");
            const auto a = id + "a", b = id + "b";
            Json right = *left;
            (*left)["shotId"] = a;
            right["shotId"] = b;
            (*left)["parentShotId"] = right["parentShotId"] = id;
            left->erase("parentShotIds");
            right.erase("parentShotIds");
            (*left)["outFrame"] = right["inFrame"] = frame;
            (*left)["boundaryOut"] = {{"type", "manual"}, {"frame", frame},
                                      {"pts", std::to_string(clock.frameAt(frame).inPts)}};
            for (Json* part : {&*left, &right}) {
                auto& locks = (*part)["manualLocks"];
                locks.erase(std::remove_if(locks.begin(), locks.end(), [&](const Json& lock) {
                    return !inside(*part, lock.at("frame").get<int64_t>());
                }), locks.end());
                if (!refresh(*part)) return fail("lock_conflict");
            }
            shots.insert(left + 1, right);
            lineage.push_back({{"op", "split"}, {"parentShotId", id}, {"children", {a, b}}, {"revision", nextRev}});
            affected.push_back(a);
            affected.push_back(b);
            changed.insert(itemId);
        } else if (op == "merge_shots") {
            const auto rid = act.value("rightShotId", "");
            const auto right = left + 1;
            if (right == shots.end() || right->at("shotId") != rid || right->at("itemId") != itemId ||
                right->at("assetVersionId") != assetId || right->value("streamIndex", clock.streamIndex) != clock.streamIndex ||
                right->at("timeBase") != left->at("timeBase") || right->at("streamStartPts") != left->at("streamStartPts") ||
                right->at("inFrame") != left->at("outFrame") ||
                right->at("inPts") != left->at("outPts")) return fail("incompatible_shots");
            for (const auto key : {"review", "label"}) {
                if (!right->contains(key) || (std::string(key) == "review" && right->at(key) == "pending")) continue;
                if (left->contains(key) && left->at(key) != right->at(key) &&
                    !(std::string(key) == "review" && left->at(key) == "pending")) return fail("label_conflict");
                (*left)[key] = right->at(key);
            }
            const auto merged = id + "+" + rid;
            (*left)["shotId"] = merged;
            (*left)["parentShotId"] = id;
            (*left)["parentShotIds"] = {id, rid};
            (*left)["outFrame"] = right->at("outFrame");
            (*left)["boundaryOut"] = right->at("boundaryOut");
            for (const auto& lock : right->at("manualLocks")) (*left)["manualLocks"].push_back(lock);
            if (!refresh(*left)) return fail("lock_conflict");
            shots.erase(right);
            lineage.push_back({{"op", "merge"}, {"parents", {id, rid}}, {"child", merged}, {"revision", nextRev}});
            affected.push_back(rid);
            affected.push_back(merged);
            changed.insert(itemId);
        } else return fail("unknown_action");
    }

    for (auto& item : doc["items"]) {
        const auto itemId = item.at("itemId").get<std::string>();
        if (!changed.count(itemId)) continue;
        const auto assetId = item.at("assetVersionId").get<std::string>();
        const auto& clock = sources.at(assetId).second;
        std::vector<ShotSpan> spans;
        for (auto& s : shots) {
            if (s.at("itemId") != itemId) continue;
            s["ordinal"] = spans.size() + 1;
            const auto lo = s.at("inFrame").get<int64_t>(), hi = s.at("outFrame").get<int64_t>();
            spans.push_back({s.at("shotId").get<std::string>(), lo, hi,
                             clock.frameAt(lo).inPts * clock.timeBase.toDouble(),
                             clock.frameAt(hi - 1).outPts * clock.timeBase.toDouble()});
        }
        item["shotCount"] = spans.size();
        for (auto& audio : doc["audio"]) {
            if (audio.at("itemId") == itemId) updateShotPacing(audio, spans);
        }
    }

    doc["revision"] = nextRev;
    Json response = {{"ok", true}, {"analysisRef", req.analysisRef}, {"baseRevision", req.baseRevision},
                     {"revision", nextRev}, {"affectedShotIds", affected}, {"conflicts", Json::array()},
                     {"lineage", lineage}};
    if (!req.requestId.empty()) receipts[req.requestId] = {{"digest", digest}, {"response", response}};
    head->payload = doc.dump();
    auto revRec = *head;
    revRec.analysisId = makeRevisionRowId(req.analysisRef, nextRev);
    revRec.kind = "shot_manifest_revision";
    if (!store.commitAnalysisRevision(*head, revRec, previous)) {
        // Another writer committed between the read and BEGIN IMMEDIATE.
        // Report the winner's revision, or its existing receipt for an identical replay.
        const auto winner = loadManifestRevision(store, req.analysisRef, 0, currentRev);
        if (!winner.is_object()) return fail("analysis_not_found");
        return receiptOrConflict(winner.value("revisionReceipts", Json::object()));
    }
    return response;
}

nlohmann::json exportShotAnalysisFrames(project::ProjectStore& store, const ShotAnalysisExportFramesRequest& req) {
    int64_t rev = 0;
    const auto doc = loadManifestRevision(store, req.analysisRef, req.revision, rev);
    if (doc.is_null()) {
        return {{"ok", false}, {"code", "analysis_not_found"}, {"message", req.analysisRef}};
    }

    nlohmann::json allFrames = nlohmann::json::array();
    nlohmann::json allFailures = nlohmann::json::array();

    // Direct explicit time/frame query on an item (for VFR display-interval verification!)
    if (!req.explicitTimesMs.empty() || !req.explicitFrames.empty()) {
        std::string avId;
        ShotFrameExportRequest freq;
        for (const auto& it : doc.value("items", nlohmann::json::array())) {
            if (it.value("status", "") != "ok") continue;
            if (req.itemId.empty() || it.value("itemId", "") == req.itemId) {
                if (!avId.empty()) return {{"ok", false}, {"code", "ambiguous_item"}};
                freq.shotInFrame = it.value("sourceInFrame", int64_t{0});
                freq.shotOutFrame = it.value("sourceOutFrame", int64_t{0});
                avId = it.value("assetVersionId", "");
            }
        }
        if (avId.empty()) return {{"ok", false}, {"code", "item_not_found"}, {"message", req.itemId}};
        freq.assetVersionId = avId;
        freq.analysisRef = req.analysisRef;
        freq.analysisRevision = rev;
        freq.shotId = req.itemId.empty() ? "explicit" : req.itemId;
        freq.explicitFrames = req.explicitFrames;
        freq.explicitTimesMs = req.explicitTimesMs;
        freq.format = req.format;
        freq.maxWidth = req.maxWidth;
        return exportShotFrames(store, freq);
    }

    const auto& shots = doc.at("shots");
    std::set<std::string> requested(req.shotIds.begin(), req.shotIds.end());
    for (const auto& sh : shots) {
        if (!sh.value("tombstone", false)) requested.erase(sh.at("shotId").get<std::string>());
    }
    if (!requested.empty()) return {{"ok", false}, {"code", "shot_not_found"}, {"missingShotIds", requested}};
    for (const auto& sh : shots) {
        if (sh.value("tombstone", false)) continue;
        const std::string sid = sh.value("shotId", "");
        if (!req.shotIds.empty() && std::find(req.shotIds.begin(), req.shotIds.end(), sid) == req.shotIds.end()) {
            continue;
        }
        ShotFrameExportRequest freq;
        freq.assetVersionId = sh.value("assetVersionId", "");
        freq.analysisRef = req.analysisRef;
        freq.analysisRevision = rev;
        freq.shotId = sid;
        freq.shotInFrame = sh.value("inFrame", int64_t{0});
        freq.shotOutFrame = sh.value("outFrame", int64_t{0});
        freq.roles = req.roles;
        freq.selectedFrames = sh.value("frames", Json::array());
        applyLocks(freq.selectedFrames, sh.value("manualLocks", Json::array()));
        freq.format = req.format;
        freq.maxWidth = req.maxWidth;
        auto res = exportShotFrames(store, freq);
        if (res.value("ok", false)) {
            for (const auto& f : res.value("frames", nlohmann::json::array())) allFrames.push_back(f);
            for (const auto& fail : res.value("failures", nlohmann::json::array())) allFailures.push_back(fail);
        } else {
            allFailures.push_back({{"shotId", sid}, {"code", res.value("code", "export_failed")},
                                   {"message", res.value("message", "")}});
        }
    }

    return {
        {"ok", true},
        {"analysisRef", req.analysisRef},
        {"revision", rev},
        {"exportedCount", static_cast<int64_t>(allFrames.size())},
        {"frames", allFrames},
        {"failures", allFailures}
    };
}

}  // namespace manduo::application
