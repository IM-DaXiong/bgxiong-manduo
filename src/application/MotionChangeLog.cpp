#include "application/MotionChangeLog.h"
#include "project/JsonCodec.h"
#include "project/ProjectStore.h"
#include "project/Sqlite.h"
#include <chrono>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace manduo::application {
namespace {
using Json = nlohmann::json;
using project::bindInt64;
using project::bindText;
using project::check;
using project::columnText;
using project::prepare;

constexpr int64_t kKeepNewest = 2000;

int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

void exec(sqlite3* db, const char* sql, const char* what) {
    check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), db, what);
}

struct Card {
    std::string trackId, assetVersionId;
    Json state;
};

std::map<std::string, Card> cardsOf(const Sequence& seq) {
    std::map<std::string, Card> out;
    for (const auto& track : seq.videoTracks)
        for (const auto& clip : track.clips)
            if (clip.assetVersionId.starts_with("motion-"))
                out[clip.clipId] = {track.trackId, clip.assetVersionId,
                    {{"trackId", track.trackId}, {"begin", clip.timeline.begin}, {"end", clip.timeline.end},
                     {"sourceStart", toJson(clip.sourceStart)}, {"sourceEnd", toJson(clip.sourceEnd)},
                     {"assetVersionId", clip.assetVersionId}}};
    return out;
}

// Origin recorded by importMotionCard: {bundleId,digest,sceneId,sceneRevision,templateRef}.
Json originOf(sqlite3* db, const std::string& assetVersionId) {
    auto stmt = prepare(db, "SELECT synopsis FROM intent WHERE asset_version_id=? AND author_kind='import' ORDER BY revision DESC,rowid DESC LIMIT 1");
    bindText(stmt.get(), 1, assetVersionId);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return Json::object();
    auto parsed = Json::parse(columnText(stmt.get(), 0), nullptr, false);
    return parsed.is_object() ? parsed : Json::object();
}

int64_t metaInt(sqlite3* db, const char* key, int64_t fallback) {
    auto stmt = prepare(db, "SELECT value FROM motion_meta WHERE key=?");
    bindText(stmt.get(), 1, key);
    return sqlite3_step(stmt.get()) == SQLITE_ROW ? sqlite3_column_int64(stmt.get(), 0) : fallback;
}

