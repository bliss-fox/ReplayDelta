#include "replaydelta/recovery/journal_store.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <cctype>
#include <utility>

namespace replaydelta::recovery {
namespace {

struct StmtGuard {
  sqlite3_stmt* stmt{nullptr};
  ~StmtGuard() {
    if (stmt != nullptr) {
      sqlite3_finalize(stmt);
    }
  }
};

std::string to_lower_ascii(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return s;
}

std::string read_col_blob_or_text(sqlite3_stmt* stmt, int col) {
  const void* ptr = sqlite3_column_blob(stmt, col);
  const int bytes = sqlite3_column_bytes(stmt, col);
  if (ptr == nullptr || bytes <= 0) {
    return {};
  }
  return std::string(static_cast<const char*>(ptr), static_cast<size_t>(bytes));
}

std::string read_col_text(sqlite3_stmt* stmt, int col) {
  const unsigned char* ptr = sqlite3_column_text(stmt, col);
  const int bytes = sqlite3_column_bytes(stmt, col);
  if (ptr == nullptr || bytes <= 0) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(ptr), static_cast<size_t>(bytes));
}

std::string path_to_utf8(const std::filesystem::path& p) {
  const auto u8 = p.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

} // namespace

JournalStore::~JournalStore() {
  Close();
}

JournalStore::JournalStore(JournalStore&& other) noexcept : db_(other.db_) {
  other.db_ = nullptr;
}

JournalStore& JournalStore::operator=(JournalStore&& other) noexcept {
  if (this != &other) {
    Close();
    db_ = other.db_;
    other.db_ = nullptr;
  }
  return *this;
}

std::string JournalStore::SqliteLibVersion() {
  return std::string(sqlite3_libversion());
}

void JournalStore::Close() {
  if (db_ != nullptr) {
    sqlite3_close_v2(db_);
    db_ = nullptr;
  }
}

bool JournalStore::ExecSimple(const char* sql, std::string& error) {
  char* errmsg = nullptr;
  const int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &errmsg);
  if (rc != SQLITE_OK) {
    error = errmsg != nullptr ? std::string(errmsg) : std::string(sqlite3_errmsg(db_));
    if (errmsg != nullptr) {
      sqlite3_free(errmsg);
    }
    return false;
  }
  return true;
}

bool JournalStore::QuerySingleText(const char* sql, std::string& out, std::string& error) const {
  StmtGuard guard;
  if (sqlite3_prepare_v2(db_, sql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db_);
    return false;
  }
  const int rc = sqlite3_step(guard.stmt);
  if (rc != SQLITE_ROW) {
    error = std::string("Expected single row for query: ") + sql;
    return false;
  }
  out = read_col_text(guard.stmt, 0);
  return true;
}

bool JournalStore::QuerySingleInt64(const char* sql, int64_t& out, std::string& error) const {
  StmtGuard guard;
  if (sqlite3_prepare_v2(db_, sql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db_);
    return false;
  }
  const int rc = sqlite3_step(guard.stmt);
  if (rc != SQLITE_ROW) {
    error = std::string("Expected single row for query: ") + sql;
    return false;
  }
  out = sqlite3_column_int64(guard.stmt, 0);
  return true;
}

