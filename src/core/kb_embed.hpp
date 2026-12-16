// PROJECT DOOMSDAY - local embedding pipeline for the knowledge base.
// No external embedding API is used. Two local embedders are provided:
//   builtin-hash  deterministic feature-hashing embedder (always available, no model)
//   gguf          a local GGUF embedding model loaded through llama.cpp
#pragma once

#include "json.hpp"

#include <memory>
#include <string>
#include <vector>

namespace dd {

struct EmbedderProfile {
    // builtin-hash or gguf
    std::string type = "builtin-hash";
    std::string name = "builtin-hash-v1";
    std::string version = "1";
    std::string model_path;      // for gguf
    std::string model_sha256;
    int dims = 256;
    std::string normalization = "l2";

    Json to_json() const;
    static EmbedderProfile from_json(const Json& j);
};

class Embedder {
public:
    virtual ~Embedder() = default;
    // Embed a batch of texts. Batch size is controlled by the caller/config.
    virtual bool embed(const std::vector<std::string>& texts, std::vector<std::vector<float>>& out,
                        std::string* err = nullptr) const = 0;
    virtual const EmbedderProfile& profile() const = 0;
};

// Built-in embedder: feature hashing of lowercase words into normalized dense vectors.
// Useful for offline semantic-ish retrieval without any model file. It is not a neural
// embedding model; retrieval quality is lower than a trained embedding model.
std::unique_ptr<Embedder> make_hash_embedder(int dims = 256);

// Local GGUF embedder. Returns nullptr and sets err when the model is missing or invalid.
std::unique_ptr<Embedder> make_gguf_embedder(const EmbedderProfile& profile, std::string* err = nullptr);

// Factory: builtin-hash or gguf. For gguf the model file must be available; if it is
// missing the factory returns nullptr with a clear error (the caller can fall back to
// keyword-only retrieval).
std::unique_ptr<Embedder> make_embedder(const EmbedderProfile& profile, std::string* err = nullptr);

std::vector<std::string> kb_embed_query_tokens(const std::string& text);
double kb_cosine(const std::vector<float>& a, const std::vector<float>& b);
void kb_l2_normalize(std::vector<float>& v);
std::string kb_vector_to_blob(const std::vector<float>& v);
std::vector<float> kb_blob_to_vector(const std::string& blob);

} // namespace dd