void setMeta(sqlite3* db, const std::string& key, int64_t value) {
    auto stmt = prepare(db, "INSERT INTO motion_meta(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    bindText(stmt.get(), 1, key);
    bindInt64(stmt.get(), 2, value);
    check(sqlite3_step(stmt.get()), db, "motion meta");
}

std::string classify(const Json& before, const Json& after) {
    if (before.is_null()) return "place";
    if (after.is_null()) return "delete";
    if (before.at("assetVersionId") != after.at("assetVersionId")) return "replace";
    const bool moved = before.at("begin") != after.at("begin") || before.at("trackId") != after.at("trackId");
    const bool trimmed = before.at("end").get<int64_t>() - before.at("begin").get<int64_t>()
                             != after.at("end").get<int64_t>() - after.at("begin").get<int64_t>()
                         || before.at("sourceStart") != after.at("sourceStart") || before.at("sourceEnd") != after.at("sourceEnd");
    if (moved && trimmed) return "moveTrim";
    if (trimmed) return "trim";
    if (moved) return "move";
    return {};
}

void bound(sqlite3* db) {
    const auto newest = metaInt(db, "nextCursor", 1) - 1;
    int64_t acked = INT64_MAX;
    auto stmt = prepare(db, "SELECT MIN(cursor) FROM motion_ack");
    if (sqlite3_step(stmt.get()) == SQLITE_ROW && sqlite3_column_type(stmt.get(), 0) != SQLITE_NULL)
        acked = sqlite3_column_int64(stmt.get(), 0);
    // Unacknowledged entries stay. Without any consumer ack nothing is removed
    // until the log passes the hard ceiling, which readMotionChanges reports as truncated.
    const int64_t floor = std::min(acked == INT64_MAX ? newest - 10 * kKeepNewest : acked, newest - kKeepNewest);
    if (floor <= 0) return;
    auto del = prepare(db, "DELETE FROM motion_change WHERE cursor<=? AND cursor NOT IN (SELECT MAX(cursor) FROM motion_change GROUP BY sequence_id,clip_id)");
    bindInt64(del.get(), 1, floor);
    check(sqlite3_step(del.get()), db, "bound motion log");
    setMeta(db, "retiredThrough", floor);
}

void append(sqlite3* db, const std::string& projectId, const std::string& sequenceId, const std::string& clipId,
            const Card* before, const Card* after, int64_t revision, const std::string& requestId, const std::string& kind,
            const char* origin) {
    const auto& ref = after ? *after : *before;
    const auto asset = after ? after->assetVersionId : before->assetVersionId;
    const auto identity = originOf(db, asset);
    const auto cursor = metaInt(db, "nextCursor", 1);
    Json entry{{"cursor", cursor}, {"projectId", projectId}, {"sequenceId", sequenceId}, {"clipId", clipId},
        {"trackId", ref.trackId}, {"sceneId", identity.value("sceneId", "")}, {"bundleId", identity.value("bundleId", "")},
        {"bundleDigest", identity.value("digest", "")}, {"sceneRevision", identity.value("sceneRevision", 0)},
        {"assetVersionId", asset}, {"revision", revision}, {"requestId", requestId}, {"kind", kind}, {"origin", origin},
        {"before", before ? before->state : Json(nullptr)}, {"after", after ? after->state : Json(nullptr)},
        {"createdAtMs", nowMs()}};
    auto ins = prepare(db, "INSERT INTO motion_change(cursor,sequence_id,clip_id,revision,request_id,kind,body,created_at_ms) "
                           "VALUES(?,?,?,?,?,?,?,?)");
    bindInt64(ins.get(), 1, cursor);
    bindText(ins.get(), 2, sequenceId);
    bindText(ins.get(), 3, clipId);
    bindInt64(ins.get(), 4, revision);
    bindText(ins.get(), 5, requestId);
    bindText(ins.get(), 6, kind);
    bindText(ins.get(), 7, entry.dump());
    bindInt64(ins.get(), 8, entry["createdAtMs"].get<int64_t>());
    check(sqlite3_step(ins.get()), db, "append motion change");
    setMeta(db, "nextCursor", cursor + 1);
}

const char* originOfRequest(const std::string& requestId, const char* kind) {
    if (std::string_view(kind) != "commit") return "user";
    return requestId.starts_with("motion-") ? "host" : "user";
}

// Last logged state of every card, keyed by sequence and clip.
std::map<std::pair<std::string, std::string>, Json> loggedState(sqlite3* db) {
    std::map<std::pair<std::string, std::string>, Json> out;
    auto stmt = prepare(db, "SELECT sequence_id,clip_id,body FROM motion_change ORDER BY cursor");
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        auto body = Json::parse(columnText(stmt.get(), 2));
        out[{columnText(stmt.get(), 0), columnText(stmt.get(), 1)}] = body.at("after");
    }
    return out;
}

} // namespace

