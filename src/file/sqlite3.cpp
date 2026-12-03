//
// Created by menv on 10/19/26.
//
#include "felis/file/sqlite3.hpp"

#include "felis/legacy.hpp"

#include "felis/file/crypto.hpp"

#include <sqlite3.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace felis::sqlite {

// At-rest encryption state for a `connection` opened with a password. Kept out
// of the public header so the crypto details and the absolute path stay private.
struct encrypted_database {
  std::filesystem::path path;
  felis::crypto::Key key{};
  felis::crypto::Salt salt{};
};

namespace detail {

[[noreturn]] void raise(std::string_view context, sqlite3 *db) {
  const char *message = db != nullptr ? sqlite3_errmsg(db) : "unknown SQLite error";
  throw std::runtime_error(
      std::string(context) + ": " + (message != nullptr ? message : "unknown"));
}

// Opens an in-memory database and, when `image` is non-empty, loads it through
// sqlite3_deserialize so writes land in that buffer. On success the new handle
// is stored in *db; on failure it is closed again and an exception is thrown.
void open_memory(sqlite3 **db, const felis::crypto::Bytes &image) {
  sqlite3 *handle = nullptr;
  if (sqlite3_open(":memory:", &handle) != SQLITE_OK) {
    const std::string error =
        handle != nullptr ? sqlite3_errmsg(handle) : "unknown SQLite error";
    if (handle != nullptr) {
      sqlite3_close(handle);
    }
    throw std::runtime_error("Failed to open in-memory SQLite database: " + error);
  }

  if (!image.empty()) {
    auto *buffer = static_cast<unsigned char *>(sqlite3_malloc64(image.size()));
    if (buffer == nullptr) {
      sqlite3_close(handle);
      throw std::bad_alloc();
    }
    std::memcpy(buffer, image.data(), image.size());

    const auto size = static_cast<sqlite3_int64>(image.size());
    // FREEONCLOSE hands ownership of `buffer` to SQLite (including on failure),
    // and RESIZEABLE lets the database grow as rows are written.
    const int rc = sqlite3_deserialize(
        handle, "main", buffer, size, size,
        SQLITE_DESERIALIZE_FREEONCLOSE | SQLITE_DESERIALIZE_RESIZEABLE);
    if (rc != SQLITE_OK) {
      const std::string error = sqlite3_errmsg(handle);
      sqlite3_close(handle);
      throw std::runtime_error("Failed to load encrypted database: " + error);
    }
  }

  *db = handle;
}

} // namespace detail

using detail::raise;

statement::statement(sqlite3 *db, sqlite3_stmt *stmt, std::unique_lock<std::mutex> lock)
    : lock_(std::move(lock)), stmt_(stmt), db_(db) {}

statement::statement(statement &&other) noexcept
    : lock_(std::move(other.lock_)), stmt_(std::exchange(other.stmt_, nullptr)),
      db_(std::exchange(other.db_, nullptr)) {}

statement &statement::operator=(statement &&other) noexcept {
  if (this != &other) {
    if (stmt_ != nullptr) {
      sqlite3_finalize(stmt_);
    }
    // Finalize before the unique_lock move-assignment releases the old mutex.
    lock_ = std::move(other.lock_);
    stmt_ = std::exchange(other.stmt_, nullptr);
    db_ = std::exchange(other.db_, nullptr);
  }
  return *this;
}

statement::~statement() {
  if (stmt_ != nullptr) {
    sqlite3_finalize(stmt_);
  }
  // lock_ releases the mutex automatically after this destructor body.
}


void sqlite_binder::operator()(std::string_view text) {
  if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    throw std::length_error("Bound text is too large for sqlite3_bind_text");
  }
  const char *data = text.empty() ? "" : text.data();
  felis::checked_invoke<sqlite3_bind_text, SQLITE_OK>(
      stmt_.stmt_, ++count_, data, static_cast<int>(text.size()), SQLITE_TRANSIENT);
}

void sqlite_binder::operator()(const std::optional<std::string> &text) {
  if (text) {
    (*this)(std::string_view(*text));
  } else {
    felis::checked_invoke<sqlite3_bind_null, SQLITE_OK>(stmt_.stmt_, ++count_);
  }
}

void sqlite_binder::operator()(int num) {
  felis::checked_invoke<sqlite3_bind_int, SQLITE_OK>(stmt_.stmt_, ++count_, num);
}

void sqlite_binder::operator()(uint32_t num) {
  felis::checked_invoke<sqlite3_bind_int64, SQLITE_OK>(
      stmt_.stmt_, ++count_, static_cast<sqlite3_int64>(num));
}

void sqlite_binder::operator()(void* ptr) {
  felis::check(ptr == nullptr,
    "Binding a pointer is intended for null binding using sqlite3_bind_null, always parse nullptr");

  felis::checked_invoke<sqlite3_bind_null, SQLITE_OK>(
      stmt_.stmt_, ++count_);
}


