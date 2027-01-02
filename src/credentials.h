#pragma once
// Where a sign in's token is kept: apart from the game's own folders, so a save folder shared with a friend or a game
// copied to another PC doesn't take the player's account along. CMakeLists.txt compiles the one file that fits:
//
//   credentials_windows.cpp  the Credential Manager, encrypted for the Windows user
//   credentials_posix.cpp    Linux, Mac, iPad and iPhone: a file in the player's own data folder that only they can read.
//                            Not the Mac's Keychain, which asks for a password after every update of a game without a
//                            paid signature, nor a Linux keyring, which a Steam Deck has in one of its modes only
//   credentials_none.cpp     Android and the Switch: nowhere, as no other app reads a game's folder there
//
// One is known by a random name, which account.json holds in its place (server_backend.cpp).

#include <string>

namespace rexglue_guide::credentials {

// Keeps `secret` under `name`; `user` is whose it is, for a system that lists them. False when it can't be kept.
bool Save(const std::string& name, const std::string& user, const std::string& secret);

// The secret kept under `name`, empty when there is none.
std::string Load(const std::string& name);

void Erase(const std::string& name);

}  // namespace rexglue_guide::credentials
