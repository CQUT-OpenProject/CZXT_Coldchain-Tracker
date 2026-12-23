-- 初始化空库。采样写入 packets，告警事件写入 records。
CREATE TABLE devices (
  device_id TEXT PRIMARY KEY NOT NULL,
  version INTEGER NOT NULL DEFAULT 0 CHECK(version >= 0),
  session TEXT,
  reported_at INTEGER NOT NULL DEFAULT 0,
  writable INTEGER NOT NULL DEFAULT 0 CHECK(writable IN (0,1))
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

CREATE UNIQUE INDEX active_trip ON batches(device_id)
  WHERE status='active' AND batch_id NOT IN ('board-diagnostics','host-diagnostics');

CREATE TRIGGER diagnostics AFTER INSERT ON devices BEGIN
  INSERT INTO batches(device_id,batch_id,status) VALUES
    (NEW.device_id,'board-diagnostics','closed'),(NEW.device_id,'host-diagnostics','closed');
END;

CREATE TABLE operations (
  device_id TEXT NOT NULL REFERENCES devices(device_id),
  operation_id TEXT NOT NULL,
  version INTEGER NOT NULL,
  target TEXT,
  session TEXT NOT NULL,
  submitted INTEGER NOT NULL,
  expires INTEGER NOT NULL,
  effective INTEGER,
  status TEXT NOT NULL DEFAULT 'pending' CHECK(status IN ('pending','applied','expired')),
  PRIMARY KEY(device_id,operation_id)
) STRICT;

CREATE UNIQUE INDEX pending_operation ON operations(device_id) WHERE status='pending';
CREATE INDEX recent_operation ON operations(device_id,submitted DESC);

-- 设备确认和批次变更由同一条语句提交。
CREATE TRIGGER apply_operation AFTER UPDATE OF status ON operations
WHEN OLD.status='pending' AND NEW.status='applied'
BEGIN
  UPDATE batches SET status='closed',ended_at=NEW.effective
    WHERE device_id=NEW.device_id AND status='active';
  INSERT INTO batches(device_id,batch_id,started_at)
    SELECT NEW.device_id,NEW.target,NEW.effective WHERE NEW.target IS NOT NULL;
  UPDATE devices SET version=NEW.version+1 WHERE device_id=NEW.device_id;
END;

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

CREATE UNIQUE INDEX event_key ON records(device_id,boot_id,seq) WHERE is_event=1;

CREATE INDEX record_page ON records(device_id,batch_id,is_event,at_ms,boot_id,seq);

-- 每次启动只维护一行，避免每次刷新设备状态时遍历逐秒采样。
CREATE TABLE boots (
  device_id TEXT NOT NULL REFERENCES devices(device_id),
  batch_id TEXT NOT NULL,
  boot_id TEXT NOT NULL,
  synced INTEGER,
  first_id INTEGER NOT NULL,
  PRIMARY KEY (device_id,batch_id,boot_id)
) STRICT;

CREATE INDEX boot_order ON boots(device_id,batch_id,synced DESC,first_id DESC);

CREATE TABLE packets (
  id INTEGER PRIMARY KEY,
  payload TEXT NOT NULL CHECK (json_valid(payload) AND json_type(payload) = 'array'),
  receipt_times TEXT NOT NULL CHECK (
    json_valid(receipt_times) AND json_type(receipt_times) = 'array'
  ),
  received_at INTEGER NOT NULL CHECK (received_at >= 0),
  device_id TEXT NOT NULL,
  batch_id TEXT NOT NULL,
  boot_id TEXT NOT NULL,
  volume_id TEXT NOT NULL,
  first_seq INTEGER NOT NULL CHECK (first_seq >= 0),
  last_seq INTEGER NOT NULL CHECK (last_seq >= first_seq),
  count INTEGER NOT NULL CHECK (count >= 1),
  last_valid_seq INTEGER,
  first_at_ms INTEGER,
  last_at_ms INTEGER,
  CHECK (last_valid_seq IS NULL OR (last_valid_seq >= first_seq AND last_valid_seq <= last_seq)),
  CHECK ((first_at_ms IS NULL) = (last_at_ms IS NULL)),
  CHECK (first_at_ms IS NULL OR first_at_ms >= 0),
  CHECK (last_at_ms IS NULL OR last_at_ms >= first_at_ms),
  CHECK (first_at_ms IS NULL OR last_at_ms - first_at_ms < 30000),
  CHECK (json_array_length(payload) = count),
  CHECK (json_array_length(receipt_times) = count),
  UNIQUE (device_id, batch_id, boot_id, first_seq),
  FOREIGN KEY (device_id, batch_id) REFERENCES batches(device_id, batch_id)
) STRICT;

CREATE INDEX packet_page
  ON packets(device_id, batch_id, first_at_ms, last_at_ms, id);
CREATE INDEX packet_boot
  ON packets(device_id, batch_id, boot_id, last_seq DESC, id DESC);
CREATE INDEX packet_valid
  ON packets(device_id, batch_id, boot_id, last_valid_seq DESC, id DESC)
  WHERE last_valid_seq IS NOT NULL;

CREATE TRIGGER packet_insert AFTER INSERT ON packets
BEGIN
  INSERT INTO boots(device_id, batch_id, boot_id, synced, first_id)
  VALUES (NEW.device_id, NEW.batch_id, NEW.boot_id, NEW.last_at_ms, NEW.id)
  ON CONFLICT(device_id, batch_id, boot_id) DO UPDATE SET synced=excluded.synced
    WHERE excluded.synced IS NOT NULL AND (boots.synced IS NULL OR boots.synced < excluded.synced);
END;
