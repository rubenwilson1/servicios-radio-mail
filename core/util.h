// Small text/codec helpers shared by the mail engine. No third-party code.
#pragma once
#include <string>
#include <vector>
#include <cstddef>

namespace src {

std::string to_lower(std::string s);
std::string to_upper(std::string s);
std::string trim(const std::string& s);
std::vector<std::string> split(const std::string& s, char sep);
bool starts_with(const std::string& s, const std::string& p);
bool istarts_with(const std::string& s, const std::string& p);
std::string replace_all(std::string s, const std::string& from, const std::string& to);

// Codecs
std::string base64_encode(const std::string& in);
std::string base64_decode(const std::string& in);
std::string base64_wrap(const std::string& in, size_t width = 76);
std::string qp_decode(const std::string& in);
std::string qp_encode(const std::string& in);

// Charsets: everything we emit is UTF-8.
std::string utf8_from_charset(const std::string& bytes, const std::string& charset);
std::string latin1_to_utf8(const std::string& in);
std::string cp1252_to_utf8(const std::string& in);
bool is_ascii(const std::string& s);

// RFC 2047 encoded words (=?UTF-8?B?...?= / =?iso-8859-1?Q?...?=)
std::string decode_rfc2047(const std::string& in);
std::string encode_rfc2047(const std::string& utf8, const std::string& header_name = "");

// Percent-encoding used by IMAP modified-UTF-7 folder names is handled in imap.cpp.

}  // namespace src