// void statement::bind_one(int index, std::string_view text) const {
//   if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
//     throw std::length_error("Bound text is too large for sqlite3_bind_text");
//   }
//   const char* data = text.empty() ? "" : text.data();
//   if (sqlite3_bind_text(stmt_, index, data, static_cast<int>(text.size()), SQLITE_TRANSIENT) !=
//       SQLITE_OK) {
//     raise("Failed to bind text", db_);
//   }
// }
//
// void statement::bind_one(int index, const std::string& text) const {
//   bind_one(index, std::string_view(text));
// }
//
// void statement::bind_one(int index, const char* text) const {
//   bind_one(index, std::string_view(text != nullptr ? text : ""));
// }
//
// void statement::bind_one(int index, const std::optional<std::string>& text) const {
//   if (text) {
//     bind_one(index, std::string_view(*text));
//     return;
//   }
//   if (sqlite3_bind_null(stmt_, index) != SQLITE_OK) {
//     raise("Failed to bind null", db_);
//   }
// }
//
// void statement::bind_one(int index, int num) const {
//   if (sqlite3_bind_int(stmt_, index, num) != SQLITE_OK) {
//     raise("Failed to bind integer", db_);
//   }
// }
//
// void statement::bind_one(int index, std::uint32_t num) const {
//   if (sqlite3_bind_int64(stmt_, index, static_cast<sqlite3_int64>(num)) != SQLITE_OK) {
//     raise("Failed to bind integer", db_);
//   }
// }

bool statement::step() const {
  const int rc = sqlite3_step(stmt_);
  if (rc == SQLITE_ROW) {
    return true;
  }
  if (rc == SQLITE_DONE) {
    return false;
  }
  raise("Failed to step SQLite statement", db_);
}

void statement::execute() const {
  if (sqlite3_step(stmt_) != SQLITE_DONE) {
    raise("Failed to execute SQLite statement", db_);
  }
}

std::uint32_t statement::execute_with_last_row_id() const {
  execute();
  const sqlite3_int64 id = sqlite3_last_insert_rowid(db_);
  if (id < 0 || static_cast<std::uint64_t>(id) > std::numeric_limits<std::uint32_t>::max()) {
    throw std::runtime_error("Inserted SQLite ID is outside the uint32_t range");
  }
  return static_cast<std::uint32_t>(id);
}

int statement::column_int(int index) const { return sqlite3_column_int(stmt_, index); }

std::uint32_t statement::column_uint32(int index) const {
  const sqlite3_int64 value = sqlite3_column_int64(stmt_, index);
  if (value < 0 || static_cast<std::uint64_t>(value) > std::numeric_limits<std::uint32_t>::max()) {
    throw std::runtime_error("SQLite value is outside the uint32_t range");
  }
  return static_cast<std::uint32_t>(value);
}

std::string statement::column_text(int index) const {
  const auto *value = sqlite3_column_text(stmt_, index);
  if (value == nullptr) {
    return {};
  }
  const int size = sqlite3_column_bytes(stmt_, index);
  return {reinterpret_cast<const char *>(value), static_cast<std::size_t>(size)};
}

std::optional<std::string> statement::column_text_opt(int index) const {
  const auto *value = sqlite3_column_text(stmt_, index);
  if (value == nullptr) {
    return std::nullopt;
  }
  const int size = sqlite3_column_bytes(stmt_, index);
  return std::string(reinterpret_cast<const char *>(value), static_cast<std::size_t>(size));
}

int statement::changes() const { return sqlite3_changes(db_); }

connection::connection(std::string_view path, std::optional<std::string> password) {
  if (password.has_value()) {
    open_encrypted(path, *password);
  } else {
    open_plain(path);
  }
}

void connection::open_plain(std::string_view path) {
  const std::filesystem::path file_path(path);

  // Fail clearly rather than with SQLite's "file is not a database" when the
  // caller forgot the password for an encrypted vault.
  if (std::filesystem::exists(file_path) &&
      std::filesystem::file_size(file_path) >= 8) {
    std::ifstream in(file_path, std::ios::binary);
    felis::crypto::Bytes head(8);
    if (in && in.read(reinterpret_cast<char *>(head.data()),
                      static_cast<std::streamsize>(head.size())) &&
        felis::crypto::has_magic(head)) {
      throw std::runtime_error("Database '" + file_path.string() +
                               "' is encrypted; a password is required");
    }
  }

  const std::string path_string(path);
  const int rc = sqlite3_open(path_string.c_str(), &db_);
  if (rc != SQLITE_OK) {
    const std::string error = db_ != nullptr ? sqlite3_errmsg(db_) : "unknown SQLite error";
    if (db_ != nullptr) {
      sqlite3_close(db_);
      db_ = nullptr;
    }
    throw std::runtime_error("Failed to open SQLite database '" + path_string + "': " + error);
  }

  // Foreign keys are off by default; the message table relies on ON DELETE
  // CASCADE, and WAL keeps readers and writers from blocking each other.
  exec("PRAGMA foreign_keys = ON;");
  exec("PRAGMA journal_mode = WAL;");
}

