// SPDX-License-Identifier: BSD-2-Clause
// Self-signed TLS certificate generation (OpenSSL 3): EC P-256 key, SHA-256,
// SANs for the host name, localhost and any given addresses.
#pragma once

#include <string>
#include <vector>

namespace ma {

// Creates cert_path and key_path (mode 0600). Fails if either already exists.
bool generate_self_signed(const std::string &cert_path, const std::string &key_path,
                          const std::vector<std::string> &extra_ips, std::string &err);

} // namespace ma
