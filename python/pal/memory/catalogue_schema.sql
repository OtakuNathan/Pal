CREATE TABLE IF NOT EXISTS generations (
 generation_id TEXT PRIMARY KEY, created_at TEXT NOT NULL,
 published_at TEXT, retired_at TEXT, collected INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS memory_head (singleton INTEGER PRIMARY KEY CHECK(singleton=1), generation_id TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS generation_bindings (
 generation_id TEXT PRIMARY KEY, provider_id TEXT NOT NULL, profile_json TEXT NOT NULL DEFAULT '{}'
);
CREATE TABLE IF NOT EXISTS workflow_pins (
 workflow_id TEXT PRIMARY KEY, generation_id TEXT NOT NULL,
 released INTEGER NOT NULL DEFAULT 0, created_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS workflow_memory_owners (
 workflow_id TEXT PRIMARY KEY
);
CREATE TABLE IF NOT EXISTS deleted_memories (document_id TEXT PRIMARY KEY, deleted_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS archive_records (
 document_id TEXT PRIMARY KEY, content_revision INTEGER NOT NULL,
 document_json TEXT NOT NULL, successors_json TEXT NOT NULL,
 reason TEXT NOT NULL, archived_at TEXT NOT NULL
);
CREATE VIRTUAL TABLE IF NOT EXISTS archive_fts USING fts5(document_id UNINDEXED, body);
CREATE TABLE IF NOT EXISTS dreaming_runs (
 run_id TEXT PRIMARY KEY, slot TEXT UNIQUE, status TEXT NOT NULL,
 source_generation TEXT, config_json TEXT NOT NULL DEFAULT '{}',
 report_json TEXT NOT NULL DEFAULT '{}', created_at TEXT NOT NULL, updated_at TEXT NOT NULL
);
CREATE UNIQUE INDEX IF NOT EXISTS dreaming_single_active ON dreaming_runs((1))
 WHERE status NOT IN ('completed','failed');
CREATE TABLE IF NOT EXISTS dreaming_batches (
 fingerprint TEXT PRIMARY KEY, refs_json TEXT NOT NULL,
 result_json TEXT NOT NULL, review_json TEXT NOT NULL, created_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS memory_settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS dreaming_neighbors (
 document_id TEXT PRIMARY KEY, fingerprint TEXT NOT NULL, neighbors_json TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS dreaming_pairs (
 left_ref TEXT NOT NULL, right_ref TEXT NOT NULL, scope TEXT NOT NULL, fingerprint TEXT NOT NULL,
 PRIMARY KEY(left_ref,right_ref,scope)
);
