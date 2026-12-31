#pragma once
#include <string_view>

namespace manduo::project {

inline constexpr char kRoughCutSchemaSql[] = R"SQL(
CREATE TABLE IF NOT EXISTS roughcut_run (
  run_id TEXT PRIMARY KEY,
  project_id TEXT NOT NULL,
  sequence_id TEXT NOT NULL,
  status TEXT NOT NULL,
  revision INTEGER NOT NULL,
  last_step_id TEXT,
  event_cursor INTEGER NOT NULL DEFAULT 0,
  skill_id TEXT NOT NULL,
  skill_version TEXT NOT NULL,
  skill_digest TEXT NOT NULL,
  host_task_id TEXT,
  error TEXT,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE UNIQUE INDEX IF NOT EXISTS roughcut_run_one_writable
  ON roughcut_run(sequence_id)
  WHERE status IN ('running','waiting','stopping');
CREATE TABLE IF NOT EXISTS roughcut_step (
  step_id TEXT PRIMARY KEY,
  run_id TEXT NOT NULL,
  kind TEXT NOT NULL,
  request_id TEXT,
  body TEXT NOT NULL,
  created_at TEXT NOT NULL,
  FOREIGN KEY(run_id) REFERENCES roughcut_run(run_id)
);
CREATE TABLE IF NOT EXISTS roughcut_event (
  run_id TEXT NOT NULL,
  event_seq INTEGER NOT NULL,
  step_id TEXT,
  phase TEXT NOT NULL,
  target TEXT,
  revision INTEGER,
  receipt_id TEXT,
  created_at TEXT NOT NULL,
  PRIMARY KEY(run_id, event_seq),
  FOREIGN KEY(run_id) REFERENCES roughcut_run(run_id)
);
CREATE TABLE IF NOT EXISTS roughcut_workspace (
  run_id TEXT PRIMARY KEY REFERENCES roughcut_run(run_id),
  window_id TEXT NOT NULL,
  project_path TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS roughcut_subscription (
  window_id TEXT PRIMARY KEY,
  project_id TEXT NOT NULL,
  sequence_id TEXT NOT NULL,
  run_id TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS roughcut_audio_link (
  run_id TEXT NOT NULL REFERENCES roughcut_run(run_id),
  cue_id TEXT NOT NULL,
  kind TEXT NOT NULL CHECK(kind IN ('music','speech')),
  attempt_id TEXT NOT NULL,
  request_key TEXT NOT NULL,
  fingerprint TEXT NOT NULL,
  host_task_id TEXT,
  change_set_id TEXT,
  plan_ref TEXT,
  state TEXT NOT NULL,
  outputs TEXT NOT NULL DEFAULT '[]',
  evidence TEXT NOT NULL DEFAULT '[]',
  choice_revision INTEGER NOT NULL DEFAULT 0,
  selection TEXT,
  placement TEXT,
  origin TEXT NOT NULL DEFAULT 'creator',
  updated_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY(run_id,cue_id,kind,attempt_id),
  UNIQUE(run_id,request_key)
);
CREATE UNIQUE INDEX IF NOT EXISTS roughcut_one_audio_selection
  ON roughcut_audio_link(run_id,cue_id,kind) WHERE selection IS NOT NULL;
)SQL";

inline constexpr int kSchemaVersion = 10;
inline constexpr char kProgramSchemaSql[] = R"SQL(
CREATE TABLE IF NOT EXISTS program_control (
  scope TEXT NOT NULL, id TEXT NOT NULL, digest TEXT NOT NULL, state TEXT NOT NULL,
  step TEXT NOT NULL DEFAULT '', PRIMARY KEY(scope,id)
);
CREATE TABLE IF NOT EXISTS program_effect (
  scope TEXT NOT NULL, id TEXT NOT NULL, step TEXT NOT NULL, args_hash TEXT NOT NULL,
  request_id TEXT NOT NULL, state TEXT NOT NULL DEFAULT 'executing', receipt_id TEXT,
  PRIMARY KEY(scope,id,step), FOREIGN KEY(scope,id) REFERENCES program_control(scope,id)
);
)SQL";

// Single authority for the on-disk SQLite schema. Statements are applied inside an exclusive
// transaction by ProjectStore::openOrCreate.
inline constexpr std::string_view kSchemaSql = R"SQL(
PRAGMA foreign_keys = ON;
CREATE TABLE IF NOT EXISTS project (
  project_id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  created_at TEXT NOT NULL,
  schema_version INTEGER NOT NULL,
  frame_rate_num INTEGER NOT NULL,
  frame_rate_den INTEGER NOT NULL,
  width INTEGER NOT NULL,
  height INTEGER NOT NULL,
  audio_sample_rate INTEGER NOT NULL,
  audio_channels INTEGER NOT NULL,
  color_space TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS schema_version (
  version INTEGER PRIMARY KEY
);
CREATE TABLE IF NOT EXISTS revision (
  revision INTEGER PRIMARY KEY,
  created_at TEXT NOT NULL,
  request_id TEXT UNIQUE,
  summary TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS source_node (
  source_node_id TEXT PRIMARY KEY,
  source_kind TEXT,
  host_project_id TEXT,
  canvas_id TEXT,
  episode_id TEXT,
  origin_id TEXT,
  alias TEXT,
  shot_index INTEGER
);
CREATE TABLE IF NOT EXISTS asset_version (
  asset_version_id TEXT PRIMARY KEY,
  source_node_id TEXT,
  alias TEXT NOT NULL,
  is_current INTEGER NOT NULL DEFAULT 0,
  duration_ticks INTEGER,
  time_base_num INTEGER,
  time_base_den INTEGER,
  width INTEGER,
  height INTEGER,
  pixel_aspect_num INTEGER DEFAULT 1,
  pixel_aspect_den INTEGER DEFAULT 1,
  rotation_degrees REAL DEFAULT 0,
  color_space TEXT,
  audio_channels INTEGER,
  sample_rate INTEGER,
  media_object_id TEXT,
  created_at TEXT NOT NULL,
  context_id TEXT,
  play_order INTEGER,
  stage TEXT,
  draft_json TEXT,
  intent_source_json TEXT,
  FOREIGN KEY(source_node_id) REFERENCES source_node(source_node_id)
);
CREATE TABLE IF NOT EXISTS bin_directory (
  path TEXT PRIMARY KEY NOT NULL
);
CREATE TABLE IF NOT EXISTS bin_organization (
  id TEXT PRIMARY KEY REFERENCES asset_version(asset_version_id) ON DELETE CASCADE,
  directory TEXT NOT NULL DEFAULT '',
  tags TEXT NOT NULL DEFAULT '[]',
  normalized TEXT NOT NULL DEFAULT ''
);
CREATE INDEX IF NOT EXISTS idx_bin_directory ON bin_organization(directory);
CREATE TABLE IF NOT EXISTS asset_media_info (
  asset_version_id TEXT PRIMARY KEY REFERENCES asset_version(asset_version_id) ON DELETE CASCADE,
  kind TEXT NOT NULL CHECK(kind IN ('audio','video','image')),
  has_audio INTEGER NOT NULL,
  sample_rate INTEGER,
  channels INTEGER
);
CREATE TABLE IF NOT EXISTS media_object (
  media_object_id TEXT PRIMARY KEY,
  sha256 TEXT NOT NULL,
  byte_size INTEGER NOT NULL,
  relative_path TEXT,
  original_path TEXT,
  collected INTEGER NOT NULL DEFAULT 0,
  available INTEGER NOT NULL DEFAULT 1
);
CREATE TABLE IF NOT EXISTS intent (
  intent_id TEXT PRIMARY KEY,
  asset_version_id TEXT NOT NULL,
  revision INTEGER NOT NULL,
  author_kind TEXT NOT NULL,
  author TEXT,
  created_at TEXT NOT NULL,
  episode TEXT,
  scene TEXT,
  shot TEXT,
  synopsis TEXT,
  characters TEXT,
  location TEXT,
  camera_move TEXT,
  keywords TEXT,
  mood TEXT,
  role TEXT,
  rhythm_notes TEXT,
  dialogue_notes TEXT,
  editor_notes TEXT,
  plan_artifact_id TEXT,
  source_revision TEXT,
  source_digest TEXT,
  redacted INTEGER NOT NULL DEFAULT 0,
  legacy_revision INTEGER,
  FOREIGN KEY(asset_version_id) REFERENCES asset_version(asset_version_id)
);
CREATE TABLE IF NOT EXISTS generation (
  generation_id TEXT PRIMARY KEY,
  asset_version_id TEXT NOT NULL,
  task_id TEXT,
  provider TEXT,
  model TEXT,
  workflow TEXT,
  workflow_version TEXT,
  seed TEXT,
  disclosed_params TEXT,
  prompt TEXT,
  negative_prompt TEXT,
  reference_ids TEXT,
  created_at TEXT,
  prompt_channels_json TEXT,
  evidence_source TEXT NOT NULL DEFAULT 'legacy_snapshot',
  redacted INTEGER NOT NULL DEFAULT 0,
  revision INTEGER NOT NULL DEFAULT 1,
  FOREIGN KEY(asset_version_id) REFERENCES asset_version(asset_version_id)
);
CREATE TABLE IF NOT EXISTS analysis (
  analysis_id TEXT PRIMARY KEY,
  asset_version_id TEXT NOT NULL,
  kind TEXT NOT NULL,
  algorithm_version TEXT,
  confidence REAL,
  start_pts INTEGER,
  end_pts INTEGER,
  time_base_num INTEGER,
  time_base_den INTEGER,
  payload TEXT,
  FOREIGN KEY(asset_version_id) REFERENCES asset_version(asset_version_id)
);
CREATE TABLE IF NOT EXISTS sequence (
  sequence_id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  frame_rate_num INTEGER NOT NULL,
  frame_rate_den INTEGER NOT NULL,
  width INTEGER NOT NULL,
  height INTEGER NOT NULL,
  audio_sample_rate INTEGER NOT NULL,
  audio_channels INTEGER NOT NULL,
  color_space TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS track (
  track_id TEXT PRIMARY KEY,
  sequence_id TEXT NOT NULL,
  kind TEXT NOT NULL,
  track_index INTEGER NOT NULL,
  locked INTEGER NOT NULL DEFAULT 0,
  muted INTEGER NOT NULL DEFAULT 0,
  gain_db REAL NOT NULL DEFAULT 0,
  FOREIGN KEY(sequence_id) REFERENCES sequence(sequence_id)
);
CREATE TABLE IF NOT EXISTS clip (
  clip_id TEXT PRIMARY KEY,
  track_id TEXT NOT NULL,
  asset_version_id TEXT NOT NULL,
  timeline_begin INTEGER NOT NULL,
  timeline_end INTEGER NOT NULL,
  source_start_pts INTEGER NOT NULL,
  source_end_pts INTEGER NOT NULL,
  source_time_base_num INTEGER NOT NULL,
  source_time_base_den INTEGER NOT NULL,
  scale REAL NOT NULL DEFAULT 1,
  rotation_deg REAL NOT NULL DEFAULT 0,
  pos_x REAL NOT NULL DEFAULT 0,
  pos_y REAL NOT NULL DEFAULT 0,
  gain_db REAL NOT NULL DEFAULT 0,
  fade_in INTEGER NOT NULL DEFAULT 0,
  fade_out INTEGER NOT NULL DEFAULT 0,
  clip_muted INTEGER NOT NULL DEFAULT 0,
  link_group_id TEXT,
  picture_only INTEGER NOT NULL DEFAULT 0,
  enabled INTEGER NOT NULL DEFAULT 1,
  FOREIGN KEY(track_id) REFERENCES track(track_id),
  FOREIGN KEY(asset_version_id) REFERENCES asset_version(asset_version_id)
);
CREATE TABLE IF NOT EXISTS edit_batch (
  request_id TEXT PRIMARY KEY,
  sequence_id TEXT NOT NULL,
  expected_revision INTEGER NOT NULL,
  new_revision INTEGER,
  status TEXT NOT NULL,
  payload TEXT NOT NULL,
  receipt TEXT,
  created_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS job (
  job_id TEXT PRIMARY KEY,
  kind TEXT NOT NULL,
  status TEXT NOT NULL,
  frozen_revision INTEGER,
  request TEXT,
  result TEXT,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS receipt (
  receipt_id TEXT PRIMARY KEY,
  request_id TEXT,
  job_id TEXT,
  kind TEXT NOT NULL,
  body TEXT NOT NULL,
  created_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS short_token (
  token TEXT NOT NULL,
  asset_version_id TEXT NOT NULL,
  field TEXT NOT NULL,
  PRIMARY KEY(token, asset_version_id, field)
);
CREATE VIRTUAL TABLE IF NOT EXISTS asset_fts USING fts5(
  asset_version_id UNINDEXED,
  alias,
  keywords,
  mood,
  characters,
  intent,
  prompt,
  tokenize = 'trigram'
);
CREATE TABLE IF NOT EXISTS episode_context (
  context_id TEXT PRIMARY KEY,
  source_project_id TEXT NOT NULL,
  canvas_kind TEXT NOT NULL,
  canvas_id TEXT NOT NULL,
  episode_id TEXT NOT NULL,
  story_id TEXT NOT NULL,
  story_name TEXT,
  story_description TEXT,
  episode_title TEXT,
  episode_order INTEGER,
  episode_summary TEXT,
  episode_script TEXT,
  script_source_digest TEXT,
  scenes_json TEXT,
  characters_json TEXT,
  dialogue_json TEXT,
  episode_slots_json TEXT,
  redacted INTEGER NOT NULL DEFAULT 0,
  revision INTEGER NOT NULL DEFAULT 1,
  metadata_digest TEXT NOT NULL,
  updated_at TEXT NOT NULL,
  UNIQUE(source_project_id, canvas_kind, canvas_id, episode_id)
);
CREATE TABLE IF NOT EXISTS clip_intent_ref (
  sequence_id TEXT NOT NULL,
  project_revision INTEGER NOT NULL,
  clip_id TEXT NOT NULL,
  asset_version_id TEXT NOT NULL,
  import_intent_revision INTEGER,
  editor_intent_revision INTEGER,
  PRIMARY KEY(sequence_id, project_revision, clip_id)
);
)SQL";

}  // namespace manduo::project
