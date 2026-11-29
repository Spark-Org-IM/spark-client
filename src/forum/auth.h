#pragma once

#include <string>

#include "api/models.h"

namespace spark {

// The forum's sign-in identity. The Flarum reading protocol (discussions,
// posts, tags) lives in the forum extension; core only keeps what it needs to
// obtain and check the access token, because credentials never cross the
// plugin ABI.
struct ForumSession {
  std::string token;
  std::string userId;
  std::string username;
  std::string displayName;
};

// Exchanges a username/email + password for a forum token. Runs on a worker
// thread.
Result<ForumSession> ForumSignIn(const std::string& baseUrl, bool insecure,
                                 const std::string& identification,
                                 const std::string& password);

// Fills in the username and display name for an existing token. Optional: a
// forum may reject /api/users/<id> while the token itself still works.
Result<ForumSession> ForumWhoAmI(const std::string& baseUrl, bool insecure,
                                 const std::string& token,
                                 const std::string& userId);

// Cheap validation of a stored token, used when the forum server changes.
bool ForumTokenWorks(const std::string& baseUrl, bool insecure,
                     const std::string& token, std::string& error);

}  // namespace spark
