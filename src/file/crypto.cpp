#include "felis/file/crypto.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <climits>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>

namespace felis::crypto {

namespace {

constexpr std::string_view magic = "TXVAULT1";

constexpr std::size_t nonce_size = 12;
constexpr std::size_t tag_size = 16;
constexpr int iterations = 600000;

using CipherContext =
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

// MAGIC is authenticated as additional data on both sides.
const auto* magic_data = reinterpret_cast<const unsigned char*>(magic.data());

[[noreturn]] void fail(const char* message) {
  throw std::runtime_error(message);
}

// Shared prologue for encrypt/decrypt: allocate the context, select AES-256-GCM
// and set the nonce length.
CipherContext make_context(bool encrypting) {
  CipherContext ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  if (!ctx) {
    fail("Cipher context allocation failed");
  }

  if (EVP_CipherInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr,
                        encrypting ? 1 : 0) != 1) {
    fail(encrypting ? "Encryption initialization failed"
                    : "Decryption initialization failed");
  }

  if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN,
                          static_cast<int>(nonce_size), nullptr) != 1) {
    fail("Nonce configuration failed");
  }

  return ctx;
}

void feed_aad(EVP_CIPHER_CTX* ctx) {
  int len = 0;
  if (EVP_CipherUpdate(ctx, nullptr, &len, magic_data,
                       static_cast<int>(magic.size())) != 1) {
    fail("AAD initialization failed");
  }
}

} // namespace

bool has_magic(const Bytes& blob) {
  if (blob.size() < magic.size()) {
    return false;
  }
  return std::equal(magic.begin(), magic.end(), blob.begin(),
                    [](char expected, unsigned char actual) {
                      return static_cast<unsigned char>(expected) == actual;
                    });
}

Salt extract_salt(const Bytes& blob) {
  constexpr std::size_t header_size = magic.size() + salt_size + nonce_size;
  if (blob.size() < header_size + tag_size) {
    fail("Encrypted database is too small");
  }
  if (!has_magic(blob)) {
    fail("Encrypted database has an invalid header");
  }

  Salt salt{};
  std::copy_n(blob.begin() + static_cast<std::ptrdiff_t>(magic.size()),
              salt_size, salt.begin());
  return salt;
}

Salt random_salt() {
  Salt salt{};
  if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1) {
    fail("Random generation failed");
  }
  return salt;
}

Key derive_key(std::string_view password, const Salt& salt) {
  if (password.size() > static_cast<std::size_t>(INT_MAX)) {
    fail("Password too long");
  }

  Key key{};
  if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                        salt.data(), static_cast<int>(salt.size()), iterations,
                        EVP_sha256(), static_cast<int>(key.size()),
                        key.data()) != 1) {
    fail("PBKDF2 failed");
  }
  return key;
}

Bytes encrypt(const Bytes& plaintext, const Key& key, const Salt& salt) {
  if (plaintext.size() > static_cast<std::size_t>(INT_MAX)) {
    fail("Input too large");
  }

  std::array<unsigned char, nonce_size> nonce{};
  if (RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) != 1) {
    fail("Random generation failed");
  }

  auto ctx = make_context(true);

  if (EVP_CipherInit_ex(ctx.get(), nullptr, nullptr, key.data(), nonce.data(),
                        1) != 1) {
    fail("Key initialization failed");
  }

  feed_aad(ctx.get());

  Bytes ciphertext(plaintext.size() + tag_size);
  int len = 0;
  if (EVP_CipherUpdate(ctx.get(), ciphertext.data(), &len, plaintext.data(),
                       static_cast<int>(plaintext.size())) != 1) {
    fail("Encryption failed");
  }

  int ciphertext_size = len;
  if (EVP_CipherFinal_ex(ctx.get(),
                         ciphertext.data() + ciphertext_size, &len) != 1) {
    fail("Encryption finalization failed");
  }
  ciphertext_size += len;
  ciphertext.resize(static_cast<std::size_t>(ciphertext_size));

  std::array<unsigned char, tag_size> tag{};
  if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG,
                          static_cast<int>(tag_size), tag.data()) != 1) {
    fail("Tag extraction failed");
  }

  Bytes result;
  result.reserve(magic.size() + salt.size() + nonce.size() +
                 ciphertext.size() + tag.size());
  result.insert(result.end(), magic.begin(), magic.end());
  result.insert(result.end(), salt.begin(), salt.end());
  result.insert(result.end(), nonce.begin(), nonce.end());
  result.insert(result.end(), ciphertext.begin(), ciphertext.end());
  result.insert(result.end(), tag.begin(), tag.end());
  return result;
}

Bytes decrypt(const Bytes& blob, const Key& key) {
  constexpr std::size_t header_size = magic.size() + salt_size + nonce_size;

  if (blob.size() < header_size + tag_size) {
    fail("Invalid encrypted database");
  }
  if (!has_magic(blob)) {
    fail("Invalid encrypted database header");
  }

  std::size_t offset = magic.size();
  // The salt is part of the header but the caller already derived `key` from it.
  offset += salt_size;

  const unsigned char* nonce = blob.data() + offset;
  offset += nonce_size;

  const std::size_t ciphertext_size = blob.size() - offset - tag_size;
  if (ciphertext_size > static_cast<std::size_t>(INT_MAX)) {
    fail("Input too large");
  }

  const unsigned char* ciphertext = blob.data() + offset;
  const unsigned char* tag = ciphertext + ciphertext_size;

  auto ctx = make_context(false);

  if (EVP_CipherInit_ex(ctx.get(), nullptr, nullptr, key.data(), nonce, 0) != 1) {
    fail("Key initialization failed");
  }

  feed_aad(ctx.get());

  Bytes plaintext(ciphertext_size + tag_size);
  int len = 0;
  if (EVP_CipherUpdate(ctx.get(), plaintext.data(), &len, ciphertext,
                       static_cast<int>(ciphertext_size)) != 1) {
    fail("Decryption failed");
  }

  int plaintext_size = len;

  // Authentication happens in the final step.
  if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG,
                          static_cast<int>(tag_size),
                          const_cast<unsigned char*>(tag)) != 1) {
    fail("Tag configuration failed");
  }

  if (EVP_CipherFinal_ex(ctx.get(), plaintext.data() + plaintext_size, &len) !=
      1) {
    fail("Wrong password or corrupted database");
  }

  plaintext_size += len;
  plaintext.resize(static_cast<std::size_t>(plaintext_size));
  return plaintext;
}

Bytes read_file(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    fail("Cannot open database file");
  }
  return Bytes(std::istreambuf_iterator<char>(file),
               std::istreambuf_iterator<char>());
}

void write_file_atomic(const std::filesystem::path& path, const Bytes& data) {
  std::filesystem::path temporary = path;
  temporary += ".tmp";

  {
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    if (!file) {
      fail("Cannot create database temporary file");
    }
    file.write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    file.flush();
    if (!file) {
      std::error_code ignored;
      std::filesystem::remove(temporary, ignored);
      fail("Database write failed");
    }
  }

  std::error_code error;
  std::filesystem::rename(temporary, path, error);
  if (error) {
    // On Windows rename cannot replace an existing file; remove and retry.
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    std::filesystem::rename(temporary, path, error);
    if (error) {
      std::filesystem::remove(temporary, ignored);
      fail("Cannot replace database file");
    }
  }
}

} // namespace felis::crypto
