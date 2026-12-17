// fwd_attach: the Linux build's source rewrite that attaches types to the global module where clang needs it
// (Docs/Context/Linux/FwdAttach.md). Plain C++, no engine code: it runs before the engine compiles.
//
//   fwd_attach scan    <Code dir> <names file> [extra names file]
//                                                    the names that must be attached to the global module (written only when changed)
//   fwd_attach rewrite <names file> <source> <copy>  the copy of one module unit that the Linux build compiles
//   fwd_attach check   <Code dir> [reference Code dir]
//                                                    compares the rewrite with the OC_FWD_ATTACH macros of a reference copy
//   fwd_attach dump    <file>                        the declarations the parser finds in one file

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace
{
// ---- Lexer ----

enum class Tok { Ident, Punct, String, Char, Number, Cond };

struct Token
{
    Tok kind;
    std::string_view text;
    size_t begin;
    size_t end;
    int line;
};

struct Include
{
    size_t pathBegin; // the quoted path, without the quotes
    size_t pathEnd;
};

struct Lexed
{
    std::vector<Token> tokens;
    std::vector<Include> includes;
};

bool isIdentStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool isIdentChar(char c) { return isIdentStart(c) || (c >= '0' && c <= '9'); }
bool isDigit(char c) { return c >= '0' && c <= '9'; }

std::string trim(std::string_view s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
        ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
        --b;
    return std::string(s.substr(a, b - a));
}

std::string removeSpaces(std::string_view s)
{
    std::string out;
    for (char c : s)
        if (c != ' ' && c != '\t' && c != '\r')
            out += c;
    return out;
}

// A conditional's value on Linux: 1 = true, 0 = false, -1 = unknown (both branches are read).
int linuxValue(const std::string& directive, const std::string& condition)
{
    const std::string c = removeSpaces(condition);
    static const std::set<std::string> no = { "_MSC_VER", "_WIN32", "_WIN64" };
    static const std::set<std::string> yes = { "__clang__", "__linux__", "__unix__" };
    const auto value = [&](const std::string& name) -> int { return no.count(name) ? 0 : yes.count(name) ? 1 : -1; };
    if (directive == "ifdef")
        return value(c);
    if (directive == "ifndef")
    {
        const int v = value(c);
        return v < 0 ? -1 : 1 - v;
    }
    std::string name = c;
    bool negate = false;
    if (!name.empty() && name[0] == '!')
    {
        negate = true;
        name = name.substr(1);
    }
    if (name.rfind("defined(", 0) == 0 && name.back() == ')')
        name = name.substr(8, name.size() - 9);
    else if (name.rfind("defined", 0) == 0)
        name = name.substr(7);
    const int v = value(name);
    return v < 0 ? -1 : negate ? 1 - v : v;
}

struct CondState
{
    bool parentActive;
    bool known;
    bool taken;
    bool active;
};

Lexed lex(const std::string& s)
{
    Lexed out;
    std::vector<CondState> conds;
    const auto active = [&] { return conds.empty() || conds.back().active; };
    size_t i = s.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0; // a UTF-8 BOM
    int line = 1;
    bool lineStart = true;
    const size_t n = s.size();
    while (i < n)
    {
        const char c = s[i];
        if (c == '\n')
        {
            ++line;
            ++i;
            lineStart = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v')
        {
            ++i;
            continue;
        }
        if (lineStart && c == '#')
        {
            // A directive, to the end of its line (with backslash continuations).
            const size_t start = i;
            size_t e = i;
            while (e < n && s[e] != '\n')
            {
                if (s[e] == '\\' && e + 1 < n && s[e + 1] == '\n')
                {
                    ++line;
                    e += 2;
                    continue;
                }
                ++e;
            }
            const std::string_view text(s.data() + start + 1, e - start - 1);
            size_t k = 0;
            while (k < text.size() && (text[k] == ' ' || text[k] == '\t'))
                ++k;
            size_t nameEnd = k;
            while (nameEnd < text.size() && isIdentChar(text[nameEnd]))
                ++nameEnd;
            const std::string name(text.substr(k, nameEnd - k));
            std::string rest = trim(text.substr(nameEnd));
            if (const size_t comment = rest.find("//"); comment != std::string::npos)
                rest = trim(rest.substr(0, comment));
            const int tokenLine = line;
            if (name == "if" || name == "ifdef" || name == "ifndef")
            {
                const bool parent = active();
                const int v = linuxValue(name, rest);
                conds.push_back({ parent, v >= 0, v == 1, parent && v != 0 });
            }
            else if (name == "elif" && !conds.empty())
            {
                CondState& st = conds.back();
                if (st.known && st.taken)
                    st.active = false;
                else
                {
                    const int v = linuxValue("if", rest);
                    st.known = st.known && v >= 0;
                    st.taken = st.taken || v == 1;
                    st.active = st.parentActive && v != 0;
                }
            }
            else if (name == "else" && !conds.empty())
            {
                CondState& st = conds.back();
                st.active = st.parentActive && (!st.known || !st.taken);
            }
            else if (name == "endif" && !conds.empty())
                conds.pop_back();
            else if (name == "include" && active())
            {
                const size_t q = text.find('"');
                if (q != std::string_view::npos)
                {
                    const size_t q2 = text.find('"', q + 1);
                    if (q2 != std::string_view::npos)
                        out.includes.push_back({ start + 1 + q + 1, start + 1 + q2 });
                }
            }
            if (name == "if" || name == "ifdef" || name == "ifndef" || name == "elif" || name == "else" || name == "endif")
                out.tokens.push_back({ Tok::Cond, std::string_view(s.data() + start, e - start), start, e, tokenLine });
            i = e;
            continue;
        }
        lineStart = false;
        if (!active())
        {
            // Skipped code: only its directives matter.
            while (i < n && s[i] != '\n')
                ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/')
        {
            while (i < n && s[i] != '\n')
                ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*')
        {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/'))
            {
                if (s[i] == '\n')
                    ++line;
                ++i;
            }
            i += 2;
            continue;
        }
        const size_t start = i;
        if (isIdentStart(c))
        {
            size_t e = i;
            while (e < n && isIdentChar(s[e]))
                ++e;
            const std::string_view word(s.data() + i, e - i);
            // A string or char literal with an encoding prefix, raw or not.
            const bool prefix = word == "R" || word == "u8R" || word == "uR" || word == "UR" || word == "LR" || word == "u8" || word == "u" ||
                                word == "U" || word == "L";
            if (prefix && e < n && (s[e] == '"' || (s[e] == '\'' && word.back() != 'R')))
            {
                if (word.back() == 'R' && s[e] == '"')
                {
                    const size_t open = s.find('(', e);
                    const std::string delim = ")" + s.substr(e + 1, open - e - 1) + "\"";
                    const size_t close = s.find(delim, open);
                    size_t endPos = close == std::string::npos ? n : close + delim.size();
                    for (size_t k = i; k < endPos; ++k)
                        if (s[k] == '\n')
                            ++line;
                    out.tokens.push_back({ Tok::String, std::string_view(s.data() + start, endPos - start), start, endPos, line });
                    i = endPos;
                    continue;
                }
                i = e; // the quote is lexed below, with the prefix as part of the token
            }
            else
            {
                out.tokens.push_back({ Tok::Ident, word, start, e, line });
                i = e;
                continue;
            }
        }
        const char q = s[i];
        if (q == '"' || q == '\'')
        {
            size_t e = i + 1;
            while (e < n && s[e] != q && s[e] != '\n')
                e += s[e] == '\\' ? 2 : 1;
            e = std::min(e + 1, n);
            out.tokens.push_back({ q == '"' ? Tok::String : Tok::Char, std::string_view(s.data() + start, e - start), start, e, line });
            i = e;
            continue;
        }
        if (isDigit(q) || (q == '.' && i + 1 < n && isDigit(s[i + 1])))
        {
            size_t e = i + 1;
            while (e < n)
            {
                const char d = s[e];
                if (isIdentChar(d) || d == '.' || (d == '\'' && e + 1 < n && isIdentChar(s[e + 1])))
                    ++e;
                else if ((d == '+' || d == '-') && (s[e - 1] == 'e' || s[e - 1] == 'E' || s[e - 1] == 'p' || s[e - 1] == 'P'))
                    ++e;
                else
                    break;
            }
            out.tokens.push_back({ Tok::Number, std::string_view(s.data() + start, e - start), start, e, line });
            i = e;
            continue;
        }
        if (q == ':' && i + 1 < n && s[i + 1] == ':')
        {
            out.tokens.push_back({ Tok::Punct, std::string_view(s.data() + i, 2), i, i + 2, line });
            i += 2;
            continue;
        }
        out.tokens.push_back({ Tok::Punct, std::string_view(s.data() + i, 1), i, i + 1, line });
        ++i;
    }
    return out;
}

// ---- Parser: the declarations at namespace scope ----

struct Decl
{
    enum Kind { Class, Other } kind;
    std::string name;       // Class: the qualified name; Other: the declarator, qualified as written ("Renderer::draw")
    std::vector<std::string> owners; // Other: the candidate qualified names of the class the declarator is a member of (empty: none)
    bool definition = false;
    bool specialization = false; // Class: an explicit or partial specialization (it defines the template; it is never rewritten)
    bool inExtern = false;   // already in the global module (an extern "C++" block or prefix)
    bool internal = false;   // in an unnamed namespace
    size_t firstTok = 0;     // the declaration's first token (with its template head; after `export`)
    size_t lastTok = 0;
    size_t insertTok = 0;    // Class: where `extern "C++" ` goes
    int line = 0;
    int scopeEpoch = 0;      // changes at every namespace / block open or close: a run of wrapped definitions never crosses one
    bool condBefore = false; // a conditional directive lies between the previous declaration and this one
};

struct Parsed
{
    std::string module; // the primary module name ("" = not a module unit)
    std::vector<Decl> decls;
};

struct Parser
{
    const std::vector<Token>& tk;
    size_t n;

    bool punct(size_t i, char c) const { return i < n && tk[i].kind == Tok::Punct && tk[i].text.size() == 1 && tk[i].text[0] == c; }
    bool scope(size_t i) const { return i < n && tk[i].kind == Tok::Punct && tk[i].text == "::"; }
    bool word(size_t i, std::string_view w) const { return i < n && tk[i].kind == Tok::Ident && tk[i].text == w; }
    bool ident(size_t i) const { return i < n && tk[i].kind == Tok::Ident; }

    // The index of the bracket that closes the one at i ( ( [ { ), counting all three; Cond tokens are skipped.
    size_t match(size_t i) const
    {
        int depth = 0;
        for (size_t k = i; k < n; ++k)
        {
            if (tk[k].kind != Tok::Punct)
                continue;
            const char c = tk[k].text[0];
            if (tk[k].text.size() != 1)
                continue;
            if (c == '(' || c == '[' || c == '{')
                ++depth;
            else if (c == ')' || c == ']' || c == '}')
            {
                if (--depth == 0)
                    return k;
            }
        }
        return n - 1;
    }

    // The `>` that closes the `<` at i (a template head or a template argument list).
    size_t matchAngle(size_t i) const
    {
        int depth = 0;
        for (size_t k = i; k < n; ++k)
        {
            if (punct(k, '(') || punct(k, '[') || punct(k, '{'))
            {
                k = match(k);
                continue;
            }
            if (punct(k, '<'))
                ++depth;
            else if (punct(k, '>'))
            {
                if (--depth == 0)
                    return k;
            }
            else if (punct(k, ';'))
                return k;
        }
        return n - 1;
    }

    // Back from the `>` at i to its `<`.
    size_t matchAngleBack(size_t i) const
    {
        int depth = 0;
        for (size_t k = i + 1; k-- > 0;)
        {
            if (punct(k, '>'))
                ++depth;
            else if (punct(k, '<'))
            {
                if (--depth == 0)
                    return k;
            }
        }
        return 0;
    }

    // The `;` that ends a simple declaration starting at i (brackets skipped).
    size_t toSemicolon(size_t i) const
    {
        for (size_t k = i; k < n; ++k)
        {
            if (punct(k, '(') || punct(k, '[') || punct(k, '{'))
                k = match(k);
            else if (punct(k, ';'))
                return k;
        }
        return n - 1;
    }

    size_t skipAttributes(size_t j) const
    {
        for (;;)
        {
            if (punct(j, '[') && punct(j + 1, '['))
                j = match(j) + 1;
            else if ((word(j, "alignas") || word(j, "__attribute__") || word(j, "__declspec")) && punct(j + 1, '('))
                j = match(j + 1) + 1;
            else
                return j;
        }
    }
};

struct Scope
{
    enum Kind { Namespace, ExternCxx, ExternC, Export } kind;
    std::vector<std::string> names; // Namespace: its name parts (empty: unnamed)
};

Parsed parse(const Lexed& lexed)
{
    const std::vector<Token>& tk = lexed.tokens;
    Parser p{ tk, tk.size() };
    Parsed out;
    std::vector<Scope> stack;
    int epoch = 0;
    bool condSeen = false;
    const size_t n = tk.size();

    const auto namespacePath = [&] {
        std::vector<std::string> path;
        for (const Scope& s : stack)
            if (s.kind == Scope::Namespace)
                path.insert(path.end(), s.names.begin(), s.names.end());
        return path;
    };
    const auto inExternCxx = [&] {
        for (const Scope& s : stack)
            if (s.kind == Scope::ExternCxx)
                return true;
        return false;
    };
    const auto inUnnamed = [&] {
        for (const Scope& s : stack)
            if (s.kind == Scope::Namespace && s.names.empty())
                return true;
        return false;
    };
    const auto join = [](const std::vector<std::string>& parts) {
        std::string s;
        for (const std::string& part : parts)
            s += (s.empty() ? "" : "::") + part;
        return s;
    };

    std::vector<std::string> usingNamespaces;
    // The candidate owners of a member defined as Q1::...::Qk::name: each leading part of the qualifiers, under each
    // enclosing namespace prefix and under each `using namespace` of the file.
    const auto ownersOf = [&](const std::vector<std::string>& qualifiers) {
        std::vector<std::string> owners;
        const std::vector<std::string> path = namespacePath();
        for (size_t len = 1; len <= qualifiers.size(); ++len)
        {
            const std::string head = join(std::vector<std::string>(qualifiers.begin(), qualifiers.begin() + len));
            for (size_t keep = path.size() + 1; keep-- > 0;)
            {
                const std::string prefix = join(std::vector<std::string>(path.begin(), path.begin() + keep));
                owners.push_back(prefix.empty() ? head : prefix + "::" + head);
            }
            for (const std::string& used : usingNamespaces)
                owners.push_back(used + "::" + head);
        }
        return owners;
    };

    size_t i = 0;
    while (i < n)
    {
        if (tk[i].kind == Tok::Cond)
        {
            condSeen = true;
            ++i;
            continue;
        }
        if (p.punct(i, ';'))
        {
            ++i;
            continue;
        }
        if (p.punct(i, '}'))
        {
            if (!stack.empty())
                stack.pop_back();
            ++epoch;
            ++i;
            continue;
        }
        bool exported = false;
        if (p.word(i, "export"))
        {
            exported = true;
            ++i;
            if (p.punct(i, '{'))
            {
                stack.push_back({ Scope::Export, {} });
                ++epoch;
                ++i;
                continue;
            }
        }
        const size_t afterExport = i;
        if (p.word(i, "module") || p.word(i, "import"))
        {
            if (p.word(i, "module") && out.module.empty() && p.ident(i + 1))
            {
                std::string name;
                size_t k = i + 1;
                while (k < n && !p.punct(k, ';') && !p.punct(k, ':'))
                    name += std::string(tk[k++].text);
                out.module = name;
            }
            i = p.toSemicolon(i) + 1;
            continue;
        }
        if (p.word(i, "inline") && p.word(i + 1, "namespace"))
            ++i;
        if (p.word(i, "namespace"))
        {
            std::vector<std::string> names;
            size_t k = i + 1;
            while (p.ident(k))
            {
                names.push_back(std::string(tk[k].text));
                ++k;
                if (p.scope(k))
                    ++k;
                else
                    break;
            }
            k = p.skipAttributes(k);
            if (p.punct(k, '{'))
            {
                stack.push_back({ Scope::Namespace, names });
                ++epoch;
                i = k + 1;
            }
            else
                i = p.toSemicolon(k) + 1; // an alias
            continue;
        }
        bool prefixedExtern = false;
        if (p.word(i, "extern") && i + 1 < n && tk[i + 1].kind == Tok::String)
        {
            const bool cxx = tk[i + 1].text == "\"C++\"";
            if (p.punct(i + 2, '{'))
            {
                stack.push_back({ cxx ? Scope::ExternCxx : Scope::ExternC, {} });
                ++epoch;
                i += 3;
                continue;
            }
            prefixedExtern = cxx;
            i += 2;
        }
        size_t templateStart = SIZE_MAX;
        while (p.word(i, "template"))
        {
            if (templateStart == SIZE_MAX)
                templateStart = i;
            if (p.punct(i + 1, '<'))
                i = p.matchAngle(i + 1) + 1;
            else
            {
                ++i; // an explicit instantiation
                break;
            }
        }
        if (p.word(i, "using") && p.word(i + 1, "namespace"))
        {
            // `using namespace X;`: X:: is one more prefix for the owner of a qualified definition (`Link::f` = X::Link::f).
            std::vector<std::string> names;
            for (size_t k = i + 2; k < n && !p.punct(k, ';'); ++k)
                if (p.ident(k))
                    names.push_back(std::string(tk[k].text));
            if (!names.empty())
                usingNamespaces.push_back(join(names));
        }
        if (p.word(i, "using") || p.word(i, "static_assert") || p.word(i, "typedef"))
        {
            i = p.toSemicolon(i) + 1;
            continue;
        }

        Decl d;
        d.firstTok = templateStart != SIZE_MAX ? templateStart : afterExport;
        d.line = tk[d.firstTok < n ? d.firstTok : n - 1].line;
        d.inExtern = prefixedExtern || inExternCxx();
        d.internal = inUnnamed();
        d.scopeEpoch = epoch;
        d.condBefore = condSeen;

        // A class, struct, union or enum declaration?
        if (p.word(i, "class") || p.word(i, "struct") || p.word(i, "union") || p.word(i, "enum"))
        {
            size_t j = i + 1;
            if (p.word(i, "enum") && (p.word(j, "class") || p.word(j, "struct")))
                ++j;
            j = p.skipAttributes(j);
            std::vector<std::string> nameParts;
            while (p.ident(j) && !p.word(j, "final"))
            {
                nameParts.push_back(std::string(tk[j].text));
                ++j;
                if (p.scope(j))
                    ++j;
                else
                    break;
            }
            const bool specialization = !nameParts.empty() && p.punct(j, '<');
            if (specialization)
                j = p.matchAngle(j) + 1;
            const bool forward = !nameParts.empty() && p.punct(j, ';');
            bool definition = !nameParts.empty() && (p.word(j, "final") || p.punct(j, ':') || p.punct(j, '{'));
            d.specialization = specialization;
            if (forward || definition)
            {
                size_t end = j;
                if (definition)
                {
                    size_t k = j;
                    while (k < n && !p.punct(k, '{') && !p.punct(k, ';'))
                    {
                        if (p.punct(k, '(') || p.punct(k, '['))
                            k = p.match(k);
                        ++k;
                    }
                    if (p.punct(k, ';'))
                    {
                        definition = false; // an opaque enum with a base: enum E : int;
                        end = k;
                    }
                    else
                    {
                        end = p.match(k);
                        if (!p.punct(end + 1, ';'))
                            end = p.toSemicolon(end + 1);
                        else
                            ++end;
                    }
                }
                std::vector<std::string> full = namespacePath();
                full.insert(full.end(), nameParts.begin(), nameParts.end());
                if (nameParts.size() > 1 && !specialization)
                {
                    // `struct Owner::Nested { ... };`: a member defined outside its class, attached as its owner is.
                    d.owners = ownersOf(std::vector<std::string>(nameParts.begin(), nameParts.end() - 1));
                    d.kind = Decl::Other;
                    d.name = join(nameParts);
                    d.definition = definition;
                    d.lastTok = end;
                    out.decls.push_back(d);
                    condSeen = false;
                    i = end + 1;
                    continue;
                }
                d.kind = Decl::Class;
                d.name = join(full);
                d.definition = definition;
                d.insertTok = exported ? afterExport : (templateStart != SIZE_MAX ? templateStart : i);
                if (prefixedExtern)
                    d.insertTok = SIZE_MAX;
                d.lastTok = end;
                out.decls.push_back(d);
                condSeen = false;
                i = end + 1;
                continue;
            }
        }

        // Anything else: a function, a variable, a specialization. Find its end and its declarator.
        size_t paramParen = SIZE_MAX;
        size_t end = SIZE_MAX;
        bool sawEquals = false;
        bool ctorInit = false;
        size_t stopTok = SIZE_MAX; // `=`, `{`, `;` or `[` that ends the declarator of a variable
        for (size_t k = i; k < n; ++k)
        {
            const Token& t = tk[k];
            if (t.kind == Tok::Cond)
                continue;
            if (p.word(k, "operator"))
            {
                // operator(), operator[], operator new[]: the brackets are part of the name
                if (p.punct(k + 1, '(') && p.punct(k + 2, ')'))
                    k += 2;
                else if (p.punct(k + 1, '[') && p.punct(k + 2, ']'))
                    k += 2;
                continue;
            }
            if (p.punct(k, '('))
            {
                const bool special = k > 0 && (p.word(k - 1, "decltype") || p.word(k - 1, "noexcept") || p.word(k - 1, "alignas") ||
                                               p.word(k - 1, "sizeof") || p.word(k - 1, "__attribute__") || p.word(k - 1, "__declspec") ||
                                               p.word(k - 1, "requires") || p.word(k - 1, "throw"));
                if (!special && paramParen == SIZE_MAX && !sawEquals)
                    paramParen = k;
                k = p.match(k);
                continue;
            }
            if (p.punct(k, '['))
            {
                if (paramParen == SIZE_MAX && stopTok == SIZE_MAX && !(p.punct(k + 1, '[')))
                    stopTok = k;
                k = p.match(k);
                continue;
            }
            if (p.punct(k, '='))
            {
                if (!sawEquals && paramParen == SIZE_MAX && stopTok == SIZE_MAX)
                    stopTok = k;
                sawEquals = true;
                continue;
            }
            if (p.punct(k, ':') && paramParen != SIZE_MAX && !sawEquals)
            {
                ctorInit = true;
                continue;
            }
            if (p.punct(k, ';'))
            {
                if (stopTok == SIZE_MAX)
                    stopTok = k;
                end = k;
                break;
            }
            if (p.punct(k, '{'))
            {
                const bool initializer = sawEquals || paramParen == SIZE_MAX ||
                                         (ctorInit && k > 0 && (tk[k - 1].kind == Tok::Ident || p.punct(k - 1, '>')));
                if (!initializer)
                {
                    end = p.match(k); // a function body
                    d.definition = true;
                    break;
                }
                if (stopTok == SIZE_MAX && paramParen == SIZE_MAX)
                    stopTok = k;
                k = p.match(k);
                continue;
            }
        }
        if (end == SIZE_MAX)
            end = n - 1;
        if (paramParen != SIZE_MAX && !d.definition && !sawEquals)
            d.definition = false;
        else if (paramParen == SIZE_MAX)
            d.definition = true; // a variable definition (or a declaration: it does not matter for the owner test)

        // The declarator-id: right before the parameter list (a function) or before the initializer (a variable).
        const size_t idEnd = paramParen != SIZE_MAX ? paramParen : stopTok;
        if (idEnd != SIZE_MAX && idEnd > i)
        {
            size_t idStart = SIZE_MAX;
            for (size_t k = idEnd; k-- > i && idEnd - k <= 6;)
                if (p.word(k, "operator"))
                {
                    idStart = k;
                    break;
                }
            if (idStart == SIZE_MAX && p.ident(idEnd - 1))
            {
                idStart = idEnd - 1;
                if (idStart > i && p.punct(idStart - 1, '~'))
                    --idStart;
            }
            if (idStart != SIZE_MAX)
            {
                std::vector<std::string> qualifiers;
                size_t q = idStart;
                while (q >= 2 && p.scope(q - 1))
                {
                    size_t prev = q - 2;
                    if (p.punct(prev, '>'))
                    {
                        const size_t open = p.matchAngleBack(prev);
                        if (open == 0)
                            break;
                        prev = open - 1;
                    }
                    if (!p.ident(prev))
                        break;
                    qualifiers.insert(qualifiers.begin(), std::string(tk[prev].text));
                    q = prev;
                }
                std::string id;
                for (size_t k = idStart; k < idEnd; ++k)
                    id += std::string(tk[k].text);
                d.name = join(qualifiers) + (qualifiers.empty() ? "" : "::") + id;
                if (!qualifiers.empty())
                    d.owners = ownersOf(qualifiers);
            }
        }
        d.kind = Decl::Other;
        d.lastTok = end;
        out.decls.push_back(d);
        condSeen = false;
        i = end + 1;
    }
    return out;
}

// ---- The names: what must be attached to the global module ----

struct NameInfo
{
    std::set<std::string> modules;
    bool defined = false;
    bool inExtern = false;
};

// A name is attached to the global module when any of its declarations is in an extern "C++" block or prefix (the
// *.fwd.ixx modules), when it is declared in two different modules (a forward declaration in one, the definition in
// another), or when no module unit defines it (a C library type that a module forward-declares).
std::set<std::string> globalNames(const std::map<std::string, NameInfo>& names)
{
    std::set<std::string> out;
    for (const auto& [name, info] : names)
        if (info.inExtern || info.modules.size() >= 2 || !info.defined)
            out.insert(name);
    return out;
}

void collect(const Parsed& parsed, std::map<std::string, NameInfo>& names)
{
    if (parsed.module.empty())
        return;
    std::string primary = parsed.module;
    if (const size_t colon = primary.find(':'); colon != std::string::npos)
        primary = primary.substr(0, colon);
    for (const Decl& d : parsed.decls)
    {
        if (d.kind != Decl::Class || d.internal)
            continue;
        NameInfo& info = names[d.name];
        info.defined = info.defined || d.definition;
        if (d.specialization)
            continue; // std::hash<X> in module M: a specialization of another module's template is no declaration of it
        info.modules.insert(primary);
        info.inExtern = info.inExtern || d.inExtern;
    }
}

// ---- The rewrite ----

struct Edit
{
    size_t offset;
    std::string text;
    size_t replaced = 0; // characters of the source that the text replaces (0: an insertion)
};

std::vector<Edit> attachEdits(const Lexed& lexed, const Parsed& parsed, const std::set<std::string>& global)
{
    std::vector<Edit> edits;
    const auto owned = [&](const Decl& d) {
        for (const std::string& owner : d.owners)
            if (global.count(owner))
                return true;
        return false;
    };
    const std::vector<Token>& tk = lexed.tokens;
    size_t runFirst = SIZE_MAX, runLast = SIZE_MAX;
    int runEpoch = 0;
    const auto closeRun = [&] {
        if (runFirst == SIZE_MAX)
            return;
        edits.push_back({ tk[runFirst].begin, "extern \"C++\" { " });
        edits.push_back({ tk[runLast].end, " }" });
        runFirst = runLast = SIZE_MAX;
    };
    for (const Decl& d : parsed.decls)
    {
        const bool member = d.kind == Decl::Other && !d.inExtern && !d.internal && owned(d);
        if (!member || d.condBefore || (runFirst != SIZE_MAX && d.scopeEpoch != runEpoch))
            closeRun();
        if (member)
        {
            if (runFirst == SIZE_MAX)
            {
                runFirst = d.firstTok;
                runEpoch = d.scopeEpoch;
            }
            runLast = d.lastTok;
        }
        if (d.kind == Decl::Class && !d.specialization && !d.inExtern && !d.internal && d.insertTok != SIZE_MAX && global.count(d.name))
            edits.push_back({ tk[d.insertTok].begin, "extern \"C++\" " });
    }
    closeRun();
    return edits;
}

std::string apply(const std::string& text, std::vector<Edit> edits)
{
    std::stable_sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return a.offset < b.offset; });
    std::string out;
    size_t at = 0;
    for (const Edit& e : edits)
    {
        out.append(text, at, e.offset - at);
        out += e.text;
        at = e.offset + e.replaced;
    }
    out.append(text, at, std::string::npos);
    return out;
}

// The copy's own edits: quoted includes relative to the source's folder become absolute, and a #line after the module
// line (`module;` or the module declaration: nothing may come before it) maps the copy back to the source.
std::vector<Edit> copyEdits(const std::string& text, const Lexed& lexed, const fs::path& source)
{
    std::vector<Edit> edits;
    const fs::path folder = source.parent_path();
    for (const Include& inc : lexed.includes)
    {
        const fs::path target = folder / text.substr(inc.pathBegin, inc.pathEnd - inc.pathBegin);
        if (fs::exists(target))
            edits.push_back({ inc.pathBegin, fs::absolute(target).lexically_normal().generic_string(), inc.pathEnd - inc.pathBegin });
    }
    const std::vector<Token>& tk = lexed.tokens;
    for (size_t k = 0; k < tk.size(); ++k)
    {
        if (tk[k].kind == Tok::Cond)
            continue;
        if (tk[k].kind == Tok::Ident && tk[k].text == "export")
            continue;
        if (tk[k].kind == Tok::Ident && tk[k].text == "module")
        {
            size_t semi = k;
            while (semi < tk.size() && !(tk[semi].kind == Tok::Punct && tk[semi].text == ";"))
                ++semi;
            size_t lineEnd = semi < tk.size() ? text.find('\n', tk[semi].end) : std::string::npos;
            if (lineEnd != std::string::npos)
            {
                const int nextLine = (int)std::count(text.begin(), text.begin() + (long)lineEnd + 1, '\n') + 1;
                edits.push_back({ lineEnd + 1, "#line " + std::to_string(nextLine) + " \"" + fs::absolute(source).lexically_normal().generic_string() + "\"\n" });
            }
        }
        break;
    }
    return edits;
}

std::string readFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool writeIfChanged(const fs::path& path, const std::string& text)
{
    if (fs::exists(path) && readFile(path) == text)
        return false;
    if (path.has_parent_path())
        fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << text;
    return true;
}

bool isModuleUnit(const Parsed& parsed) { return !parsed.module.empty(); }

std::vector<fs::path> sourceFiles(const fs::path& root)
{
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(root))
        if (entry.is_regular_file() && (entry.path().extension() == ".ixx" || entry.path().extension() == ".cpp"))
            files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    return files;
}

std::set<std::string> readNames(const fs::path& path)
{
    std::set<std::string> names;
    std::istringstream in(readFile(path));
    std::string line;
    while (std::getline(in, line))
    {
        if (const size_t comment = line.find('#'); comment != std::string::npos)
            line = line.substr(0, comment);
        line = trim(line);
        if (!line.empty())
            names.insert(line);
    }
    return names;
}

// The rules' names, plus the names that the extra file lists (Linux/FwdAttach/global-names.txt).
std::set<std::string> scanNames(const fs::path& root, const fs::path& extra, const std::map<fs::path, std::string>* texts = nullptr)
{
    std::map<std::string, NameInfo> names;
    for (const fs::path& file : sourceFiles(root))
    {
        const std::string text = texts ? texts->at(file) : readFile(file);
        collect(parse(lex(text)), names);
    }
    std::set<std::string> out = globalNames(names);
    if (!extra.empty() && fs::exists(extra))
        for (const std::string& name : readNames(extra))
            out.insert(name);
    return out;
}

std::string namesText(const std::set<std::string>& names)
{
    std::string out;
    for (const std::string& name : names)
        out += name + "\n";
    return out;
}

// Removes the OC_FWD_ATTACH macros (keeping every line) or expands them as the Linux build did.
std::string macros(const std::string& text, bool expand)
{
    std::string out;
    size_t at = 0;
    for (;;)
    {
        const size_t k = text.find("OC_FWD_ATTACH", at);
        if (k == std::string::npos)
            break;
        out.append(text, at, k - at);
        size_t e = k + 13;
        std::string with = expand ? "extern \"C++\"" : "";
        if (text.compare(e, 6, "_BEGIN") == 0)
        {
            e += 6;
            with = expand ? "extern \"C++\" {" : "";
        }
        else if (text.compare(e, 4, "_END") == 0)
        {
            e += 4;
            with = expand ? "}" : "";
        }
        out += with;
        at = e;
    }
    out.append(text, at, std::string::npos);
    return out;
}

// Compares the rewrite of the sources in `root` with `reference` (a copy of Code with the OC_FWD_ATTACH macros, expanded
// as the Linux build did); without a reference, with the macros in `root` itself. Declarations are matched by name and
// by their order among the declarations of that name.
int check(const fs::path& root, const fs::path& reference)
{
    std::map<fs::path, std::string> stripped, expanded;
    for (const fs::path& file : sourceFiles(root))
    {
        const std::string text = readFile(file);
        stripped[file] = macros(text, false);
        const fs::path ref = reference.empty() ? file : reference / fs::relative(file, root);
        if (fs::exists(ref))
            expanded[file] = macros(readFile(ref), true);
    }
    const std::set<std::string> global = scanNames(root, root.parent_path() / "Linux" / "FwdAttach" / "global-names.txt", &stripped);
    std::cout << "Global names (" << global.size() << "):";
    for (const std::string& name : global)
        std::cout << " " << name;
    std::cout << "\n\n";

    int differences = 0;
    for (const auto& [file, text] : stripped)
    {
        const Lexed lexed = lex(text);
        const Parsed parsed = parse(lexed);
        if (!isModuleUnit(parsed) || !expanded.count(file))
            continue;
        const std::string rewritten = apply(text, attachEdits(lexed, parsed, global));
        const Parsed mine = parse(lex(rewritten));
        const Parsed theirs = parse(lex(expanded.at(file)));
        struct Seen
        {
            int line;
            bool inExtern;
        };
        std::map<std::pair<std::string, int>, Seen> a, b;
        const auto index = [](const Parsed& parsedFile, std::map<std::pair<std::string, int>, Seen>& out) {
            std::map<std::string, int> count;
            for (const Decl& d : parsedFile.decls)
                if (!d.name.empty())
                    out[{ d.name, count[d.name]++ }] = { d.line, d.inExtern };
        };
        index(theirs, a);
        index(mine, b);
        // Consistency: a member definition left in the module whose class name is the last part of a global name (an owner
        // the rules could not resolve - a using-declaration, an alias) is reported as a suspect.
        for (const Decl& d : mine.decls)
        {
            if (d.kind != Decl::Other || d.inExtern || d.internal || d.owners.empty())
                continue;
            const size_t last = d.name.rfind("::");
            const size_t before = last == std::string::npos ? std::string::npos : d.name.rfind("::", last - 1);
            const std::string owner = d.name.substr(before == std::string::npos ? 0 : before + 2, last - (before == std::string::npos ? 0 : before + 2));
            for (const std::string& g : global)
                if (g == owner || (g.size() >= owner.size() + 2 && g.compare(g.size() - owner.size() - 2, std::string::npos, "::" + owner) == 0))
                {
                    std::cout << file.generic_string() << ":" << d.line << ": " << d.name << " - suspect: in the module, but " << g << " is global\n";
                    ++differences;
                    break;
                }
        }
        for (const auto& [key, seen] : a)
        {
            const auto it = b.find(key);
            if (it == b.end())
            {
                std::cout << file.generic_string() << ":" << seen.line << ": " << key.first << " - only in the macro version\n";
                ++differences;
            }
            else if (it->second.inExtern != seen.inExtern)
            {
                std::cout << file.generic_string() << ":" << it->second.line << ": " << key.first << " - macros: "
                          << (seen.inExtern ? "global" : "module") << ", rewrite: " << (it->second.inExtern ? "global" : "module") << "\n";
                ++differences;
            }
        }
        for (const auto& [key, seen] : b)
            if (!a.count(key))
            {
                std::cout << file.generic_string() << ":" << seen.line << ": " << key.first << " - only in the rewrite\n";
                ++differences;
            }
    }
    std::cout << differences << " differences\n";
    return differences == 0 ? 0 : 1;
}
} // namespace

