// Round-trip coverage for password-protected SQLite databases.
//
// The connection keeps an encrypted database in memory (AES-256-GCM) and only
// writes it back on destruction. This checks that data survives that cycle, that
// the on-disk file is not plaintext SQLite, and that wrong passwords are
// rejected before anything is touched.

#include "felis/file/sqlite3.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

int main() {
  namespace fs = std::filesystem;

  const fs::path dir = fs::temp_directory_path() / "felis-sqlite-crypto-test";
  fs::remove_all(dir);
  fs::create_directories(dir);

  const fs::path encrypted = dir / "vault.db";
  const fs::path plain = dir / "plain.db";
  const std::string password = "correct horse battery staple";

  // Create an encrypted database and write a row.
  {
    felis::sqlite::connection conn(encrypted.string(), password);
    conn.exec("CREATE TABLE notes (id INTEGER PRIMARY KEY, body TEXT NOT NULL);");
    auto insert = conn.prepare("INSERT INTO notes (body) VALUES (?);");
    insert.bind(std::string("hello from the vault"));
    insert.execute();
  }

  assert(fs::exists(encrypted));

  // The file must not be a plaintext SQLite database.
  {
    std::ifstream in(encrypted, std::ios::binary);
    std::string header(16, '\0');
    in.read(header.data(), static_cast<std::streamsize>(header.size()));
    assert(header.substr(0, 15) != "SQLite format 3");
  }

  // A wrong password must be rejected.
  bool wrong_rejected = false;
  try {
    felis::sqlite::connection conn(encrypted.string(), "wrong password");
  } catch (const std::exception &) {
    wrong_rejected = true;
  }
  assert(wrong_rejected);

  // Opening an encrypted file without a password must fail clearly.
  bool missing_rejected = false;
  try {
    felis::sqlite::connection conn(encrypted.string());
  } catch (const std::exception &) {
    missing_rejected = true;
  }
  assert(missing_rejected);

  // Reopen with the right password and read the row back.
  {
    felis::sqlite::connection conn(encrypted.string(), password);
    auto select = conn.prepare("SELECT body FROM notes;");
    assert(select.step());
    assert(select.column_text(0) == "hello from the vault");
    assert(!select.step());
  }

  // Plaintext databases keep working when no password is supplied.
  {
    felis::sqlite::connection conn(plain.string());
    conn.exec("CREATE TABLE plain_notes (body TEXT NOT NULL);");
    conn.exec("INSERT INTO plain_notes (body) VALUES ('unencrypted');");
  }
  {
    felis::sqlite::connection conn(plain.string());
    auto select = conn.prepare("SELECT body FROM plain_notes;");
    assert(select.step());
    assert(select.column_text(0) == "unencrypted");
    assert(!select.step());
  }

  fs::remove_all(dir);
  std::cout << "sqlite crypto ok\n";
  return 0;
}
