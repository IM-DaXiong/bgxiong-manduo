#pragma once
#include "domain/Model.h"
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <string>

namespace manduo::project { class ProjectStore; }

namespace manduo::application {

// Durable per-project log of motion-card edits. Writers run inside the caller's
// open edit transaction so an entry exists exactly when its revision exists.
void ensureMotionSchema(sqlite3* db);
void noteMotionHistory(sqlite3* db, int64_t sourceRevision, int64_t revision, bool undone);

// Appends one entry per motion card whose placement changed between the two
// states of one sequence. `kind` is commit | undo | redo.
void recordMotionChanges(sqlite3* db, const std::string& projectId, const Sequence& before, const Sequence& after,
                         int64_t revision, const std::string& requestId, const char* kind);

// Appends restore/delete entries for differences between the log and the stored
// sequences, e.g. after recovery. Safe to call on every open.
void reconcileMotionLog(project::ProjectStore& store);

nlohmann::json readMotionChanges(project::ProjectStore& store, const nlohmann::json& args);
nlohmann::json ackMotionChanges(project::ProjectStore& store, int64_t cursor, const std::string& consumer);
nlohmann::json motionSyncState(project::ProjectStore& store);

// Durable outbound queue for Manduo-initiated work. Flush sends rows in
// revision order and stops at the first failure.
void enqueueMotionPending(sqlite3* db, const std::string& requestId, const std::string& kind, int64_t revision,
                          const nlohmann::json& payload);
nlohmann::json flushMotionPending(project::ProjectStore& store, bool online,
    nlohmann::json (*send)(project::ProjectStore&, const nlohmann::json&));

// Read-only receipt lookup for uncertain commits.
nlohmann::json lookupEditReceipt(project::ProjectStore& store, const std::string& requestId);

} // namespace manduo::application
