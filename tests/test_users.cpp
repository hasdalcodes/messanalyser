// SPDX-License-Identifier: BSD-2-Clause
#include "test.h"
#include "../src/store/users.h"

#include <unistd.h>

using namespace ma;

TEST(password_hash_roundtrip) {
    std::string h = UserStore::hash_password("correct horse");
    CHECK(h.rfind("$6$", 0) == 0);
    CHECK(UserStore::check_password("correct horse", h));
    CHECK(!UserStore::check_password("correct hors", h));
    CHECK(!UserStore::check_password("correct horse", "plaintext"));
    CHECK(UserStore::hash_password("x12345678") != UserStore::hash_password("x12345678"));  // salted
}

TEST(user_store_crud_and_verify) {
    char path[] = "/tmp/ma-users-XXXXXX";
    close(mkstemp(path));
    {
        UserStore u;
        std::string err;
        CHECK(u.open(path, err));
        CHECK(u.add("alice", "s3cret-pass", Role::Operator, err));
        CHECK(u.add("bob", "another-pass", Role::Viewer, err));
        CHECK(!u.add("alice", "whatever123", Role::Viewer, err));     // duplicate
        CHECK(!u.add("bad name", "whatever123", Role::Viewer, err));  // invalid name
        CHECK(!u.add("carol", "short", Role::Viewer, err));           // too short

        auto a = u.verify("alice", "s3cret-pass");
        CHECK(a.has_value() && a->role == Role::Operator);
        CHECK(!u.verify("alice", "wrong-pass").has_value());
        CHECK(!u.verify("nobody", "s3cret-pass").has_value());

        CHECK(u.set_password("bob", "new-password", err));
        CHECK(u.verify("bob", "new-password").has_value());
        CHECK(!u.verify("bob", "another-pass").has_value());
        CHECK(u.set_role("bob", Role::Operator, err));
        CHECK(u.verify("bob", "new-password")->role == Role::Operator);

        CHECK(u.remove("bob", err));
        CHECK(!u.remove("bob", err));
        auto all = u.list(err);
        CHECK_EQ(int(all.size()), 1);
    }
    unlink(path);
}
