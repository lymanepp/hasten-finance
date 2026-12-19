-- Preserve unique names, keep the oldest name in each duplicate group, and
-- assign the remaining rows the first available numbered variant.
CREATE TEMP TABLE connection_name_before AS
SELECT id, name AS original, created, rowid AS sort_id,
       trim(name, char(9)||char(10)||char(13)||' ') AS normalized,
       row_number() OVER (PARTITION BY trim(name, char(9)||char(10)||char(13)||' ') COLLATE NOCASE
                          ORDER BY created, rowid) AS duplicate_rank,
       count(*) OVER (PARTITION BY trim(name, char(9)||char(10)||char(13)||' ') COLLATE NOCASE) AS duplicate_count
FROM feed_connection;

CREATE TEMP TABLE connection_name_groups AS
SELECT normalized,
       (SELECT oldest.original FROM connection_name_before oldest
        WHERE oldest.normalized = current.normalized COLLATE NOCASE
        ORDER BY oldest.created, oldest.sort_id LIMIT 1) AS base_name,
       count(*) AS duplicate_count
FROM connection_name_before current
GROUP BY normalized COLLATE NOCASE
HAVING count(*) > 1;

CREATE TEMP TABLE connection_name_after AS
WITH RECURSIVE suffix(number) AS (
    SELECT 2
    UNION ALL
    SELECT number + 1 FROM suffix
    WHERE number < (SELECT count(*) * 2 + 2 FROM feed_connection)
), available AS (
    SELECT groups.normalized, groups.base_name, suffix.number,
           row_number() OVER (PARTITION BY groups.normalized COLLATE NOCASE ORDER BY suffix.number) AS available_rank
    FROM connection_name_groups groups CROSS JOIN suffix
    WHERE NOT EXISTS (
        SELECT 1 FROM connection_name_before existing
        WHERE existing.normalized = trim(groups.base_name || ' ' || suffix.number, char(9)||char(10)||char(13)||' ') COLLATE NOCASE
    )
)
SELECT before.id,
       CASE WHEN before.duplicate_count = 1 OR before.duplicate_rank = 1 THEN before.original
            ELSE available.base_name || ' ' || available.number END AS name
FROM connection_name_before before
LEFT JOIN connection_name_groups groups ON groups.normalized = before.normalized COLLATE NOCASE
LEFT JOIN available ON available.normalized = groups.normalized COLLATE NOCASE
                    AND available.available_rank = before.duplicate_rank - 1;

CREATE TEMP TABLE connection_name_logging AS SELECT logging FROM session_state;
UPDATE session_state SET logging = 0;
UPDATE feed_connection SET name = (SELECT name FROM connection_name_after WHERE id = feed_connection.id);
UPDATE session_state SET logging = (SELECT logging FROM connection_name_logging);

-- Keep only snapshots of names this migration changed in step with their row.
-- Historical names outside the migration's rename must remain undoable.
UPDATE change_log SET before = json_set(before, '$.name', (
    SELECT migrated.name FROM connection_name_before original
    JOIN connection_name_after migrated USING (id)
    WHERE original.id = json_extract(change_log.before, '$.id')))
WHERE table_name = 'feed_connection' AND before IS NOT NULL
  AND EXISTS (SELECT 1 FROM connection_name_before original
              JOIN connection_name_after migrated USING (id)
              WHERE original.id = json_extract(change_log.before, '$.id')
                AND original.original <> migrated.name
                AND json_extract(change_log.before, '$.name') = original.original);
UPDATE change_log SET after = json_set(after, '$.name', (
    SELECT migrated.name FROM connection_name_before original
    JOIN connection_name_after migrated USING (id)
    WHERE original.id = json_extract(change_log.after, '$.id')))
WHERE table_name = 'feed_connection' AND after IS NOT NULL
  AND EXISTS (SELECT 1 FROM connection_name_before original
              JOIN connection_name_after migrated USING (id)
              WHERE original.id = json_extract(change_log.after, '$.id')
                AND original.original <> migrated.name
                AND json_extract(change_log.after, '$.name') = original.original);

CREATE UNIQUE INDEX feed_connection_name_unique
ON feed_connection(trim(name, char(9)||char(10)||char(13)||' ') COLLATE NOCASE);

DROP TABLE connection_name_logging;
DROP TABLE connection_name_after;
DROP TABLE connection_name_groups;
DROP TABLE connection_name_before;