void ensureMotionSchema(sqlite3* db) {
    exec(db, R"SQL(
        CREATE TABLE IF NOT EXISTS motion_edit_status (
            original_revision INTEGER PRIMARY KEY, latest_revision INTEGER UNIQUE NOT NULL, status TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS motion_change (
            cursor INTEGER PRIMARY KEY, sequence_id TEXT NOT NULL, clip_id TEXT NOT NULL,
            revision INTEGER NOT NULL, request_id TEXT NOT NULL, kind TEXT NOT NULL,
            body TEXT NOT NULL, created_at_ms INTEGER NOT NULL);
        CREATE INDEX IF NOT EXISTS ix_motion_change_seq ON motion_change(sequence_id,cursor);
        CREATE TABLE IF NOT EXISTS motion_ack (consumer TEXT PRIMARY KEY, cursor INTEGER NOT NULL);
        CREATE TABLE IF NOT EXISTS motion_meta (key TEXT PRIMARY KEY, value INTEGER NOT NULL);
        CREATE TABLE IF NOT EXISTS motion_pending (
            request_id TEXT PRIMARY KEY, kind TEXT NOT NULL, revision INTEGER NOT NULL,
            payload TEXT NOT NULL, status TEXT NOT NULL, attempts INTEGER NOT NULL DEFAULT 0,
            last_error TEXT, created_at_ms INTEGER NOT NULL);
    )SQL", "motion schema");
}

void noteMotionHistory(sqlite3* db, int64_t sourceRevision, int64_t revision, bool undone) {
    ensureMotionSchema(db);
    auto row = prepare(db, "INSERT INTO motion_edit_status(original_revision,latest_revision,status) "
        "VALUES(COALESCE((SELECT original_revision FROM motion_edit_status WHERE latest_revision=?),?),?,?) "
        "ON CONFLICT(original_revision) DO UPDATE SET latest_revision=excluded.latest_revision,status=excluded.status");
    bindInt64(row.get(), 1, sourceRevision);
    bindInt64(row.get(), 2, sourceRevision);
    bindInt64(row.get(), 3, revision);
    bindText(row.get(), 4, undone ? "undone" : "redone");
    check(sqlite3_step(row.get()), db, "record motion history");
}

void recordMotionChanges(sqlite3* db, const std::string& projectId, const Sequence& before, const Sequence& after,
                         int64_t revision, const std::string& requestId, const char* kind) {
    ensureMotionSchema(db);
    const auto oldCards = cardsOf(before), newCards = cardsOf(after);
    std::set<std::string> ids;
    for (const auto& [id, _] : oldCards) ids.insert(id);
    for (const auto& [id, _] : newCards) ids.insert(id);
    bool wrote = false;
    for (const auto& id : ids) {
        const auto o = oldCards.find(id), n = newCards.find(id);
        const Card* b = o == oldCards.end() ? nullptr : &o->second;
        const Card* a = n == newCards.end() ? nullptr : &n->second;
        std::string change = !b ? (std::string_view(kind) == "commit" ? "place" : "restore") : !a ? "delete"
                                                                                              : classify(b->state, a->state);
        if (change.empty()) continue;
        append(db, projectId, after.sequenceId, id, b, a, revision, requestId, change, originOfRequest(requestId, kind));
        wrote = true;
    }
    if (wrote) {
        enqueueMotionPending(db, "refs-" + std::to_string(revision), "referenceSync", revision, {{"sequenceId", after.sequenceId}});
        bound(db);
    }
}

void reconcileMotionLog(project::ProjectStore& store) {
    auto* db = store.raw();
    ensureMotionSchema(db);
    project::Transaction tx(db);
    const auto logged = loggedState(db);
    const auto revision = store.currentRevision();
    for (const auto& seqId : store.sequenceIds()) {
        const auto live = cardsOf(store.loadSequence(seqId));
        for (const auto& [id, card] : live) {
            const auto it = logged.find({seqId, id});
            if (it != logged.end() && it->second == card.state) continue;
            if (it != logged.end() && !it->second.is_null()) {
                Card previous{it->second.at("trackId"), it->second.at("assetVersionId"), it->second};
                const auto kind = classify(previous.state, card.state);
                if (!kind.empty()) append(db, store.projectId(), seqId, id, &previous, &card, revision, "reconcile", kind, "reconcile");
                continue;
            }
            append(db, store.projectId(), seqId, id, nullptr, &card, revision, "reconcile",
                   it == logged.end() ? "place" : "restore", "reconcile");
        }
        for (const auto& [key, state] : logged) {
            if (key.first != seqId || state.is_null() || live.contains(key.second)) continue;
            Card previous{state.at("trackId"), state.at("assetVersionId"), state};
            append(db, store.projectId(), seqId, key.second, &previous, nullptr, revision, "reconcile", "delete", "reconcile");
        }
    }
    bound(db);
    tx.commit();
}

nlohmann::json readMotionChanges(project::ProjectStore& store, const Json& args) {
    auto* db = store.raw();
    ensureMotionSchema(db);
    const auto after = args.value("afterCursor", int64_t{0});
    const auto limit = args.value("limit", 100);
    if (after < 0 || limit < 1 || limit > 500) return {{"ok", false}, {"code", "motion_cursor_invalid"}};
    const auto sequence = args.value("sequenceId", std::string{});
    Json entries = Json::array();
    auto stmt = prepare(db, "SELECT body FROM motion_change WHERE cursor>? AND (?='' OR sequence_id=?) ORDER BY cursor LIMIT ?");
    bindInt64(stmt.get(), 1, after);
    bindText(stmt.get(), 2, sequence);
    bindText(stmt.get(), 3, sequence);
    bindInt64(stmt.get(), 4, limit + 1);
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) entries.push_back(Json::parse(columnText(stmt.get(), 0)));
    const bool more = static_cast<int>(entries.size()) > limit;
    if (more) entries.erase(entries.size() - 1);
    auto oldest = prepare(db, "SELECT COALESCE(MIN(cursor),0) FROM motion_change");
    check(sqlite3_step(oldest.get()), db, "oldest motion cursor");
    const auto oldestCursor = sqlite3_column_int64(oldest.get(), 0);
    const auto next = metaInt(db, "nextCursor", 1);
    int64_t acked = 0;
    auto ack = prepare(db, "SELECT cursor FROM motion_ack WHERE consumer='host'");
    if (sqlite3_step(ack.get()) == SQLITE_ROW) acked = sqlite3_column_int64(ack.get(), 0);
    return {{"ok", true}, {"projectId", store.projectId()}, {"revision", store.currentRevision()}, {"entries", entries},
            {"nextCursor", entries.empty() ? std::max(after, next - 1) : entries.back().at("cursor").get<int64_t>()},
            {"hasMore", more}, {"ackedCursor", acked}, {"oldestCursor", oldestCursor ? oldestCursor : next},
            {"truncated", after < metaInt(db, "retiredThrough", 0)}};
}

