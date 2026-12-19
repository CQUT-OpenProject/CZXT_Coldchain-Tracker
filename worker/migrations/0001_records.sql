CREATE TABLE devices (
  device_id TEXT PRIMARY KEY NOT NULL
) STRICT;

CREATE TABLE batches (
  device_id TEXT NOT NULL REFERENCES devices(device_id),
  batch_id TEXT NOT NULL,
  started_at INTEGER CHECK (started_at >= 0),
  ended_at INTEGER CHECK (ended_at >= 0 AND ended_at >= started_at),
  status TEXT NOT NULL DEFAULT 'active' CHECK (status IN ('active','closed')),
  CHECK (status = 'closed' OR ended_at IS NULL),
  PRIMARY KEY (device_id, batch_id)
) STRICT;

CREATE INDEX batch_page ON batches(device_id, coalesce(started_at,-1) DESC, batch_id);

CREATE TABLE records (
  id INTEGER PRIMARY KEY,
  payload TEXT NOT NULL CHECK (json_valid(payload)),
  received_at INTEGER NOT NULL CHECK (received_at >= 0),
  device_id TEXT GENERATED ALWAYS AS (json_extract(payload,'$.deviceId')) STORED NOT NULL,
  batch_id TEXT GENERATED ALWAYS AS (json_extract(payload,'$.batchId')) STORED NOT NULL,
  boot_id TEXT GENERATED ALWAYS AS (json_extract(payload,'$.bootId')) STORED NOT NULL,
  at_ms INTEGER GENERATED ALWAYS AS (json_extract(payload,'$.atMs')) STORED,
  is_event INTEGER GENERATED ALWAYS AS (json_type(payload,'$.eventSeq') IS NOT NULL) STORED,
  seq INTEGER GENERATED ALWAYS AS (coalesce(json_extract(payload,'$.seq'),json_extract(payload,'$.eventSeq'))) STORED NOT NULL,
  FOREIGN KEY (device_id, batch_id) REFERENCES batches(device_id, batch_id)
) STRICT;

CREATE UNIQUE INDEX sample_key ON records(device_id,batch_id,boot_id,seq) WHERE is_event=0;

CREATE UNIQUE INDEX event_key ON records(device_id,boot_id,seq) WHERE is_event=1;

CREATE INDEX record_page ON records(device_id,batch_id,is_event,at_ms,boot_id,seq);

CREATE INDEX sample_boot ON records(device_id,boot_id,seq DESC,id DESC) WHERE is_event=0;

CREATE INDEX valid_sample ON records(device_id,boot_id,batch_id,seq DESC,id DESC)
  WHERE is_event=0 AND json_extract(payload,'$.temperature.status')='valid';

-- 每次启动只维护一行，避免每次刷新设备状态时遍历逐秒采样。
CREATE TABLE boots (
  device_id TEXT NOT NULL REFERENCES devices(device_id),
  boot_id TEXT NOT NULL,
  synced INTEGER,
  first_id INTEGER NOT NULL,
  PRIMARY KEY (device_id,boot_id)
) STRICT;

CREATE INDEX boot_order ON boots(device_id,synced DESC,first_id DESC);

CREATE TRIGGER sample_insert AFTER INSERT ON records WHEN NEW.is_event=0
BEGIN
  INSERT INTO boots(device_id,boot_id,synced,first_id)
  VALUES (NEW.device_id,NEW.boot_id,NEW.at_ms,NEW.id)
  ON CONFLICT(device_id,boot_id) DO UPDATE SET synced=excluded.synced
    WHERE excluded.synced IS NOT NULL AND (boots.synced IS NULL OR boots.synced < excluded.synced);
END;
