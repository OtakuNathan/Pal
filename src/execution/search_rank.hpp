#pragma once
#include "discovery_catalog.hpp"
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <string_view>
#include <utility>

namespace pal::native_v1::execution::search {
using Words = std::vector<std::string>;
inline void normalize(Words& words) {
    std::sort(words.begin(), words.end());
    words.erase(std::unique(words.begin(), words.end()), words.end());
}
inline bool has(Words const& words, std::string const& word) {
    return std::binary_search(words.begin(), words.end(), word);
}
inline Words join(Words const& a, Words const& b) {
    Words result;
    result.reserve(a.size() + b.size());
    std::set_union(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(result));
    return result;
}
inline Words intersect(Words const& a, Words const& b) {
    Words result;
    result.reserve(std::min(a.size(), b.size()));
    std::set_intersection(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(result));
    return result;
}
inline Words minus(Words const& a, Words const& b) {
    Words result;
    result.reserve(a.size());
    std::set_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(result));
    return result;
}
inline bool overlaps(Words const& a, Words const& b) {
    auto i = a.begin(), j = b.begin();
    while (i != a.end() && j != b.end()) {
        if (*i == *j)
            return true;
        if (*i < *j)
            ++i;
        else
            ++j;
    }
    return false;
}
inline std::string noun(std::string const& word) {
    if (!std::all_of(word.begin(), word.end(), [](unsigned char c) { return c < 128; }))
        return word;
    if (word.size() > 4 && word.ends_with("ies"))
        return word.substr(0, word.size() - 3) + "y";
    if (word.size() > 3 && word.ends_with("s") && !word.ends_with("ss") && !word.ends_with("us") &&
        !word.ends_with("is"))
        return word.substr(0, word.size() - 1);
    return word;
}
inline Words nouns(Words const& words) {
    Words result;
    result.reserve(words.size());
    for (auto const& word : words)
        result.push_back(noun(word));
    normalize(result);
    return result;
}
// The Portal Unicode converter supplies UTF-8. Compare code points rather than
// bytes, so spelling recovery has the same boundary as Python's Unicode strings.
inline std::vector<std::string_view> codepoints(std::string_view word) {
    std::vector<std::string_view> result;
    result.reserve(word.size());
    for (std::size_t i = 0; i < word.size();) {
        auto begin = i++;
        while (i < word.size() && (static_cast<unsigned char>(word[i]) & 0xc0) == 0x80)
            ++i;
        result.push_back(word.substr(begin, i - begin));
    }
    return result;
}
inline bool one_edit(std::string const& left, std::string const& right) {
    auto a = codepoints(left), b = codepoints(right);
    if (a.size() > b.size())
        a.swap(b);
    if (a.size() < 4 || b.size() - a.size() > 1)
        return false;
    if (a.size() == b.size()) {
        std::size_t first = 0, second = 0, n = 0;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (a[i] != b[i]) {
                if (n == 0)
                    first = i;
                else if (n == 1)
                    second = i;
                else
                    return false;
                ++n;
            }
        return n == 1 ||
               (n == 2 && second == first + 1 && a[first] == b[second] && a[second] == b[first]);
    }
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (a[i] == b[j]) {
            ++i;
            ++j;
        } else {
            if (j != i)
                return false;
            ++j;
        }
    }
    return true;
}
struct Policy {
    Words stop, actions, modifiers, inspection_actions, inspection_context, domains, negations;
    std::vector<Words> fuzzy_groups;
};
struct Rule {
    Words requires_any, terms, domain_terms;
};
struct Intent {
    Words words, leading;
};
struct Record {
    std::string alias, lower_alias, domain;
    Words alias_words, alias_action, objects, vocabulary, scope, purpose, primary, domain_base,
        intent_doc;
    std::vector<Rule> rules;
    std::vector<Intent> intents;
};
struct Manifest {
    std::uint64_t generation;
    Policy policy;
    std::vector<Record> records;
};
struct Query {
    std::string raw, lower, domain;
    Words domain_words, terms, selected;
};
struct Ranked {
    std::string alias;
    std::uint64_t score = 0;
    unsigned tier = 0;
    Words matched, unmatched;
    bool show_evidence = false;
    std::vector<std::string> sources;
};
struct Plan {
    CatalogCode code = CatalogCode::ok;
    std::vector<Ranked> rows;
    Words query_matches;
    std::vector<Ranked> suggestions;
};
struct Evidence {
    double score = 0;
    Words matched;
};
struct Stats {
    std::size_t count = 0, total = 0;
    std::map<std::string, std::size_t, std::less<>> frequency;
    void add(Words const& words) {
        ++count;
        total += words.size();
        for (auto const& word : words)
            ++frequency[word];
    }
    Evidence evaluate(Words const& doc, Words const& query) const {
        Evidence result;
        result.matched = intersect(doc, query);
        double average =
            count && total ? static_cast<double>(total) / static_cast<double>(count) : 1.;
        for (auto const& word : result.matched) {
            auto it = frequency.find(word);
            if (it == frequency.end())
                continue; // evaluated documents belong to this corpus
            double f = static_cast<double>(it->second);
            result.score += std::log(1 + (static_cast<double>(count) - f + .5) / (f + .5)) * 2.2 /
                            (1 + 1.2 * (.25 + .75 * static_cast<double>(doc.size()) / average));
        }
        return result;
    }
};
class Index {
    std::uint64_t generation_;
    Policy policy_;
    std::vector<Record> records_;
    Words known_;
    Stats purpose_all_;
    std::map<std::string, Stats, std::less<>> purpose_domains_;
    CatalogCode code_ = CatalogCode::invalid_manifest;
    using Records = std::vector<Record const*>;
    static bool by_score(Ranked const& a, Ranked const& b) {
        return a.score != b.score ? a.score > b.score : a.alias < b.alias;
    }
    static void prepared(Record& r) {
        for (auto* words : {&r.alias_words, &r.alias_action, &r.objects, &r.vocabulary, &r.scope,
                            &r.purpose, &r.primary, &r.domain_base, &r.intent_doc})
            normalize(*words);
        for (auto& rule : r.rules) {
            normalize(rule.requires_any);
            normalize(rule.terms);
            normalize(rule.domain_terms);
        }
        for (auto& intent : r.intents) {
            normalize(intent.words);
            normalize(intent.leading);
        }
    }
    Record const* lookup(std::string const& alias) const {
        auto it =
            std::lower_bound(records_.begin(), records_.end(), alias,
                             [](Record const& r, std::string const& key) { return r.alias < key; });
        return it == records_.end() || it->alias != alias ? nullptr : &*it;
    }
    bool prepare_query(Query& q, Records& visible) const {
        normalize(q.terms);
        normalize(q.domain_words);
        // Bound the integer tier score, whose largest term is cubic in the
        // number of query words. The ordinary request domain is far smaller.
        if (q.terms.size() > 1'000'000 || !std::is_sorted(q.selected.begin(), q.selected.end()) ||
            std::adjacent_find(q.selected.begin(), q.selected.end()) != q.selected.end())
            return false;
        visible.reserve(q.selected.size());
        for (auto const& alias : q.selected) {
            auto* r = lookup(alias);
            if (!r || (!q.domain.empty() && r->domain != q.domain))
                return false;
            visible.push_back(r);
        }
        return true;
    }
    Words vocabulary(Record const& r, Words const& terms) const {
        auto words = r.vocabulary;
        for (auto const& rule : r.rules)
            if (overlaps(terms, rule.requires_any))
                words = join(words, rule.terms);
        return words;
    }
    Words blocked(Record const& r, Words const& terms) const {
        Words words;
        for (auto const& rule : r.rules)
            if (!overlaps(terms, rule.requires_any))
                words = join(words, rule.terms);
        return words;
    }
    Words action_evidence(Record const& r, Words const& terms) const {
        auto primary = intersect(r.primary, r.purpose);
        if (overlaps(terms, join(r.primary, r.alias_action)))
            return join(intersect(r.purpose, policy_.actions), primary);
        return primary;
    }
    bool partial(Record const& r, Query const& q, Words const& evidence, Words const& actions,
                 Words const& disabled) const {
        auto meaningful = minus(q.terms, policy_.stop);
        auto requested = intersect(q.terms, actions);
        auto operations = intersect(q.terms, policy_.actions);
        auto modifiers = overlaps(operations, policy_.inspection_actions)
                             ? join(policy_.modifiers, policy_.inspection_context)
                             : policy_.modifiers;
        auto matched = intersect(evidence, meaningful);
        return matched.size() >= 2 &&
               !minus(matched, join(join(join(policy_.actions, policy_.modifiers), requested),
                                    Words{r.domain}))
                    .empty() &&
               !requested.empty() && minus(operations, actions).empty() &&
               minus(minus(meaningful, evidence), modifiers).empty() &&
               !overlaps(q.terms, disabled) && !overlaps(q.terms, policy_.negations) &&
               (!q.domain.empty() || minus(intersect(q.terms, policy_.domains), evidence).empty());
    }
    Words domains_in(Words const& words) const {
        Words result;
        for (auto const& word : words) {
            if (has(policy_.domains, word))
                result.push_back(word);
            else if (word.ends_with("s") && has(policy_.domains, word.substr(0, word.size() - 1)))
                result.push_back(word.substr(0, word.size() - 1));
        }
        normalize(result);
        return result;
    }
    bool fuzzy(Record const& r, Query const& q, Words const& vocab, Words const& missing) const {
        auto domains = q.domain.empty() ? domains_in(q.terms) : Words{q.domain};
        if (domains.empty() ||
            (q.domain.empty() && !minus(domains, domains_in(r.alias_words)).empty()) ||
            missing.size() != 1)
            return false;
        auto const& word = missing.front();
        if (!domains_in(missing).empty())
            return false;
        Words targets;
        for (auto const& target : vocab)
            if (domains_in(Words{target}).empty())
                targets.push_back(target);
        for (auto const& group : policy_.fuzzy_groups)
            if (has(group, word) && overlaps(group, targets))
                return true;
        if (domains == Words{"browser"} && (word == "page" || word == "webpage"))
            return true;
        if (has(known_, word))
            return false;
        return std::any_of(targets.begin(), targets.end(),
                           [&](auto const& target) { return one_edit(word, target); });
    }
    std::vector<Ranked> recovery(Records const& visible, Query const& q,
                                 std::vector<Ranked> const& fuzzy_rows) const {
        auto meaningful = minus(q.terms, policy_.stop);
        if (meaningful.empty() || overlaps(q.terms, policy_.negations))
            return {};
        Stats pstats, istats;
        for (auto* r : visible) {
            pstats.add(r->purpose);
            istats.add(r->intent_doc);
        }
        struct Candidate {
            Record const* r;
            Words evidence, fuzzy;
            double purpose, intent, score = 0;
            std::vector<std::string> sources;
            bool authored = false;
        };
        std::vector<Candidate> pool;
        for (auto* r : visible) {
            auto structured = join(r->alias_words, vocabulary(*r, q.terms));
            Words evidence;
            if (!overlaps(q.terms, blocked(*r, q.terms))) {
                auto actions =
                    join(intersect(structured, policy_.actions), action_evidence(*r, q.terms));
                auto modifiers = overlaps(q.terms, policy_.inspection_actions)
                                     ? join(policy_.modifiers, policy_.inspection_context)
                                     : policy_.modifiers;
                for (auto const& intent : r->intents) {
                    auto matched =
                        intersect(meaningful, join(join(structured, r->purpose), intent.words));
                    auto objects = minus(
                        join(join(structured, r->purpose), minus(intent.words, intent.leading)),
                        join(join(policy_.actions, modifiers), Words{r->domain}));
                    if (matched.size() >= 2 && overlaps(matched, objects) &&
                        (!q.domain.empty() ||
                         minus(matched, join(join(policy_.actions, modifiers), Words{r->domain}))
                                 .size() >= 2) &&
                        minus(minus(intersect(q.terms, policy_.actions), actions), intent.words)
                            .empty() &&
                        minus(minus(meaningful, matched), modifiers).empty() &&
                        (!q.domain.empty() ||
                         minus(intersect(q.terms, policy_.domains), matched).empty()))
                        evidence = join(evidence, matched);
                }
            }
            auto found = std::find_if(fuzzy_rows.begin(), fuzzy_rows.end(),
                                      [&](auto const& f) { return f.alias == r->alias; });
            if (evidence.empty() && found == fuzzy_rows.end())
                continue;
            bool authored = !evidence.empty();
            pool.push_back({r,
                            std::move(evidence),
                            found == fuzzy_rows.end() ? Words{} : found->matched,
                            pstats.evaluate(r->purpose, meaningful).score,
                            istats.evaluate(r->intent_doc, meaningful).score,
                            0,
                            {},
                            authored});
        }
        auto order = [&](std::string const& source, auto key, auto include) {
            std::vector<std::pair<double, Candidate*>> route;
            for (auto& c : pool)
                if (include(c))
                    route.emplace_back(key(c), &c);
            std::sort(route.begin(), route.end(), [](auto const& a, auto const& b) {
                return a.first != b.first ? a.first > b.first
                                          : a.second->r->alias < b.second->r->alias;
            });
            std::size_t rank = 0;
            for (auto [_, c] : route) {
                c->score += 1. / (60. + static_cast<double>(++rank));
                c->sources.push_back(source);
            }
        };
        order(
            "structured",
            [&](auto const& c) {
                return static_cast<double>(
                    intersect(meaningful, join(c.r->alias_words, vocabulary(*c.r, q.terms)))
                        .size());
            },
            [](auto const&) { return true; });
        order(
            "purpose", [](auto const& c) { return c.purpose; },
            [](auto const& c) { return c.purpose > 0; });
        order(
            "intent", [](auto const& c) { return c.intent; },
            [](auto const& c) { return c.authored && c.intent > 0; });
        std::size_t rank = 0;
        for (auto const& row : fuzzy_rows) {
            auto it = std::find_if(pool.begin(), pool.end(),
                                   [&](auto const& c) { return c.r->alias == row.alias; });
            if (it != pool.end()) {
                it->score += 1. / (60. + static_cast<double>(++rank));
                it->sources.push_back("fuzzy");
            }
        }
        std::sort(pool.begin(), pool.end(), [](auto const& a, auto const& b) {
            return a.score != b.score ? a.score > b.score : a.r->alias < b.r->alias;
        });
        std::vector<Ranked> result;
        result.reserve(pool.size());
        for (auto& c : pool) {
            auto matched = join(c.evidence, c.fuzzy);
            result.push_back({c.r->alias,
                              static_cast<std::uint64_t>(std::nearbyint(c.score * 1'000'000)), 0,
                              matched, minus(meaningful, matched), true, std::move(c.sources)});
        }
        return result;
    }
    Words document(Record const& r, Words const& words) const {
        auto result = r.domain_base;
        for (auto const& rule : r.rules)
            if (overlaps(words, rule.requires_any))
                result = join(result, rule.domain_terms);
        return result;
    }
    std::vector<Ranked> domain_rank(Records const& visible, Query const& q,
                                    Words const& words) const {
        auto meaningful = minus(minus(words, policy_.stop), q.domain_words);
        auto normalized = nouns(meaningful);
        if (normalized.empty())
            return {};
        std::vector<Words> documents;
        documents.reserve(visible.size());
        Stats stats;
        for (auto* r : visible) {
            documents.push_back(minus(document(*r, words), q.domain_words));
            stats.add(documents.back());
        }
        std::vector<Ranked> ranked;
        for (std::size_t i = 0; i < visible.size(); ++i) {
            auto e = stats.evaluate(documents[i], normalized);
            if (e.matched.empty() || (q.domain.empty() && e.matched.size() < 2))
                continue;
            Words matches;
            for (auto const& word : meaningful)
                if (has(e.matched, noun(word)))
                    matches.push_back(word);
            ranked.push_back({visible[i]->alias,
                              std::max<std::uint64_t>(1, static_cast<std::uint64_t>(
                                                             std::nearbyint(e.score * 1'000'000))),
                              0,
                              matches,
                              minus(meaningful, matches),
                              true,
                              {}});
        }
        std::sort(ranked.begin(), ranked.end(), by_score);
        return ranked;
    }