nlohmann::json ackMotionChanges(project::ProjectStore& store, int64_t cursor, const std::string& consumer) {
    auto* db = store.raw();
    ensureMotionSchema(db);
    if (cursor < 0 || consumer.empty() || consumer.size() > 32) return {{"ok", false}, {"code", "motion_cursor_invalid"}};
    project::Transaction tx(db);
    auto stmt = prepare(db, "INSERT INTO motion_ack(consumer,cursor) VALUES(?,?) "
                            "ON CONFLICT(consumer) DO UPDATE SET cursor=MAX(cursor,excluded.cursor)");
    bindText(stmt.get(), 1, consumer);
    bindInt64(stmt.get(), 2, std::min(cursor, metaInt(db, "nextCursor", 1) - 1));
    check(sqlite3_step(stmt.get()), db, "ack motion changes");
    bound(db);
    tx.commit();
    auto read = prepare(db, "SELECT cursor FROM motion_ack WHERE consumer=?");
    bindText(read.get(), 1, consumer);
    check(sqlite3_step(read.get()), db, "read motion ack");
    return {{"ok", true}, {"ackedCursor", sqlite3_column_int64(read.get(), 0)}};
}

void enqueueMotionPending(sqlite3* db, const std::string& requestId, const std::string& kind, int64_t revision,
                          const Json& payload) {
    ensureMotionSchema(db);
    auto stmt = prepare(db, "INSERT OR IGNORE INTO motion_pending(request_id,kind,revision,payload,status,created_at_ms) "
                            "VALUES(?,?,?,?,'pending',?)");
    bindText(stmt.get(), 1, requestId);
    bindText(stmt.get(), 2, kind);
    bindInt64(stmt.get(), 3, revision);
    bindText(stmt.get(), 4, payload.dump());
    bindInt64(stmt.get(), 5, nowMs());
    check(sqlite3_step(stmt.get()), db, "enqueue motion pending");
}