void connection::open_encrypted(std::string_view path, std::string_view password) {
  auto vault = std::make_unique<encrypted_database>();
  vault->path = std::filesystem::path(path);

  const bool existing =
      std::filesystem::exists(vault->path) &&
      std::filesystem::file_size(vault->path) > 0;

  try {
    if (existing) {
      const felis::crypto::Bytes blob = felis::crypto::read_file(vault->path);
      if (!felis::crypto::has_magic(blob)) {
        throw std::runtime_error("Database '" + vault->path.string() +
                                 "' is not an encrypted database");
      }
      vault->salt = felis::crypto::extract_salt(blob);
      vault->key = felis::crypto::derive_key(password, vault->salt);
      // Decrypts into memory; throws on a wrong password before any write.
      const felis::crypto::Bytes image = felis::crypto::decrypt(blob, vault->key);
      detail::open_memory(&db_, image);
    } else {
      // New vault: a fresh salt, then an empty in-memory database.
      vault->salt = felis::crypto::random_salt();
      vault->key = felis::crypto::derive_key(password, vault->salt);
      detail::open_memory(&db_, {});
    }

    // A memory database journals in memory, so WAL is neither possible nor
    // wanted here; only foreign keys need enabling.
    exec("PRAGMA foreign_keys = ON;");
  } catch (...) {
    if (db_ != nullptr) {
      sqlite3_close(db_);
      db_ = nullptr;
    }
    throw;
  }

  vault_ = std::move(vault);
}

void connection::save_encrypted() {
  sqlite3_int64 size = 0;
  unsigned char *image = sqlite3_serialize(db_, "main", &size, 0);

  // A never-written database serializes to nothing. Persist an empty file so a
  // later open starts from a fresh vault with the same password.
  if (image == nullptr || size <= 0) {
    sqlite3_free(image);
    felis::crypto::write_file_atomic(vault_->path, {});
    return;
  }

  felis::crypto::Bytes plaintext(image, image + size);
  sqlite3_free(image);

  const felis::crypto::Bytes blob =
      felis::crypto::encrypt(plaintext, vault_->key, vault_->salt);
  felis::crypto::write_file_atomic(vault_->path, blob);
}

connection::~connection() {
  std::scoped_lock lock(mutex_);
  if (db_ != nullptr) {
    if (vault_) {
      // A destructor must not throw; report a failed save instead.
      try {
        save_encrypted();
      } catch (const std::exception &error) {
        felis::log::error("Failed to save encrypted database: {}", error.what());
      }
    }
    sqlite3_close(db_);
    db_ = nullptr;
  }
}

statement connection::prepare(std::string_view sql) const {
  if (sql.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    throw std::length_error("SQL statement is too long for sqlite3_prepare_v2");
  }

  std::unique_lock<std::mutex> lock(mutex_);
  sqlite3_stmt *stmt = nullptr;
  const int rc = sqlite3_prepare_v2(db_, sql.data(), static_cast<int>(sql.size()), &stmt, nullptr);
  if (rc != SQLITE_OK) {
    if (stmt != nullptr) {
      sqlite3_finalize(stmt);
    }
    raise("Failed to prepare SQL statement", db_);
  }

  return statement(db_, stmt, std::move(lock));
}

void connection::exec(std::string_view sql) const {
  std::scoped_lock lock(mutex_);
  char *error_message = nullptr;
  const int rc = sqlite3_exec(db_, std::string(sql).c_str(), nullptr, nullptr, &error_message);
  if (rc != SQLITE_OK) {
    const std::string error = error_message != nullptr ? error_message : sqlite3_errmsg(db_);
    sqlite3_free(error_message);
    throw std::runtime_error("Failed to execute SQL: " + error);
  }
}

void connection::save() {
  std::scoped_lock lock(mutex_);
  if (db_ != nullptr && vault_)
    save_encrypted();
}

void connection::change_password(std::string_view new_password) {
  std::scoped_lock lock(mutex_);
  if (!vault_)
    throw std::runtime_error("Cannot change the password of a plaintext database");

  const felis::crypto::Salt old_salt = vault_->salt;
  const felis::crypto::Key old_key = vault_->key;

  vault_->salt = felis::crypto::random_salt();
  vault_->key = felis::crypto::derive_key(new_password, vault_->salt);

  try {
    // Re-encrypts the current in-memory image with the new key and salt.
    save_encrypted();
  } catch (...) {
    // Leave the connection consistent with the file that is still on disk.
    vault_->salt = old_salt;
    vault_->key = old_key;
    throw;
  }
}


} // namespace felis::sqlite
