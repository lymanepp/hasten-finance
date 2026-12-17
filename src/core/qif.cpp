// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/qif.h"

#include "core/money.h"

#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace core::qif {
namespace {

using namespace std::chrono;

// Windows-1252 differs from Latin-1 only in 0x80 to 0x9F.
constexpr char32_t kWindows1252[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

void appendUtf8(std::string& out, char32_t c)
{
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

std::string_view trim(std::string_view text)
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        text.remove_suffix(1);
    return text;
}

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// Reads up to `maxDigits` digits as a number; false if there are none or
// anything else is in the text.
bool readNumber(std::string_view text, std::int64_t& value, std::size_t maxDigits = 12)
{
    if (text.empty() || text.size() > maxDigits)
        return false;
    value = 0;
    for (char c : text) {
        if (!isDigit(c))
            return false;
        value = value * 10 + (c - '0');
    }
    return true;
}

enum class Section { None, Account, Category, Tag, Security, Prices, Memorized, Register, Unknown };

struct Field {
    int line;
    std::string text;
};

class Parser {
public:
    File run(std::string_view bytes);

private:
    void header(std::string_view text, int line);
    void record(std::vector<Field>& fields);
    void problem(int line, std::string kind, std::string detail = {})
    {
        file_.problems.push_back({line, std::move(kind), std::move(detail)});
    }
    void unknownField(char code, int line);

    void account(const std::vector<Field>& fields, const Source& source);
    void category(const std::vector<Field>& fields, const Source& source);
    void tag(const std::vector<Field>& fields, const Source& source);
    void security(const std::vector<Field>& fields, const Source& source);
    void prices(const std::vector<Field>& fields, const Source& source);
    Transaction transaction(const std::vector<Field>& fields, const Source& source, bool investment,
                            char* memorizedKind = nullptr);

    File file_;
    Section section_ = Section::None;
    std::string sectionName_;
    std::string currentAccount_;
    std::map<std::string, std::size_t> accountIndex_;
    std::set<std::pair<std::string, char>> reportedFields_;
};

File Parser::run(std::string_view bytes)
{
    std::string text;
    if (bytes.starts_with("\xEF\xBB\xBF"))
        text = std::string(bytes.substr(3));
    else
        text = fromWindows1252(bytes);

    std::vector<Field> fields;
    int lineNumber = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos)
            end = text.size();
        std::string_view line(text.data() + start, end - start);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        ++lineNumber;
        start = end + 1;

        if (line.starts_with('!')) {
            if (!fields.empty()) {
                problem(fields.front().line, "Record not ended with ^");
                record(fields);
            }
            header(line, lineNumber);
        } else if (line == "^") {
            record(fields);
        } else if (!trim(line).empty()) {
            fields.push_back({lineNumber, std::string(line)});
        }
        if (end == text.size())
            break;
    }
    if (!fields.empty())
        record(fields);
    return std::move(file_);
}

void Parser::header(std::string_view text, int line)
{
    const std::string_view name = trim(text.substr(1));
    // Quicken brackets its account list with these, but also repeats
    // Option:AutoSwitch before the registers without clearing it, so they
    // can't be relied on; see Parser::account.
    if (name == "Option:AutoSwitch" || name == "Clear:AutoSwitch")
        return;
    if (name == "Account") {
        section_ = Section::Account;
        return;
    }
    if (!name.starts_with("Type:")) {
        section_ = Section::Unknown;
        problem(line, "Unknown section", std::string(name));
        return;
    }
    const std::string_view type = trim(name.substr(5));
    sectionName_ = std::string(type);
    if (type == "Cat")
        section_ = Section::Category;
    else if (type == "Tag" || type == "Class")
        section_ = Section::Tag;
    else if (type == "Security")
        section_ = Section::Security;
    else if (type == "Prices")
        section_ = Section::Prices;
    else if (type == "Memorized")
        section_ = Section::Memorized;
    else if (type == "Bank" || type == "Cash" || type == "CCard" || type == "Invst" || type == "Oth A"
             || type == "Oth L")
        section_ = Section::Register;
    else {
        section_ = Section::Unknown;
        problem(line, "Unknown section", std::string(name));
    }
}

void Parser::unknownField(char code, int line)
{
    if (reportedFields_.insert({sectionName_, code}).second)
        problem(line, "Unknown field (reported once per section)", std::string(1, code) + " in " + sectionName_);
}