nlohmann::json motionSyncState(project::ProjectStore& store) {
    auto* db = store.raw();
    ensureMotionSchema(db);
    auto stmt = prepare(db, "SELECT COUNT(*), COALESCE(MAX(last_error),'') FROM motion_pending WHERE status!='done'");
    check(sqlite3_step(stmt.get()), db, "motion pending");
    const auto pending = sqlite3_column_int64(stmt.get(), 0);
    const auto error = columnText(stmt.get(), 1);
    int64_t acked = 0;
    auto ack = prepare(db, "SELECT cursor FROM motion_ack WHERE consumer='manduo'");
    if (sqlite3_step(ack.get()) == SQLITE_ROW) acked = sqlite3_column_int64(ack.get(), 0);
    Json conflict = nullptr;
    if (error == "motion_revision_changed" || error == "motion_replace_mismatch" || error == "motion_sync_conflict")
        conflict = error;
    return {{"ok", pending == 0 || conflict.is_null()}, {"code", conflict.is_null() ? "" : "motion_sync_conflict"},
            {"data", {{"pending", pending}, {"lastCursor", metaInt(db, "nextCursor", 1) - 1}, {"ackedCursor", acked},
                      {"conflict", conflict}, {"lastError", error}}}};
}

nlohmann::json flushMotionPending(project::ProjectStore& store, bool online, Json (*send)(project::ProjectStore&, const Json&)) {
    auto* db = store.raw();
    ensureMotionSchema(db);
    if (online) {
        auto rows = prepare(db, "SELECT request_id,kind,payload FROM motion_pending WHERE status!='done' ORDER BY revision, created_at_ms");
        std::vector<std::tuple<std::string, std::string, Json>> pending;
        while (sqlite3_step(rows.get()) == SQLITE_ROW)
            pending.emplace_back(columnText(rows.get(), 0), columnText(rows.get(), 1), Json::parse(columnText(rows.get(), 2)));
        rows.reset();
        for (const auto& [requestId, kind, payload] : pending) {
            Json outcome{{"ok", true}};
            if (kind == "referenceSync") {
                const auto seqId = payload.value("sequenceId", "");
                if (seqId.empty() || store.currentRevision() < 0) outcome = {{"ok", false}, {"code", "motion_sequence_changed"}};
                else {
                    // Reuse the existing reconcile path; it is idempotent for an unchanged inventory.
                    outcome = send(store, {{"action", "motion.storage.reconcile"},
                        {"projectId", store.projectId()}, {"sequenceId", seqId},
                        {"expectedRevision", store.currentRevision()}, {"params", Json::object()}});
                }
            }
            const bool done = outcome.value("ok", false);
            auto upd = prepare(db, "UPDATE motion_pending SET status=?, attempts=attempts+1, last_error=? WHERE request_id=?");
            bindText(upd.get(), 1, done ? "done" : "pending");
            bindText(upd.get(), 2, done ? "" : outcome.value("code", "motion_sync_conflict"));
            bindText(upd.get(), 3, requestId);
            check(sqlite3_step(upd.get()), db, "update motion pending");
            if (!done) break;
        }
    }
    return motionSyncState(store);
}

nlohmann::json lookupEditReceipt(project::ProjectStore& store, const std::string& requestId) {
    auto* db = store.raw();
    auto stmt = prepare(db, "SELECT status,sequence_id,receipt FROM edit_batch WHERE request_id=?");
    bindText(stmt.get(), 1, requestId);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW || columnText(stmt.get(), 0) != "committed")
        return {{"ok", true}, {"found", false}, {"requestId", requestId}, {"status", "unknown"}};
    const auto receipt = Json::parse(columnText(stmt.get(), 2));
    const auto revision = receipt.value("revision", int64_t{0});
    std::string status = "committed";
    auto event = prepare(db, "SELECT status FROM motion_edit_status WHERE original_revision=?");
    bindInt64(event.get(), 1, revision);
    if (sqlite3_step(event.get()) == SQLITE_ROW) status = columnText(event.get(), 0);
    return {{"ok", true}, {"found", true}, {"requestId", requestId}, {"status", status},
            {"sequenceId", columnText(stmt.get(), 1)}, {"revision", revision},
            {"receiptId", receipt.value("receiptId", "")}, {"undoToken", receipt.value("undoToken", "")},
            {"newClipIds", receipt.value("newClipIds", Json::array())}, {"changes", receipt.value("changes", Json::array())}};
}

} // namespace manduo::application
