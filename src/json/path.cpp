// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

#include "json/path.h"

namespace fbmdr {

std::vector<PathStep> parse_path(const std::string &text) {
    std::vector<PathStep> out;
    size_t                i = 0, n = text.size();
    auto bad = [&](const char *why) { fail(FBMDR_ERR_CONFIG, "invalid path '" + text + "': " + why); };
    if (i < n && text[i] == '$') ++i;
    bool first = true;
    while (i < n) {
        char c = text[i];
        if (c == '.') {
            ++i;
            if (i < n && text[i] == '.') bad("recursive descent '..' is not supported");
        } else if (c == '[') {
            ++i;
            if (i >= n) bad("unterminated '['");
            PathStep st;
            if (text[i] == '*') {
                st.kind = PathStep::Wildcard;
                ++i;
            } else if (text[i] == '\'' || text[i] == '"') {
                char q = text[i++];
                st.kind = PathStep::Key;
                while (i < n && text[i] != q) {
                    if (text[i] == '\\' && i + 1 < n) ++i;
                    st.key.push_back(text[i++]);
                }
                if (i >= n) bad("unterminated quoted key");
                ++i;
            } else if (text[i] >= '0' && text[i] <= '9') {
                st.kind = PathStep::Index;
                while (i < n && text[i] >= '0' && text[i] <= '9') st.index = st.index * 10 + (uint64_t)(text[i++] - '0');
            } else {
                bad("expected '*', a number or a quoted key after '['");
            }
            if (i >= n || text[i] != ']') bad("expected ']'");
            ++i;
            out.push_back(std::move(st));
            first = false;
            continue;
        } else if (!first) {
            bad("expected '.' or '['");
        }
        // Bare key after '.' (or at the start without '$').
        PathStep st;
        st.kind = PathStep::Key;
        while (i < n && text[i] != '.' && text[i] != '[') st.key.push_back(text[i++]);
        if (st.key.empty()) {
            if (i >= n && first) break; // "$" or "$." alone
            bad("empty key");
        }
        if (st.key == "*") st.kind = PathStep::Wildcard, st.key.clear();
        out.push_back(std::move(st));
        first = false;
    }
    return out;
}

std::string path_to_string(const std::vector<PathStep> &path) {
    std::string s = "$";
    for (const auto &st : path) {
        if (st.kind == PathStep::Key) s += "." + st.key;
        else if (st.kind == PathStep::Index) s += "[" + std::to_string(st.index) + "]";
        else s += "[*]";
    }
    return s;
}

} // namespace fbmdr