void Parser::record(std::vector<Field>& fields)
{
    if (fields.empty())
        return;
    Source source{fields.front().line, {}};
    for (const Field& field : fields) {
        if (!source.text.empty())
            source.text += '\n';
        source.text += field.text;
    }

    switch (section_) {
    case Section::Account: account(fields, source); break;
    case Section::Category: category(fields, source); break;
    case Section::Tag: tag(fields, source); break;
    case Section::Security: security(fields, source); break;
    case Section::Prices: prices(fields, source); break;
    case Section::Memorized: {
        Memorized memorized;
        memorized.transaction = transaction(fields, source, false, &memorized.kind);
        file_.memorized.push_back(std::move(memorized));
        break;
    }
    case Section::Register: {
        if (currentAccount_.empty())
            problem(source.line, "Transaction before any account");
        Transaction txn = transaction(fields, source, sectionName_ == "Invst");
        txn.account = currentAccount_;
        txn.accountType = sectionName_;
        file_.transactions.push_back(std::move(txn));
        break;
    }
    case Section::None:
    case Section::Unknown:
        problem(source.line, "Record outside a known section");
        break;
    }
    fields.clear();
}

void Parser::account(const std::vector<Field>& fields, const Source& source)
{
    Account account;
    account.source = source;
    for (const Field& field : fields) {
        const std::string value = field.text.substr(1);
        switch (field.text[0]) {
        case 'N': account.name = value; break;
        case 'T': account.type = std::string(trim(value)); break;
        case 'D': account.description = value; break;
        case 'L': account.creditLimitCents = parseCents(value); break;
        case '/':
        case '$': break; // Balance as of a date; the transactions are the truth.
        default: unknownField(field.text[0], field.line);
        }
    }
    if (account.name.empty()) {
        problem(source.line, "Account without a name");
        return;
    }
    // Each account record names the account whose transactions follow. In
    // the account list the next record replaces it before any transactions.
    currentAccount_ = account.name;
    const auto found = accountIndex_.find(account.name);
    if (found == accountIndex_.end()) {
        accountIndex_.emplace(account.name, file_.accounts.size());
        file_.accounts.push_back(std::move(account));
        return;
    }
    Account& existing = file_.accounts[found->second];
    const auto investment = [](const std::string& type) {
        return type == "Invst" || type == "Port" || type == "401(k)/403(b)";
    };
    if (existing.type.empty() || (existing.type == "Invst" && investment(account.type)))
        existing.type = account.type;
    if (existing.description.empty())
        existing.description = account.description;
    if (!existing.creditLimitCents)
        existing.creditLimitCents = account.creditLimitCents;
    if (!account.type.empty() && account.type != existing.type
        && !(investment(account.type) && investment(existing.type)))
        problem(source.line, "Account appears with two types", account.name);
}

void Parser::category(const std::vector<Field>& fields, const Source& source)
{
    Category category;
    category.source = source;
    for (const Field& field : fields) {
        const std::string value = field.text.substr(1);
        switch (field.text[0]) {
        case 'N': category.name = value; break;
        case 'D': category.description = value; break;
        case 'T': category.taxRelated = true; break;
        case 'I': category.income = true; break;
        case 'E': category.income = false; break;
        case 'R': category.taxLine = value; break;
        case 'B': break; // Budget amounts are out of scope.
        default: unknownField(field.text[0], field.line);
        }
    }
    if (category.name.empty())
        problem(source.line, "Category without a name");
    else
        file_.categories.push_back(std::move(category));
}

void Parser::tag(const std::vector<Field>& fields, const Source& source)
{
    Tag tag;
    tag.source = source;
    for (const Field& field : fields) {
        switch (field.text[0]) {
        case 'N': tag.name = field.text.substr(1); break;
        case 'D': tag.description = field.text.substr(1); break;
        default: unknownField(field.text[0], field.line);
        }
    }
    if (tag.name.empty())
        problem(source.line, "Tag without a name");
    else
        file_.tags.push_back(std::move(tag));
}

void Parser::security(const std::vector<Field>& fields, const Source& source)
{
    Security security;
    security.source = source;
    for (const Field& field : fields) {
        const std::string value = field.text.substr(1);
        switch (field.text[0]) {
        case 'N': security.name = value; break;
        case 'S': security.symbol = std::string(trim(value)); break;
        case 'T': security.type = value; break;
        case 'G': security.goal = value; break;
        default: unknownField(field.text[0], field.line);
        }
    }
    if (security.name.empty())
        problem(source.line, "Security without a name");
    else
        file_.securities.push_back(std::move(security));
}

