#pragma once
#include "../include/pal_native/transfer.hpp"
#include "discovery_catalog.hpp"
#include <cmath>
#include <span>
#include <tuple>
#include <iterator>
#include <limits>
#include <map>
#include <string_view>
#include <utility>

namespace pal::native_v1::execution::search {
using Words = std::vector<std::string>;
using WordView = std::span<const std::string>;
inline void normalize(Words* words) {
    std::ranges::sort(*words);
    words->erase(std::unique(words->begin(), words->end()), words->end());
}
inline bool has(WordView words, std::string_view word) {
    return std::binary_search(words.begin(), words.end(), word);
}
inline Words join(WordView a, WordView b) {
    Words result;
    result.reserve(a.size() + b.size());
    std::set_union(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(result));
    return result;
}
inline Words intersect(WordView a, WordView b) {
    Words result;
    result.reserve(std::min(a.size(), b.size()));
    std::set_intersection(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(result));
    return result;
}
inline Words minus(WordView a, WordView b) {
    Words result;
    result.reserve(a.size());
    std::set_difference(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(result));
    return result;
}
inline bool overlaps(WordView a, WordView b) {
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
inline std::string noun(std::string_view word) {
    if (!std::all_of(word.begin(), word.end(), [](unsigned char c) { return c < 128; }))
        return std::string(word);
    if (word.size() > 4 && word.ends_with("ies"))
        return std::string(word.substr(0, word.size() - 3)) + "y";
    if (word.size() > 3 && word.ends_with("s") && !word.ends_with("ss") && !word.ends_with("us") &&
        !word.ends_with("is"))
        return std::string(word.substr(0, word.size() - 1));
    return std::string(word);
}
inline Words nouns(WordView words) {
    Words result;
    result.reserve(words.size());
    for (std::string_view word : words)
        result.push_back(noun(word));
    normalize(&result);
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
inline bool one_edit(std::string_view left, std::string_view right) {
    auto lhs = codepoints(left), rhs = codepoints(right);
    std::span<const std::string_view> a = lhs.size() <= rhs.size() ? lhs : rhs,
                                      b = lhs.size() <= rhs.size() ? rhs : lhs;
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
    Words alias_words, alias_action, objects, vocabulary{}, scope{}, purpose, primary,
        domain_base{}, intent_doc{};
    std::vector<Rule> rules{};
    std::vector<Intent> intents{};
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
    auto order_key() const noexcept {
        return std::pair{std::numeric_limits<std::uint64_t>::max() - score,
                         std::string_view(alias)};
    }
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
    void add(WordView words) {
        ++count;
        total += words.size();
        for (auto word = words.begin(); word != words.end(); ++word)
            ++frequency[*word];
    }
    Evidence evaluate(WordView doc, WordView query) const {
        Evidence result{0, intersect(doc, query)};
        double average =
            count && total ? static_cast<double>(total) / static_cast<double>(count) : 1.;
        for (std::string_view word : result.matched) {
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

    static void prepared(Record* r) {
        for (auto* words : {&r->alias_words, &r->alias_action, &r->objects, &r->vocabulary,
                            &r->scope, &r->purpose, &r->primary, &r->domain_base, &r->intent_doc})
            normalize(words);
        for (auto rule_it = (r->rules).begin(); rule_it != (r->rules).end(); ++rule_it) {
            auto* rule = &*rule_it;
            normalize(&rule->requires_any);
            normalize(&rule->terms);
            normalize(&rule->domain_terms);
        }
        for (auto intent_it = (r->intents).begin(); intent_it != (r->intents).end(); ++intent_it) {
            auto* intent = &*intent_it;
            normalize(&intent->words);
            normalize(&intent->leading);
        }
    }
    Record const* lookup(std::string_view alias) const {
        auto it = std::ranges::lower_bound(records_, alias, {}, &Record::alias);
        return it == records_.end() || it->alias != alias ? nullptr : &*it;
    }
    bool prepare_query(Query* q, Records* visible) const {
        normalize(&q->terms);
        normalize(&q->domain_words);
        // Bound the integer tier score, whose largest term is cubic in the
        // number of query words. The ordinary request domain is far smaller.
        if (q->terms.size() > 1'000'000 ||
            !std::is_sorted(q->selected.begin(), q->selected.end()) ||
            std::adjacent_find(q->selected.begin(), q->selected.end()) != q->selected.end())
            return false;
        visible->reserve(q->selected.size());
        for (std::string_view alias : q->selected) {
            auto* r = lookup(alias);
            if (!r || (!q->domain.empty() && r->domain != q->domain))
                return false;
            visible->push_back(r);
        }
        return true;
    }
    Words vocabulary(Record const* r, WordView terms) const {
        auto words = r->vocabulary;
        for (auto rule = r->rules.cbegin(); rule != r->rules.cend(); ++rule)
            if (overlaps(terms, rule->requires_any))
                words.insert(words.end(), rule->terms.begin(), rule->terms.end());
        normalize(&words);
        return words;
    }
    Words blocked(Record const* r, WordView terms) const {
        Words words;
        for (auto rule = r->rules.cbegin(); rule != r->rules.cend(); ++rule)
            if (!overlaps(terms, rule->requires_any))
                words.insert(words.end(), rule->terms.begin(), rule->terms.end());
        normalize(&words);
        return words;
    }
    Words action_evidence(Record const* r, WordView terms) const {
        auto primary = intersect(r->primary, r->purpose);
        if (overlaps(terms, join(r->primary, r->alias_action)))
            return join(intersect(r->purpose, policy_.actions), primary);
        return primary;
    }
    bool partial(Record const* r, Query const* q, WordView evidence, WordView actions,
                 WordView disabled) const {
        auto meaningful = minus(q->terms, policy_.stop);
        auto requested = intersect(q->terms, actions);
        auto operations = intersect(q->terms, policy_.actions);
        auto modifiers = overlaps(operations, policy_.inspection_actions)
                             ? join(policy_.modifiers, policy_.inspection_context)
                             : policy_.modifiers;
        auto matched = intersect(evidence, meaningful);
        return matched.size() >= 2 &&
               !minus(matched, join(join(join(policy_.actions, policy_.modifiers), requested),
                                    Words{r->domain}))
                    .empty() &&
               !requested.empty() && minus(operations, actions).empty() &&
               minus(minus(meaningful, evidence), modifiers).empty() &&
               !overlaps(q->terms, disabled) && !overlaps(q->terms, policy_.negations) &&
               (!q->domain.empty() ||
                minus(intersect(q->terms, policy_.domains), evidence).empty());
    }
    Words domains_in(WordView words) const {
        Words result;
        for (auto it = words.begin(); it != words.end(); ++it) {
            auto* word = &*it;
            if (has(policy_.domains, *word))
                result.push_back(*word);
            else if (word->ends_with("s") &&
                     has(policy_.domains, word->substr(0, word->size() - 1)))
                result.push_back(word->substr(0, word->size() - 1));
        }
        normalize(&result);
        return result;
    }
    bool fuzzy(Record const* r, Query const* q, WordView vocab, WordView missing) const {
        auto domains = q->domain.empty() ? domains_in(q->terms) : Words{q->domain};
        if (domains.empty() ||
            (q->domain.empty() && !minus(domains, domains_in(r->alias_words)).empty()) ||
            missing.size() != 1)
            return false;
        std::string_view word = missing.front();
        if (!domains_in(missing).empty())
            return false;
        Words targets;
        for (auto target = vocab.begin(); target != vocab.end(); ++target)
            if (domains_in(WordView{&*target, 1}).empty())
                targets.push_back(*target);
        for (WordView group : policy_.fuzzy_groups)
            if (has(group, word) && overlaps(group, targets))
                return true;
        if (domains == Words{"browser"} && (word == "page" || word == "webpage"))
            return true;
        if (has(known_, word))
            return false;
        return std::any_of(targets.begin(), targets.end(),
                           [word](std::string_view target) { return one_edit(word, target); });
    }
    void recovery(std::vector<Ranked>* result, std::span<Record const* const> visible,
                  Query const* q, std::span<Ranked const> fuzzy_rows) const {
        auto meaningful = minus(q->terms, policy_.stop);
        if (meaningful.empty() || overlaps(q->terms, policy_.negations))
            return;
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
            auto order_key() const noexcept {
                return std::pair{-score, std::string_view(r->alias)};
            }
        };
        std::vector<Candidate> pool;
        for (auto* r : visible) {
            auto structured = join(r->alias_words, vocabulary(r, q->terms));
            Words evidence;
            if (!overlaps(q->terms, blocked(r, q->terms))) {
                auto actions =
                    join(intersect(structured, policy_.actions), action_evidence(r, q->terms));
                auto modifiers = overlaps(q->terms, policy_.inspection_actions)
                                     ? join(policy_.modifiers, policy_.inspection_context)
                                     : policy_.modifiers;
                for (auto intent_it = (r->intents).begin(); intent_it != (r->intents).end();
                     ++intent_it) {
                    auto* intent = &*intent_it;
                    auto matched =
                        intersect(meaningful, join(join(structured, r->purpose), intent->words));
                    auto objects = minus(
                        join(join(structured, r->purpose), minus(intent->words, intent->leading)),
                        join(join(policy_.actions, modifiers), Words{r->domain}));
                    if (matched.size() >= 2 && overlaps(matched, objects) &&
                        (!q->domain.empty() ||
                         minus(matched, join(join(policy_.actions, modifiers), Words{r->domain}))
                                 .size() >= 2) &&
                        minus(minus(intersect(q->terms, policy_.actions), actions), intent->words)
                            .empty() &&
                        minus(minus(meaningful, matched), modifiers).empty() &&
                        (!q->domain.empty() ||
                         minus(intersect(q->terms, policy_.domains), matched).empty()))
                        evidence.insert(evidence.end(), matched.begin(), matched.end());
                }
            }
            normalize(&evidence);
            auto found = std::ranges::find(fuzzy_rows, r->alias, &Ranked::alias);
            if (evidence.empty() && found == fuzzy_rows.end())
                continue;
            bool authored = !evidence.empty();
            pool.push_back({r,
                            transfer::move(evidence),
                            found == fuzzy_rows.end() ? Words{} : found->matched,
                            pstats.evaluate(r->purpose, meaningful).score,
                            istats.evaluate(r->intent_doc, meaningful).score,
                            0,
                            {},
                            authored});
        }
        auto order = [pool = &pool](std::string_view source, auto key, auto include) {
            std::vector<std::pair<double, Candidate*>> route;
            for (auto c = pool->begin(); c != pool->end(); ++c)
                if (include(&*c))
                    route.emplace_back(key(&*c), &*c);
            std::sort(route.begin(), route.end(), [](auto a, auto b) {
                return a.first != b.first ? a.first > b.first
                                          : a.second->r->alias < b.second->r->alias;
            });
            std::size_t rank = 0;
            for (auto rank_entry : route) {
                auto* c = rank_entry.second;
                c->score += 1. / (60. + static_cast<double>(++rank));
                c->sources.emplace_back(source);
            }
        };
        order(
            "structured",
            [this, terms = WordView{q->terms},
             meaningful = WordView{meaningful}](Candidate const* c) {
                return static_cast<double>(
                    intersect(meaningful, join(c->r->alias_words, vocabulary(c->r, terms))).size());
            },
            [](Candidate const*) { return true; });
        order(
            "purpose", [](Candidate const* c) { return c->purpose; },
            [](Candidate const* c) { return c->purpose > 0; });
        order(
            "intent", [](Candidate const* c) { return c->intent; },
            [](Candidate const* c) { return c->authored && c->intent > 0; });
        std::size_t rank = 0;
        for (auto row = fuzzy_rows.begin(); row != fuzzy_rows.end(); ++row) {
            auto it = pool.begin();
            while (it != pool.end() && it->r->alias != row->alias)
                ++it;
            if (it != pool.end()) {
                it->score += 1. / (60. + static_cast<double>(++rank));
                it->sources.push_back("fuzzy");
            }
        }
        std::ranges::sort(pool, {}, &Candidate::order_key);

        result->reserve(pool.size());
        for (auto c_it = (pool).begin(); c_it != (pool).end(); ++c_it) {
            auto* c = &*c_it;
            auto matched = join(c->evidence, c->fuzzy);
            result->push_back(
                {c->r->alias, static_cast<std::uint64_t>(std::nearbyint(c->score * 1'000'000)), 0,
                 matched, minus(meaningful, matched), true, std::exchange(c->sources, {})});
        }
    }
    Words document(Record const* r, WordView words) const {
        auto result = r->domain_base;
        for (auto rule = r->rules.cbegin(); rule != r->rules.cend(); ++rule)
            if (overlaps(words, rule->requires_any))
                result.insert(result.end(), rule->domain_terms.begin(), rule->domain_terms.end());
        normalize(&result);
        return result;
    }
    void domain_rank(std::vector<Ranked>* ranked, std::span<Record const* const> visible,
                     Query const* q, WordView words) const {
        auto meaningful = minus(minus(words, policy_.stop), q->domain_words);
        auto normalized = nouns(meaningful);
        if (normalized.empty())
            return;
        std::vector<Words> documents;
        documents.reserve(visible.size());
        Stats stats;
        for (auto* r : visible) {
            documents.push_back(minus(document(r, words), q->domain_words));
            stats.add(documents.back());
        }

        for (std::size_t i = 0; i < visible.size(); ++i) {
            auto e = stats.evaluate(documents[i], normalized);
            if (e.matched.empty() || (q->domain.empty() && e.matched.size() < 2))
                continue;
            Words matches;
            for (auto word = meaningful.cbegin(); word != meaningful.cend(); ++word)
                if (has(e.matched, noun(*word)))
                    matches.push_back(*word);
            ranked->push_back({visible[i]->alias,
                               std::max<std::uint64_t>(1, static_cast<std::uint64_t>(
                                                              std::nearbyint(e.score * 1'000'000))),
                               0,
                               matches,
                               minus(meaningful, matches),
                               true,
                               {}});
        }
        std::ranges::sort(*ranked, {}, &Ranked::order_key);
    }

  public:
    explicit Index(Manifest manifest)
        : generation_(manifest.generation), policy_(std::exchange(manifest.policy, {})),
          records_(transfer::move(manifest).records) {
        for (auto* words :
             {&policy_.stop, &policy_.actions, &policy_.modifiers, &policy_.inspection_actions,
              &policy_.inspection_context, &policy_.domains, &policy_.negations})
            normalize(words);
        for (auto group = policy_.fuzzy_groups.begin(); group != policy_.fuzzy_groups.end();
             ++group)
            normalize(&*group);
        std::ranges::sort(records_, {}, &Record::alias);
        std::string previous;
        for (auto r_it = (records_).begin(); r_it != (records_).end(); ++r_it) {
            auto* r = &*r_it;
            if (r->alias.empty() || r->lower_alias.empty() || r->alias == previous)
                return;
            previous.assign(r->alias);
            prepared(r);
            known_.insert(known_.end(), r->alias_words.begin(), r->alias_words.end());
            known_.insert(known_.end(), r->vocabulary.begin(), r->vocabulary.end());
            for (auto rule = r->rules.cbegin(); rule != r->rules.cend(); ++rule)
                known_.insert(known_.end(), rule->terms.begin(), rule->terms.end());
            purpose_all_.add(r->purpose);
            purpose_domains_[r->domain].add(r->purpose);
        }
        normalize(&known_);

        code_ = CatalogCode::ok;
    }
    CatalogBuild build_receipt() const noexcept {
        return {code_, generation_};
    }
    Plan keywords(Query q) const {
        if (code_ != CatalogCode::ok)
            return {code_, {}, {}, {}};
        Records visible;
        if (!prepare_query(&q, &visible))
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
            auto order_key() const noexcept {
                return std::tuple{std::numeric_limits<std::size_t>::max() - coverage,
                                  std::numeric_limits<unsigned>::max() - scope,
                                  std::string_view(row.alias)};
            }
        };
        std::vector<Near> near;
        auto base = std::max<std::uint64_t>(6, q.terms.size() + 1);
        for (auto r_it = (records_).begin(); r_it != (records_).end(); ++r_it) {
            auto* r = &*r_it;
            auto object_words = vocabulary(r, q.terms);
            auto object_matches = intersect(q.terms, object_words),
                 alias_matches = intersect(q.terms, r->alias_words);
            auto matched = join(alias_matches, object_matches);
            auto coverage = matched.size();
            unsigned tier = 0;
            if (q.raw == r->alias)
                tier = 6;
            else if (!q.lower.empty() && q.lower == r->lower_alias)
                tier = 5;
            else if (!q.terms.empty() &&
                     (q.terms == r->alias_words ||
                      (minus(q.terms, object_words) == minus(r->alias_words, object_words) &&
                       overlaps(q.terms, object_words) && overlaps(r->alias_words, object_words))))
                tier = 4;
            else if (!q.terms.empty() && matched == q.terms)
                tier = 3;
            bool filters = has(q.selected, r->alias);
            if (!q.lower.empty() && q.terms.empty() && r->lower_alias != q.lower)
                continue;
            unsigned scope = r->scope.empty() || overlaps(q.terms, r->scope) ? 1 : 0;
            auto p = (!q.domain.empty() && q.domain != r->domain)
                         ? Evidence{}
                         : stats->evaluate(r->purpose, meaningful);
            auto evidence = join(matched, p.matched), disabled = blocked(r, q.terms);
            auto action =
                join(join(intersect(matched, policy_.actions), intersect(q.terms, r->alias_action)),
                     action_evidence(r, q.terms));
            bool anchor = !q.domain.empty() ||
                          !minus(matched, join(policy_.actions, Words{r->domain})).empty() ||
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
            if (!tier && (purpose || (anchor && partial(r, &q, evidence, action, disabled))))
                tier = 2;
            if (!q.terms.empty() && !tier) {
                auto missing = minus(q.terms, matched);
                if (filters && coverage + (!q.domain.empty()) >= 2 &&
                    fuzzy(r, &q, join(r->alias_words, object_words), missing) &&
                    overlaps(matched, r->objects))
                    near.push_back({coverage,
                                    scope,
                                    {r->alias, 0, 0, matched, transfer::move(missing), true, {}}});
                continue;
            }
            result.query_matches.push_back(r->alias);
            if (!filters)
                continue;
            std::uint64_t estimate = 0;
            if (tier == 2) {
                auto unmatched = minus(meaningful, evidence);
                auto score = std::nearbyint(1000 * p.score) + static_cast<double>(coverage) * 250 +
                             static_cast<double>(scope) * 50 -
                             static_cast<double>(unmatched.size()) * 150;
                estimate = static_cast<std::uint64_t>(std::max(0., score));
                if (!unmatched.empty()) {
                    result.rows.push_back({r->alias,
                                           estimate,
                                           tier,
                                           transfer::move(meaningful_evidence),
                                           transfer::move(unmatched),
                                           true,
                                           {}});
                    continue;
                }
            } else {
                estimate =
                    (((tier > 4 ? tier - 4 : 0) * base + coverage) * base + tier) * base + scope;
                if (tier >= 3)
                    estimate += 10'000'000 * std::max(1u, tier - 3);
            }
            result.rows.push_back({r->alias, estimate, tier, {}, {}, false, {}});
        }
        std::ranges::sort(result.rows, {}, &Ranked::order_key);
        if (result.rows.empty() && result.query_matches.empty()) {
            std::ranges::sort(near, {}, &Near::order_key);
            std::vector<Ranked> fuzzy_rows;
            for (auto f = near.begin(); f != near.end(); ++f)
                fuzzy_rows.push_back(std::exchange(f->row, {}));
            recovery(&result.suggestions, visible, &q, fuzzy_rows);
        }
        return result;
    }
    Plan domain(Query q) const {
        if (code_ != CatalogCode::ok)
            return {code_, {}, {}, {}};
        Records visible;
        if (!prepare_query(&q, &visible))
            return {CatalogCode::invalid_request, {}, {}, {}};
        Plan result;
        if (q.lower.empty())
            return result;
        auto exact = std::ranges::find(records_, q.lower, &Record::lower_alias);
        bool excluded = exact != records_.end() && !has(q.selected, exact->alias);
        auto selected_exact = std::find_if(
            visible.begin(), visible.end(),
            [key = std::string_view(q.lower)](auto* r) { return r->lower_alias == key; });
        if (selected_exact != visible.end()) {
            result.rows.push_back({(*selected_exact)->alias, 1, 0, q.terms, {}, true, {}});
            return result;
        }
        if (excluded)
            return result;
        domain_rank(&result.rows, visible, &q, q.terms);
        if (!result.rows.empty() || q.domain.empty() || visible.empty())
            return result;
        Words known;
        for (auto* r : visible) {
            auto words = document(r, q.terms);
            known.insert(known.end(), words.begin(), words.end());
        }
        normalize(&known);
        std::map<std::string, Ranked, std::less<>> alternatives;
        auto unknown = minus(minus(minus(q.terms, policy_.stop), q.domain_words), known);
        for (auto word = unknown.cbegin(); word != unknown.cend(); ++word)
            for (auto target = known.cbegin(); target != known.cend(); ++target)
                if (one_edit(*word, *target)) {
                    std::vector<Ranked> alternatives_for_word;
                    domain_rank(&alternatives_for_word, visible, &q,
                                join(minus(q.terms, Words{*word}), Words{*target}));
                    for (auto row = alternatives_for_word.cbegin();
                         row != alternatives_for_word.cend(); ++row) {
                        auto* r = lookup(row->alias);
                        if (!r)
                            continue;
                        auto it = alternatives.find(row->alias);
                        if (it != alternatives.end() && row->score <= it->second.score)
                            continue;
                        auto original = document(r, q.terms);
                        auto remaining = minus(minus(q.terms, policy_.stop), Words{q.domain});
                        Words matches;
                        for (auto term = remaining.cbegin(); term != remaining.cend(); ++term)
                            if (has(original, noun(*term)))
                                matches.push_back(*term);
                        auto missing = minus(remaining, matches);
                        alternatives.insert_or_assign(row->alias, Ranked{row->alias,
                                                                         row->score,
                                                                         row->tier,
                                                                         transfer::move(matches),
                                                                         transfer::move(missing),
                                                                         row->show_evidence,
                                                                         {"fuzzy"}});
                    }
                }
        for (auto it = alternatives.begin(); it != alternatives.end(); ++it)
            result.suggestions.push_back(std::exchange(it->second, {}));
        std::ranges::sort(result.suggestions, {}, &Ranked::order_key);
        return result;
    }
};
}
