// Credentials on a system that keeps each game's folder from the others (credentials.h): none, so the token stays in
// account.json.

#include "credentials.h"

namespace rexglue_guide::credentials {

bool Save(const std::string&, const std::string&, const std::string&) {
  return false;
}

std::string Load(const std::string&) {
  return {};
}

void Erase(const std::string&) {}

}  // namespace rexglue_guide::credentials
