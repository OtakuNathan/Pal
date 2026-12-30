#include "history/ollama_codec.hpp"
#include <iostream>

using namespace pal::native_v1::memory::ollama;

int main() {
    Endpoint endpoint{"http://localhost:11434/", "bge-m3", "5m", 120000};
    auto tags = request(endpoint, {});
    auto embed = request(endpoint, std::vector<std::string>{"清单\n\"test\"", "", "abc\\def"});
    auto* get = std::get_if<WireRequest>(&tags);
    auto* post = std::get_if<WireRequest>(&embed);
    if (!get || !post || get->body || !post->body || get->method != "GET" ||
        post->method != "POST" || get->url != "http://localhost:11434/api/tags" ||
        post->url != "http://localhost:11434/api/embed" || post->timeout_ms != 120000 ||
        post->headers.size() != 2 || get->headers.size() != 1)
        return 1;
    std::cout << *post->body << '\n';
    auto list = R"({"models":[{"name":"other"},{"name":" BGE-M3:latest ","digest":"pin"}]})";
    auto health = inventory(200, list, endpoint.model, "pin");
    auto* profile = std::get_if<Inventory>(&health);
    if (!profile || profile->installed != 2 || !profile->available || profile->digest != "pin")
        return 2;
    auto fails = [](auto outcome, Error expected) {
        auto* failure = std::get_if<Failure>(&outcome);
        return failure && failure->code == expected;
    };
    if (!fails(inventory(200, list, endpoint.model, "stale"), Error::digest_mismatch) ||
        !fails(inventory(200, list, "other", "pin"), Error::missing_digest) ||
        !fails(inventory(200, list, "missing", "pin"), Error::missing_model) ||
        !fails(inventory(503, list, "other"), Error::http_status) ||
        !fails(inventory(200, R"({"models":[{"name":"other","digest":"pin","digest":"x"}]})",
                         "other", "pin"),
               Error::invalid_rows))
        return 3;
    if (!fails(request(endpoint, std::vector<std::string>{}), Error::invalid_input) ||
        !fails(request(endpoint, std::vector<std::string>{"\xff"}), Error::invalid_input))
        return 4;
    if (!fails(vectors(200, R"({"embeddings":[[1]]})", 2, 0), Error::invalid_rows) ||
        !fails(vectors(200, R"({"embeddings":[[],[]]})", 2, 0), Error::invalid_dimension) ||
        !fails(vectors(200, R"({"embeddings":[[1],[1,2]]})", 2, 0), Error::invalid_dimension) ||
        !fails(vectors(200, R"({"embeddings":[[1]]})", 1, 2), Error::invalid_dimension) ||
        !fails(vectors(200, R"({"embeddings":[[true]]})", 1, 0), Error::invalid_number) ||
        !fails(vectors(200, R"({"embeddings":[[1e80]]})", 1, 0), Error::invalid_number) ||
        !fails(vectors(200, R"({"embeddings":[[0]],"embeddings":[[1]]})", 1, 0),
               Error::invalid_rows) ||
        !fails(vectors(200, "{", 1, 0), Error::invalid_json))
        return 5;
    std::string body;
    if (!std::getline(std::cin, body))
        return 6;
    auto decoded = vectors(200, pal::native_v1::transfer::move(body), 3, 2);
    auto* rows = std::get_if<Vectors>(&decoded);
    if (!rows)
        return 7;
    std::cout.precision(17);
    for (auto row = rows->cbegin(); row != rows->cend(); ++row)
        std::cout << row->front() << ' ' << row->back() << '\n';
}