// Each line is "SYMBOL",price,"date". The price may be blank.
void Parser::prices(const std::vector<Field>& fields, const Source& source)
{
    for (const Field& field : fields) {
        std::vector<std::string> parts(1);
        bool quoted = false;
        for (char c : field.text) {
            if (c == '"')
                quoted = !quoted;
            else if (c == ',' && !quoted)
                parts.emplace_back();
            else
                parts.back() += c;
        }
        const auto date = parts.size() == 3 ? parseDate(parts[2]) : std::nullopt;
        if (!date || trim(parts[0]).empty()) {
            problem(field.line, "Unreadable price", field.text);
            continue;
        }
        Price price;
        price.symbol = std::string(trim(parts[0]));
        price.date = *date;
        price.source = {field.line, field.text};
        if (!trim(parts[1]).empty()) {
            price.price = parseMillionths(parts[1], &price.exact);
            if (!price.price) {
                problem(field.line, "Unreadable price", field.text);
                continue;
            }
        }
        file_.prices.push_back(std::move(price));
    }
    (void)source;
}

Transaction Parser::transaction(const std::vector<Field>& fields, const Source& source, bool investment,
                                char* memorizedKind)
{
    Transaction txn;
    txn.source = source;
    bool haveDate = false;
    for (const Field& field : fields) {
        const char code = field.text[0];
        const std::string value = field.text.substr(1);
        const auto bad = [&](const char* what) { problem(field.line, std::string("Unreadable ") + what, value); };
        switch (code) {
        case 'D':
            if (const auto date = parseDate(value)) {
                txn.date = *date;
                haveDate = true;
            } else {
                bad("date");
            }
            break;
        case 'T':
        case 'U': {
            const auto cents = parseCents(value);
            if (!cents)
                bad("amount");
            else if (code == 'T' || !txn.cents)
                txn.cents = cents;
            break;
        }
        case 'C': txn.cleared = value.empty() ? ' ' : value[0]; break;
        case 'N':
            if (investment)
                txn.action = std::string(trim(value));
            else
                txn.number = value;
            break;
        case 'P': txn.payee = value; break;
        case 'M': txn.memo = value; break;
        case 'A': txn.address.push_back(value); break;
        case 'L': txn.target = parseTarget(value); break;
        case 'S': txn.splits.push_back({parseTarget(value), {}, std::nullopt}); break;
        case 'E':
            if (txn.splits.empty())
                txn.splits.emplace_back();
            txn.splits.back().memo = value;
            break;
        case '$': {
            const auto cents = parseCents(value);
            if (!cents)
                bad("amount");
            else if (investment)
                txn.transferCents = cents;
            else {
                if (txn.splits.empty() || txn.splits.back().cents)
                    txn.splits.emplace_back();
                txn.splits.back().cents = cents;
            }
            break;
        }
        case '%': break; // A split's percentage; its amount is what counts.
        case 'Y': txn.security = value; break;
        case 'I':
            txn.price = parseMillionths(value);
            if (!txn.price)
                bad("price");
            break;
        case 'Q':
            txn.quantity = parseMillionths(value);
            if (!txn.quantity)
                bad("quantity");
            break;
        case 'O':
            txn.commissionCents = parseCents(value);
            if (!txn.commissionCents)
                bad("commission");
            break;
        case 'K':
            if (memorizedKind) {
                *memorizedKind = value.empty() ? ' ' : value[0];
                investment = *memorizedKind == 'I';
                break;
            }
            [[fallthrough]];
        default: unknownField(code, field.line);
        }
    }
    if (!haveDate && !memorizedKind)
        problem(source.line, "Transaction without a date");
    return txn;
}

} // namespace

std::string fromWindows1252(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x80)
            out += c;
        else if (byte < 0xA0)
            appendUtf8(out, kWindows1252[byte - 0x80]);
        else
            appendUtf8(out, byte);
    }
    return out;
}