  public:
    explicit Index(Manifest manifest)
        : generation_(manifest.generation), policy_(std::move(manifest.policy)) {
        for (auto* words :
             {&policy_.stop, &policy_.actions, &policy_.modifiers, &policy_.inspection_actions,
              &policy_.inspection_context, &policy_.domains, &policy_.negations})
            normalize(*words);
        for (auto& words : policy_.fuzzy_groups)
            normalize(words);
        std::sort(manifest.records.begin(), manifest.records.end(),
                  [](auto const& a, auto const& b) { return a.alias < b.alias; });
        std::string previous;
        for (auto& r : manifest.records) {
            if (r.alias.empty() || r.lower_alias.empty() || r.alias == previous)
                return;
            previous = r.alias;
            prepared(r);
            known_.insert(known_.end(), r.alias_words.begin(), r.alias_words.end());
            known_.insert(known_.end(), r.vocabulary.begin(), r.vocabulary.end());
            for (auto const& rule : r.rules)
                known_.insert(known_.end(), rule.terms.begin(), rule.terms.end());
            purpose_all_.add(r.purpose);
            purpose_domains_[r.domain].add(r.purpose);
        }
        normalize(known_);
        records_ = std::move(manifest.records);
        code_ = CatalogCode::ok;
    }
    CatalogBuild build_receipt() const noexcept {
        return {code_, generation_};
    }
    Plan keywords(Query q) const {
        if (code_ != CatalogCode::ok)
            return {code_, {}, {}, {}};
        Records visible;
        if (!prepare_query(q, visible))
            return {CatalogCode::invalid_request, {}, {}, {}};
        Plan result;
        if (q.raw.empty())
            return result;
        auto meaningful = minus(q.terms, policy_.stop);
        auto stats = &purpose_all_;
        Stats empty;
        if (!q.domain.empty()) {
            auto it = purpose_domains_.find(q.domain);
            stats = it == purpose_domains_.end() ? &empty : &it->second;
        }
        struct Near {
            std::size_t coverage;
            unsigned scope;
            Ranked row;
        };
        std::vector<Near> near;
        auto base = std::max<std::uint64_t>(6, q.terms.size() + 1);
        for (auto const& r : records_) {
            auto object_words = vocabulary(r, q.terms);
            auto object_matches = intersect(q.terms, object_words),
                 alias_matches = intersect(q.terms, r.alias_words);
            auto matched = join(alias_matches, object_matches);
            auto coverage = matched.size();
            unsigned tier = 0;
            if (q.raw == r.alias)
                tier = 6;
            else if (!q.lower.empty() && q.lower == r.lower_alias)
                tier = 5;
            else if (!q.terms.empty() &&
                     (q.terms == r.alias_words ||
                      (minus(q.terms, object_words) == minus(r.alias_words, object_words) &&
                       overlaps(q.terms, object_words) && overlaps(r.alias_words, object_words))))
                tier = 4;
            else if (!q.terms.empty() && matched == q.terms)
                tier = 3;
            bool filters = has(q.selected, r.alias);
            if (!q.lower.empty() && q.terms.empty() && r.lower_alias != q.lower)
                continue;
            unsigned scope = r.scope.empty() || overlaps(q.terms, r.scope) ? 1 : 0;
            auto p = (!q.domain.empty() && q.domain != r.domain)
                         ? Evidence{}
                         : stats->evaluate(r.purpose, meaningful);
            auto evidence = join(matched, p.matched), disabled = blocked(r, q.terms);
            auto action =
                join(join(intersect(matched, policy_.actions), intersect(q.terms, r.alias_action)),
                     action_evidence(r, q.terms));
            bool anchor = !q.domain.empty() ||
                          !minus(matched, join(policy_.actions, Words{r.domain})).empty() ||
                          minus(p.matched, policy_.actions).size() >= 2;
            auto meaningful_evidence = intersect(evidence, meaningful);
            bool purpose =
                !minus(p.matched, matched).empty() && meaningful_evidence.size() >= 2 && anchor &&
                static_cast<double>(meaningful_evidence.size()) /
                        static_cast<double>(std::max<std::size_t>(1, meaningful.size())) >=
                    .6 &&
                minus(intersect(q.terms, policy_.actions), action).empty() &&
                minus(minus(meaningful, evidence), policy_.modifiers).empty() &&
                !overlaps(q.terms, disabled) && !overlaps(q.terms, policy_.negations);
            if (!tier && (purpose || (anchor && partial(r, q, evidence, action, disabled))))
                tier = 2;
            if (!q.terms.empty() && !tier) {
                auto missing = minus(q.terms, matched);
                if (filters && coverage + (!q.domain.empty()) >= 2 &&
                    fuzzy(r, q, join(r.alias_words, object_words), missing) &&
                    overlaps(matched, r.objects))
                    near.push_back(
                        {coverage, scope, {r.alias, 0, 0, matched, std::move(missing), true, {}}});
                continue;
            }
            result.query_matches.push_back(r.alias);
            if (!filters)
                continue;
            Ranked row{r.alias, 0, tier, {}, {}, false, {}};
            if (tier == 2) {
                auto unmatched = minus(meaningful, evidence);
                auto score = std::nearbyint(1000 * p.score) + static_cast<double>(coverage) * 250 +
                             static_cast<double>(scope) * 50 -
                             static_cast<double>(unmatched.size()) * 150;
                row.score = static_cast<std::uint64_t>(std::max(0., score));
                if (!unmatched.empty()) {
                    row.matched = std::move(meaningful_evidence);
                    row.unmatched = std::move(unmatched);
                    row.show_evidence = true;
                }
            } else {
                row.score =
                    (((tier > 4 ? tier - 4 : 0) * base + coverage) * base + tier) * base + scope;
                if (tier >= 3)
                    row.score += 10'000'000 * std::max(1u, tier - 3);
            }
            result.rows.push_back(std::move(row));
        }
        std::sort(result.rows.begin(), result.rows.end(), by_score);
        if (result.rows.empty() && result.query_matches.empty()) {
            std::sort(near.begin(), near.end(), [](auto const& a, auto const& b) {
                return a.coverage != b.coverage ? a.coverage > b.coverage
                       : a.scope != b.scope     ? a.scope > b.scope
                                                : a.row.alias < b.row.alias;
            });
            std::vector<Ranked> fuzzy_rows;
            for (auto& f : near)
                fuzzy_rows.push_back(std::move(f.row));
            result.suggestions = recovery(visible, q, fuzzy_rows);
        }
        return result;
    }
    Plan domain(Query q) const {
        if (code_ != CatalogCode::ok)
            return {code_, {}, {}, {}};
        Records visible;
        if (!prepare_query(q, visible))
            return {CatalogCode::invalid_request, {}, {}, {}};
        Plan result;
        if (q.lower.empty())
            return result;
        auto exact = std::find_if(records_.begin(), records_.end(),
                                  [&](auto const& r) { return r.lower_alias == q.lower; });
        bool excluded = exact != records_.end() && !has(q.selected, exact->alias);
        auto selected_exact = std::find_if(visible.begin(), visible.end(),
                                           [&](auto* r) { return r->lower_alias == q.lower; });
        if (selected_exact != visible.end()) {
            result.rows.push_back({(*selected_exact)->alias, 1, 0, q.terms, {}, true, {}});
            return result;
        }
        if (excluded)
            return result;
        result.rows = domain_rank(visible, q, q.terms);
        if (!result.rows.empty() || q.domain.empty() || visible.empty())
            return result;
        Words known;
        for (auto* r : visible)
            known = join(known, document(*r, q.terms));
        std::map<std::string, Ranked, std::less<>> alternatives;
        for (auto const& word : minus(minus(minus(q.terms, policy_.stop), q.domain_words), known))
            for (auto const& target : known)
                if (one_edit(word, target)) {
                    for (auto row : domain_rank(visible, q,
                                                join(minus(q.terms, Words{word}), Words{target}))) {
                        auto* r = lookup(row.alias);
                        if (!r)
                            continue;
                        auto original = document(*r, q.terms);
                        auto remaining = minus(minus(q.terms, policy_.stop), Words{q.domain});
                        row.matched.clear();
                        for (auto const& term : remaining)
                            if (has(original, noun(term)))
                                row.matched.push_back(term);
                        row.unmatched = minus(remaining, row.matched);
                        row.sources = {"fuzzy"};
                        auto it = alternatives.find(row.alias);
                        if (it == alternatives.end() || row.score > it->second.score) {
                            auto key = row.alias;
                            alternatives.insert_or_assign(std::move(key), std::move(row));
                        }
                    }
                }
        for (auto& [_, row] : alternatives)
            result.suggestions.push_back(std::move(row));
        std::sort(result.suggestions.begin(), result.suggestions.end(), by_score);
        return result;
    }
};
}
