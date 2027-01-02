// Credentials on Windows (credentials.h): the Credential Manager, which encrypts them for the Windows user. The player
// sees each there as "RexLiveless:<name>" with their gamertag.

#include <windows.h>

#include <wincred.h>

#include "credentials.h"

namespace rexglue_guide::credentials {

namespace {

std::wstring Wide(const std::string& text) {
  std::wstring wide(size_t(MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0)), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), wide.data(), int(wide.size()));
  return wide;
}

std::wstring Target(const std::string& name) {
  return L"RexLiveless:" + Wide(name);
}

}  // namespace

bool Save(const std::string& name, const std::string& user, const std::string& secret) {
  std::wstring target = Target(name), owner = Wide(user);
  std::string blob = secret;
  CREDENTIALW credential{};
  credential.Type = CRED_TYPE_GENERIC;
  credential.TargetName = target.data();
  credential.UserName = owner.data();
  credential.CredentialBlob = reinterpret_cast<LPBYTE>(blob.data());
  credential.CredentialBlobSize = DWORD(blob.size());
  credential.Persist = CRED_PERSIST_LOCAL_MACHINE;  // across restarts, on this PC alone
  return CredWriteW(&credential, 0) != FALSE;
}

std::string Load(const std::string& name) {
  PCREDENTIALW credential = nullptr;
  if (!CredReadW(Target(name).c_str(), CRED_TYPE_GENERIC, 0, &credential)) return {};
  std::string secret(reinterpret_cast<const char*>(credential->CredentialBlob), credential->CredentialBlobSize);
  CredFree(credential);
  return secret;
}

void Erase(const std::string& name) {
  CredDeleteW(Target(name).c_str(), CRED_TYPE_GENERIC, 0);
}

}  // namespace rexglue_guide::credentials