int main(int argc, char* argv[])
{
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "scan" && (argc == 4 || argc == 5))
    {
        writeIfChanged(argv[3], namesText(scanNames(argv[2], argc == 5 ? fs::path(argv[4]) : fs::path())));
        return 0;
    }
    if (mode == "rewrite" && argc == 5)
    {
        const std::set<std::string> global = readNames(argv[2]);
        const fs::path source = argv[3];
        const std::string text = readFile(source);
        const Lexed lexed = lex(text);
        const Parsed parsed = parse(lexed);
        std::vector<Edit> edits = attachEdits(lexed, parsed, global);
        const std::vector<Edit> copy = copyEdits(text, lexed, source);
        edits.insert(edits.end(), copy.begin(), copy.end());
        // Always written: the copy is the build step's output, so it must be newer than its inputs afterwards.
        const fs::path out = argv[4];
        if (out.has_parent_path())
            fs::create_directories(out.parent_path());
        std::ofstream(out, std::ios::binary) << apply(text, edits);
        return 0;
    }
    if (mode == "check" && (argc == 3 || argc == 4))
        return check(argv[2], argc == 4 ? fs::path(argv[3]) : fs::path());
    if (mode == "dump" && argc == 3) // the declarations the parser finds in one file
    {
        const Parsed parsed = parse(lex(macros(readFile(argv[2]), false)));
        std::cout << "module " << parsed.module << "\n";
        for (const Decl& d : parsed.decls)
            std::cout << d.line << (d.kind == Decl::Class ? " class " : " other ") << d.name << (d.definition ? " def" : "")
                      << (d.inExtern ? " extern" : "") << (d.internal ? " internal" : "") << "\n";
        return 0;
    }
    std::cerr << "usage: fwd_attach scan <Code dir> <names file> [extra names file] | rewrite <names file> <source> <copy>"
                 " | check <Code dir> [reference Code dir] | dump <file>\n";
    return 2;
}
