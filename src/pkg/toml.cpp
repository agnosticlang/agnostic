// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 AnmiTaliDev <anmitalidev@nuros.org>
#include "pkg/toml.hpp"

#include <cctype>
#include <set>

namespace agn::pkg::toml {

const Value* Value::find(const std::string& key) const {
    for (auto& entry : entries) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

std::string quote(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        if (c == '\n') out += "\\n";
        else if (c == '\t') out += "\\t";
        else if (c == '\r') out += "\\r";
        else out += c;
    }
    return out + "\"";
}

namespace {

constexpr int kMaxDepth = 32;

Value* findEntry(Value& table, const std::string& key) {
    for (auto& entry : table.entries) {
        if (entry.first == key) return &entry.second;
    }
    return nullptr;
}

class Parser {
public:
    Parser(const std::string& text, const std::string& file) : text_(text), file_(file) {}

    Value parse() {
        Value root;
        Value* current = &root;
        std::set<std::string> headers;
        while (true) {
            skipBlank();
            if (done()) return root;
            if (peek() == '[') {
                current = header(root, headers);
            } else {
                size_t line = line_;
                auto key = this->key();
                skipSpaces();
                expect('=');
                skipSpaces();
                Value parsed = value(0);
                parsed.line = line;
                if (findEntry(*current, key)) fail("key '" + key + "' is set twice");
                current->entries.emplace_back(key, std::move(parsed));
            }
            endOfLine();
        }
    }

private:
    const std::string& text_;
    const std::string& file_;
    size_t pos_ = 0;
    size_t line_ = 1;

    [[noreturn]] void fail(const std::string& message) const {
        throw Error(file_ + ":" + std::to_string(line_) + ": " + message);
    }

    bool done() const { return pos_ >= text_.size(); }
    char peek(size_t offset = 0) const { return pos_ + offset < text_.size() ? text_[pos_ + offset] : '\0'; }

    char take() {
        char c = peek();
        if (c == '\n') line_++;
        pos_++;
        return c;
    }

    void expect(char c) {
        if (peek() != c) fail(std::string("expected '") + c + "'");
        take();
    }

    void skipSpaces() {
        while (peek() == ' ' || peek() == '\t') take();
    }

    void skipComment() {
        if (peek() != '#') return;
        while (!done() && peek() != '\n') take();
    }

    void skipBlank() {
        while (true) {
            skipSpaces();
            skipComment();
            if (peek() != '\n' && peek() != '\r') return;
            take();
        }
    }

    void endOfLine() {
        skipSpaces();
        skipComment();
        if (peek() == '\r') take();
        if (!done() && peek() != '\n') fail("unexpected text at the end of the line");
    }

    static bool isBare(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; }

    std::string key() {
        if (peek() == '"') return basicString();
        if (peek() == '\'') return literalString();
        std::string out;
        while (isBare(peek())) out += take();
        if (out.empty()) fail("expected a key");
        skipSpaces();
        if (peek() == '.') fail("dotted keys are not supported, use a [table] header");
        return out;
    }

    Value* header(Value& root, std::set<std::string>& headers) {
        take();
        bool isArray = peek() == '[';
        if (isArray) take();
        std::vector<std::string> path;
        while (true) {
            skipSpaces();
            std::string part;
            if (peek() == '"') part = basicString();
            else if (peek() == '\'') part = literalString();
            else while (isBare(peek())) part += take();
            if (part.empty()) fail("expected a table name");
            path.push_back(part);
            skipSpaces();
            if (peek() != '.') break;
            take();
        }
        expect(']');
        if (isArray) expect(']');

        Value* table = &root;
        std::string joined;
        for (size_t i = 0; i < path.size(); i++) {
            joined += path[i] + '\x1f';
            bool last = i + 1 == path.size();
            Value* next = findEntry(*table, path[i]);
            if (!next) {
                Value created;
                created.kind = last && isArray ? Kind::Array : Kind::Table;
                created.line = line_;
                table->entries.emplace_back(path[i], std::move(created));
                next = &table->entries.back().second;
            }
            if (last && isArray) {
                if (next->kind != Kind::Array) fail("'" + path[i] + "' is not an array of tables");
                Value element;
                element.line = line_;
                next->items.push_back(std::move(element));
                return &next->items.back();
            }
            if (next->kind != Kind::Table) fail("'" + path[i] + "' is not a table");
            table = next;
        }
        if (!headers.insert(joined).second) fail("a table is defined twice");
        return table;
    }