std::optional<Date> parseDate(std::string_view text)
{
    std::string compact;
    for (char c : text) {
        if (c != ' ')
            compact += c;
    }
    const auto first = compact.find('/');
    const auto second = compact.find_first_of("/'", first == std::string::npos ? 0 : first + 1);
    if (first == std::string::npos || second == std::string::npos)
        return std::nullopt;
    std::int64_t m = 0, d = 0, y = 0;
    const std::string yearText = compact.substr(second + 1);
    if (!readNumber(std::string_view(compact).substr(0, first), m, 2)
        || !readNumber(std::string_view(compact).substr(first + 1, second - first - 1), d, 2)
        || !readNumber(yearText, y, 4) || yearText.size() == 3)
        return std::nullopt;
    if (yearText.size() <= 2)
        y += compact[second] == '\'' ? 2000 : 1900;
    const Date date = year{static_cast<int>(y)} / month{static_cast<unsigned>(m)} / day{static_cast<unsigned>(d)};
    return date.ok() ? std::optional(date) : std::nullopt;
}

std::optional<std::int64_t> parseCents(std::string_view text)
{
    // Past $10 trillion an amount is damage, not money. The limit also keeps
    // every sum, difference and negation in the importer far from overflow.
    constexpr std::int64_t kLimit = 1'000'000'000'000'000;
    const auto money = Money::parse(trim(text));
    if (!money || money->cents() > kLimit || money->cents() < -kLimit)
        return std::nullopt;
    return money->cents();
}

std::optional<std::int64_t> parseMillionths(std::string_view text, bool* exact)
{
    constexpr std::int64_t kScale = 1'000'000;
    if (exact)
        *exact = true;
    text = trim(text);
    bool negative = false;
    if (!text.empty() && (text.front() == '-' || text.front() == '+')) {
        negative = text.front() == '-';
        text.remove_prefix(1);
    }
    std::string digits;
    for (char c : text) {
        if (c != ',')
            digits += c;
    }

    std::int64_t value = 0;
    if (const auto slash = digits.find('/'); slash != std::string::npos) {
        // "20 1/4" or "5/64".
        const auto space = digits.find(' ');
        std::int64_t whole = 0, numerator = 0, denominator = 0;
        const std::string_view all(digits);
        if (space != std::string::npos && !readNumber(all.substr(0, space), whole))
            return std::nullopt;
        const std::size_t from = space == std::string::npos ? 0 : space + 1;
        if (!readNumber(all.substr(from, slash - from), numerator, 6)
            || !readNumber(all.substr(slash + 1), denominator, 6) || denominator == 0)
            return std::nullopt;
        const std::int64_t scaled = numerator * kScale;
        value = whole * kScale + (scaled + denominator / 2) / denominator;
        if (exact)
            *exact = scaled % denominator == 0;
    } else {
        const auto point = digits.find('.');
        std::int64_t whole = 0;
        const std::string_view all(digits);
        const std::string_view wholeText = all.substr(0, point);
        if (!wholeText.empty() && !readNumber(wholeText, whole))
            return std::nullopt;
        std::string_view fraction = point == std::string::npos ? std::string_view() : all.substr(point + 1);
        if (wholeText.empty() && fraction.empty())
            return std::nullopt;
        std::int64_t part = 0;
        int places = 0;
        for (char c : fraction) {
            if (!isDigit(c))
                return std::nullopt;
            if (places < 6) {
                part = part * 10 + (c - '0');
                ++places;
            } else if (places == 6) {
                if (c >= '5')
                    ++part; // Round the seventh place.
                if (exact)
                    *exact = false;
                ++places;
            } else if (exact) {
                *exact = false;
            }
        }
        for (int i = std::min(places, 6); i < 6; ++i)
            part *= 10;
        value = whole * kScale + part;
    }
    return negative ? -value : value;
}

Target parseTarget(std::string_view text)
{
    Target target;
    text = trim(text);
    if (text == "--Split--")
        return target;
    if (text.starts_with('[')) {
        const auto close = text.find(']');
        if (close != std::string_view::npos) {
            target.transferAccount = std::string(text.substr(1, close - 1));
            const std::string_view rest = text.substr(close + 1);
            if (rest.starts_with('/'))
                target.tag = std::string(rest.substr(1));
            return target;
        }
    }
    const auto slash = text.find('/');
    target.category = std::string(text.substr(0, slash));
    if (slash != std::string_view::npos)
        target.tag = std::string(text.substr(slash + 1));
    return target;
}

File parse(std::string_view bytes) { return Parser().run(bytes); }

File parseFile(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("Can't read " + path);
    std::stringstream buffer;
    buffer << in.rdbuf();
    return parse(buffer.str());
}

} // namespace core::qif