bool JournalStore::Open(const std::filesystem::path& db_path, std::string& error) {
  Close();
  if (db_path.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(db_path.parent_path(), ec);
    if (ec) {
      error = "Failed to create SQLite parent directory: " + ec.message();
      return false;
    }
  }

  const std::string utf8_path = path_to_utf8(db_path);
  const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
  if (sqlite3_open_v2(utf8_path.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
    error = db_ != nullptr ? std::string(sqlite3_errmsg(db_)) : "sqlite3_open_v2 failed";
    Close();
    return false;
  }

  // Enforce strict single-writer WAL + FULL durability pragmas and verify readback.
  if (!ExecSimple("PRAGMA busy_timeout=0;", error) ||
      !ExecSimple("PRAGMA foreign_keys=ON;", error) ||
      !ExecSimple("PRAGMA journal_mode=WAL;", error) ||
      !ExecSimple("PRAGMA synchronous=FULL;", error)) {
    Close();
    return false;
  }

  std::string journal_mode;
  if (!QuerySingleText("PRAGMA journal_mode;", journal_mode, error)) {
    Close();
    return false;
  }
  if (to_lower_ascii(journal_mode) != "wal") {
    error = "SQLite PRAGMA journal_mode readback mismatch: expected 'wal', got '" + journal_mode + "'";
    Close();
    return false;
  }

  int64_t sync_mode = -1;
  if (!QuerySingleInt64("PRAGMA synchronous;", sync_mode, error)) {
    Close();
    return false;
  }
  if (sync_mode != 2) {
    error = "SQLite PRAGMA synchronous readback mismatch: expected 2 (FULL), got " +
            std::to_string(sync_mode);
    Close();
    return false;
  }

  static constexpr const char* kSchemaSql = R"sql(
CREATE TABLE IF NOT EXISTS journal_events (
  seq INTEGER PRIMARY KEY,
  request_key TEXT UNIQUE NOT NULL,
  payload_hash TEXT NOT NULL,
  cmd_blob BLOB NOT NULL,
  result_blob BLOB NOT NULL,
  book_digest TEXT NOT NULL,
  committed_at_ns INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS checkpoints (
  checkpoint_seq INTEGER PRIMARY KEY,
  schema_version TEXT NOT NULL,
  rule_version TEXT NOT NULL,
  engine_version TEXT NOT NULL,
  state_blob BLOB NOT NULL,
  state_sha256 TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS recovery_meta (
  id INTEGER PRIMARY KEY CHECK (id = 1),
  last_committed_seq INTEGER NOT NULL,
  last_checkpoint_seq INTEGER NOT NULL
);

INSERT OR IGNORE INTO recovery_meta (id, last_committed_seq, last_checkpoint_seq)
VALUES (1, 0, 0);
)sql";

  if (!ExecSimple(kSchemaSql, error)) {
    Close();
    return false;
  }

  return true;
}

bool JournalStore::BeginImmediate(std::string& error) {
  return ExecSimple("BEGIN IMMEDIATE;", error);
}

bool JournalStore::Commit(std::string& error) {
  return ExecSimple("COMMIT;", error);
}

void JournalStore::Rollback() noexcept {
  if (db_ != nullptr) {
    char* errmsg = nullptr;
    sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, &errmsg);
    if (errmsg != nullptr) {
      sqlite3_free(errmsg);
    }
  }
}

bool JournalStore::LoadMeta(RecoveryMeta& out, std::string& error) const {
  StmtGuard guard;
  static constexpr const char* kSql =
      "SELECT last_committed_seq, last_checkpoint_seq FROM recovery_meta WHERE id = 1;";
  if (sqlite3_prepare_v2(db_, kSql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db_);
    return false;
  }
  const int rc = sqlite3_step(guard.stmt);
  if (rc != SQLITE_ROW) {
    error = "recovery_meta row id=1 missing";
    return false;
  }
  out.last_committed_seq = static_cast<uint64_t>(sqlite3_column_int64(guard.stmt, 0));
  out.last_checkpoint_seq = static_cast<uint64_t>(sqlite3_column_int64(guard.stmt, 1));
  return true;
}

bool JournalStore::FindEventByRequestKey(const std::string& request_key,
                                         std::optional<CommittedJournalEvent>& out,
                                         std::string& error) const {
  out.reset();
  StmtGuard guard;
  static constexpr const char* kSql =
      "SELECT seq, request_key, payload_hash, cmd_blob, result_blob, book_digest, committed_at_ns "
      "FROM journal_events WHERE request_key = ?1;";
  if (sqlite3_prepare_v2(db_, kSql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db_);
    return false;
  }
  sqlite3_bind_text(guard.stmt, 1, request_key.data(), static_cast<int>(request_key.size()), SQLITE_TRANSIENT);
  const int rc = sqlite3_step(guard.stmt);
  if (rc == SQLITE_DONE) {
    return true;
  }
  if (rc != SQLITE_ROW) {
    error = sqlite3_errmsg(db_);
    return false;
  }
  CommittedJournalEvent ev;
  ev.seq = static_cast<uint64_t>(sqlite3_column_int64(guard.stmt, 0));
  ev.request_key = read_col_text(guard.stmt, 1);
  ev.payload_hash = read_col_text(guard.stmt, 2);
  ev.cmd_blob = read_col_blob_or_text(guard.stmt, 3);
  ev.result_blob = read_col_blob_or_text(guard.stmt, 4);
  ev.book_digest = read_col_text(guard.stmt, 5);
  ev.committed_at_ns = sqlite3_column_int64(guard.stmt, 6);
  out = std::move(ev);
  return true;
}

bool JournalStore::InsertEventAndAdvanceMeta(const CommittedJournalEvent& ev, std::string& error) {
  {
    StmtGuard guard;
    static constexpr const char* kInsertSql =
        "INSERT INTO journal_events "
        "(seq, request_key, payload_hash, cmd_blob, result_blob, book_digest, committed_at_ns) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7);";
    if (sqlite3_prepare_v2(db_, kInsertSql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
      error = sqlite3_errmsg(db_);
      return false;
    }
    sqlite3_bind_int64(guard.stmt, 1, static_cast<sqlite3_int64>(ev.seq));
    sqlite3_bind_text(guard.stmt, 2, ev.request_key.data(), static_cast<int>(ev.request_key.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(guard.stmt, 3, ev.payload_hash.data(), static_cast<int>(ev.payload_hash.size()), SQLITE_TRANSIENT);
    sqlite3_bind_blob(guard.stmt, 4, ev.cmd_blob.data(), static_cast<int>(ev.cmd_blob.size()), SQLITE_TRANSIENT);
    sqlite3_bind_blob(guard.stmt, 5, ev.result_blob.data(), static_cast<int>(ev.result_blob.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(guard.stmt, 6, ev.book_digest.data(), static_cast<int>(ev.book_digest.size()), SQLITE_TRANSIENT);
    sqlite3_bind_int64(guard.stmt, 7, static_cast<sqlite3_int64>(ev.committed_at_ns));

    if (sqlite3_step(guard.stmt) != SQLITE_DONE) {
      error = sqlite3_errmsg(db_);
      return false;
    }
  }

  {
    StmtGuard guard;
    static constexpr const char* kUpdateSql =
        "UPDATE recovery_meta SET last_committed_seq = ?1 WHERE id = 1;";
    if (sqlite3_prepare_v2(db_, kUpdateSql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
      error = sqlite3_errmsg(db_);
      return false;
    }
    sqlite3_bind_int64(guard.stmt, 1, static_cast<sqlite3_int64>(ev.seq));
    if (sqlite3_step(guard.stmt) != SQLITE_DONE) {
      error = sqlite3_errmsg(db_);
      return false;
    }
  }
  return true;
}

bool JournalStore::SaveCheckpointAndAdvanceMeta(const StoredCheckpoint& cp, std::string& error) {
  {
    StmtGuard guard;
    static constexpr const char* kInsertSql =
        "INSERT OR REPLACE INTO checkpoints "
        "(checkpoint_seq, schema_version, rule_version, engine_version, state_blob, state_sha256) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6);";
    if (sqlite3_prepare_v2(db_, kInsertSql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
      error = sqlite3_errmsg(db_);
      return false;
    }
    sqlite3_bind_int64(guard.stmt, 1, static_cast<sqlite3_int64>(cp.checkpoint_seq));
    sqlite3_bind_text(guard.stmt, 2, cp.schema_version.data(), static_cast<int>(cp.schema_version.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(guard.stmt, 3, cp.rule_version.data(), static_cast<int>(cp.rule_version.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(guard.stmt, 4, cp.engine_version.data(), static_cast<int>(cp.engine_version.size()), SQLITE_TRANSIENT);
    sqlite3_bind_blob(guard.stmt, 5, cp.state_blob.data(), static_cast<int>(cp.state_blob.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(guard.stmt, 6, cp.state_sha256.data(), static_cast<int>(cp.state_sha256.size()), SQLITE_TRANSIENT);
    if (sqlite3_step(guard.stmt) != SQLITE_DONE) {
      error = sqlite3_errmsg(db_);
      return false;
    }
  }

  {
    StmtGuard guard;
    static constexpr const char* kUpdateSql =
        "UPDATE recovery_meta SET last_checkpoint_seq = ?1 WHERE id = 1;";
    if (sqlite3_prepare_v2(db_, kUpdateSql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
      error = sqlite3_errmsg(db_);
      return false;
    }
    sqlite3_bind_int64(guard.stmt, 1, static_cast<sqlite3_int64>(cp.checkpoint_seq));
    if (sqlite3_step(guard.stmt) != SQLITE_DONE) {
      error = sqlite3_errmsg(db_);
      return false;
    }
  }
  return true;
}

bool JournalStore::LoadLatestCheckpoint(std::optional<StoredCheckpoint>& out,
                                        std::string& error) const {
  out.reset();
  StmtGuard guard;
  static constexpr const char* kSql =
      "SELECT checkpoint_seq, schema_version, rule_version, engine_version, state_blob, state_sha256 "
      "FROM checkpoints ORDER BY checkpoint_seq DESC LIMIT 1;";
  if (sqlite3_prepare_v2(db_, kSql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db_);
    return false;
  }
  const int rc = sqlite3_step(guard.stmt);
  if (rc == SQLITE_DONE) {
    return true;
  }
  if (rc != SQLITE_ROW) {
    error = sqlite3_errmsg(db_);
    return false;
  }
  StoredCheckpoint cp;
  cp.checkpoint_seq = static_cast<uint64_t>(sqlite3_column_int64(guard.stmt, 0));
  cp.schema_version = read_col_text(guard.stmt, 1);
  cp.rule_version = read_col_text(guard.stmt, 2);
  cp.engine_version = read_col_text(guard.stmt, 3);
  cp.state_blob = read_col_blob_or_text(guard.stmt, 4);
  cp.state_sha256 = read_col_text(guard.stmt, 5);
  out = std::move(cp);
  return true;
}

bool JournalStore::LoadEventsAfter(uint64_t after_seq,
                                   std::vector<CommittedJournalEvent>& out,
                                   std::string& error) const {
  out.clear();
  StmtGuard guard;
  static constexpr const char* kSql =
      "SELECT seq, request_key, payload_hash, cmd_blob, result_blob, book_digest, committed_at_ns "
      "FROM journal_events WHERE seq > ?1 ORDER BY seq ASC;";
  if (sqlite3_prepare_v2(db_, kSql, -1, &guard.stmt, nullptr) != SQLITE_OK) {
    error = sqlite3_errmsg(db_);
    return false;
  }
  sqlite3_bind_int64(guard.stmt, 1, static_cast<sqlite3_int64>(after_seq));
  for (;;) {
    const int rc = sqlite3_step(guard.stmt);
    if (rc == SQLITE_DONE) {
      break;
    }
    if (rc != SQLITE_ROW) {
      error = sqlite3_errmsg(db_);
      return false;
    }
    CommittedJournalEvent ev;
    ev.seq = static_cast<uint64_t>(sqlite3_column_int64(guard.stmt, 0));
    ev.request_key = read_col_text(guard.stmt, 1);
    ev.payload_hash = read_col_text(guard.stmt, 2);
    ev.cmd_blob = read_col_blob_or_text(guard.stmt, 3);
    ev.result_blob = read_col_blob_or_text(guard.stmt, 4);
    ev.book_digest = read_col_text(guard.stmt, 5);
    ev.committed_at_ns = sqlite3_column_int64(guard.stmt, 6);
    out.push_back(std::move(ev));
  }
  return true;
}

bool JournalStore::LoadAllEvents(std::vector<CommittedJournalEvent>& out,
                                 std::string& error) const {
  return LoadEventsAfter(0, out, error);
}

bool JournalStore::IntegrityCheck(std::string& result_out, std::string& error) const {
  return QuerySingleText("PRAGMA integrity_check;", result_out, error);
}

} // namespace replaydelta::recovery
