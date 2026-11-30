// SPDX-License-Identifier: BSD-2-Clause
// Web users in the SQLite database (table `users`), managed from the CLI
// (--add-user / --del-user / --passwd / --list-users) and read by the web
// server. Passwords are stored as crypt(3) SHA-512 hashes ("$6$...").
#pragma once

#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace ma {

enum class Role { Viewer, Operator };

std::string to_string(Role r);
std::optional<Role> parse_role(const std::string &s);

struct User {
    std::string name;
    Role role = Role::Viewer;
    int64_t created_ms = 0;
};

class UserStore {
public:
    ~UserStore();
    bool open(const std::string &db_path, std::string &err);  // creates the table if needed

    bool add(const std::string &name, const std::string &password, Role role, std::string &err);
    bool remove(const std::string &name, std::string &err);
    bool set_password(const std::string &name, const std::string &password, std::string &err);
    bool set_role(const std::string &name, Role role, std::string &err);
    std::vector<User> list(std::string &err);
    // Returns the user if the password matches (constant-time compare).
    std::optional<User> verify(const std::string &name, const std::string &password);

    static std::string hash_password(const std::string &password);
    static bool check_password(const std::string &password, const std::string &hash);
    static bool valid_name(const std::string &name);

private:
    sqlite3 *db_ = nullptr;
};

} // namespace ma