    void appendCodePoint(std::string& out, unsigned long code) {
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    std::string basicString() {
        take();
        if (peek() == '"' && peek(1) == '"') fail("multi-line strings are not supported");
        std::string out;
        while (true) {
            if (done() || peek() == '\n') fail("unterminated string");
            char c = take();
            if (c == '"') return out;
            if (c != '\\') {
                out += c;
                continue;
            }
            char escape = take();
            if (escape == 'n') out += '\n';
            else if (escape == 't') out += '\t';
            else if (escape == 'r') out += '\r';
            else if (escape == '"' || escape == '\\') out += escape;
            else if (escape == 'u') {
                std::string digits;
                while (digits.size() < 4 && std::isxdigit(static_cast<unsigned char>(peek()))) digits += take();
                if (digits.size() != 4) fail("'\\u' needs four hexadecimal digits");
                unsigned long code = std::stoul(digits, nullptr, 16);
                if (code == 0 || (code >= 0xD800 && code <= 0xDFFF)) fail("invalid character code");
                appendCodePoint(out, code);
            } else {
                fail("unknown escape in a string");
            }
        }
    }

    std::string literalString() {
        take();
        if (peek() == '\'' && peek(1) == '\'') fail("multi-line strings are not supported");
        std::string out;
        while (true) {
            if (done() || peek() == '\n') fail("unterminated string");
            char c = take();
            if (c == '\'') return out;
            out += c;
        }
    }

    Value value(int depth) {
        if (depth > kMaxDepth) fail("values are nested too deeply");
        Value out;
        out.line = line_;
        if (peek() == '"') {
            out.kind = Kind::String;
            out.text = basicString();
        } else if (peek() == '\'') {
            out.kind = Kind::String;
            out.text = literalString();
        } else if (peek() == '[') {
            take();
            out.kind = Kind::Array;
            while (true) {
                skipBlank();
                if (peek() == ']') break;
                out.items.push_back(value(depth + 1));
                skipBlank();
                if (peek() != ',') break;
                take();
            }
            expect(']');
        } else if (peek() == '{') {
            take();
            out.kind = Kind::Table;
            skipSpaces();
            while (peek() != '}') {
                auto name = key();
                skipSpaces();
                expect('=');
                skipSpaces();
                if (out.find(name)) fail("key '" + name + "' is set twice");
                Value item = value(depth + 1);
                out.entries.emplace_back(name, std::move(item));
                skipSpaces();
                if (peek() != ',') break;
                take();
                skipSpaces();
                if (peek() == '}') fail("an inline table cannot end with ','");
            }
            if (peek() == '\n') fail("an inline table must be on one line");
            expect('}');
        } else {
            std::string word;
            while (!done() && (isBare(peek()) || peek() == '+' || peek() == '.' || peek() == ':')) word += take();
            if (word == "true" || word == "false") {
                out.kind = Kind::Boolean;
                out.boolean = word == "true";
            } else {
                out.kind = Kind::Integer;
                out.integer = integer(word);
            }
        }
        return out;
    }

    int64_t integer(const std::string& word) {
        std::string digits;
        size_t start = !word.empty() && (word[0] == '+' || word[0] == '-') ? 1 : 0;
        bool valid = word.size() > start;
        for (size_t i = start; i < word.size(); i++) {
            bool separator = word[i] == '_' && i > start && i + 1 < word.size() && word[i - 1] != '_';
            if (separator) continue;
            if (!std::isdigit(static_cast<unsigned char>(word[i]))) valid = false;
            digits += word[i];
        }
        if (!valid || digits.size() > 18 || (digits.size() > 1 && digits[0] == '0')) {
            fail("unsupported value '" + word + "', expected a string, integer, boolean, array, or inline table");
        }
        int64_t result = std::stoll(digits);
        return !word.empty() && word[0] == '-' ? -result : result;
    }
};

} // namespace

Value parse(const std::string& text, const std::string& file) { return Parser(text, file).parse(); }

} // namespace agn::pkg::toml
