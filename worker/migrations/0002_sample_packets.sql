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

INSERT INTO packets(
  device_id, batch_id, boot_id, volume_id, first_seq, last_seq, count, last_valid_seq,
  first_at_ms, last_at_ms, payload, receipt_times, received_at
)
SELECT
  device_id,
  batch_id,
  boot_id,
  volume_id,
  MIN(seq),
  MAX(seq),
  COUNT(*),
  MAX(CASE WHEN json_extract(payload, '$.temperature.status') = 'valid' THEN seq END),
  MIN(at_ms),
  MAX(at_ms),
  json_group_array(json(payload)),
  json_group_array(received_at),
  MAX(received_at)
FROM (
  SELECT
    device_id,
    batch_id,
    boot_id,
    json_extract(payload, '$.volumeId') AS volume_id,
    seq,
    at_ms,
    payload,
    received_at
  FROM records
  WHERE is_event = 0
  ORDER BY device_id, batch_id, boot_id, seq, id
)
GROUP BY device_id, batch_id, boot_id, volume_id, seq / 30,
  CASE WHEN at_ms IS NULL THEN NULL ELSE at_ms / 30000 END;

DELETE FROM records WHERE is_event = 0;

DELETE FROM boots;
INSERT INTO boots(device_id, batch_id, boot_id, synced, first_id)
SELECT device_id, batch_id, boot_id, MAX(last_at_ms), MIN(id)
FROM packets
GROUP BY device_id, batch_id, boot_id;
