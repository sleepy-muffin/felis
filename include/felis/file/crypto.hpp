#pragma once

// Whole-buffer authenticated encryption used for at-rest database files.
//
// This is a small, self-contained AES-256-GCM vault: PBKDF2-HMAC-SHA256 turns a
// password and a per-database salt into a key, and the key encrypts an entire
// byte buffer with a fresh random nonce on every save. The on-disk layout is
//   MAGIC | SALT | NONCE | CIPHERTEXT | TAG
// where MAGIC is also authenticated as additional data. Nothing here knows about
// SQLite; the SQLite wrapper serializes the in-memory database through these
// helpers.

#include <array>
#include <cstddef>
#include <filesystem>
#include <string_view>
#include <vector>

namespace felis::crypto {

using Bytes = std::vector<unsigned char>;

inline constexpr std::size_t salt_size = 16;
inline constexpr std::size_t key_size = 32;

using Salt = std::array<unsigned char, salt_size>;
using Key = std::array<unsigned char, key_size>;

// True when `blob` begins with the vault magic header.
[[nodiscard]] bool has_magic(const Bytes& blob);

// Returns the salt stored in an already-validated blob header.
[[nodiscard]] Salt extract_salt(const Bytes& blob);

// A fresh random salt for a newly created database.
[[nodiscard]] Salt random_salt();

// PBKDF2-HMAC-SHA256. Throws on failure.
[[nodiscard]] Key derive_key(std::string_view password, const Salt& salt);

// Encrypts `plaintext` under `key`, binding `salt` into the stored header and
// using a fresh random nonce. Throws on failure.
[[nodiscard]] Bytes encrypt(const Bytes& plaintext, const Key& key, const Salt& salt);

// Decrypts a blob produced by `encrypt`. Throws when the password is wrong or
// the blob has been corrupted (the GCM tag fails to authenticate).
[[nodiscard]] Bytes decrypt(const Bytes& blob, const Key& key);

// Binary file helpers.

// Reads the whole file into memory. Throws when it cannot be opened.
[[nodiscard]] Bytes read_file(const std::filesystem::path& path);

// Writes `data` to `path` atomically: a sibling temporary file is written first
// and then renamed over the destination, so a crash never leaves a half-written
// database. Overwrites an existing file.
void write_file_atomic(const std::filesystem::path& path, const Bytes& data);

} // namespace felis::crypto
