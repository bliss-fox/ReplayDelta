#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace replaydelta::recovery {

struct CommittedJournalEvent {
  uint64_t seq{0};
  std::string request_key;
  std::string payload_hash;
  std::string cmd_blob;
  std::string result_blob;
  std::string book_digest;
  int64_t committed_at_ns{0};
};

struct StoredCheckpoint {
  uint64_t checkpoint_seq{0};
  std::string schema_version;
  std::string rule_version;
  std::string engine_version;
  std::string state_blob;
  std::string state_sha256;
};

struct RecoveryMeta {
  uint64_t last_committed_seq{0};
  uint64_t last_checkpoint_seq{0};
};

class JournalStore {
public:
  JournalStore() = default;
  ~JournalStore();

  JournalStore(const JournalStore&) = delete;
  JournalStore& operator=(const JournalStore&) = delete;
  JournalStore(JournalStore&& other) noexcept;
  JournalStore& operator=(JournalStore&& other) noexcept;

  static std::string SqliteLibVersion();

  bool Open(const std::filesystem::path& db_path, std::string& error);
  void Close();
  bool IsOpen() const noexcept { return db_ != nullptr; }

  bool BeginImmediate(std::string& error);
  bool Commit(std::string& error);
  void Rollback() noexcept;

  bool LoadMeta(RecoveryMeta& out, std::string& error) const;
  bool FindEventByRequestKey(const std::string& request_key,
                             std::optional<CommittedJournalEvent>& out,
                             std::string& error) const;
  bool InsertEventAndAdvanceMeta(const CommittedJournalEvent& ev, std::string& error);
  bool SaveCheckpointAndAdvanceMeta(const StoredCheckpoint& cp, std::string& error);
  bool LoadLatestCheckpoint(std::optional<StoredCheckpoint>& out, std::string& error) const;
  bool LoadEventsAfter(uint64_t after_seq,
                       std::vector<CommittedJournalEvent>& out,
                       std::string& error) const;
  bool LoadAllEvents(std::vector<CommittedJournalEvent>& out, std::string& error) const;
  bool IntegrityCheck(std::string& result_out, std::string& error) const;

private:
  bool ExecSimple(const char* sql, std::string& error);
  bool QuerySingleText(const char* sql, std::string& out, std::string& error) const;
  bool QuerySingleInt64(const char* sql, int64_t& out, std::string& error) const;

  sqlite3* db_{nullptr};
};

} // namespace replaydelta::recovery
