// SPDX-License-Identifier: BSD-2-Clause
#include "users.h"

#include "../core/clock.h"

#include <sqlite3.h>

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cctype>

namespace ma {

namespace {

constexpr const char *kSchema = R"sql(
CREATE TABLE IF NOT EXISTS users (
    name       TEXT PRIMARY KEY,
    hash       TEXT NOT NULL,                 -- crypt(3) SHA-512
    role       TEXT NOT NULL CHECK (role IN ('viewer', 'operator')),
    created_ms INTEGER NOT NULL
);
)sql";

struct Stmt {
    sqlite3_stmt *s = nullptr;
    Stmt(sqlite3 *db, const char *sql) { sqlite3_prepare_v2(db, sql, -1, &s, nullptr); }
    ~Stmt() { sqlite3_finalize(s); }
    explicit operator bool() const { return s != nullptr; }
};

std::string col_text(sqlite3_stmt *s, int i) {
    const unsigned char *t = sqlite3_column_text(s, i);
    return t ? reinterpret_cast<const char *>(t) : "";
}

} // namespace

std::string to_string(Role r) { return r == Role::Operator ? "operator" : "viewer"; }

std::optional<Role> parse_role(const std::string &s) {
    if (s == "viewer")
        return Role::Viewer;
    if (s == "operator")
        return Role::Operator;
    return std::nullopt;
}

UserStore::~UserStore() { sqlite3_close(db_); }

bool UserStore::open(const std::string &path, std::string &err) {
    if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK) {
        err = path + ": " + sqlite3_errmsg(db_);
        return false;
    }
    sqlite3_busy_timeout(db_, 3000);
    char *msg = nullptr;
    if (sqlite3_exec(db_, kSchema, nullptr, nullptr, &msg) != SQLITE_OK) {
        err = path + ": " + (msg ? msg : "schema error");
        sqlite3_free(msg);
        return false;
    }
    return true;
}

bool UserStore::valid_name(const std::string &n) {
    if (n.empty() || n.size() > 64)
        return false;
    for (unsigned char c : n)
        if (!isalnum(c) && c != '_' && c != '-' && c != '.')
            return false;
    return true;
}

std::string UserStore::hash_password(const std::string &password) {
    static const char alphabet[] =
        "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    unsigned char rnd[16];
    arc4random_buf(rnd, sizeof rnd);
    std::string salt = "$6$";
    for (unsigned char b : rnd)
        salt += alphabet[b % 64];
    salt += "$";
    struct crypt_data cd;
    memset(&cd, 0, sizeof cd);
    const char *h = crypt_r(password.c_str(), salt.c_str(), &cd);
    return h ? h : "";
}

bool UserStore::check_password(const std::string &password, const std::string &hash) {
    if (hash.size() < 4 || hash.compare(0, 3, "$6$") != 0)
        return false;
    struct crypt_data cd;
    memset(&cd, 0, sizeof cd);
    const char *h = crypt_r(password.c_str(), hash.c_str(), &cd);
    return h && strlen(h) == hash.size() && timingsafe_bcmp(h, hash.data(), hash.size()) == 0;
}

bool UserStore::add(const std::string &name, const std::string &password, Role role,
                    std::string &err) {
    if (!valid_name(name))
        return err = "user names: 1-64 characters of A-Z a-z 0-9 _ - .", false;
    if (password.size() < 8)
        return err = "password must be at least 8 characters", false;
    Stmt st(db_, "INSERT INTO users(name, hash, role, created_ms) VALUES(?,?,?,?)");
    std::string hash = hash_password(password), r = to_string(role);
    sqlite3_bind_text(st.s, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st.s, 2, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st.s, 3, r.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st.s, 4, wall_ms());
    int rc = sqlite3_step(st.s);
    if (rc == SQLITE_CONSTRAINT)
        return err = "user '" + name + "' already exists", false;
    if (rc != SQLITE_DONE)
        return err = sqlite3_errmsg(db_), false;
    return true;
}

bool UserStore::remove(const std::string &name, std::string &err) {
    Stmt st(db_, "DELETE FROM users WHERE name = ?");
    sqlite3_bind_text(st.s, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st.s) != SQLITE_DONE)
        return err = sqlite3_errmsg(db_), false;
    if (sqlite3_changes(db_) == 0)
        return err = "no such user '" + name + "'", false;
    return true;
}

bool UserStore::set_password(const std::string &name, const std::string &password,
                             std::string &err) {
    if (password.size() < 8)
        return err = "password must be at least 8 characters", false;
    Stmt st(db_, "UPDATE users SET hash = ? WHERE name = ?");
    std::string hash = hash_password(password);
    sqlite3_bind_text(st.s, 1, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st.s, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st.s) != SQLITE_DONE)
        return err = sqlite3_errmsg(db_), false;
    if (sqlite3_changes(db_) == 0)
        return err = "no such user '" + name + "'", false;
    return true;
}

bool UserStore::set_role(const std::string &name, Role role, std::string &err) {
    Stmt st(db_, "UPDATE users SET role = ? WHERE name = ?");
    std::string r = to_string(role);
    sqlite3_bind_text(st.s, 1, r.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st.s, 2, name.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st.s) != SQLITE_DONE)
        return err = sqlite3_errmsg(db_), false;
    if (sqlite3_changes(db_) == 0)
        return err = "no such user '" + name + "'", false;
    return true;
}

std::vector<User> UserStore::list(std::string &err) {
    std::vector<User> out;
    Stmt st(db_, "SELECT name, role, created_ms FROM users ORDER BY name");
    if (!st)
        return err = sqlite3_errmsg(db_), out;
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        User u;
        u.name = col_text(st.s, 0);
        u.role = parse_role(col_text(st.s, 1)).value_or(Role::Viewer);
        u.created_ms = sqlite3_column_int64(st.s, 2);
        out.push_back(std::move(u));
    }
    return out;
}

std::optional<User> UserStore::verify(const std::string &name, const std::string &password) {
    Stmt st(db_, "SELECT hash, role, created_ms FROM users WHERE name = ?");
    sqlite3_bind_text(st.s, 1, name.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st.s) != SQLITE_ROW) {
        // Spend the same time as a real check so user names can't be probed.
        check_password(password, "$6$aaaaaaaaaaaaaaaa$" + std::string(86, 'a'));
        return std::nullopt;
    }
    std::string hash = col_text(st.s, 0);
    if (!check_password(password, hash))
        return std::nullopt;
    User u;
    u.name = name;
    u.role = parse_role(col_text(st.s, 1)).value_or(Role::Viewer);
    u.created_ms = sqlite3_column_int64(st.s, 2);
    return u;
}

} // namespace ma
