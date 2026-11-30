// SPDX-License-Identifier: BSD-2-Clause
#include "tls_cert.h"

#include <openssl/bn.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace ma {

namespace {

std::string ssl_error() {
    char buf[256];
    ERR_error_string_n(ERR_get_error(), buf, sizeof buf);
    return buf;
}

bool add_ext(X509 *x, int nid, const std::string &value) {
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, x, x, nullptr, nullptr, 0);
    X509_EXTENSION *ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value.c_str());
    if (!ext)
        return false;
    bool ok = X509_add_ext(x, ext, -1) == 1;
    X509_EXTENSION_free(ext);
    return ok;
}

FILE *create_file(const std::string &path, mode_t mode, std::string &err) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0) {
        err = path + ": " + strerror(errno);
        return nullptr;
    }
    return fdopen(fd, "w");
}

} // namespace

bool generate_self_signed(const std::string &cert_path, const std::string &key_path,
                          const std::vector<std::string> &extra_ips, std::string &err) {
    char host[256] = "localhost";
    gethostname(host, sizeof host - 1);

    EVP_PKEY *pkey = EVP_EC_gen("P-256");
    X509 *x = X509_new();
    BIGNUM *bn = BN_new();
    bool ok = pkey && x && bn;
    if (ok) {
        X509_set_version(x, X509_VERSION_3);
        ok = BN_rand(bn, 63, BN_RAND_TOP_ANY, BN_RAND_BOTTOM_ANY) == 1 &&
             BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(x)) != nullptr;
    }
    if (ok) {
        X509_gmtime_adj(X509_getm_notBefore(x), -3600);
        X509_gmtime_adj(X509_getm_notAfter(x), 825L * 24 * 3600);  // browsers' max for leaf certs
        X509_set_pubkey(x, pkey);
        X509_NAME *name = X509_get_subject_name(x);
        X509_NAME_add_entry_by_txt(name, "O", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char *>("messanalyser"), -1, -1, 0);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char *>(host), -1, -1, 0);
        X509_set_issuer_name(x, name);

        std::string san = std::string("DNS:") + host + ",DNS:localhost,IP:127.0.0.1,IP:::1";
        for (auto &ip : extra_ips)
            if (!ip.empty() && ip != "0.0.0.0" && ip != "::" && ip != "127.0.0.1" && ip != "::1")
                san += ",IP:" + ip;
        ok = add_ext(x, NID_basic_constraints, "critical,CA:FALSE") &&
             add_ext(x, NID_key_usage, "critical,digitalSignature") &&
             add_ext(x, NID_ext_key_usage, "serverAuth") &&
             add_ext(x, NID_subject_alt_name, san) && X509_sign(x, pkey, EVP_sha256()) > 0;
    }
    if (!ok)
        err = "certificate generation failed: " + ssl_error();

    if (ok) {
        FILE *kf = create_file(key_path, 0600, err);
        ok = kf && PEM_write_PrivateKey(kf, pkey, nullptr, nullptr, 0, nullptr, nullptr) == 1;
        if (kf)
            fclose(kf);
        if (ok) {
            FILE *cf = create_file(cert_path, 0644, err);
            ok = cf && PEM_write_X509(cf, x) == 1;
            if (cf)
                fclose(cf);
            if (!ok)
                unlink(key_path.c_str());
        }
        if (!ok && err.empty())
            err = "writing certificate failed: " + ssl_error();
    }
    BN_free(bn);
    X509_free(x);
    EVP_PKEY_free(pkey);
    return ok;
}

} // namespace ma
